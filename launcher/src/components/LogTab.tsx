import { useState, useEffect, useRef } from "react";
import { invoke } from "@tauri-apps/api/core";

export default function LogTab() {
  const [lines, setLines] = useState<string[]>([]);
  const [autoRefresh, setAutoRefresh] = useState(true);
  const [tail, setTail] = useState(200);
  const bottomRef = useRef<HTMLDivElement>(null);

  async function refresh() {
    const data = await invoke<string[]>("read_log", { lines: tail });
    setLines(data);
  }

  useEffect(() => {
    refresh();
  }, [tail]);

  useEffect(() => {
    if (!autoRefresh) return;
    const id = setInterval(refresh, 1000);
    return () => clearInterval(id);
  }, [autoRefresh, tail]);

  useEffect(() => {
    bottomRef.current?.scrollIntoView({ behavior: "smooth" });
  }, [lines]);

  return (
    <div className="tab-panel" style={{ display: "flex", flexDirection: "column", height: "100%", padding: "14px" }}>
      <div className="log-toolbar">
        <label className="toggle-row" style={{ cursor: "pointer" }}>
          <input
            type="checkbox"
            checked={autoRefresh}
            onChange={(e) => setAutoRefresh(e.target.checked)}
          />
          <span style={{ fontSize: 12, color: "var(--text)" }}>Auto-refresh (1s)</span>
        </label>
        <div className="spacer" />
        <select
          value={tail}
          onChange={(e) => setTail(Number(e.target.value))}
          style={{ width: "auto", padding: "5px 8px" }}
        >
          <option value={100}>tail 100</option>
          <option value={200}>tail 200</option>
          <option value={500}>tail 500</option>
          <option value={99999}>all</option>
        </select>
        <button className="btn btn-secondary btn-sm" onClick={refresh}>
          Refresh
        </button>
        <button className="btn btn-secondary btn-sm" onClick={() => setLines([])}>
          Clear view
        </button>
      </div>
      <div className="log-wrap">
        {lines.length === 0 ? (
          <span style={{ color: "var(--muted)" }}>no log entries — z.log empty or not found</span>
        ) : (
          lines.map((l, i) => <div key={i}>{l}</div>)
        )}
        <div ref={bottomRef} />
      </div>
    </div>
  );
}
