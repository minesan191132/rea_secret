import { useState } from "react";
import InjectTab from "./components/InjectTab";
import ScriptTab from "./components/ScriptTab";
import AutoExecTab from "./components/AutoExecTab";
import SettingsTab from "./components/SettingsTab";
import LogTab from "./components/LogTab";
import logo from "./assets/logo.png";
import "./index.css";

type Tab = "inject" | "script" | "autoexec" | "settings" | "log";

const TABS: { id: Tab; label: string }[] = [
  { id: "inject",   label: "Inject" },
  { id: "script",   label: "Script" },
  { id: "autoexec", label: "AutoExec" },
  { id: "settings", label: "Settings" },
  { id: "log",      label: "Log" },
];

export default function App() {
  const [active, setActive] = useState<Tab>("inject");

  return (
    <div className="layout">
      <header className="header">
        <img src={logo} alt="Zaka" style={{ height: 28, width: 28, borderRadius: 4, marginRight: 2 }} />
        <span className="header-brand">Zaka</span>
        {TABS.map((t) => (
          <button
            key={t.id}
            className={`tab-btn${active === t.id ? " active" : ""}`}
            onClick={() => setActive(t.id)}
          >
            {t.label}
          </button>
        ))}
      </header>
      <main className="content">
        {active === "inject"   && <InjectTab />}
        {active === "script"   && <ScriptTab />}
        {active === "autoexec" && <AutoExecTab />}
        {active === "settings" && <SettingsTab />}
        {active === "log"      && <LogTab />}
      </main>
    </div>
  );
}
