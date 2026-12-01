import { useState, useEffect } from "react";
import { invoke } from "@tauri-apps/api/core";

interface Config {
  console: boolean;
  hook: string;
  autoexec: string;
  log_path: string;
  cmd_path: string;
}

export default function SettingsTab() {
  const [cfg, setCfg] = useState<Config>({
    console: false,
    hook: "dr",
    autoexec: "",
    log_path: "",
    cmd_path: "",
  });
  const [status, setStatus] = useState<{ msg: string; kind: "idle" | "ok" | "err" }>({
    msg: "",
    kind: "idle",
  });

  useEffect(() => {
    invoke<Config>("read_config").then(setCfg).catch(() => {});
  }, []);

  async function save() {
    try {
      await invoke("write_config", { config: cfg });
      setStatus({ msg: "saved to %LOCALAPPDATA%\\Zaka\\z.ini", kind: "ok" });
    } catch (e) {
      setStatus({ msg: String(e), kind: "err" });
    }
  }

  function set<K extends keyof Config>(key: K, val: Config[K]) {
    setCfg((prev) => ({ ...prev, [key]: val }));
    setStatus({ msg: "", kind: "idle" });
  }

  return (
    <div className="tab-panel" style={{ maxWidth: 520 }}>
      <div className="card">
        <div className="card-title">z.ini — %LOCALAPPDATA%\Zaka</div>

        <div className="field">
          <label className="toggle-row" style={{ textTransform: "none", letterSpacing: 0 }}>
            <input
              type="checkbox"
              checked={cfg.console}
              onChange={(e) => set("console", e.target.checked)}
            />
            <span className="toggle-label">Console window (console=1)</span>
          </label>
          <div style={{ marginTop: 4, fontSize: 11, color: "var(--muted)", paddingLeft: 25 }}>
            off = kênh file (z.log / z.cmd), on = AllocConsole + stdin
          </div>
        </div>

        <div className="field">
          <label>Hook engine</label>
          <select
            value={cfg.hook}
            onChange={(e) => set("hook", e.target.value)}
            style={{ maxWidth: 200 }}
          >
            <option value="dr">DR hooks (stealth, default)</option>
            <option value="minhook">MinHook (fallback)</option>
          </select>
          <div style={{ marginTop: 4, fontSize: 11, color: "var(--muted)" }}>
            DR = debug register, byte-perfect, không ghi đè prologue
          </div>
        </div>

        <div className="field">
          <label>Autoexec script</label>
          <input
            type="text"
            placeholder="%LOCALAPPDATA%\Zaka\autoexec.lua"
            value={cfg.autoexec}
            onChange={(e) => set("autoexec", e.target.value)}
          />
        </div>
      </div>

      <div className="card">
        <div className="card-title">File channel paths</div>

        <div className="field">
          <label>Log file (z.log)</label>
          <input
            type="text"
            value={cfg.log_path}
            onChange={(e) => set("log_path", e.target.value)}
          />
        </div>

        <div className="field">
          <label>Command file (z.cmd)</label>
          <input
            type="text"
            value={cfg.cmd_path}
            onChange={(e) => set("cmd_path", e.target.value)}
          />
        </div>
      </div>

      <div style={{ display: "flex", gap: 10, alignItems: "center" }}>
        <button className="btn btn-primary" onClick={save}>
          Save Config
        </button>
        <button
          className="btn btn-secondary"
          onClick={() => invoke<Config>("read_config").then(setCfg)}
        >
          Reload
        </button>
        {status.msg && (
          <span
            style={{
              fontSize: 11,
              color: status.kind === "ok" ? "var(--success)" : "var(--error)",
            }}
          >
            {status.msg}
          </span>
        )}
      </div>
    </div>
  );
}
