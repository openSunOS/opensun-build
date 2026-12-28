// Minimal read-only libscf (SMF repository) bindings: every instance's
// restarter state and timestamp, and its dependencies.

use std::ffi::{CStr, CString};
use std::os::raw::{c_char, c_int, c_ulong};

#[allow(non_camel_case_types)]
type opaque = std::ffi::c_void;

#[link(name = "scf")]
extern "C" {
    fn scf_handle_create(version: c_ulong) -> *mut opaque;
    fn scf_handle_bind(h: *mut opaque) -> c_int;
    fn scf_handle_destroy(h: *mut opaque);
    fn scf_scope_create(h: *mut opaque) -> *mut opaque;
    fn scf_handle_get_scope(h: *mut opaque, name: *const c_char, scope: *mut opaque) -> c_int;
    fn scf_iter_create(h: *mut opaque) -> *mut opaque;
    fn scf_iter_scope_services(it: *mut opaque, scope: *const opaque) -> c_int;
    fn scf_iter_next_service(it: *mut opaque, svc: *mut opaque) -> c_int;
    fn scf_iter_service_instances(it: *mut opaque, svc: *const opaque) -> c_int;
    fn scf_iter_next_instance(it: *mut opaque, inst: *mut opaque) -> c_int;
    fn scf_iter_service_pgs_typed(it: *mut opaque, svc: *const opaque, t: *const c_char) -> c_int;
    fn scf_iter_instance_pgs_typed(it: *mut opaque, inst: *const opaque, t: *const c_char) -> c_int;
    fn scf_iter_next_pg(it: *mut opaque, pg: *mut opaque) -> c_int;
    fn scf_iter_property_values(it: *mut opaque, prop: *const opaque) -> c_int;
    fn scf_iter_next_value(it: *mut opaque, v: *mut opaque) -> c_int;
    fn scf_service_create(h: *mut opaque) -> *mut opaque;
    fn scf_service_get_name(svc: *const opaque, buf: *mut c_char, len: usize) -> isize;
    fn scf_instance_create(h: *mut opaque) -> *mut opaque;
    fn scf_instance_get_name(inst: *const opaque, buf: *mut c_char, len: usize) -> isize;
    fn scf_instance_get_pg(inst: *const opaque, name: *const c_char, pg: *mut opaque) -> c_int;
    fn scf_handle_decode_fmri(
        h: *mut opaque,
        fmri: *const c_char,
        scope: *mut opaque,
        svc: *mut opaque,
        inst: *mut opaque,
        pg: *mut opaque,
        prop: *mut opaque,
        flags: c_int,
    ) -> c_int;
    fn scf_pg_create(h: *mut opaque) -> *mut opaque;
    fn scf_pg_get_property(pg: *const opaque, name: *const c_char, prop: *mut opaque) -> c_int;
    fn scf_property_create(h: *mut opaque) -> *mut opaque;
    fn scf_property_get_value(prop: *const opaque, v: *mut opaque) -> c_int;
    fn scf_value_create(h: *mut opaque) -> *mut opaque;
    fn scf_value_get_astring(v: *const opaque, buf: *mut c_char, len: usize) -> isize;
    fn scf_value_get_time(v: *const opaque, sec: *mut i64, nsec: *mut i32) -> c_int;
}

const SCF_VERSION: c_ulong = 1;

#[derive(Clone, Debug)]
pub struct Dep {
    /// require_all, require_any, optional_all or exclude_all
    pub grouping: String,
    /// FMRIs of services or instances (type "service" dependencies only)
    pub entities: Vec<String>,
}

#[derive(Clone, Debug)]
pub struct Instance {
    /// "svc:/system/opensun/greetd:default"
    pub fmri: String,
    pub state: String,
    pub next_state: String,
    /// restarter/state_timestamp, seconds since the epoch
    pub stamp: f64,
    /// restarter/auxiliary_state ("method_failed", "dependency_cycle", ...)
    pub aux: String,
    pub deps: Vec<Dep>,
}

impl Instance {
    /// "system/opensun/greetd:default"
    pub fn short(&self) -> &str {
        self.fmri.strip_prefix("svc:/").unwrap_or(&self.fmri)
    }
}

pub struct Repo {
    h: *mut opaque,
    scope: *mut opaque,
    svc: *mut opaque,
    inst: *mut opaque,
    pg: *mut opaque,
    prop: *mut opaque,
    val: *mut opaque,
    it_svc: *mut opaque,
    it_inst: *mut opaque,
    it_pg: *mut opaque,
    it_val: *mut opaque,
}

fn buf_to_string(buf: &[u8]) -> String {
    CStr::from_bytes_until_nul(buf)
        .map(|c| c.to_string_lossy().into_owned())
        .unwrap_or_default()
}

impl Repo {
    pub fn open() -> Option<Repo> {
        unsafe {
            let h = scf_handle_create(SCF_VERSION);
            if h.is_null() || scf_handle_bind(h) != 0 {
                return None;
            }
            let r = Repo {
                h,
                scope: scf_scope_create(h),
                svc: scf_service_create(h),
                inst: scf_instance_create(h),
                pg: scf_pg_create(h),
                prop: scf_property_create(h),
                val: scf_value_create(h),
                it_svc: scf_iter_create(h),
                it_inst: scf_iter_create(h),
                it_pg: scf_iter_create(h),
                it_val: scf_iter_create(h),
            };
            if [r.scope, r.svc, r.inst, r.pg, r.prop, r.val, r.it_svc, r.it_inst, r.it_pg, r.it_val]
                .iter()
                .any(|p| p.is_null())
                || scf_handle_get_scope(h, c"localhost".as_ptr(), r.scope) != 0
            {
                return None;
            }
            Some(r)
        }
    }

