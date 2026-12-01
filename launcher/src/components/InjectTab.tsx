import { useState, useEffect, useRef } from "react";
import { invoke } from "@tauri-apps/api/core";

interface ProcessInfo { pid: number; name: string; }
interface VersionStatus {
  current: string;
  last_good: string;
  changed: boolean;
  roblox_running: boolean;
}

export default function InjectTab() {
  const [processes, setProcesses] = useState<ProcessInfo[]>([]);
  const [filter, setFilter] = useState("");
  const [selected, setSelected] = useState<ProcessInfo | null>(null);

  const [dllPath, setDllPath] = useState("");
  const [injectorPath, setInjectorPath] = useState("zaka-injector.exe");
  const [method, setMethod] = useState("manualmap");
  const [kernel, setKernel] = useState(false);
  const [driverPath, setDriverPath] = useState("");

  const [status, setStatus] = useState<{ msg: string; kind: "idle" | "ok" | "err" }>({ msg: "", kind: "idle" });
  const [loading, setLoading] = useState(false);
  const [ver, setVer] = useState<VersionStatus | null>(null);

  const dllInputRef = useRef<HTMLInputElement>(null);
  const driverInputRef = useRef<HTMLInputElement>(null);
  const injectorInputRef = useRef<HTMLInputElement>(null);

  async function refresh() {
    const list = await invoke<ProcessInfo[]>("list_processes");
    setProcesses(list);
    const v = await invoke<VersionStatus>("check_roblox_version").catch(() => null);
    setVer(v);
  }

  useEffect(() => {
    refresh();
    // auto-fill paths from resource dir (bundled install)
    invoke<string>("get_resource_dir").then(dir => {
      if (!dir) return;
      const sep = dir.includes("/") ? "/" : "\\";
      setInjectorPath(p => p === "zaka-injector.exe" ? dir + sep + "zaka-injector.exe" : p);
      setDllPath(p => !p ? dir + sep + "executor.dll" : p);
    }).catch(() => {});
  }, []);

  const filtered = processes.filter(p =>
    p.name.toLowerCase().includes(filter.toLowerCase()) || p.pid.toString().includes(filter)
  );

  async function doInject() {
    if (!selected) return;
    setLoading(true);
    setStatus({ msg: "injecting...", kind: "idle" });
    try {
      const out = await invoke<string>("inject", {
        args: { injector_path: injectorPath, dll_path: dllPath, pid: selected.pid, method, kernel, driver_path: kernel ? driverPath : null },
      });
      setStatus({ msg: out || "done", kind: "ok" });
      // confirm version after successful inject
      if (ver?.current) {
        await invoke("confirm_roblox_version", { version: ver.current }).catch(() => {});
        setVer(v => v ? { ...v, last_good: v.current, changed: false } : v);
      }
    } catch (e) {
      setStatus({ msg: String(e), kind: "err" });
    } finally {
      setLoading(false);
    }
  }

  function pickFile(ref: React.RefObject<HTMLInputElement | null>, setter: (v: string) => void) {
    const el = ref.current; if (!el) return;
    el.onchange = () => { if (el.files?.[0]) setter((el.files[0] as unknown as { path: string }).path); };
    el.click();
  }

  const versionBadge = () => {
    if (!ver || !ver.roblox_running) return null;
    const shortVer = ver.current.replace("version-", "");
    if (ver.changed) {
      return (
        <div style={{
          background: "rgba(234,88,12,.15)", border: "1px solid rgba(234,88,12,.4)",
          borderRadius: 6, padding: "8px 12px", marginBottom: 10,
          fontSize: 11, lineHeight: 1.6, color: "#fdba74",
        }}>
          <strong style={{ color: "#fb923c" }}>⚠ Roblox đã cập nhật</strong><br />
          Phiên bản cũ: <code>{ver.last_good.replace("version-", "")}</code><br />
          Phiên bản mới: <code style={{ color: "#fcd34d" }}>{shortVer}</code><br />
          <span style={{ color: "rgba(253,186,116,.7)" }}>
            Thử inject bình thường — nếu fail, cần re-derive sigs.ini cho build mới.
          </span>
        </div>
      );
    }
    return (
      <div style={{
        background: "rgba(22,163,74,.1)", border: "1px solid rgba(22,163,74,.25)",
        borderRadius: 6, padding: "6px 12px", marginBottom: 10,
        fontSize: 11, color: "var(--success)", display: "flex", alignItems: "center", gap: 6,
      }}>
        <span>✓</span>
        <span>Roblox <code>{shortVer}</code> — phiên bản đã được xác nhận</span>
      </div>
    );
  };

  return (
    <div className="tab-panel" style={{ padding: "14px" }}>
      {versionBadge()}
      <div className="inject-grid">
        {/* left: process list */}
        <div className="inject-col">
          <div className="card" style={{ flex: 1, display: "flex", flexDirection: "column" }}>
            <div className="card-title" style={{ display: "flex", justifyContent: "space-between", alignItems: "center" }}>
              <span>Process</span>
              <button className="btn btn-secondary btn-sm" onClick={refresh}>Refresh</button>
            </div>
            <div className="field">
              <input type="search" placeholder="Filter by name or PID…" value={filter} onChange={e => setFilter(e.target.value)} />
            </div>
            <div className="process-table-wrap" style={{ flex: 1 }}>
              <table className="process-table">
                <thead><tr><th className="pid-col">PID</th><th>Name</th></tr></thead>
                <tbody>
                  {filtered.map(p => (
                    <tr key={p.pid} className={selected?.pid === p.pid ? "selected" : ""} onClick={() => setSelected(p)}>
                      <td className="pid-col">{p.pid}</td>
                      <td>{p.name}</td>
                    </tr>
                  ))}
                  {filtered.length === 0 && (
                    <tr><td colSpan={2} style={{ color: "var(--muted)", textAlign: "center", padding: "20px" }}>no results</td></tr>
                  )}
                </tbody>
              </table>
            </div>
            {selected && (
              <div style={{ marginTop: 8, fontSize: 11, color: "var(--accent-h)" }}>
                selected: <strong>{selected.name}</strong> (PID {selected.pid})
              </div>
            )}
          </div>
        </div>

        {/* right: config + inject */}
        <div className="inject-col">
          <div className="card">
            <div className="card-title">Paths</div>
            <div className="field">
              <label>Executor DLL</label>
              <div className="input-row">
                <input type="text" placeholder="executor.dll" value={dllPath} onChange={e => setDllPath(e.target.value)} />
                <button className="btn btn-secondary btn-sm" onClick={() => pickFile(dllInputRef, setDllPath)}>Browse</button>
              </div>
            </div>
            <div className="field">
              <label>Injector EXE</label>
              <div className="input-row">
                <input type="text" placeholder="zaka-injector.exe" value={injectorPath} onChange={e => setInjectorPath(e.target.value)} />
                <button className="btn btn-secondary btn-sm" onClick={() => pickFile(injectorInputRef, setInjectorPath)}>Browse</button>
              </div>
            </div>
          </div>

          <div className="card">
            <div className="card-title">Options</div>
            <div className="field">
              <label>Method</label>
              <select value={method} onChange={e => setMethod(e.target.value)}>
                <option value="manualmap">Manual Map</option>
                <option value="auto">Auto</option>
              </select>
            </div>
            <div className="field">
              <label className="toggle-row" style={{ textTransform: "none", letterSpacing: 0 }}>
                <input type="checkbox" checked={kernel} onChange={e => setKernel(e.target.checked)} />
                <span className="toggle-label">Kernel mode (BYOVD)</span>
              </label>
            </div>
            {kernel && (
              <div className="field">
                <label>Driver (iqvw64e.sys)</label>
                <div className="input-row">
                  <input type="text" placeholder="iqvw64e.sys" value={driverPath} onChange={e => setDriverPath(e.target.value)} />
                  <button className="btn btn-secondary btn-sm" onClick={() => pickFile(driverInputRef, setDriverPath)}>Browse</button>
                </div>
              </div>
            )}
          </div>

          <button
            className="btn btn-primary"
            style={{ width: "100%", padding: "10px" }}
            disabled={!selected || !dllPath || loading}
            onClick={doInject}
          >
            {loading ? "Injecting…" : `Inject → ${selected?.name ?? "select process"}`}
          </button>

          <div className={`status-box ${status.kind === "ok" ? "ok" : status.kind === "err" ? "err" : ""}`}>
            {status.msg || "ready"}
          </div>
        </div>
      </div>

      <input ref={dllInputRef} type="file" accept=".dll" style={{ display: "none" }} />
      <input ref={driverInputRef} type="file" accept=".sys" style={{ display: "none" }} />
      <input ref={injectorInputRef} type="file" accept=".exe" style={{ display: "none" }} />
    </div>
  );
}
