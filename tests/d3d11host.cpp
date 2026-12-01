// d3d11host.cpp - Minimal D3D11 window for testing the ImGui overlay.
// Clears to dark grey at 60fps.  Inject executor.dll, press INSERT.
//
// Build:  g++ -O2 -static -o build/d3d11host.exe tests/d3d11host.cpp -ld3d11 -ldxgi -ld3dcompiler -lgdi32
// Run:    build\d3d11host.exe
//         build\zaka-injector.exe build\executor.dll --pid <shown PID>
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <cstdio>

// Force D3DCompiler_47.dll to load at startup so the injected DLL finds it.
#pragma comment(lib, "d3dcompiler")
static volatile auto dummy_d3dcompile = &D3DCompile;

static LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DESTROY) { PostQuitMessage(0); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { DestroyWindow(hw); return 0; }
    return DefWindowProcW(hw, msg, wp, lp);
}

int main() {
    printf("[host] PID %lu\n", GetCurrentProcessId());
    printf("[host] inject:  build\\zaka-injector.exe build\\executor.dll --pid %lu\n\n",
           GetCurrentProcessId());

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc   = WndProc;
    wc.hInstance      = GetModuleHandleW(nullptr);
    wc.hCursor        = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName  = L"ZkHost";
    RegisterClassExW(&wc);

    RECT rc{0, 0, 1280, 720};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hw = CreateWindowExW(0, L"ZkHost",
        L"D3D11 Host  |  inject here  |  INSERT = toggle overlay",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        100, 100, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount       = 1;
    sd.BufferDesc.Width  = 1280;
    sd.BufferDesc.Height = 720;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate = {60, 1};
    sd.BufferUsage       = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow      = hw;
    sd.SampleDesc.Count  = 1;
    sd.Windowed          = TRUE;
    sd.SwapEffect        = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain*      sc  = nullptr;
    ID3D11Device*        dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;

    if (FAILED(D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &fl, 1,
            D3D11_SDK_VERSION, &sd, &sc, &dev, nullptr, &ctx))) {
        printf("[!] D3D11 init failed\n");
        return 1;
    }

    ID3D11Texture2D* back = nullptr;
    sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back));
    ID3D11RenderTargetView* rtv = nullptr;
    dev->CreateRenderTargetView(back, nullptr, &rtv);
    back->Release();

    const float clear[4] = {0.08f, 0.08f, 0.12f, 1.0f};
    printf("[host] rendering — INSERT toggles overlay, ESC quits\n");

    MSG msg{};
    while (true) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->ClearRenderTargetView(rtv, clear);
        sc->Present(1, 0);
    }

done:
    rtv->Release();
    ctx->Release();
    dev->Release();
    sc->Release();
    return 0;
}
