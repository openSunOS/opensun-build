// opensun-chkpwd: setuid-root helper that checks a password against the
// shadow database, for PAM callers that are not root (screen lockers).
//
// It is the illumos counterpart of Linux's unix_chkpwd. An unprivileged
// caller may only ask about its own account (the real uid's), and its checks
// are rate limited per uid (see Limiter): failures back off from 2 s to 30 s,
// and killing the helper early does not skip the wait. Root may ask about
// any user.
//
// See src/proto.rs for the arguments and exit codes.

use std::ffi::{CStr, CString};
use std::io::Read;
use std::os::raw::{c_char, c_int, c_long, c_uint};
use std::time::Duration;

#[path = "../proto.rs"]
mod proto;

const FAIL_DELAY: Duration = Duration::from_secs(2);
/// Wait before a check after N failures in a row: 2 s, 4 s, ... up to 30 s.
const MAX_BACKOFF_SECS: u64 = 30;
/// Per-uid failure records (tmpfs: they reset at boot). Root only.
const STATE_DIR: &str = "/var/run/opensun-chkpwd";

#[repr(C)]
struct Passwd {
    pw_name: *mut c_char,
    // Further fields are not read.
}

// illumos <shadow.h>
#[repr(C)]
struct Spwd {
    sp_namp: *mut c_char,
    sp_pwdp: *mut c_char,
    sp_lstchg: c_int,
    sp_min: c_int,
    sp_max: c_int,
    sp_warn: c_int,
    sp_inact: c_int,
    sp_expire: c_int,
    sp_flag: c_uint,
}

const LOG_AUTH: c_int = 4 << 3;
const LOG_NOTICE: c_int = 5;

extern "C" {
    fn getuid() -> u32;
    fn getpwuid(uid: u32) -> *mut Passwd;
    fn getspnam(name: *const c_char) -> *mut Spwd;
    fn crypt(key: *const c_char, salt: *const c_char) -> *mut c_char;
    fn time(t: *mut c_long) -> c_long;
    fn syslog(priority: c_int, format: *const c_char, ...);
    fn flock(fd: c_int, op: c_int) -> c_int;
}

const LOCK_EX: c_int = 2;

/// Rate limit for one uid's password checks.
///
/// The delay after a failed check alone is no limit: the caller is the
/// helper's real uid, so it may kill the helper as soon as crypt() is done
/// and a wrong guess is evident, and start the next guess. So the attempt is
/// written down *before* the check, and the next check waits out the backoff
/// first; killing the helper no longer saves any time. The lock makes
/// parallel helpers of one uid take turns.
struct Limiter {
    file: std::fs::File,
}

impl Limiter {
    fn open(uid: u32) -> Option<Limiter> {
        use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt};
        use std::os::unix::io::AsRawFd;
        let _ = std::fs::DirBuilder::new().mode(0o700).create(STATE_DIR);
        // Only root may write there: refuse a directory that is not ours.
        let meta = std::fs::symlink_metadata(STATE_DIR).ok()?;
        {
            use std::os::unix::fs::MetadataExt;
            if !meta.is_dir() || meta.uid() != 0 || meta.mode() & 0o022 != 0 {
                return None;
            }
        }
        let file = std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .mode(0o600)
            .custom_flags(0x20000) // O_NOFOLLOW (illumos)
            .open(format!("{STATE_DIR}/{uid}"))
            .ok()?;
        if unsafe { flock(file.as_raw_fd(), LOCK_EX) } != 0 {
            return None;
        }
        Some(Limiter { file })
    }

    /// (failures in a row, time of the last attempt)
    fn read(&mut self) -> (u64, u64) {
        use std::io::Seek;
        let mut s = String::new();
        let _ = self.file.seek(std::io::SeekFrom::Start(0));
        let _ = self.file.read_to_string(&mut s);
        let mut it = s.split_whitespace().map(|f| f.parse::<u64>().unwrap_or(0));
        (it.next().unwrap_or(0), it.next().unwrap_or(0))
    }

    fn write(&mut self, failures: u64, at: u64) {
        use std::io::{Seek, Write};
        let _ = self.file.set_len(0);
        let _ = self.file.seek(std::io::SeekFrom::Start(0));
        let _ = write!(self.file, "{failures} {at}\n");
        let _ = self.file.sync_data();
    }

    /// Wait out the backoff, then record this attempt as a failure until
    /// it is known to have succeeded.
    fn begin(&mut self) {
        let (failures, last) = self.read();
        if failures > 0 {
            let wait = (FAIL_DELAY.as_secs() << (failures - 1).min(5)).min(MAX_BACKOFF_SECS);
            let ready = last.saturating_add(wait);
            let now = now_secs();
            if ready > now {
                std::thread::sleep(Duration::from_secs(ready - now));
            }
        }
        self.write(failures.saturating_add(1), now_secs());
    }

    fn succeeded(&mut self) {
        self.write(0, 0);
    }
}

