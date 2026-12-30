// pam_opensun_runtime: PAM session module that makes the user's runtime
// directory, /var/run/user/<uid>, and puts XDG_RUNTIME_DIR in the PAM
// environment (greetd hands it to the session).
//
// On Linux, logind creates /run/user/<uid>. illumos has nothing like it, and
// a directory the session makes for itself in /tmp can be made first by any
// other local user (the session then refuses it and the login fails). Here
// root makes it in /var/run/user, where only root can write:
//
//   /var/run/user          root, 0755
//   /var/run/user/<uid>    the user, 0700
//
// /var/run is tmpfs, so the directories go away at reboot. Stack it in the
// session stack of greetd's services:
//
//   greetd          session required pam_unix_session.so.1
//   greetd          session optional pam_opensun_runtime.so.1
//
// It never fails the session: on any error it logs and returns PAM_IGNORE,
// and the session falls back to its old /tmp directory.

use std::ffi::{c_void, CStr, CString};
use std::os::raw::{c_char, c_int};
use std::os::unix::fs::{DirBuilderExt, MetadataExt, PermissionsExt};
use std::path::Path;

// illumos <security/pam_appl.h>
const PAM_SUCCESS: c_int = 0;
const PAM_IGNORE: c_int = 25;
const PAM_USER: c_int = 2;

const BASE: &str = "/var/run/user";

const LOG_AUTH: c_int = 4 << 3;
const LOG_ERR: c_int = 3;

type PamHandle = c_void;

// illumos <pwd.h>; only the leading fields are read.
#[repr(C)]
struct Passwd {
    pw_name: *mut c_char,
    pw_passwd: *mut c_char,
    pw_uid: u32,
    pw_gid: u32,
}

extern "C" {
    fn pam_get_item(pamh: *const PamHandle, item_type: c_int, item: *mut *mut c_void) -> c_int;
    fn pam_putenv(pamh: *mut PamHandle, name_value: *const c_char) -> c_int;
    fn getpwnam(name: *const c_char) -> *mut Passwd;
    fn syslog(priority: c_int, format: *const c_char, ...);
}

fn log(msg: &str) {
    if let Ok(m) = CString::new(format!("pam_opensun_runtime: {msg}")) {
        unsafe { syslog(LOG_AUTH | LOG_ERR, c"%s".as_ptr(), m.as_ptr()) };
    }
}

/// (uid, gid) of the session's user.
fn user_ids(pamh: *mut PamHandle) -> Result<(u32, u32), String> {
    let mut item: *mut c_void = std::ptr::null_mut();
    if unsafe { pam_get_item(pamh, PAM_USER, &mut item) } != PAM_SUCCESS || item.is_null() {
        return Err("no PAM user".into());
    }
    let name = unsafe { CStr::from_ptr(item as *const c_char) };
    let pw = unsafe { getpwnam(name.as_ptr()) };
    if pw.is_null() {
        return Err(format!("unknown user {}", name.to_string_lossy()));
    }
    Ok(unsafe { ((*pw).pw_uid, (*pw).pw_gid) })
}

/// A real directory (not a link) owned by `uid`, with exactly `mode`;
/// create it if missing, repair owner and mode if not.
fn ensure_dir(path: &Path, uid: u32, gid: u32, mode: u32) -> Result<(), String> {
    match std::fs::DirBuilder::new().mode(mode).create(path) {
        Ok(()) => {}
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
        Err(e) => return Err(format!("mkdir {}: {e}", path.display())),
    }
    let m = std::fs::symlink_metadata(path).map_err(|e| format!("{}: {e}", path.display()))?;
    if !m.file_type().is_dir() {
        return Err(format!("{} is not a directory", path.display()));
    }
    if m.uid() != uid || m.gid() != gid {
        std::os::unix::fs::lchown(path, Some(uid), Some(gid)).map_err(|e| format!("chown {}: {e}", path.display()))?;
    }
    if m.mode() & 0o7777 != mode {
        std::fs::set_permissions(path, std::fs::Permissions::from_mode(mode))
            .map_err(|e| format!("chmod {}: {e}", path.display()))?;
    }
    Ok(())
}

fn open_session(pamh: *mut PamHandle) -> Result<(), String> {
    let (uid, gid) = user_ids(pamh)?;
    // Only root may write in the base directory, so nothing below can be
    // raced by users.
    ensure_dir(Path::new(BASE), 0, 0, 0o755)?;
    let dir = format!("{BASE}/{uid}");
    ensure_dir(Path::new(&dir), uid, gid, 0o700)?;
    let env = CString::new(format!("XDG_RUNTIME_DIR={dir}")).map_err(|e| e.to_string())?;
    if unsafe { pam_putenv(pamh, env.as_ptr()) } != PAM_SUCCESS {
        return Err("pam_putenv failed".into());
    }
    Ok(())
}

/// Never unwind into the C caller.
fn guard(f: impl FnOnce() -> c_int + std::panic::UnwindSafe) -> c_int {
    std::panic::catch_unwind(f).unwrap_or(PAM_IGNORE)
}

#[no_mangle]
pub extern "C" fn pam_sm_open_session(
    pamh: *mut PamHandle,
    _flags: c_int,
    _argc: c_int,
    _argv: *const *const c_char,
) -> c_int {
    let pamh = pamh as usize;
    guard(move || match open_session(pamh as *mut PamHandle) {
        Ok(()) => PAM_SUCCESS,
        Err(e) => {
            log(&e);
            PAM_IGNORE
        }
    })
}

/// The directory stays until reboot: the user may have other sessions.
#[no_mangle]
pub extern "C" fn pam_sm_close_session(
    _pamh: *mut PamHandle,
    _flags: c_int,
    _argc: c_int,
    _argv: *const *const c_char,
) -> c_int {
    PAM_IGNORE
}