    /// The single value of property NAME in the property group in self.pg.
    fn pg_string(&self, name: &CStr) -> Option<String> {
        unsafe {
            if scf_pg_get_property(self.pg, name.as_ptr(), self.prop) != 0
                || scf_property_get_value(self.prop, self.val) != 0
            {
                return None;
            }
            let mut buf = [0u8; 1024];
            if scf_value_get_astring(self.val, buf.as_mut_ptr() as *mut c_char, buf.len()) < 0 {
                return None;
            }
            Some(buf_to_string(&buf))
        }
    }

    fn pg_time(&self, name: &CStr) -> Option<f64> {
        unsafe {
            if scf_pg_get_property(self.pg, name.as_ptr(), self.prop) != 0
                || scf_property_get_value(self.prop, self.val) != 0
            {
                return None;
            }
            let (mut s, mut ns) = (0i64, 0i32);
            if scf_value_get_time(self.val, &mut s, &mut ns) != 0 {
                return None;
            }
            Some(s as f64 + ns as f64 / 1e9)
        }
    }

    /// Every value of property NAME in self.pg.
    fn pg_strings(&self, name: &CStr) -> Vec<String> {
        let mut out = Vec::new();
        unsafe {
            if scf_pg_get_property(self.pg, name.as_ptr(), self.prop) != 0
                || scf_iter_property_values(self.it_val, self.prop) != 0
            {
                return out;
            }
            while scf_iter_next_value(self.it_val, self.val) == 1 {
                let mut buf = [0u8; 1024];
                if scf_value_get_astring(self.val, buf.as_mut_ptr() as *mut c_char, buf.len()) >= 0 {
                    out.push(buf_to_string(&buf));
                }
            }
        }
        out
    }

    /// Dependencies from the "dependency" property groups now in self.it_pg.
    fn read_deps(&self, out: &mut Vec<Dep>) {
        unsafe {
            while scf_iter_next_pg(self.it_pg, self.pg) == 1 {
                if self.pg_string(c"type").as_deref() != Some("service") {
                    continue; // "path" dependencies are files
                }
                let grouping = self.pg_string(c"grouping").unwrap_or_default();
                let entities = self.pg_strings(c"entities");
                if !entities.is_empty() {
                    out.push(Dep { grouping, entities });
                }
            }
        }
    }

    /// Every instance with its state. With deps, also its dependencies
    /// (service and instance level).
    pub fn instances(&self, deps: bool) -> Vec<Instance> {
        let mut out = Vec::new();
        unsafe {
            if scf_iter_scope_services(self.it_svc, self.scope) != 0 {
                return out;
            }
            while scf_iter_next_service(self.it_svc, self.svc) == 1 {
                let mut name = [0u8; 512];
                if scf_service_get_name(self.svc, name.as_mut_ptr() as *mut c_char, name.len()) < 0 {
                    continue;
                }
                let svc_name = buf_to_string(&name);
                let mut svc_deps = Vec::new();
                if deps && scf_iter_service_pgs_typed(self.it_pg, self.svc, c"dependency".as_ptr()) == 0 {
                    self.read_deps(&mut svc_deps);
                }
                if scf_iter_service_instances(self.it_inst, self.svc) != 0 {
                    continue;
                }
                while scf_iter_next_instance(self.it_inst, self.inst) == 1 {
                    let mut iname = [0u8; 512];
                    if scf_instance_get_name(self.inst, iname.as_mut_ptr() as *mut c_char, iname.len()) < 0 {
                        continue;
                    }
                    let mut i = Instance {
                        fmri: format!("svc:/{}:{}", svc_name, buf_to_string(&iname)),
                        state: String::new(),
                        next_state: String::new(),
                        stamp: 0.0,
                        aux: String::new(),
                        deps: svc_deps.clone(),
                    };
                    if scf_instance_get_pg(self.inst, c"restarter".as_ptr(), self.pg) == 0 {
                        i.state = self.pg_string(c"state").unwrap_or_default();
                        i.next_state = self.pg_string(c"next_state").unwrap_or_default();
                        i.stamp = self.pg_time(c"state_timestamp").unwrap_or(0.0);
                        i.aux = self.pg_string(c"auxiliary_state").unwrap_or_default();
                    }
                    if deps && scf_iter_instance_pgs_typed(self.it_pg, self.inst, c"dependency".as_ptr()) == 0 {
                        self.read_deps(&mut i.deps);
                    }
                    out.push(i);
                }
            }
        }
        out
    }

    /// A property of an instance, e.g. ("svc:/system/svc/restarter:default",
    /// "options", "logging").
    pub fn instance_prop(&self, fmri: &str, pg: &str, prop: &str) -> Option<String> {
        let (f, g, p) = (CString::new(fmri).ok()?, CString::new(pg).ok()?, CString::new(prop).ok()?);
        unsafe {
            if scf_handle_decode_fmri(
                self.h,
                f.as_ptr(),
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                self.inst,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                0,
            ) != 0
                || scf_instance_get_pg(self.inst, g.as_ptr(), self.pg) != 0
            {
                return None;
            }
        }
        self.pg_string(&p)
    }
}

impl Drop for Repo {
    fn drop(&mut self) {
        unsafe { scf_handle_destroy(self.h) };
    }
}
