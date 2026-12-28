// opensun-boot: watch SMF bring the system up.
//
//   opensun-boot --console   live view on /dev/console during boot (the
//                            svc:/system/opensun/boot-view service runs this)
//   opensun-boot --once      one frame of the live view on stdout
//   opensun-boot [--replay]  the last boot: time to login, critical chain,
//                            slowest services, failures
//
// Everything comes from the SMF repository (libscf): each instance's state,
// next state, state timestamp and dependencies.

mod scf;

use scf::{Instance, Repo};
use std::collections::{HashMap, HashSet};
use std::fs::OpenOptions;
use std::io::Write;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const TICK: Duration = Duration::from_millis(250);
/// The view stops after this long even if boot never settles.
const GIVE_UP: Duration = Duration::from_secs(600);
/// Services whose arrival means the system is up.
const TARGETS: [&str; 2] = ["svc:/system/opensun/greetd:default", "svc:/milestone/multi-user-server:default"];

const RESET: &str = "\x1b[0m";
const BOLD: &str = "\x1b[1m";
const RED: &str = "\x1b[31m";
const GREEN: &str = "\x1b[32m";
const YELLOW: &str = "\x1b[33m";
const CYAN: &str = "\x1b[36m";

fn now() -> f64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs_f64()).unwrap_or(0.0)
}

/// Boot time in seconds since the epoch (kstat unix:0:system_misc:boot_time).
fn boot_time() -> f64 {
    std::process::Command::new("/usr/bin/kstat")
        .args(["-p", "unix:0:system_misc:boot_time"])
        .output()
        .ok()
        .and_then(|o| String::from_utf8(o.stdout).ok())
        .and_then(|s| s.split_whitespace().nth(1).and_then(|t| t.parse().ok()))
        .unwrap_or_else(now)
}

fn is_up(state: &str) -> bool {
    state == "online" || state == "degraded"
}

fn enabled(i: &Instance) -> bool {
    !i.state.is_empty() && i.state != "disabled"
}

/// Maps a dependency entity (service or instance FMRI) to instances.
struct Index<'a> {
    by_fmri: HashMap<&'a str, &'a Instance>,
    by_service: HashMap<&'a str, Vec<&'a Instance>>,
}

impl<'a> Index<'a> {
    fn new(all: &'a [Instance]) -> Self {
        let mut by_fmri = HashMap::new();
        let mut by_service: HashMap<&str, Vec<&Instance>> = HashMap::new();
        for i in all {
            by_fmri.insert(i.fmri.as_str(), i);
            if let Some(pos) = i.fmri.rfind(':') {
                if pos > 4 {
                    by_service.entry(&i.fmri[..pos]).or_default().push(i);
                }
            }
        }
        Index { by_fmri, by_service }
    }

    fn resolve(&self, entity: &str) -> Vec<&'a Instance> {
        // "svc:/a/b:inst", "svc:/a/b", or the old "svc:a/b" spelling.
        let e = if entity.starts_with("svc:/") {
            entity.to_string()
        } else {
            entity.replacen("svc:", "svc:/", 1)
        };
        if let Some(i) = self.by_fmri.get(e.as_str()) {
            return vec![*i];
        }
        self.by_service.get(e.as_str()).cloned().unwrap_or_default()
    }

    /// The dependencies an offline instance still waits for.
    fn waiting_for(&self, i: &Instance) -> Vec<&'a Instance> {
        let mut out: Vec<&Instance> = Vec::new();
        for d in &i.deps {
            let targets: Vec<&Instance> = d.entities.iter().flat_map(|e| self.resolve(e)).collect();
            let blocking: Vec<&Instance> = match d.grouping.as_str() {
                "require_all" => targets.into_iter().filter(|t| !is_up(&t.state)).collect(),
                "require_any" if targets.iter().any(|t| is_up(&t.state)) => vec![],
                "require_any" => targets,
                // Optional dependencies block only while they are starting.
                "optional_all" => targets.into_iter().filter(|t| t.state == "offline").collect(),
                _ => vec![],
            };
            for b in blocking {
                if !out.iter().any(|o| o.fmri == b.fmri) {
                    out.push(b);
                }
            }
        }
        out
    }

    /// The up dependency of an up instance that came up last before it:
    /// what it waited for last.
    fn last_dep(&self, i: &Instance) -> Option<&'a Instance> {
        let mut best: Option<&Instance> = None;
        for d in i.deps.iter().filter(|d| d.grouping != "exclude_all") {
            for e in &d.entities {
                for c in self.resolve(e) {
                    let later = match best {
                        Some(b) => c.stamp > b.stamp,
                        None => true,
                    };
                    if is_up(&c.state) && c.stamp <= i.stamp && later {
                        best = Some(c);
                    }
                }
            }
        }
        best
    }
}

