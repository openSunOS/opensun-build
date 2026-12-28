// pam_opensun_chkpwd: PAM auth and account module for callers that are not
// root.
//
// illumos pam_unix_auth and pam_unix_account read /etc/shadow, which only
// root can do, so a screen locker running as the user can never unlock.
// This module asks the setuid helper opensun-chkpwd instead, which checks the
// caller's own account only. Stack it after pam_authtok_get, which prompts
// for the password:
//
//   cosmic-greeter auth requisite  pam_authtok_get.so.1
//   cosmic-greeter auth required   pam_opensun_chkpwd.so.1
//   cosmic-greeter account required pam_opensun_chkpwd.so.1

use std::ffi::{c_void, CStr};
use std::io::Write;
use std::os::raw::{c_char, c_int};
use std::process::{Command, Stdio};

mod proto;

// illumos <security/pam_appl.h>
const PAM_SUCCESS: c_int = 0;
const PAM_SYSTEM_ERR: c_int = 4;
const PAM_PERM_DENIED: c_int = 7;
const PAM_AUTH_ERR: c_int = 9;
const PAM_AUTHINFO_UNAVAIL: c_int = 12;
const PAM_USER_UNKNOWN: c_int = 13;
const PAM_ACCT_EXPIRED: c_int = 17;
const PAM_IGNORE: c_int = 25;
const PAM_AUTHTOK: c_int = 6;

type PamHandle = c_void;

extern "C" {
    fn pam_get_user(pamh: *mut PamHandle, user: *mut *mut c_char, prompt: *const c_char) -> c_int;
    fn pam_get_item(pamh: *const PamHandle, item_type: c_int, item: *mut *mut c_void) -> c_int;
}

fn user_of(pamh: *mut PamHandle) -> Result<String, c_int> {
    let mut user: *mut c_char = std::ptr::null_mut();
    let rc = unsafe { pam_get_user(pamh, &mut user, std::ptr::null()) };
    if rc != PAM_SUCCESS {
        return Err(rc);
    }
    if user.is_null() {
        return Err(PAM_USER_UNKNOWN);
    }
    let user = unsafe { CStr::from_ptr(user) }.to_str().map_err(|_| PAM_USER_UNKNOWN)?;
    if user.is_empty() {
        return Err(PAM_USER_UNKNOWN);
    }
    Ok(user.to_owned())
}

fn helper(mode: &str, user: &str, input: Option<&[u8]>) -> c_int {
    let child = Command::new(proto::HELPER)
        .arg(mode)
        .arg(user)
        .env_clear()
        .stdin(if input.is_some() { Stdio::piped() } else { Stdio::null() })
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn();
    let Ok(mut child) = child else {
        return PAM_AUTHINFO_UNAVAIL;
    };
    if let (Some(data), Some(mut stdin)) = (input, child.stdin.take()) {
        // Dropping stdin closes the pipe: the helper reads to EOF.
        if stdin.write_all(data).is_err() {
            let _ = child.kill();
            let _ = child.wait();
            return PAM_SYSTEM_ERR;
        }
    }
    match child.wait().ok().and_then(|s| s.code()) {
        Some(proto::OK) => PAM_SUCCESS,
        Some(proto::AUTH_ERR) => PAM_AUTH_ERR,
        Some(proto::USER_UNKNOWN) => PAM_USER_UNKNOWN,
        Some(proto::ACCT_EXPIRED) => PAM_ACCT_EXPIRED,
        Some(proto::PERM_DENIED) => PAM_PERM_DENIED,
        _ => PAM_SYSTEM_ERR,
    }
}

fn authenticate(pamh: *mut PamHandle) -> c_int {
    let user = match user_of(pamh) {
        Ok(u) => u,
        Err(rc) => return rc,
    };
    let mut tok: *mut c_void = std::ptr::null_mut();
    if unsafe { pam_get_item(pamh, PAM_AUTHTOK, &mut tok) } != PAM_SUCCESS || tok.is_null() {
        // No password collected: pam_authtok_get must run first.
        return PAM_AUTH_ERR;
    }
    let tok = unsafe { CStr::from_ptr(tok as *const c_char) }.to_bytes();
    helper("auth", &user, Some(tok))
}

fn acct_mgmt(pamh: *mut PamHandle) -> c_int {
    match user_of(pamh) {
        Ok(user) => helper("account", &user, None),
        Err(rc) => rc,
    }
}

/// Never unwind into the C caller.
fn guard(f: impl FnOnce() -> c_int + std::panic::UnwindSafe) -> c_int {
    std::panic::catch_unwind(f).unwrap_or(PAM_SYSTEM_ERR)
}

#[no_mangle]
pub extern "C" fn pam_sm_authenticate(
    pamh: *mut PamHandle,
    _flags: c_int,
    _argc: c_int,
    _argv: *const *const c_char,
) -> c_int {
    let pamh = pamh as usize;
    guard(move || authenticate(pamh as *mut PamHandle))
}

#[no_mangle]
pub extern "C" fn pam_sm_setcred(
    _pamh: *mut PamHandle,
    _flags: c_int,
    _argc: c_int,
    _argv: *const *const c_char,
) -> c_int {
    PAM_IGNORE
}

#[no_mangle]
pub extern "C" fn pam_sm_acct_mgmt(
    pamh: *mut PamHandle,
    _flags: c_int,
    _argc: c_int,
    _argv: *const *const c_char,
) -> c_int {
    let pamh = pamh as usize;
    guard(move || acct_mgmt(pamh as *mut PamHandle))
}
