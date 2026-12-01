import React from "react";
import ReactDOM from "react-dom/client";
import App from "./App";

// restore saved accent on boot
const saved = localStorage.getItem("zaka-accent");
if (saved) {
  const r = parseInt(saved.slice(1, 3), 16);
  const g = parseInt(saved.slice(3, 5), 16);
  const b = parseInt(saved.slice(5, 7), 16);
  const lighter = `#${[r, g, b].map(c => Math.min(255, c + 30).toString(16).padStart(2, "0")).join("")}`;
  document.documentElement.style.setProperty("--accent", saved);
  document.documentElement.style.setProperty("--accent-h", lighter);
  document.documentElement.style.setProperty("--accent-bg", `rgba(${r},${g},${b},.12)`);
}

ReactDOM.createRoot(document.getElementById("root") as HTMLElement).render(
  <React.StrictMode>
    <App />
  </React.StrictMode>,
);
