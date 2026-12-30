// opensun-logind: the parts of systemd-logind's D-Bus API (org.freedesktop.login1)
// that desktops use, for illumos.
//
// Sessions: one per user that is at the seat, i.e. holds the DRM card or input
// devices seatd hands out (a display server or
// compositor). Its id is "c<uid>" and its object is
// /org/freedesktop/login1/session/c<uid>. The user that greetd runs the login
// screen as (GREETER_USER) gets class "greeter".
//
// What it does:
//   locking      Manager.LockSession(s)/LockSessions and Session.Lock emit the
//                session's Lock signal, which a screen locker (cosmic-greeter)
//                listens for; Unlock likewise.
//   power        PowerOff and Reboot run shutdown(8) for root and for users at
//                the seat (polkit's default for local active sessions). There is
//                no suspend on OpenSun yet: CanSuspend is "na".
//   inhibitors   Inhibit returns a file descriptor and is otherwise a no-op.
//   lookups      GetSession, GetSessionByPID, GetUser, GetUserByPID,
//                ListSessions, ListUsers.

use std::collections::HashSet;
use std::os::unix::fs::MetadataExt;
use std::path::Path;
use std::process::Command;
use zbus::fdo;
use zbus::message::Header;
use zbus::names::BusName;
use zbus::object_server::SignalEmitter;
use zbus::zvariant::{OwnedFd, OwnedObjectPath};
use zbus::{interface, Connection};

/// Device directories whose nodes only seatd hands out (they are 0600 root):
/// a process that holds one of them open is the seat's display server.
const SEAT_DEVICE_DIRS: &[&str] = &["/dev/dri", "/dev/input"];
const GREETER_USER: &str = "cosmic-greeter";
const SEAT: &str = "/org/freedesktop/login1/seat/seat0";

fn session_path(uid: u32) -> OwnedObjectPath {
    OwnedObjectPath::try_from(format!("/org/freedesktop/login1/session/c{uid}")).expect("valid path")
}

fn user_path(uid: u32) -> OwnedObjectPath {
    OwnedObjectPath::try_from(format!("/org/freedesktop/login1/user/_{uid}")).expect("valid path")
}

fn user_name(uid: u32) -> String {
    std::fs::read_to_string("/etc/passwd")
        .ok()
        .and_then(|p| {
            p.lines().find_map(|l| {
                let f: Vec<&str> = l.split(':').collect();
                (f.len() > 2 && f[2].parse::<u32>().ok() == Some(uid)).then(|| f[0].to_string())
            })
        })
        .unwrap_or_else(|| uid.to_string())
}

fn user_gid(uid: u32) -> u32 {
    std::fs::read_to_string("/etc/passwd")
        .ok()
        .and_then(|p| {
            p.lines().find_map(|l| {
                let f: Vec<&str> = l.split(':').collect();
                if f.len() > 3 && f[2].parse::<u32>().ok() == Some(uid) {
                    f[3].parse().ok()
                } else {
                    None
                }
            })
        })
        .unwrap_or(uid)
}

fn uid_of_pid(pid: u32) -> Option<u32> {
    std::fs::metadata(format!("/proc/{pid}")).ok().map(|m| m.uid())
}

/// A user in the password database. Objects are only made for these, so
/// callers cannot grow the daemon with made-up uids.
fn known_user(uid: u32) -> bool {
    uid == 0
        || std::fs::read_to_string("/etc/passwd").is_ok_and(|p| {
            p.lines().any(|l| l.split(':').nth(2).and_then(|f| f.parse::<u32>().ok()) == Some(uid))
        })
}

fn known(uid: u32) -> fdo::Result<u32> {
    if known_user(uid) {
        Ok(uid)
    } else {
        Err(fdo::Error::Failed(format!("No user with uid {uid}")))
    }
}

/// illumos 64-bit dev_t: the major number is the upper 32 bits. Clone opens
/// (DRM, evdev) change the minor, so compare majors.
fn major(rdev: u64) -> u64 {
    rdev >> 32
}

