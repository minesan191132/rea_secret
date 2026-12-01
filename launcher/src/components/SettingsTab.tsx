import { useState, useEffect } from "react";

const PRESETS = [
  { label: "Purple",  value: "#7c3aed" },
  { label: "Blue",    value: "#2563eb" },
  { label: "Cyan",    value: "#0891b2" },
  { label: "Green",   value: "#16a34a" },
  { label: "Rose",    value: "#e11d48" },
  { label: "Orange",  value: "#ea580c" },
];

function applyAccent(color: string) {
  const r = parseInt(color.slice(1, 3), 16);
  const g = parseInt(color.slice(3, 5), 16);
  const b = parseInt(color.slice(5, 7), 16);
  const lighter = `#${[r, g, b].map(c => Math.min(255, c + 30).toString(16).padStart(2, "0")).join("")}`;
  document.documentElement.style.setProperty("--accent", color);
  document.documentElement.style.setProperty("--accent-h", lighter);
  document.documentElement.style.setProperty("--accent-bg", `rgba(${r},${g},${b},.12)`);
}

export default function SettingsTab() {
  const [accent, setAccent] = useState(() => localStorage.getItem("zaka-accent") ?? "#7c3aed");

  useEffect(() => { applyAccent(accent); }, [accent]);

  function pickColor(value: string) {
    setAccent(value);
    localStorage.setItem("zaka-accent", value);
    applyAccent(value);
  }

  function reset() { pickColor("#7c3aed"); }

  return (
    <div className="tab-panel" style={{ maxWidth: 420 }}>
      <div className="card">
        <div className="card-title">Appearance</div>

        <div className="field">
          <label>Accent color</label>
          <div style={{ display: "flex", gap: 8, flexWrap: "wrap", marginBottom: 10 }}>
            {PRESETS.map(p => (
              <button
                key={p.value}
                onClick={() => pickColor(p.value)}
                style={{
                  width: 32, height: 32, borderRadius: "50%",
                  background: p.value, border: "none", cursor: "pointer",
                  outline: accent === p.value ? `3px solid ${p.value}` : "none",
                  outlineOffset: 2,
                  boxShadow: accent === p.value ? "0 0 0 1px var(--surface)" : "none",
                  transition: "transform .1s",
                  transform: accent === p.value ? "scale(1.15)" : "scale(1)",
                }}
                title={p.label}
              />
            ))}
            {/* custom color */}
            <label style={{
              width: 32, height: 32, borderRadius: "50%",
              border: "2px dashed var(--border)", cursor: "pointer",
              display: "flex", alignItems: "center", justifyContent: "center",
              fontSize: 16, color: "var(--muted)", position: "relative",
              textTransform: "none", letterSpacing: 0,
            }}
              title="Custom color"
            >
              +
              <input
                type="color"
                value={accent}
                onChange={e => pickColor(e.target.value)}
                style={{ position: "absolute", opacity: 0, width: "100%", height: "100%", cursor: "pointer" }}
              />
            </label>
          </div>
          <div style={{ display: "flex", alignItems: "center", gap: 10 }}>
            <div style={{ width: 24, height: 24, borderRadius: 4, background: accent }} />
            <span style={{ fontFamily: "var(--mono)", fontSize: 12, color: "var(--text)" }}>{accent}</span>
            <button className="btn btn-secondary btn-sm" onClick={reset}>Reset</button>
          </div>
        </div>
      </div>

      <div className="card">
        <div className="card-title">Storage locations</div>
        <div style={{ fontSize: 11, color: "var(--muted)", lineHeight: 2, fontFamily: "var(--mono)" }}>
          <div>Config &nbsp;&nbsp;→ %LOCALAPPDATA%\Zaka\z.ini</div>
          <div>Log &nbsp;&nbsp;&nbsp;&nbsp;→ %LOCALAPPDATA%\Zaka\z.log</div>
          <div>Scripts &nbsp;→ %LOCALAPPDATA%\Zaka\scripts\</div>
          <div>AutoExec → %LOCALAPPDATA%\Zaka\autoexec\</div>
        </div>
      </div>
    </div>
  );
}
