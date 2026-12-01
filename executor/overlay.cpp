// overlay.cpp - D3D11 Present hook + Dear ImGui rendering.
//
// Flow:
//   Init() creates a throw-away D3D11 device to read the IDXGISwapChain
//   vtable, then hooks Present (index 8) and ResizeBuffers (index 13)
//   through MinHook (DR slots are reserved for the Luau hooks).  When the
//   game calls Present for the first time after the hook is live, ImGui is
//   initialised against the real device and swap chain.  Every subsequent
//   Present renders one frame.
//
//   Input goes through a WndProc subclass on the game window.  INSERT
//   toggles the overlay; while visible, mouse/keyboard are consumed.
#include "overlay.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>

#include <d3d11.h>
#include <dxgi.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include "MinHook.h"

#include "env.h"
#include "luau.h"
#include "obf.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// Defined in dllmain.cpp — the overlay uses these instead of reaching into
// the anonymous namespace.
void QueueFromOverlay(const std::string& src);
bool IsGameAttached();
int  PendingQueueSize();

namespace overlay {
namespace {

std::atomic<bool> g_visible{false};
std::atomic<bool> g_imguiReady{false};

// Console output ring buffer.
std::mutex              g_conMutex;
std::deque<std::string> g_conLines;
constexpr size_t        kMaxLines = 512;

// D3D11 objects captured from the game.
ID3D11Device*           g_device     = nullptr;
ID3D11DeviceContext*    g_context    = nullptr;
ID3D11RenderTargetView* g_rtv       = nullptr;
HWND                    g_hwnd       = nullptr;
WNDPROC                 g_origWndProc = nullptr;

using PresentFn       = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT,
                                         DXGI_FORMAT, UINT);
PresentFn       g_origPresent       = nullptr;
ResizeBuffersFn g_origResizeBuffers = nullptr;

char g_scriptBuf[1 << 16]{};

// ---- render target -------------------------------------------------------

void CreateRTV(IDXGISwapChain* sc) {
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                reinterpret_cast<void**>(&back)))) {
        g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

void ReleaseRTV() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

// ---- WndProc subclass ----------------------------------------------------

LRESULT CALLBACK HookWndProc(HWND hWnd, UINT msg, WPARAM wParam,
                              LPARAM lParam) {
    if (msg == WM_KEYDOWN && wParam == VK_INSERT) {
        g_visible.store(!g_visible.load());
        return 0;
    }
    if (g_visible.load()) {
        if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
            return 1;
        if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) return 0;
        if (msg >= WM_KEYFIRST   && msg <= WM_KEYLAST)   return 0;
    }
    return CallWindowProcW(g_origWndProc, hWnd, msg, wParam, lParam);
}

// ---- ImGui init (once, inside the first Present call) --------------------

bool InitImGui(IDXGISwapChain* sc) {
    DXGI_SWAP_CHAIN_DESC desc{};
    sc->GetDesc(&desc);
    g_hwnd = desc.OutputWindow;

    sc->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&g_device));
    if (!g_device) return false;
    g_device->GetImmediateContext(&g_context);
    if (!g_context) return false;
    CreateRTV(sc);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding   = 6.0f;
    st.FrameRounding    = 4.0f;
    st.GrabRounding     = 3.0f;
    st.Alpha            = 0.95f;
    st.Colors[ImGuiCol_WindowBg]      = ImVec4(0.06f, 0.06f, 0.08f, 0.94f);
    st.Colors[ImGuiCol_TitleBg]       = ImVec4(0.08f, 0.08f, 0.12f, 1.00f);
    st.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.12f, 0.10f, 0.18f, 1.00f);
    st.Colors[ImGuiCol_Tab]           = ImVec4(0.10f, 0.10f, 0.14f, 1.00f);
    st.Colors[ImGuiCol_TabSelected]   = ImVec4(0.20f, 0.16f, 0.28f, 1.00f);
    st.Colors[ImGuiCol_Button]        = ImVec4(0.18f, 0.14f, 0.24f, 1.00f);
    st.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.28f, 0.22f, 0.36f, 1.00f);
    st.Colors[ImGuiCol_FrameBg]       = ImVec4(0.10f, 0.10f, 0.14f, 1.00f);

    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    g_origWndProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(HookWndProc)));
    return true;
}

// ---- UI tabs -------------------------------------------------------------

void DrawConsoleTab() {
    std::lock_guard<std::mutex> lk(g_conMutex);
    ImGui::BeginChild("##con_scroll", ImVec2(0, 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_HorizontalScrollbar);
    for (const std::string& line : g_conLines)
        ImGui::TextUnformatted(line.c_str(), line.c_str() + line.size());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY())
        ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
}