/// Majors of the seat's devices (DRM cards, evdev nodes).
fn seat_majors() -> HashSet<u64> {
    let mut out = HashSet::new();
    for d in SEAT_DEVICE_DIRS {
        let Ok(dir) = std::fs::read_dir(d) else { continue };
        for e in dir.flatten() {
            // metadata follows the /dev symlink to the /devices node.
            if let Ok(m) = std::fs::metadata(e.path()) {
                if m.rdev() != 0 {
                    out.insert(major(m.rdev()));
                }
            }
        }
    }
    out
}

/// Does PID hold one of the seat's devices open?
fn holds_seat_device(pid: u32, majors: &HashSet<u64>) -> bool {
    let Ok(fds) = std::fs::read_dir(format!("/proc/{pid}/fd")) else { return false };
    fds.flatten().any(|fd| {
        // /proc/<pid>/fd/<n> stats as the open file itself.
        std::fs::metadata(fd.path()).is_ok_and(|m| m.rdev() != 0 && majors.contains(&major(m.rdev())))
    })
}

/// Users whose processes hold a seat device: the compositor that seatd gave
/// the DRM card and input devices to. Program names prove nothing (anyone can
/// copy a binary to ~/sway), but these device nodes are root-only and seatd
/// only hands them to the session at the seat. Root (seatd, inputd) is
/// left out: root is allowed everything anyway.
fn seat_users() -> Vec<u32> {
    let majors = seat_majors();
    let mut out = HashSet::new();
    if majors.is_empty() {
        return Vec::new();
    }
    if let Ok(dir) = std::fs::read_dir("/proc") {
        for e in dir.flatten() {
            let Ok(pid) = e.file_name().to_string_lossy().parse::<u32>() else { continue };
            let Some(uid) = uid_of_pid(pid) else { continue };
            if uid != 0 && !out.contains(&uid) && holds_seat_device(pid, &majors) {
                out.insert(uid);
            }
        }
    }
    let mut v: Vec<u32> = out.into_iter().collect();
    v.sort();
    v
}

async fn caller_uid(conn: &Connection, hdr: &Header<'_>) -> fdo::Result<u32> {
    let sender = hdr.sender().ok_or_else(|| fdo::Error::AccessDenied("no sender".into()))?;
    let dbus = fdo::DBusProxy::new(conn).await?;
    dbus.get_connection_unix_user(BusName::from(sender.to_owned())).await
}

async fn caller_pid(conn: &Connection, hdr: &Header<'_>) -> fdo::Result<u32> {
    let sender = hdr.sender().ok_or_else(|| fdo::Error::AccessDenied("no sender".into()))?;
    let dbus = fdo::DBusProxy::new(conn).await?;
    dbus.get_connection_unix_process_id(BusName::from(sender.to_owned())).await
}

/// Make sure the session and user objects of UID exist.
async fn ensure(conn: &Connection, uid: u32) -> fdo::Result<()> {
    let uid = known(uid)?;
    let srv = conn.object_server();
    srv.at(session_path(uid), Session { uid, locked: false }).await?;
    srv.at(user_path(uid), User { uid }).await?;
    Ok(())
}

/// "c<uid>", or "" / "self" / "auto" for the caller's own session.
async fn session_uid(conn: &Connection, hdr: &Header<'_>, id: &str) -> fdo::Result<u32> {
    match id {
        "" | "self" | "auto" => caller_uid(conn, hdr).await,
        _ => id
            .strip_prefix('c')
            .and_then(|u| u.parse().ok())
            .ok_or_else(|| fdo::Error::Failed(format!("No session '{id}' known"))),
    }
}

async fn emit_lock(conn: &Connection, uid: u32, lock: bool) -> fdo::Result<()> {
    ensure(conn, uid).await?;
    let path = session_path(uid);
    let e = SignalEmitter::new(conn, path.clone())?;
    if lock {
        Session::lock_signal(&e).await?;
    } else {
        Session::unlock_signal(&e).await?;
    }
    Ok(())
}

