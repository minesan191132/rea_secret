import { useState, useRef } from "react";
import { invoke } from "@tauri-apps/api/core";

export default function ScriptTab() {
  const [code, setCode] = useState("");
  const [status, setStatus] = useState<{ msg: string; kind: "idle" | "ok" | "err" }>({
    msg: "",
    kind: "idle",
  });
  const textareaRef = useRef<HTMLTextAreaElement>(null);

  async function execute() {
    if (!code.trim()) return;
    try {
      await invoke("send_script", { script: code });
      setStatus({ msg: "queued → z.cmd", kind: "ok" });
    } catch (e) {
      setStatus({ msg: String(e), kind: "err" });
    }
  }

  function handleKey(e: React.KeyboardEvent) {
    if (e.key === "F5" || (e.ctrlKey && e.key === "Enter")) {
      e.preventDefault();
      execute();
    }
    // Tab → insert 2 spaces
    if (e.key === "Tab") {
      e.preventDefault();
      const el = textareaRef.current!;
      const start = el.selectionStart;
      const end = el.selectionEnd;
      const next = code.slice(0, start) + "  " + code.slice(end);
      setCode(next);
      requestAnimationFrame(() => {
        el.selectionStart = el.selectionEnd = start + 2;
      });
    }
  }

  return (
    <div
      className="tab-panel"
      style={{ display: "flex", flexDirection: "column", height: "100%", padding: "14px", gap: 10 }}
    >
      <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
        <span style={{ fontSize: 11, color: "var(--muted)", flex: 1 }}>
          Lua script → executor via z.cmd &nbsp;·&nbsp; F5 or Ctrl+Enter to execute
        </span>
        <button
          className="btn btn-secondary btn-sm"
          onClick={() => { setCode(""); textareaRef.current?.focus(); }}
        >
          Clear
        </button>
        <button
          className="btn btn-primary"
          style={{ minWidth: 90 }}
          disabled={!code.trim()}
          onClick={execute}
        >
          Execute (F5)
        </button>
      </div>

      <textarea
        ref={textareaRef}
        value={code}
        onChange={(e) => setCode(e.target.value)}
        onKeyDown={handleKey}
        placeholder={"print(\"hello from zaka\")\n-- paste script here, F5 to run"}
        spellCheck={false}
        autoCapitalize="off"
        autoCorrect="off"
        style={{
          flex: 1,
          resize: "none",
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
        onFocus={(e) =>
          (e.currentTarget.style.borderColor = "var(--accent)")
        }
        onBlur={(e) =>
          (e.currentTarget.style.borderColor = "var(--border)")
        }
      />

      <div
        className={`status-box${status.kind === "ok" ? " ok" : status.kind === "err" ? " err" : ""}`}
        style={{ flexShrink: 0 }}
      >
        {status.msg || "ready — executor must be injected and attached"}
      </div>
    </div>
  );
}
