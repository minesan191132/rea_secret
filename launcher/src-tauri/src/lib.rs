use serde::{Deserialize, Serialize};
use sysinfo::System;
use tauri::Manager;

#[derive(Serialize, Clone)]
pub struct ProcessInfo {
    pid: u32,
    name: String,
}

#[tauri::command]
fn list_processes() -> Vec<ProcessInfo> {
    let mut sys = System::new_all();
    sys.refresh_all();
    let mut procs: Vec<ProcessInfo> = sys
        .processes()
        .values()
        .map(|p| ProcessInfo {
            pid: p.pid().as_u32(),
            name: p.name().to_string_lossy().to_string(),
        })
        .collect();
    procs.sort_by(|a, b| a.name.to_lowercase().cmp(&b.name.to_lowercase()));
    procs
}

// ── Roblox version detection ─────────────────────────────────────────────────

#[derive(Serialize)]
pub struct VersionStatus {
    current: String,          // e.g. "version-abc123def456"
    last_good: String,        // what was stored in z.ini
    changed: bool,            // current != last_good && last_good != ""
    roblox_running: bool,
}

/// Extract "version-<hash>" from a Roblox exe path.
/// Path looks like: C:\Users\...\AppData\Local\Roblox\Versions\version-<hash>\RobloxPlayerBeta.exe
fn extract_roblox_version(path: &std::path::Path) -> Option<String> {
    path.components().find_map(|c| {
        let s = c.as_os_str().to_string_lossy();
        if s.starts_with("version-") { Some(s.to_string()) } else { None }
    })
}

#[tauri::command]
fn check_roblox_version() -> VersionStatus {
    let mut sys = System::new_all();
    sys.refresh_all();

    // Find any running Roblox player process and grab its exe path
    let current = sys.processes().values().find_map(|p| {
        let name = p.name().to_string_lossy().to_lowercase();
        if name.contains("robloxplayer") || name == "robloxplayerbeta.exe" {
            p.exe().and_then(|path| extract_roblox_version(path))
        } else {
            None
        }
    });

    let roblox_running = current.is_some();
    let current = current.unwrap_or_default();

    // Read last_good_version from z.ini
    let dir = zaka_dir();
    let ini_path = dir.join("z.ini");
    let ini_content = std::fs::read_to_string(&ini_path).unwrap_or_default();
    let last_good = ini_content.lines()
        .find_map(|line| {
            let line = line.trim();
            if line.starts_with("roblox_version=") {
                Some(line.trim_start_matches("roblox_version=").to_string())
            } else { None }
        })
        .unwrap_or_default();

    let changed = roblox_running && !last_good.is_empty() && current != last_good;

    VersionStatus { current, last_good, changed, roblox_running }
}

/// Call after a successful inject to record the current version as good.
#[tauri::command]
fn confirm_roblox_version(version: String) -> Result<(), String> {
    let dir = zaka_dir();
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let ini_path = dir.join("z.ini");
    let old = std::fs::read_to_string(&ini_path).unwrap_or_default();

    let mut lines: Vec<String> = old.lines()
        .filter(|l| !l.trim().starts_with("roblox_version="))
        .map(|l| l.to_string())
        .collect();
    lines.push(format!("roblox_version={}", version));
    std::fs::write(&ini_path, lines.join("\n") + "\n").map_err(|e| e.to_string())
}

#[derive(Deserialize)]
pub struct InjectArgs {
    injector_path: String,
    dll_path: String,
    pid: u32,
    method: String,
    kernel: bool,
    driver_path: Option<String>,
}

#[tauri::command]
fn inject(args: InjectArgs) -> Result<String, String> {
    let mut cmd = std::process::Command::new(&args.injector_path);
    // DLL is positional argv[1], then --pid; no --dll flag
    cmd.arg(&args.dll_path);
    cmd.arg("--pid").arg(args.pid.to_string());
    cmd.arg("--method").arg(&args.method);
    if args.kernel {
        cmd.arg("--kernel");
        if let Some(drv) = &args.driver_path {
            if !drv.is_empty() {
                cmd.arg("--driver").arg(drv);
            }
        }
    }
    match cmd.output() {
        Ok(out) => {
            let stdout = String::from_utf8_lossy(&out.stdout).to_string();
            let stderr = String::from_utf8_lossy(&out.stderr).to_string();
            let combined = format!("{}{}", stdout, stderr).trim().to_string();
            if out.status.success() {
                Ok(combined)
            } else {
                Err(format!(
                    "exit {}: {}",
                    out.status.code().unwrap_or(-1),
                    combined
                ))
            }
        }
        Err(e) => Err(format!("failed to launch injector: {}", e)),
    }
}