/// Root and users at the seat may power off and reboot.
async fn may_power(conn: &Connection, hdr: &Header<'_>) -> fdo::Result<()> {
    let uid = caller_uid(conn, hdr).await?;
    if uid == 0 || seat_users().contains(&uid) {
        Ok(())
    } else {
        Err(fdo::Error::AccessDenied("only users at the seat may do this".into()))
    }
}

async fn shutdown(conn: &Connection, state: &str) -> fdo::Result<()> {
    let e = SignalEmitter::new(conn, "/org/freedesktop/login1")?;
    let _ = Manager::prepare_for_shutdown(&e, true).await;
    Command::new("/usr/sbin/shutdown")
        .args(["-y", "-g", "0", "-i", state])
        .spawn()
        .map_err(|err| fdo::Error::Failed(format!("shutdown: {err}")))?;
    Ok(())
}

struct Manager;

#[interface(name = "org.freedesktop.login1.Manager")]
impl Manager {
    async fn get_session(
        &self,
        #[zbus(connection)] conn: &Connection,
        #[zbus(header)] hdr: Header<'_>,
        session_id: &str,
    ) -> fdo::Result<OwnedObjectPath> {
        let uid = session_uid(conn, &hdr, session_id).await?;
        ensure(conn, uid).await?;
        Ok(session_path(uid))
    }

    #[zbus(name = "GetSessionByPID")]
    async fn get_session_by_pid(
        &self,
        #[zbus(connection)] conn: &Connection,
        #[zbus(header)] hdr: Header<'_>,
        pid: u32,
    ) -> fdo::Result<OwnedObjectPath> {
        let pid = if pid == 0 { caller_pid(conn, &hdr).await? } else { pid };
        let uid = uid_of_pid(pid).ok_or_else(|| fdo::Error::Failed(format!("PID {pid} does not belong to any known session")))?;
        ensure(conn, uid).await?;
        Ok(session_path(uid))
    }

    async fn get_user(&self, #[zbus(connection)] conn: &Connection, uid: u32) -> fdo::Result<OwnedObjectPath> {
        ensure(conn, uid).await?;
        Ok(user_path(uid))
    }

    #[zbus(name = "GetUserByPID")]
    async fn get_user_by_pid(&self, #[zbus(connection)] conn: &Connection, pid: u32) -> fdo::Result<OwnedObjectPath> {
        let uid = uid_of_pid(pid).ok_or_else(|| fdo::Error::Failed(format!("PID {pid} is unknown")))?;
        ensure(conn, uid).await?;
        Ok(user_path(uid))
    }

    /// (id, uid, user name, seat, object)
    async fn list_sessions(
        &self,
        #[zbus(connection)] conn: &Connection,
    ) -> fdo::Result<Vec<(String, u32, String, String, OwnedObjectPath)>> {
        let mut out = Vec::new();
        for uid in seat_users() {
            ensure(conn, uid).await?;
            out.push((format!("c{uid}"), uid, user_name(uid), "seat0".into(), session_path(uid)));
        }
        Ok(out)
    }

    async fn list_users(&self, #[zbus(connection)] conn: &Connection) -> fdo::Result<Vec<(u32, String, OwnedObjectPath)>> {
        let mut out = Vec::new();
        for uid in seat_users() {
            ensure(conn, uid).await?;
            out.push((uid, user_name(uid), user_path(uid)));
        }
        Ok(out)
    }

    async fn lock_session(
        &self,
        #[zbus(connection)] conn: &Connection,
        #[zbus(header)] hdr: Header<'_>,
        session_id: &str,
    ) -> fdo::Result<()> {
        let uid = session_uid(conn, &hdr, session_id).await?;
        let caller = caller_uid(conn, &hdr).await?;
        if caller != 0 && caller != uid {
            return Err(fdo::Error::AccessDenied("not your session".into()));
        }
        emit_lock(conn, uid, true).await
    }