fn fmt_secs(s: f64) -> String {
    if s < 0.0 {
        "     -".into()
    } else if s < 100.0 {
        format!("{:5.1}s", s)
    } else {
        format!("{:5.0}s", s)
    }
}

fn clip(s: &str, w: usize) -> String {
    if s.chars().count() <= w {
        s.to_string()
    } else {
        let mut t: String = s.chars().take(w.saturating_sub(1)).collect();
        t.push('~');
        t
    }
}

fn reason(i: &Instance) -> &'static str {
    match i.aux.as_str() {
        "method_failed" => "start method failed",
        "fault_threshold_reached" => "restarting too quickly",
        "dependency_cycle" => "dependency cycle",
        "invalid_dependency" => "invalid dependency",
        "stop_method_failed" => "stop method failed",
        "administrative_request" => "put in maintenance by an administrator",
        _ => "",
    }
}

/// What the live view remembers between ticks.
#[derive(Default)]
struct Watch {
    /// When each start method was first seen running.
    started: HashMap<String, f64>,
    /// Recently finished instances: (name, seconds after its last dependency, or -1).
    done: Vec<(String, f64)>,
    last_state: HashMap<String, String>,
    primed: bool,
}

impl Watch {
    fn update(&mut self, all: &[Instance], t: f64) {
        let idx = Index::new(all);
        for i in all {
            if i.next_state == "online" {
                self.started.entry(i.fmri.clone()).or_insert(t);
            }
            let was = self.last_state.insert(i.fmri.clone(), i.state.clone());
            let came_up = match was.as_deref() {
                Some(w) => !is_up(w) && is_up(&i.state),
                None => false,
            };
            if self.primed && came_up {
                let took = match idx.last_dep(i) {
                    Some(p) => (i.stamp - p.stamp).max(0.0),
                    None => -1.0,
                };
                self.done.push((i.short().to_string(), took));
            }
        }
        self.primed = true;
        if self.done.len() > 50 {
            let extra = self.done.len() - 50;
            self.done.drain(..extra);
        }
    }
}

/// One frame of the live view: lines with color codes for a WIDTH x HEIGHT screen.
fn frame(all: &[Instance], w: &Watch, boot: f64, width: usize, height: usize) -> Vec<String> {
    let idx = Index::new(all);
    let t = now();
    let on: Vec<&Instance> = all.iter().filter(|i| enabled(i)).collect();
    let up = on.iter().filter(|i| is_up(&i.state)).count();
    let failed: Vec<&Instance> = on.iter().copied().filter(|i| i.state == "maintenance").collect();
    let running: Vec<&Instance> = on.iter().copied().filter(|i| i.next_state == "online").collect();
    let mut waiting: Vec<&Instance> = on
        .iter()
        .copied()
        .filter(|i| i.state == "offline" && i.next_state != "online")
        .collect();
    waiting.sort_by(|a, b| a.fmri.cmp(&b.fmri));

    let mut lines = Vec::new();
    let clock = fmt_secs(t - boot);
    // " OpenSun is starting" is 20 columns wide.
    let pad = width.saturating_sub(20 + clock.len() + 1);
    lines.push(format!("{BOLD}{CYAN} OpenSun{RESET}{BOLD} is starting{RESET}{}{clock}", " ".repeat(pad)));
    let bar_w = width.saturating_sub(26).max(10);
    let fill = if on.is_empty() { 0 } else { up * bar_w / on.len() };
    lines.push(format!(
        " [{GREEN}{}{RESET}{}] {:>3} of {:>3} up",
        "=".repeat(fill),
        " ".repeat(bar_w - fill),
        up,
        on.len()
    ));
    lines.push(String::new());

    let name_w = width.saturating_sub(16);
    // Failures stay on screen.
    for f in &failed {
        lines.push(format!(" {RED}[FAIL]{RESET} {}", clip(f.short(), name_w)));
        let r = reason(f);
        if !r.is_empty() {
            lines.push(format!("        {RED}{r}{RESET}: see svcs -x"));
        }
    }
    // Start methods running now.
    for r in &running {
        let since = w.started.get(&r.fmri).copied().unwrap_or(t);
        lines.push(format!(
            " {YELLOW}[ .. ]{RESET} {:<nw$} {}",
            clip(r.short(), name_w),
            fmt_secs(t - since),
            nw = name_w
        ));
    }
    // Instances waiting for dependencies, as a small tree.
    let budget = height.saturating_sub(lines.len() + 8);
    let mut shown = 0;
    for i in &waiting {
        if shown + 2 > budget {
            break;
        }
        let deps = idx.waiting_for(i);
        lines.push(format!("  ....  {}", clip(i.short(), name_w)));
        shown += 1;
        let n = deps.len().min(3);
        for (k, d) in deps.iter().take(n).enumerate() {
            let glyph = if k + 1 == n && deps.len() <= 3 { "`-" } else { "|-" };
            lines.push(format!("        {glyph} waits for {}", clip(d.short(), name_w.saturating_sub(12))));
            shown += 1;
        }
        if deps.len() > 3 {
            lines.push(format!("        `- and {} more", deps.len() - 3));
            shown += 1;
        }
    }
    if !waiting.is_empty() && shown < waiting.len() {
        lines.push(format!("  ....  {} services waiting in all", waiting.len()));
    }
    // The most recent completions fill the rest.
    lines.push(String::new());
    let room = height.saturating_sub(lines.len() + 1);
    let start = w.done.len().saturating_sub(room);
    for (name, took) in &w.done[start..] {
        lines.push(format!(" {GREEN}[ OK ]{RESET} {:<nw$} {}", clip(name, name_w), fmt_secs(*took), nw = name_w));
    }
    lines.truncate(height.saturating_sub(1));
    lines
}

