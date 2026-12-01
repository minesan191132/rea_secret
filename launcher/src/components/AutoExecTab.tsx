import { useState, useEffect, useRef } from "react";
import { invoke } from "@tauri-apps/api/core";

interface ScriptEntry {
  name: string;
  size: number;
}

type Mode = "list" | "edit";

export default function AutoExecTab() {
  const [entries, setEntries] = useState<ScriptEntry[]>([]);
  const [mode, setMode] = useState<Mode>("list");
  const [editName, setEditName] = useState("");
  const [editCode, setEditCode] = useState("");
  const [isNew, setIsNew] = useState(false);
  const [status, setStatus] = useState("");
  const [statusKind, setStatusKind] = useState<"idle" | "ok" | "err">("idle");
  const textareaRef = useRef<HTMLTextAreaElement>(null);

  async function refresh() {
    const list = await invoke<ScriptEntry[]>("list_autoexec");
    setEntries(list);
  }

  useEffect(() => { refresh(); }, []);

  async function openEntry(entry: ScriptEntry) {
    try {
      const code = await invoke<string>("read_autoexec", { name: entry.name });
      setEditName(entry.name.replace(/\.lua$/i, ""));
      setEditCode(code);
      setIsNew(false);
      setMode("edit");
      setStatus("");
    } catch (e) {
      setStatus(String(e)); setStatusKind("err");
    }
  }

  function newScript() {
    setEditName("");
    setEditCode("");
    setIsNew(true);
    setMode("edit");
    setStatus("");
    setTimeout(() => textareaRef.current?.focus(), 50);
  }

  async function save() {
    const name = editName.trim() || "script";
    try {
      await invoke("save_autoexec", { name, content: editCode });
      setStatus("saved"); setStatusKind("ok");
      await refresh();
      setIsNew(false);
      setEditName(name.endsWith(".lua") ? name : name + ".lua");
    } catch (e) {
      setStatus(String(e)); setStatusKind("err");
    }
  }

  async function del(name: string) {
    try {
      await invoke("delete_autoexec", { name });
      await refresh();
      if (mode === "edit" && (editName === name || editName + ".lua" === name)) {
        setMode("list");
      }
    } catch (e) {
      setStatus(String(e)); setStatusKind("err");
    }
  }

  function handleKey(e: React.KeyboardEvent) {
    if ((e.ctrlKey && e.key === "s") || (e.ctrlKey && e.key === "Enter")) {
      e.preventDefault(); save();
    }
    if (e.key === "Tab") {
      e.preventDefault();
      const el = textareaRef.current!;
      const s = el.selectionStart, end = el.selectionEnd;
      const next = editCode.slice(0, s) + "  " + editCode.slice(end);
      setEditCode(next);
      requestAnimationFrame(() => { el.selectionStart = el.selectionEnd = s + 2; });
    }
  }

  function fmt(bytes: number) {
    return bytes < 1024 ? `${bytes} B` : `${(bytes / 1024).toFixed(1)} KB`;
  }

  if (mode === "edit") {
    return (
      <div className="tab-panel" style={{ display: "flex", flexDirection: "column", height: "100%", padding: 14, gap: 10 }}>
        <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
          <button className="btn btn-secondary btn-sm" onClick={() => setMode("list")}>
            ← Back
          </button>
          <input
            type="text"
            value={editName}
            onChange={(e) => setEditName(e.target.value)}
            placeholder="script name"
            style={{ width: 200, padding: "5px 8px" }}
          />
          <span style={{ fontSize: 11, color: "var(--muted)" }}>.lua</span>
          <div style={{ flex: 1 }} />
          {!isNew && (
            <button
              className="btn btn-secondary btn-sm"
              style={{ color: "var(--error)", borderColor: "var(--error)" }}
              onClick={() => del(editName.endsWith(".lua") ? editName : editName + ".lua")}
            >
              Delete
            </button>
          )}
          <button className="btn btn-primary btn-sm" onClick={save}>
            Save (Ctrl+S)
          </button>
        </div>

        <textarea
          ref={textareaRef}
          value={editCode}
          onChange={(e) => setEditCode(e.target.value)}
          onKeyDown={handleKey}
          placeholder={"-- runs automatically on attach\nprint(\"autoexec loaded\")"}
          spellCheck={false}
          autoCapitalize="off"
          autoCorrect="off"
          style={{
            flex: 1, resize: "none",
            background: "var(--surface2)",
            border: "1px solid var(--border)",
            borderRadius: "var(--radius)",
            color: "var(--text)",
            fontFamily: "var(--mono)",
            fontSize: 12,
            padding: 12,
            outline: "none",
            lineHeight: 1.6,
            width: "100%",
          }}
          onFocus={(e) => (e.currentTarget.style.borderColor = "var(--accent)")}
          onBlur={(e) => (e.currentTarget.style.borderColor = "var(--border)")}
        />

        {status && (
          <div style={{ fontSize: 11, color: statusKind === "ok" ? "var(--success)" : "var(--error)" }}>
            {status}
          </div>
        )}
      </div>
    );
  }

  return (
    <div className="tab-panel" style={{ maxWidth: 560 }}>
      <div className="card">
        <div className="card-title" style={{ display: "flex", justifyContent: "space-between", alignItems: "center" }}>
          <span>AutoExec — %LOCALAPPDATA%\Zaka\autoexec\</span>
          <div style={{ display: "flex", gap: 6 }}>
            <button className="btn btn-secondary btn-sm" onClick={() => invoke("open_autoexec_dir").then(refresh)}>
              Open folder
            </button>
            <button className="btn btn-secondary btn-sm" onClick={refresh}>
              Refresh
            </button>
            <button className="btn btn-primary btn-sm" onClick={newScript}>
              + New
            </button>
          </div>
        </div>

        {entries.length === 0 ? (
          <div style={{ padding: "24px 0", textAlign: "center", color: "var(--muted)", fontSize: 12 }}>
            folder empty — scripts here run automatically on attach
          </div>
        ) : (
          <div style={{ display: "flex", flexDirection: "column", gap: 4 }}>
            {entries.map((e) => (
              <div
                key={e.name}
                style={{
                  display: "flex", alignItems: "center", gap: 10,
                  padding: "8px 10px",
                  background: "var(--surface2)",
                  border: "1px solid var(--border)",
                  borderRadius: "var(--radius)",
                  cursor: "pointer",
                }}
                onClick={() => openEntry(e)}
              >
                <span style={{ fontFamily: "var(--mono)", fontSize: 12, flex: 1, color: "var(--accent-h)" }}>
                  {e.name}
                </span>
                <span style={{ fontSize: 11, color: "var(--muted)" }}>{fmt(e.size)}</span>
                <button
                  className="btn btn-secondary btn-sm"
                  style={{ color: "var(--error)", borderColor: "transparent", padding: "3px 8px" }}
                  onClick={(ev) => { ev.stopPropagation(); del(e.name); }}
                >
                  ×
                </button>
              </div>
            ))}
          </div>
        )}
      </div>

      <div style={{ fontSize: 11, color: "var(--muted)", lineHeight: 1.7 }}>
        Hỗ trợ <code style={{ color: "var(--text)" }}>.lua</code> và <code style={{ color: "var(--text)" }}>.txt</code> — chạy alphabetical khi attach.<br />
        Có thể drop file trực tiếp vào thư mục qua <strong>Open folder</strong>.
      </div>

      {status && (
        <div style={{ marginTop: 8, fontSize: 11, color: statusKind === "ok" ? "var(--success)" : "var(--error)" }}>
          {status}
        </div>
      )}
    </div>
  );
}
