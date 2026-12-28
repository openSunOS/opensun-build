// loginctl: the commands of systemd's loginctl that desktops call, talking to
// opensun-logind (org.freedesktop.login1).
//
//   loginctl lock-session [ID]     lock a session (default: your own)
//   loginctl unlock-session [ID]
//   loginctl lock-sessions | unlock-sessions      (root)
//   loginctl list-sessions | list-users
//   loginctl poweroff | reboot | halt | suspend

use zbus::blocking::Connection;
use zbus::zvariant::OwnedObjectPath;

const DEST: &str = "org.freedesktop.login1";
const PATH: &str = "/org/freedesktop/login1";
const MANAGER: &str = "org.freedesktop.login1.Manager";

fn usage() -> ! {
    eprintln!(
        "usage: loginctl lock-session [ID] | unlock-session [ID] | lock-sessions | unlock-sessions\n       \
         loginctl list-sessions | list-users | poweroff | reboot | halt | suspend"
    );
    std::process::exit(2);
}

fn run() -> zbus::Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let Some(cmd) = args.first() else { usage() };
    let id = args.get(1).map(String::as_str).unwrap_or("");
    let conn = Connection::system()?;
    let call0 = |method: &str| conn.call_method(Some(DEST), PATH, Some(MANAGER), method, &()).map(|_| ());
    match cmd.as_str() {
        "lock-session" => conn.call_method(Some(DEST), PATH, Some(MANAGER), "LockSession", &(id,)).map(|_| ()),
        "unlock-session" => conn.call_method(Some(DEST), PATH, Some(MANAGER), "UnlockSession", &(id,)).map(|_| ()),
        "lock-sessions" => call0("LockSessions"),
        "unlock-sessions" => call0("UnlockSessions"),
        "poweroff" | "reboot" | "halt" | "suspend" => {
            let method = match cmd.as_str() {
                "poweroff" => "PowerOff",
                "reboot" => "Reboot",
                "halt" => "Halt",
                _ => "Suspend",
            };
            conn.call_method(Some(DEST), PATH, Some(MANAGER), method, &(false,)).map(|_| ())
        }
        "list-sessions" => {
            let reply = conn.call_method(Some(DEST), PATH, Some(MANAGER), "ListSessions", &())?;
            let sessions: Vec<(String, u32, String, String, OwnedObjectPath)> = reply.body().deserialize()?;
            println!("{:<10} {:>6} {:<16} {}", "SESSION", "UID", "USER", "SEAT");
            for (s, uid, user, seat, _) in &sessions {
                println!("{s:<10} {uid:>6} {user:<16} {seat}");
            }
            println!("\n{} sessions listed.", sessions.len());
            Ok(())
        }
        "list-users" => {
            let reply = conn.call_method(Some(DEST), PATH, Some(MANAGER), "ListUsers", &())?;
            let users: Vec<(u32, String, OwnedObjectPath)> = reply.body().deserialize()?;
            println!("{:>6} {}", "UID", "USER");
            for (uid, user, _) in &users {
                println!("{uid:>6} {user}");
            }
            println!("\n{} users listed.", users.len());
            Ok(())
        }
        _ => usage(),
    }
}

fn main() {
    if let Err(e) = run() {
        eprintln!("loginctl: {e}");
        std::process::exit(1);
    }
}