fn console_size(f: &std::fs::File) -> (usize, usize) {
    use std::os::fd::AsRawFd;
    #[repr(C)]
    struct Winsize {
        row: u16,
        col: u16,
        x: u16,
        y: u16,
    }
    extern "C" {
        fn ioctl(fd: i32, req: i32, ...) -> i32;
    }
    const TIOCGWINSZ: i32 = ((b'T' as i32) << 8) | 104;
    let mut ws = Winsize { row: 0, col: 0, x: 0, y: 0 };
    if unsafe { ioctl(f.as_raw_fd(), TIOCGWINSZ, &mut ws as *mut Winsize) } == 0 && ws.row > 5 && ws.col > 40 {
        (ws.col as usize, ws.row as usize)
    } else {
        (80, 25)
    }
}

fn target_up(all: &[Instance]) -> Option<&Instance> {
    TARGETS
        .iter()
        .find_map(|t| all.iter().find(|i| i.fmri == *t && is_up(&i.state)))
}

fn settled(all: &[Instance]) -> bool {
    target_up(all).is_some() && !all.iter().any(|i| i.next_state == "online")
}

fn console() -> i32 {
    let Some(repo) = Repo::open() else {
        eprintln!("opensun-boot: cannot reach the SMF repository");
        return 1;
    };
    let boot = boot_time();
    // Only during boot, and not over svc.startd's own verbose output.
    if now() - boot > 300.0 {
        return 0;
    }
    let logging = repo
        .instance_prop("svc:/system/svc/restarter:default", "options", "logging")
        .unwrap_or_default();
    if logging == "verbose" || logging == "debug" {
        return 0;
    }
    let Ok(mut out) = OpenOptions::new().write(true).open("/dev/console") else {
        return 1;
    };
    let (width, height) = console_size(&out);
    let began = Instant::now();
    let mut w = Watch::default();
    let mut all = repo.instances(true);
    let mut deps_read = Instant::now();
    let mut quiet_since: Option<Instant> = None;
    let _ = out.write_all(b"\x1b[2J");
    loop {
        w.update(&all, now());
        let mut buf = String::from("\x1b[H");
        for l in frame(&all, &w, boot, width, height) {
            buf.push_str(&l);
            buf.push_str("\x1b[K\r\n");
        }
        buf.push_str("\x1b[J");
        let _ = out.write_all(buf.as_bytes());

        if settled(&all) {
            if quiet_since.get_or_insert_with(Instant::now).elapsed() >= Duration::from_secs(1) {
                break;
            }
        } else {
            quiet_since = None;
        }
        if began.elapsed() > GIVE_UP {
            break;
        }
        std::thread::sleep(TICK);
        // Dependencies rarely change: reread them every few seconds.
        if deps_read.elapsed() > Duration::from_secs(5) {
            deps_read = Instant::now();
            all = repo.instances(true);
        } else {
            let mut old: HashMap<String, Vec<scf::Dep>> = all.drain(..).map(|i| (i.fmri, i.deps)).collect();
            all = repo.instances(false);
            for i in all.iter_mut() {
                if let Some(d) = old.remove(&i.fmri) {
                    i.deps = d;
                }
            }
        }
    }
    // Leave a summary on the console.
    let total = all.iter().filter(|i| enabled(i)).count();
    let up = all.iter().filter(|i| is_up(&i.state)).count();
    let failed: Vec<&Instance> = all.iter().filter(|i| i.state == "maintenance").collect();
    let mut s = format!(
        "\x1b[H\x1b[J{BOLD}{CYAN} OpenSun{RESET}{BOLD} started in {:.1} s{RESET}: {up} of {total} services up",
        now() - boot
    );
    if failed.is_empty() {
        s.push_str(&format!(", {GREEN}no failures{RESET}\r\n"));
    } else {
        s.push_str(&format!(", {RED}{} failed{RESET}\r\n", failed.len()));
        for f in &failed {
            s.push_str(&format!(" {RED}[FAIL]{RESET} {} {}\r\n", f.short(), reason(f)));
        }
        s.push_str(" svcs -x explains each failure.\r\n");
    }
    s.push_str(" opensun-boot --replay shows where the time went. Press Enter to log in here.\r\n\r\n");
    let _ = out.write_all(s.as_bytes());
    0
}