void DrawEditorTab() {
    ImGui::InputTextMultiline("##src", g_scriptBuf, sizeof(g_scriptBuf),
                              ImVec2(-1, -ImGui::GetFrameHeightWithSpacing()),
                              ImGuiInputTextFlags_AllowTabInput);
    if (ImGui::Button("Execute  [F5]") ||
        (ImGui::IsKeyPressed(ImGuiKey_F5) && !ImGui::GetIO().WantTextInput)) {
        const std::string src(g_scriptBuf);
        if (!src.empty()) {
            QueueFromOverlay(src);
            PushLine("[queued from overlay]");
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) g_scriptBuf[0] = '\0';
}

void DrawStatusTab() {
    const bool attached = IsGameAttached();
    ImGui::TextColored(
        attached ? ImVec4(0.3f, 0.9f, 0.3f, 1) : ImVec4(0.9f, 0.5f, 0.2f, 1),
        attached ? "state: attached" : "state: waiting for luau_load");
    ImGui::Separator();
    ImGui::Text("API: %d resolved, %d missing",
                luau.ResolvedCount(), luau.MissingCount());
    ImGui::Text("Extensions: metatable=%s  readonly=%s  identity=%s",
                luau.MetatableReady() ? "on" : "off",
                luau.ReadonlyReady()  ? "on" : "off",
                luau.IdentityReady()  ? "on" : "off");
    ImGui::Text("Output: %s",
                env::CapturesOutput() ? "captured" : "game log (fallback)");
    ImGui::Text("Queue: %d pending", PendingQueueSize());
    ImGui::Separator();
    ImGui::TextDisabled("INSERT to toggle overlay");
}

// ---- frame ---------------------------------------------------------------

void Render() {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    ImGui::SetNextWindowSize(ImVec2(560, 380), ImGuiCond_FirstUseEver);
    ImGui::Begin(OB("Zaka").c_str(), nullptr,
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);

    if (ImGui::BeginTabBar("##tabs")) {
        if (ImGui::BeginTabItem("Editor"))  { DrawEditorTab();  ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Console")) { DrawConsoleTab(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Status"))  { DrawStatusTab();  ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::End();

    ImGui::Render();
    g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

// ---- hooks ---------------------------------------------------------------

HRESULT WINAPI HookPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (!g_imguiReady.load()) {
        if (InitImGui(sc)) g_imguiReady.store(true);
    }
    if (g_imguiReady.load() && g_visible.load()) Render();
    return g_origPresent(sc, sync, flags);
}

HRESULT WINAPI HookResizeBuffers(IDXGISwapChain* sc, UINT count, UINT w,
                                  UINT h, DXGI_FORMAT fmt, UINT fl) {
    ReleaseRTV();
    HRESULT hr = g_origResizeBuffers(sc, count, w, h, fmt, fl);
    if (g_imguiReady.load()) CreateRTV(sc);
    return hr;
}

// ---- dummy device for vtable discovery -----------------------------------

bool GetVtableAddrs(void** outPresent, void** outResize) {
    WNDCLASSEXA wc{sizeof(wc)};
    wc.lpfnWndProc   = DefWindowProcA;
    wc.lpszClassName  = "zk_dx";
    wc.hInstance      = GetModuleHandleA(nullptr);
    RegisterClassExA(&wc);
    HWND hw = CreateWindowExA(0, wc.lpszClassName, "", WS_OVERLAPPED,
                               0, 0, 2, 2, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hw) return false;

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount       = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage       = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow      = hw;
    sd.SampleDesc.Count  = 1;
    sd.Windowed          = TRUE;

    IDXGISwapChain* sc = nullptr;
    ID3D11Device*   dev = nullptr;
    const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1,
        D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, nullptr);
    if (FAILED(hr) || !sc || !dev) {
        if (sc)  sc->Release();
        if (dev) dev->Release();
        DestroyWindow(hw);
        UnregisterClassA(wc.lpszClassName, wc.hInstance);
        return false;
    }

    void** vtable = *reinterpret_cast<void***>(sc);
    *outPresent = vtable[8];
    *outResize  = vtable[13];

    sc->Release();
    dev->Release();
    DestroyWindow(hw);
    UnregisterClassA(wc.lpszClassName, wc.hInstance);
    return true;
}

}  // namespace

// ---- public (inside overlay namespace for access to the anon block) ------

void PushLine(const char* text) {
    std::lock_guard<std::mutex> lk(g_conMutex);
    g_conLines.emplace_back(text);
    while (g_conLines.size() > kMaxLines) g_conLines.pop_front();
}

bool Visible() { return g_visible.load(); }

bool Init() {
    void* presentAddr = nullptr;
    void* resizeAddr  = nullptr;
    if (!GetVtableAddrs(&presentAddr, &resizeAddr)) return false;

    if (MH_CreateHook(presentAddr, reinterpret_cast<void*>(&HookPresent),
                      reinterpret_cast<void**>(&g_origPresent)) != MH_OK)
        return false;
    if (MH_CreateHook(resizeAddr, reinterpret_cast<void*>(&HookResizeBuffers),
                      reinterpret_cast<void**>(&g_origResizeBuffers)) != MH_OK)
        return false;

    MH_EnableHook(presentAddr);
    MH_EnableHook(resizeAddr);
    return true;
}

void Shutdown() {
    if (!g_imguiReady.load()) return;
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    ReleaseRTV();
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device)  { g_device->Release();  g_device  = nullptr; }
    if (g_origWndProc && g_hwnd) {
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(g_origWndProc));
    }
}

}  // namespace overlay
