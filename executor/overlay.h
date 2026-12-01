// overlay.h - D3D11 ImGui overlay, toggled with INSERT.
#pragma once

namespace overlay {

// Starts the overlay system: creates a dummy D3D11 device to find Present's
// vtable slot, hooks it, and from then on renders each frame. Safe to call
// before the game has a device (the hook fires when it does).  Returns false
// only when the dummy device cannot be created at all.
bool Init();

// Shuts down ImGui and unhooks Present. Only for orderly process exit.
void Shutdown();

// True while the overlay window is visible (INSERT toggles).
bool Visible();

// Feed a line into the output console tab.  Thread-safe.
void PushLine(const char* text);

}  // namespace overlay