#[derive(Serialize, Deserialize)]
pub struct Config {
    pub console: bool,
    pub hook: String,
    pub autoexec: String,
    pub log_path: String,
    pub cmd_path: String,
}

fn zaka_dir() -> std::path::PathBuf {
    let local = std::env::var("LOCALAPPDATA").unwrap_or_default();
    std::path::PathBuf::from(local).join("Zaka")
}

impl Default for Config {
    fn default() -> Self {
        let dir = zaka_dir();
        Config {
            console: false,
            hook: "dr".into(),
            autoexec: String::new(),
            log_path: dir.join("z.log").to_string_lossy().to_string(),
            cmd_path: dir.join("z.cmd").to_string_lossy().to_string(),
        }
    }
}

fn resolve_ini_path(val: &str, base: &std::path::Path) -> String {
    let p = std::path::Path::new(val);
    if p.is_absolute() {
        val.to_string()
    } else {
        base.join(p).to_string_lossy().to_string()
    }
}

#[tauri::command]
fn read_config() -> Config {
    let dir = zaka_dir();
    let ini_path = dir.join("z.ini");
    let content = std::fs::read_to_string(&ini_path).unwrap_or_default();
    let mut cfg = Config::default();
    for line in content.lines() {
        let line = line.trim();
        if line.starts_with(';') { continue; }
        if let Some((k, v)) = line.split_once('=') {
            match k.trim() {
                "console"  => cfg.console  = v.trim() == "1",
                "hook"     => cfg.hook     = v.trim().to_string(),
                "autoexec" => cfg.autoexec = resolve_ini_path(v.trim(), &dir),
                "log"      => cfg.log_path = resolve_ini_path(v.trim(), &dir),
                "cmd"      => cfg.cmd_path = resolve_ini_path(v.trim(), &dir),
                _ => {}
            }
        }
    }
    cfg
}

#[tauri::command]
fn write_config(config: Config) -> Result<(), String> {
    let dir = zaka_dir();
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let content = format!(
        "console={}\nhook={}\nautoexec={}\nlog={}\ncmd={}\n",
        if config.console { "1" } else { "0" },
        config.hook,
        config.autoexec,
        config.log_path,
        config.cmd_path,
    );
    std::fs::write(dir.join("z.ini"), content).map_err(|e| e.to_string())
}

fn autoexec_dir() -> std::path::PathBuf {
    zaka_dir().join("autoexec")
}

fn scripts_dir() -> std::path::PathBuf {
    zaka_dir().join("scripts")
}

#[derive(Serialize)]
pub struct ScriptEntry {
    name: String,
    size: u64,
}

#[tauri::command]
fn list_autoexec() -> Vec<ScriptEntry> {
    let dir = autoexec_dir();
    let rd = match std::fs::read_dir(&dir) {
        Ok(r) => r,
        Err(_) => return vec![],
    };
    let mut entries: Vec<ScriptEntry> = rd
        .flatten()
        .filter(|e| {
            e.path()
                .extension()
                .and_then(|x| x.to_str())
                .map(|x| x.eq_ignore_ascii_case("lua"))
                .unwrap_or(false)
        })
        .map(|e| {
            let size = e.metadata().map(|m| m.len()).unwrap_or(0);
            ScriptEntry {
                name: e.file_name().to_string_lossy().to_string(),
                size,
            }
        })
        .collect();
    entries.sort_by(|a, b| a.name.cmp(&b.name));
    entries
}

#[tauri::command]
fn read_autoexec(name: String) -> Result<String, String> {
    let path = autoexec_dir().join(&name);
    std::fs::read_to_string(&path).map_err(|e| e.to_string())
}

#[tauri::command]
fn save_autoexec(name: String, content: String) -> Result<(), String> {
    let dir = autoexec_dir();
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let safe = name.replace(['/', '\\', ':', '*', '?', '"', '<', '>', '|'], "_");
    let fname = if safe.to_lowercase().ends_with(".lua") {
        safe
    } else {
        format!("{}.lua", safe)
    };
    std::fs::write(dir.join(fname), content).map_err(|e| e.to_string())
}

