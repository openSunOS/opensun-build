// Protocol between the PAM module and the setuid helper.
//
//   opensun-chkpwd auth USER      password on stdin (raw bytes, no newline)
//   opensun-chkpwd account USER   no input
//
// The exit status is one of the codes below.

pub const HELPER: &str = "/usr/lib/opensun/bin/opensun-chkpwd";
pub const MAX_PASSWORD: usize = 4096;

pub const OK: i32 = 0;
pub const AUTH_ERR: i32 = 1;
pub const USER_UNKNOWN: i32 = 2;
pub const ACCT_EXPIRED: i32 = 3;
pub const PERM_DENIED: i32 = 4;
pub const SYSTEM_ERR: i32 = 5;