    async fn unlock_session(
        &self,
        #[zbus(connection)] conn: &Connection,
        #[zbus(header)] hdr: Header<'_>,
        session_id: &str,
    ) -> fdo::Result<()> {
        let uid = session_uid(conn, &hdr, session_id).await?;
        let caller = caller_uid(conn, &hdr).await?;
        if caller != 0 && caller != uid {
            return Err(fdo::Error::AccessDenied("not your session".into()));
        }
        emit_lock(conn, uid, false).await
    }

    async fn lock_sessions(&self, #[zbus(connection)] conn: &Connection, #[zbus(header)] hdr: Header<'_>) -> fdo::Result<()> {
        if caller_uid(conn, &hdr).await? != 0 {
            return Err(fdo::Error::AccessDenied("only root may lock every session".into()));
        }
        for uid in seat_users() {
            emit_lock(conn, uid, true).await?;
        }
        Ok(())
    }

    async fn unlock_sessions(&self, #[zbus(connection)] conn: &Connection, #[zbus(header)] hdr: Header<'_>) -> fdo::Result<()> {
        if caller_uid(conn, &hdr).await? != 0 {
            return Err(fdo::Error::AccessDenied("only root may unlock every session".into()));
        }
        for uid in seat_users() {
            emit_lock(conn, uid, false).await?;
        }
        Ok(())
    }

    async fn power_off(&self, #[zbus(connection)] conn: &Connection, #[zbus(header)] hdr: Header<'_>, _interactive: bool) -> fdo::Result<()> {
        may_power(conn, &hdr).await?;
        shutdown(conn, "5").await
    }

    async fn reboot(&self, #[zbus(connection)] conn: &Connection, #[zbus(header)] hdr: Header<'_>, _interactive: bool) -> fdo::Result<()> {
        may_power(conn, &hdr).await?;
        shutdown(conn, "6").await
    }

    async fn halt(&self, #[zbus(connection)] conn: &Connection, #[zbus(header)] hdr: Header<'_>, _interactive: bool) -> fdo::Result<()> {
        may_power(conn, &hdr).await?;
        shutdown(conn, "0").await
    }

    async fn suspend(&self, _interactive: bool) -> fdo::Result<()> {
        Err(fdo::Error::NotSupported("suspend is not available on OpenSun".into()))
    }

    async fn hibernate(&self, _interactive: bool) -> fdo::Result<()> {
        Err(fdo::Error::NotSupported("hibernate is not available on OpenSun".into()))
    }

    async fn hybrid_sleep(&self, _interactive: bool) -> fdo::Result<()> {
        Err(fdo::Error::NotSupported("hybrid sleep is not available on OpenSun".into()))
    }

    async fn suspend_then_hibernate(&self, _interactive: bool) -> fdo::Result<()> {
        Err(fdo::Error::NotSupported("suspend is not available on OpenSun".into()))
    }

    async fn can_power_off(&self) -> String {
        "yes".into()
    }

    async fn can_reboot(&self) -> String {
        "yes".into()
    }

    async fn can_halt(&self) -> String {
        "yes".into()
    }

    async fn can_suspend(&self) -> String {
        "na".into()
    }

    async fn can_hibernate(&self) -> String {
        "na".into()
    }

    async fn can_hybrid_sleep(&self) -> String {
        "na".into()
    }

    async fn can_suspend_then_hibernate(&self) -> String {
        "na".into()
    }

    async fn can_reboot_to_firmware_setup(&self) -> String {
        "na".into()
    }

    async fn set_reboot_to_firmware_setup(&self, _enable: bool) -> fdo::Result<()> {
        Ok(())
    }

    /// Inhibitors are accepted and not enforced: the descriptor only has to
    /// stay valid for as long as the caller holds it.
    async fn inhibit(&self, _what: &str, _who: &str, _why: &str, _mode: &str) -> fdo::Result<OwnedFd> {
        let (reader, _writer) = std::io::pipe().map_err(|e| fdo::Error::Failed(format!("pipe: {e}")))?;
        Ok(OwnedFd::from(std::os::fd::OwnedFd::from(reader)))
    }