fn now_secs() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

fn log(msg: &str) {
    if let Ok(m) = CString::new(msg) {
        unsafe { syslog(LOG_AUTH | LOG_NOTICE, c"%s".as_ptr(), m.as_ptr()) };
    }
}

/// Compare without an early exit on the first differing byte.
fn same(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

fn fail(code: i32) -> i32 {
    std::thread::sleep(FAIL_DELAY);
    code
}

/// The account's password field says it cannot be used to log in.
fn locked(hash: &[u8]) -> bool {
    hash.starts_with(b"*LK*")
}

fn expired(sp: &Spwd) -> bool {
    if sp.sp_expire <= 0 {
        return false;
    }
    let today = unsafe { time(std::ptr::null_mut()) } / 86400;
    today >= sp.sp_expire as c_long
}

fn run() -> i32 {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 || (args[1] != "auth" && args[1] != "account") {
        eprintln!("usage: opensun-chkpwd auth|account USER");
        return proto::SYSTEM_ERR;
    }
    let mode = args[1].as_str();
    let user = args[2].as_str();
    let Ok(cuser) = CString::new(user) else {
        return proto::USER_UNKNOWN;
    };

    // An unprivileged caller may only check its own account.
    let ruid = unsafe { getuid() };
    if ruid != 0 {
        let pw = unsafe { getpwuid(ruid) };
        let own = !pw.is_null()
            && !unsafe { (*pw).pw_name }.is_null()
            && unsafe { CStr::from_ptr((*pw).pw_name) }.to_bytes() == user.as_bytes();
        if !own {
            log(&format!("opensun-chkpwd: uid {ruid} denied a check of user {user}"));
            return fail(proto::PERM_DENIED);
        }
    }

    let sp = unsafe { getspnam(cuser.as_ptr()) };
    if sp.is_null() {
        return fail(proto::USER_UNKNOWN);
    }
    let sp = unsafe { &*sp };
    if sp.sp_pwdp.is_null() {
        return fail(proto::USER_UNKNOWN);
    }
    let hash = unsafe { CStr::from_ptr(sp.sp_pwdp) }.to_bytes().to_vec();

    if mode == "account" {
        if locked(&hash) || expired(sp) {
            return proto::ACCT_EXPIRED;
        }
        return proto::OK;
    }

    // auth: the password arrives on stdin.
    let mut password = Vec::with_capacity(256);
    if std::io::stdin()
        .take(proto::MAX_PASSWORD as u64 + 1)
        .read_to_end(&mut password)
        .is_err()
        || password.len() > proto::MAX_PASSWORD
    {
        return fail(proto::AUTH_ERR);
    }
    // Unprivileged callers are rate limited; without the state file (cannot
    // be created or locked) there is no check at all.
    let mut limiter = None;
    if ruid != 0 {
        match Limiter::open(ruid) {
            Some(mut l) => {
                l.begin();
                limiter = Some(l);
            }
            None => {
                password.iter_mut().for_each(|b| *b = 0);
                log("opensun-chkpwd: cannot open the rate limit state; refusing the check");
                return fail(proto::SYSTEM_ERR);
            }
        }
    }

    // Locked accounts, "NP" (no password) and empty fields never match.
    let ok = if locked(&hash) || hash.len() < 2 || password.contains(&0) {
        false
    } else {
        let key = CString::new(password.clone()).expect("no NUL");
        let salt = CString::new(hash.clone()).expect("CStr has no NUL");
        let out = unsafe { crypt(key.as_ptr(), salt.as_ptr()) };
        let ok = !out.is_null() && same(unsafe { CStr::from_ptr(out) }.to_bytes(), &hash);
        let mut key = key.into_bytes();
        key.iter_mut().for_each(|b| *b = 0);
        ok
    };
    password.iter_mut().for_each(|b| *b = 0);

    if ok {
        if let Some(l) = limiter.as_mut() {
            l.succeeded();
        }
        proto::OK
    } else {
        log(&format!("opensun-chkpwd: authentication failure for {user} (uid {ruid})"));
        fail(proto::AUTH_ERR)
    }
}

fn main() {
    std::process::exit(run());
}