fn once() -> i32 {
    let Some(repo) = Repo::open() else {
        eprintln!("opensun-boot: cannot reach the SMF repository");
        return 1;
    };
    let all = repo.instances(true);
    let mut w = Watch::default();
    w.update(&all, now());
    for l in frame(&all, &w, boot_time(), 100, 40) {
        println!("{l}");
    }
    0
}

fn replay() -> i32 {
    let Some(repo) = Repo::open() else {
        eprintln!("opensun-boot: cannot reach the SMF repository");
        return 1;
    };
    let boot = boot_time();
    let all = repo.instances(true);
    let idx = Index::new(&all);
    let at = |i: &Instance| i.stamp - boot;
    let target = target_up(&all);

    match target {
        Some(t) => println!(
            "{BOLD}{} was up {:.1} s after boot{RESET} ({})\n",
            if t.fmri.contains("greetd") { "The login screen" } else { "Multi-user mode" },
            at(t),
            t.short()
        ),
        None => println!("The system has not finished starting: neither {} is up.\n", TARGETS.join(" nor ")),
    }

    if let Some(t) = target {
        println!("{BOLD}Critical chain{RESET} (each line waited for the one below it):");
        let mut cur = t;
        let mut seen = HashSet::new();
        loop {
            let prev = idx.last_dep(cur);
            let own = match prev {
                Some(p) => cur.stamp - p.stamp,
                None => at(cur),
            };
            println!("  {}  {:<55} +{:.1}s", fmt_secs(at(cur)), cur.short(), own);
            match prev {
                Some(p) if seen.insert(p.fmri.clone()) => cur = p,
                _ => break,
            }
        }
        println!();
    }

    let mut slow: Vec<(f64, &Instance)> = all
        .iter()
        .filter(|i| is_up(&i.state) && i.stamp > boot)
        .map(|i| {
            let from = idx.last_dep(i).map(|p| p.stamp).unwrap_or(boot);
            (i.stamp - from, i)
        })
        .collect();
    slow.sort_by(|a, b| b.0.total_cmp(&a.0));
    println!("{BOLD}Slowest services{RESET} (time after their last dependency was up):");
    for (d, i) in slow.iter().take(10) {
        println!("  {}  {}", fmt_secs(*d), i.short());
    }

    let failed: Vec<&Instance> = all
        .iter()
        .filter(|i| i.state == "maintenance" || i.state == "degraded")
        .collect();
    if !failed.is_empty() {
        println!("\n{BOLD}{RED}Not running properly{RESET}:");
        for f in failed {
            println!("  {:<11} {} {}", f.state, f.short(), reason(f));
        }
        println!("  (svcs -x explains each one)");
    }
    if let Some(t) = target {
        let late = all.iter().filter(|i| is_up(&i.state) && i.stamp > t.stamp + 120.0).count();
        if late > 0 {
            println!("\n{late} services changed state well after boot (restarted or enabled later): their times above are not boot times.");
        }
    }
    0
}

fn main() {
    let arg = std::env::args().nth(1).unwrap_or_default();
    let code = match arg.as_str() {
        "--console" => console(),
        "--once" => once(),
        "" | "--replay" => replay(),
        _ => {
            eprintln!("usage: opensun-boot [--replay | --console | --once]");
            2
        }
    };
    std::process::exit(code);
}