    #[zbus(signal)]
    async fn prepare_for_sleep(emitter: &SignalEmitter<'_>, start: bool) -> zbus::Result<()>;

    #[zbus(signal)]
    async fn prepare_for_shutdown(emitter: &SignalEmitter<'_>, start: bool) -> zbus::Result<()>;

    #[zbus(property)]
    async fn preparing_for_shutdown(&self) -> bool {
        false
    }

    #[zbus(property)]
    async fn preparing_for_sleep(&self) -> bool {
        false
    }

    #[zbus(property)]
    async fn docked(&self) -> bool {
        false
    }
}

struct Session {
    uid: u32,
    locked: bool,
}

#[interface(name = "org.freedesktop.login1.Session")]
impl Session {
    #[zbus(name = "Lock")]
    async fn lock_method(
        &self,
        #[zbus(connection)] conn: &Connection,
        #[zbus(header)] hdr: Header<'_>,
        #[zbus(signal_emitter)] e: SignalEmitter<'_>,
    ) -> fdo::Result<()> {
        let caller = caller_uid(conn, &hdr).await?;
        if caller != 0 && caller != self.uid {
            return Err(fdo::Error::AccessDenied("not your session".into()));
        }
        Session::lock_signal(&e).await?;
        Ok(())
    }

    #[zbus(name = "Unlock")]
    async fn unlock_method(
        &self,
        #[zbus(connection)] conn: &Connection,
        #[zbus(header)] hdr: Header<'_>,
        #[zbus(signal_emitter)] e: SignalEmitter<'_>,
    ) -> fdo::Result<()> {
        let caller = caller_uid(conn, &hdr).await?;
        if caller != 0 && caller != self.uid {
            return Err(fdo::Error::AccessDenied("not your session".into()));
        }
        Session::unlock_signal(&e).await?;
        Ok(())
    }

    async fn activate(&self) {}

    async fn set_locked_hint(
        &mut self,
        #[zbus(connection)] conn: &Connection,
        #[zbus(header)] hdr: Header<'_>,
        #[zbus(signal_emitter)] e: SignalEmitter<'_>,
        locked: bool,
    ) -> fdo::Result<()> {
        let caller = caller_uid(conn, &hdr).await?;
        if caller != 0 && caller != self.uid {
            return Err(fdo::Error::AccessDenied("not your session".into()));
        }
        self.locked = locked;
        let _ = self.locked_hint_changed(&e).await;
        Ok(())
    }

    async fn set_idle_hint(&self, _idle: bool) {}

    async fn set_type(&self, _type: &str) {}

    async fn set_brightness(&self, _subsystem: &str, _name: &str, _brightness: u32) -> fdo::Result<()> {
        Err(fdo::Error::NotSupported("brightness control is not available".into()))
    }

    async fn terminate(&self) -> fdo::Result<()> {
        Err(fdo::Error::NotSupported("log out from the desktop instead".into()))
    }

    #[zbus(signal, name = "Lock")]
    async fn lock_signal(emitter: &SignalEmitter<'_>) -> zbus::Result<()>;

    #[zbus(signal, name = "Unlock")]
    async fn unlock_signal(emitter: &SignalEmitter<'_>) -> zbus::Result<()>;

    #[zbus(property)]
    async fn id(&self) -> String {
        format!("c{}", self.uid)
    }

    #[zbus(property)]
    async fn user(&self) -> (u32, OwnedObjectPath) {
        (self.uid, user_path(self.uid))
    }

    #[zbus(property)]
    async fn name(&self) -> String {
        user_name(self.uid)
    }

    #[zbus(property, name = "Type")]
    async fn type_(&self) -> String {
        "wayland".into()
    }

    #[zbus(property)]
    async fn class(&self) -> String {
        if user_name(self.uid) == GREETER_USER { "greeter".into() } else { "user".into() }
    }

    #[zbus(property)]
    async fn active(&self) -> bool {
        true
    }

    #[zbus(property)]
    async fn state(&self) -> String {
        "active".into()
    }

    #[zbus(property)]
    async fn remote(&self) -> bool {
        false
    }

    #[zbus(property)]
    async fn remote_host(&self) -> String {
        String::new()
    }

    #[zbus(property)]
    async fn remote_user(&self) -> String {
        String::new()
    }

    #[zbus(property)]
    async fn seat(&self) -> (String, OwnedObjectPath) {
        ("seat0".into(), OwnedObjectPath::try_from(SEAT).expect("valid path"))
    }

    #[zbus(property, name = "TTY")]
    async fn tty(&self) -> String {
        String::new()
    }

    #[zbus(property, name = "VTNr")]
    async fn vt_nr(&self) -> u32 {
        7
    }

    #[zbus(property)]
    async fn display(&self) -> String {
        String::new()
    }

    #[zbus(property)]
    async fn service(&self) -> String {
        "greetd".into()
    }

    #[zbus(property)]
    async fn desktop(&self) -> String {
        "COSMIC".into()
    }

    #[zbus(property)]
    async fn scope(&self) -> String {
        String::new()
    }

    #[zbus(property)]
    async fn leader(&self) -> u32 {
        0
    }

    #[zbus(property)]
    async fn audit(&self) -> u32 {
        0
    }

    #[zbus(property)]
    async fn timestamp(&self) -> u64 {
        0
    }

    #[zbus(property)]
    async fn timestamp_monotonic(&self) -> u64 {
        0
    }

    #[zbus(property)]
    async fn locked_hint(&self) -> bool {
        self.locked
    }

    #[zbus(property)]
    async fn idle_hint(&self) -> bool {
        false
    }

    #[zbus(property)]
    async fn idle_since_hint(&self) -> u64 {
        0
    }

    #[zbus(property)]
    async fn idle_since_hint_monotonic(&self) -> u64 {
        0
    }
}

struct User {
    uid: u32,
}

#[interface(name = "org.freedesktop.login1.User")]
impl User {
    async fn terminate(&self) -> fdo::Result<()> {
        Err(fdo::Error::NotSupported("log out from the desktop instead".into()))
    }

    #[zbus(property, name = "UID")]
    async fn uid(&self) -> u32 {
        self.uid
    }

    #[zbus(property, name = "GID")]
    async fn gid(&self) -> u32 {
        user_gid(self.uid)
    }

    #[zbus(property)]
    async fn name(&self) -> String {
        user_name(self.uid)
    }

    #[zbus(property)]
    async fn sessions(&self) -> Vec<(String, OwnedObjectPath)> {
        vec![(format!("c{}", self.uid), session_path(self.uid))]
    }

    #[zbus(property)]
    async fn display(&self) -> (String, OwnedObjectPath) {
        (format!("c{}", self.uid), session_path(self.uid))
    }

    #[zbus(property)]
    async fn state(&self) -> String {
        if seat_users().contains(&self.uid) { "active".into() } else { "offline".into() }
    }

    #[zbus(property)]
    async fn runtime_path(&self) -> String {
        // Made by pam_opensun_runtime for greetd sessions; session-env falls
        // back to /tmp/runtime-<uid> without it.
        let run = format!("/var/run/user/{}", self.uid);
        if Path::new(&run).is_dir() { run } else { format!("/tmp/runtime-{}", self.uid) }
    }

    #[zbus(property)]
    async fn linger(&self) -> bool {
        false
    }
}

fn main() {
    let result: zbus::Result<()> = zbus::block_on(async {
        let _conn = zbus::connection::Builder::system()?
            .name("org.freedesktop.login1")?
            .serve_at("/org/freedesktop/login1", Manager)?
            .build()
            .await?;
        std::future::pending::<()>().await;
        Ok(())
    });
    if let Err(e) = result {
        eprintln!("opensun-logind: {e}");
        std::process::exit(1);
    }
}