#[tauri::command]
fn delete_autoexec(name: String) -> Result<(), String> {
    let path = autoexec_dir().join(&name);
    std::fs::remove_file(&path).map_err(|e| e.to_string())
}

#[tauri::command]
fn open_autoexec_dir() -> Result<(), String> {
    let dir = autoexec_dir();
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    std::process::Command::new("explorer")
        .arg(dir.to_string_lossy().as_ref())
        .spawn()
        .map_err(|e| e.to_string())?;
    Ok(())
}

// ── script vault ────────────────────────────────────────────────────────────

#[tauri::command]
fn list_scripts() -> Vec<ScriptEntry> {
    let dir = scripts_dir();
    let rd = match std::fs::read_dir(&dir) {
        Ok(r) => r,
        Err(_) => return vec![],
    };
    let mut entries: Vec<ScriptEntry> = rd
        .flatten()
        .filter(|e| {
            e.path().extension()
                .and_then(|x| x.to_str())
                .map(|x| x.eq_ignore_ascii_case("lua") || x.eq_ignore_ascii_case("txt"))
                .unwrap_or(false)
        })
        .map(|e| ScriptEntry {
            name: e.file_name().to_string_lossy().to_string(),
            size: e.metadata().map(|m| m.len()).unwrap_or(0),
        })
        .collect();
    entries.sort_by(|a, b| a.name.cmp(&b.name));
    entries
}

#[tauri::command]
fn read_script(name: String) -> Result<String, String> {
    std::fs::read_to_string(scripts_dir().join(&name)).map_err(|e| e.to_string())
}

#[tauri::command]
fn save_script(name: String, content: String) -> Result<(), String> {
    let dir = scripts_dir();
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let safe = name.replace(['/', '\\', ':', '*', '?', '"', '<', '>', '|'], "_");
    let fname = if safe.to_lowercase().ends_with(".lua") || safe.to_lowercase().ends_with(".txt") {
        safe
    } else {
        format!("{}.lua", safe)
    };
    std::fs::write(dir.join(fname), content).map_err(|e| e.to_string())
}

#[tauri::command]
fn delete_script(name: String) -> Result<(), String> {
    std::fs::remove_file(scripts_dir().join(&name)).map_err(|e| e.to_string())
}

// ── send script ─────────────────────────────────────────────────────────────

#[tauri::command]
fn send_script(script: String) -> Result<(), String> {
    let path = zaka_dir().join("z.cmd");
    // append a newline-terminated script block; executor reads and clears the file
    let mut content = std::fs::read_to_string(&path).unwrap_or_default();
    if !content.ends_with('\n') && !content.is_empty() {
        content.push('\n');
    }
    content.push_str(&script);
    if !content.ends_with('\n') {
        content.push('\n');
    }
    std::fs::write(&path, content).map_err(|e| e.to_string())
}

#[tauri::command]
fn read_log(lines: usize) -> Vec<String> {
    let path = zaka_dir().join("z.log");
    let content = std::fs::read_to_string(&path).unwrap_or_default();
    let all: Vec<&str> = content.lines().collect();
    if all.len() > lines {
        all[all.len() - lines..]
            .iter()
            .map(|s| s.to_string())
            .collect()
    } else {
        all.iter().map(|s| s.to_string()).collect()
    }
}

/// Returns the directory where bundled resources (injector, dll) live.
/// In dev: the project dist/ folder. In installed build: next to the exe.
#[tauri::command]
fn get_resource_dir(app: tauri::AppHandle) -> String {
    app.path().resource_dir()
        .map(|p| p.to_string_lossy().to_string())
        .unwrap_or_default()
}

#[cfg_attr(mobile, tauri::mobile_entry_point)]
pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_opener::init())
        .invoke_handler(tauri::generate_handler![
            list_processes,
            inject,
            read_config,
            write_config,
            send_script,
            read_log,
            list_autoexec,
            read_autoexec,
            save_autoexec,
            delete_autoexec,
            open_autoexec_dir,
            list_scripts,
            read_script,
            save_script,
            delete_script,
            check_roblox_version,
            confirm_roblox_version,
            get_resource_dir,
        ])
        .run(tauri::generate_context!())
        .expect("error while running tauri application");
}
