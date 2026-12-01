import { useState, useEffect, useRef } from "react";
import { invoke } from "@tauri-apps/api/core";

interface ScriptEntry { name: string; size: number; }

export default function ScriptTab() {
  const [code, setCode] = useState("");
  const [logLines, setLogLines] = useState<string[]>([]);
  const [vault, setVault] = useState<ScriptEntry[]>([]);
  const [saveName, setSaveName] = useState("");
  const [showSave, setShowSave] = useState(false);
  const [status, setStatus] = useState("");
  const [statusKind, setStatusKind] = useState<"ok" | "err" | "idle">("idle");
  const textareaRef = useRef<HTMLTextAreaElement>(null);
  const logEndRef = useRef<HTMLDivElement>(null);

  async function refreshVault() {
    const list = await invoke<ScriptEntry[]>("list_scripts").catch(() => []);
    setVault(list);
  }

  async function refreshLog() {
    const lines = await invoke<string[]>("read_log", { lines: 80 }).catch(() => []);
    setLogLines(lines);
  }

  useEffect(() => { refreshVault(); refreshLog(); }, []);

  useEffect(() => {
    const id = setInterval(refreshLog, 1000);
    return () => clearInterval(id);
  }, []);

  useEffect(() => {
    logEndRef.current?.scrollIntoView({ behavior: "smooth" });
  }, [logLines]);

  async function execute(src?: string) {
    const script = src ?? code;
    if (!script.trim()) return;
    try {
      await invoke("send_script", { script });
      setStatus("queued"); setStatusKind("ok");
    } catch (e) {
      setStatus(String(e)); setStatusKind("err");
    }
  }

  async function saveScript() {
    const name = saveName.trim() || "script";
    try {
      await invoke("save_script", { name, content: code });
      setShowSave(false); setSaveName("");
      setStatus("saved"); setStatusKind("ok");
      refreshVault();
    } catch (e) {
      setStatus(String(e)); setStatusKind("err");
    }
  }

  async function loadScript(name: string) {
    try {
      const src = await invoke<string>("read_script", { name });
      setCode(src);
      textareaRef.current?.focus();
    } catch {}
  }

  async function deleteScript(name: string) {
    await invoke("delete_script", { name }).catch(() => {});
    refreshVault();
  }

  function handleKey(e: React.KeyboardEvent) {
    if (e.key === "F5" || (e.ctrlKey && e.key === "Enter")) { e.preventDefault(); execute(); }
    if (e.key === "Tab") {
      e.preventDefault();
      const el = textareaRef.current!;
      const s = el.selectionStart, end = el.selectionEnd;
      const next = code.slice(0, s) + "  " + code.slice(end);
      setCode(next);
      requestAnimationFrame(() => { el.selectionStart = el.selectionEnd = s + 2; });
    }
  }

  return (
    <div style={{ display: "flex", height: "100%", overflow: "hidden" }}>

      {/* ── vault sidebar ── */}
      <div style={{
        width: 200, flexShrink: 0,
        background: "var(--surface)", borderRight: "1px solid var(--border)",
        display: "flex", flexDirection: "column",
      }}>
        <div style={{
          padding: "10px 12px 8px", fontSize: 11, fontWeight: 700,
          letterSpacing: ".06em", textTransform: "uppercase", color: "var(--muted)",
          borderBottom: "1px solid var(--border)", display: "flex",
          justifyContent: "space-between", alignItems: "center",
        }}>
          <span>Scripts</span>
          <button
            className="btn btn-primary btn-sm"
            style={{ padding: "3px 8px", fontSize: 11 }}
            onClick={() => { setShowSave(true); setTimeout(() => document.getElementById("save-name-input")?.focus(), 50); }}
          >+ Save
          </button>
        </div>

        {showSave && (
          <div style={{ padding: "8px 10px", borderBottom: "1px solid var(--border)", display: "flex", gap: 4 }}>
            <input
              id="save-name-input"
              type="text"
              placeholder="name"
              value={saveName}
              onChange={e => setSaveName(e.target.value)}
              onKeyDown={e => { if (e.key === "Enter") saveScript(); if (e.key === "Escape") setShowSave(false); }}
              style={{ flex: 1, padding: "4px 6px", fontSize: 11 }}
            />
            <button className="btn btn-primary btn-sm" style={{ padding: "3px 7px" }} onClick={saveScript}>✓</button>
            <button className="btn btn-secondary btn-sm" style={{ padding: "3px 7px" }} onClick={() => setShowSave(false)}>✕</button>
          </div>
        )}

        <div style={{ flex: 1, overflowY: "auto" }}>
          {vault.length === 0 && (
            <div style={{ padding: "16px 12px", fontSize: 11, color: "var(--muted)", textAlign: "center" }}>
              no saved scripts
            </div>
          )}
          {vault.map(s => (
            <div
              key={s.name}
              style={{
                padding: "7px 10px", cursor: "pointer", borderBottom: "1px solid rgba(255,255,255,.03)",
                display: "flex", alignItems: "center", gap: 4,
              }}
              onClick={() => loadScript(s.name)}
            >
              <span style={{
                flex: 1, fontSize: 11, color: "var(--text)",
                overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap",
              }}>
                {s.name.replace(/\.(lua|txt)$/i, "")}
              </span>
              <button
                className="btn btn-primary btn-sm"
                style={{ padding: "2px 6px", fontSize: 10, flexShrink: 0 }}
                title="Execute"
                onClick={async e => {
                  e.stopPropagation();
                  const src = await invoke<string>("read_script", { name: s.name }).catch(() => "");
                  execute(src);
                }}
              >▶</button>
              <button
                className="btn btn-secondary btn-sm"
                style={{ padding: "2px 6px", fontSize: 10, color: "var(--error)", flexShrink: 0 }}
                title="Delete"
                onClick={e => { e.stopPropagation(); deleteScript(s.name); }}
              >✕</button>
            </div>
          ))}
        </div>
      </div>

      {/* ── right pane ── */}
      <div style={{ flex: 1, display: "flex", flexDirection: "column", overflow: "hidden" }}>

        {/* editor */}
        <div style={{ flex: "0 0 52%", display: "flex", flexDirection: "column", padding: "10px 12px 0" }}>
          <div style={{ display: "flex", gap: 6, marginBottom: 6, alignItems: "center" }}>
            <span style={{ fontSize: 11, color: "var(--muted)", flex: 1 }}>
              {status && (
                <span style={{ color: statusKind === "ok" ? "var(--success)" : "var(--error)" }}>
                  {status}
                </span>
              )}
              {!status && "F5 · Ctrl+Enter to execute"}
            </span>
            <button className="btn btn-secondary btn-sm" onClick={() => { setCode(""); textareaRef.current?.focus(); }}>Clear</button>
            <button
              className="btn btn-primary btn-sm"
              style={{ minWidth: 80 }}
              disabled={!code.trim()}
              onClick={() => execute()}
            >Execute (F5)</button>
          </div>
          <textarea
            ref={textareaRef}
            value={code}
            onChange={e => setCode(e.target.value)}
            onKeyDown={handleKey}
            placeholder={"-- paste or write script here\nprint(\"hello\")"}
            spellCheck={false}
            autoCapitalize="off"
            autoCorrect="off"
            style={{
              flex: 1, resize: "none",
              background: "var(--surface2)", border: "1px solid var(--border)",
              borderRadius: "var(--radius)", color: "var(--text)",
              fontFamily: "var(--mono)", fontSize: 12, padding: 10,
              outline: "none", lineHeight: 1.6,
            }}
            onFocus={e => (e.currentTarget.style.borderColor = "var(--accent)")}
            onBlur={e => (e.currentTarget.style.borderColor = "var(--border)")}
          />
        </div>

        {/* log */}
        <div style={{ flex: 1, display: "flex", flexDirection: "column", padding: "8px 12px 10px", minHeight: 0 }}>
          <div style={{ fontSize: 11, color: "var(--muted)", marginBottom: 4, letterSpacing: ".04em" }}>
            LOG
          </div>
          <div style={{
            flex: 1, overflowY: "auto",
            fontFamily: "var(--mono)", fontSize: 11,
            background: "var(--surface2)", border: "1px solid var(--border)",
            borderRadius: "var(--radius)", padding: "8px 10px",
            lineHeight: 1.6, color: "var(--muted)",
            whiteSpace: "pre-wrap", wordBreak: "break-all",
          }}>
            {logLines.length === 0
              ? <span style={{ color: "var(--muted)" }}>no log yet</span>
              : logLines.map((l, i) => <div key={i}>{l}</div>)
            }
            <div ref={logEndRef} />
          </div>
        </div>
      </div>
    </div>
  );
}
