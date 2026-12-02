// Win32 + DirectX11 外壳，只负责窗口/设备/字体，界面逻辑全在 app.cpp
#include "app.hpp"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <d3d11.h>
#include <tchar.h>
#include <windows.h>

#include <string>

// ---------------------------------------------------------------- D3D 状态
static ID3D11Device*           g_pd3dDevice = nullptr;
static ID3D11DeviceContext*    g_pd3dDeviceContext = nullptr;
static IDXGISwapChain*         g_pSwapChain = nullptr;
static bool                    g_SwapChainOccluded = false;
static UINT                    g_ResizeWidth = 0;
static UINT                    g_ResizeHeight = 0;
static ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;

// ---------------------------------------------------------------- 预览纹理
// 预览帧用：尺寸不变就复用，内容每次覆盖（B8G8R8A8 正好对应 BGRA）
namespace gui {
ImTextureID gui_upload_texture(const void* bgra, int w, int h) {
    static ID3D11Texture2D* tex = nullptr;
    static ID3D11ShaderResourceView* srv = nullptr;
    static int tw = 0, th = 0;

    if (!g_pd3dDevice || !bgra || w <= 0 || h <= 0) return 0;

    if (!tex || tw != w || th != h) {
        if (srv) { srv->Release(); srv = nullptr; }
        if (tex) { tex->Release(); tex = nullptr; }

        D3D11_TEXTURE2D_DESC d{};
        d.Width = static_cast<UINT>(w);
        d.Height = static_cast<UINT>(h);
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DYNAMIC;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(g_pd3dDevice->CreateTexture2D(&d, nullptr, &tex))) { tex = nullptr; return 0; }

        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = d.Format;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(g_pd3dDevice->CreateShaderResourceView(tex, &sd, &srv))) {
            tex->Release(); tex = nullptr; srv = nullptr;
            return 0;
        }
        tw = w;
        th = h;
    }

    D3D11_MAPPED_SUBRESOURCE ms{};
    if (FAILED(g_pd3dDeviceContext->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms)))
        return (ImTextureID)(uintptr_t)srv;

    const uint8_t* src = static_cast<const uint8_t*>(bgra);
    for (int y = 0; y < h; ++y)
        std::memcpy(static_cast<uint8_t*>(ms.pData) + static_cast<size_t>(y) * ms.RowPitch,
                    src + static_cast<size_t>(y) * static_cast<size_t>(w) * 4,
                    static_cast<size_t>(w) * 4);
    g_pd3dDeviceContext->Unmap(tex, 0);
    return (ImTextureID)(uintptr_t)srv;
}
} // namespace gui
static gui::App*               g_app = nullptr;

static bool  CreateDeviceD3D(HWND hWnd);
static void  CleanupDeviceD3D();
static void  CreateRenderTarget();
static void  CleanupRenderTarget();
static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static std::string wide_to_utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<size_t>(n - 1));
    return s;
}

// 字形范围必须活到 atlas 构建完成
static ImVector<ImWchar> g_cjk_ranges;
static ImVector<ImWchar> g_title_ranges;

static void load_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    // Common 只有 2500 字，"帧""裸"都缺。下面的字符集是 test/extract_glyphs.py
    // 从 src/ 里所有字符串字面量扫出来的 —— 改了界面文案就重跑一次脚本，
    // 别手工维护（已经漏过两次）。用完整字表 ChineseFull 会让图集多占 100 MB。
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(io.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    builder.AddText(
        "·×—一下不与丢个中于仅从件任低何侧信值偏先入全六共内出分切列创到制前加包十参口只"
        "可吃含告器在均型处备大失始子字存完容导小属峰左已布帧常平序底度建开式引当录性息或"
        "所才打扫把拖按据排接描提效数整文断方是显最有未析柱根档正步段每没流点率现的码示私"
        "秒移窗第类索红绘续编缺能致节裸要解警记设象败起足载辨近还进连选部里重钮锯长集需页"
        "顺齿（），：；");
    g_cjk_ranges.clear();
    builder.BuildRanges(&g_cjk_ranges);

    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 1;
    cfg.PixelSnapH = true;
    ImFont* ui = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 16.0f, &cfg,
                                              g_cjk_ranges.Data);
    if (!ui) ui = io.Fonts->AddFontDefault();
    io.FontDefault = ui;

    ImFontConfig mc;
    mc.OversampleH = 1;
    mc.OversampleV = 1;
    mc.PixelSnapH = true;
    ImFont* mono = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\consola.ttf", 14.0f, &mc);
    if (!mono) mono = ui;

    // 欢迎页标题：30px，只带这几个字，图集基本不涨
    ImFontGlyphRangesBuilder tb;
    tb.AddText("码流分析器");
    g_title_ranges.clear();
    tb.BuildRanges(&g_title_ranges);
    ImFontConfig tc;
    tc.OversampleH = 2;
    tc.OversampleV = 1;
    ImFont* title = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 30.0f, &tc,
                                                 g_title_ranges.Data);
    if (!title) title = ui;

    if (g_app) {
        g_app->font_ui = ui;
        g_app->font_mono = mono;
        g_app->font_title = title;
    }
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    ImGui_ImplWin32_EnableDpiAwareness();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    wc.hIconSm = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"esanalyzer_wnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName, L"esanalyzer — 码流分析器",
                              WS_OVERLAPPEDWINDOW, 80, 60, 1440, 880,
                              nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;
    DragAcceptFiles(hwnd, TRUE);

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        MessageBoxW(nullptr, L"D3D11 设备创建失败", L"esanalyzer", MB_ICONERROR);
        return 1;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;                 // 不在工作目录留 imgui.ini
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.ChildRounding = 4.0f;
    st.FrameRounding = 4.0f;
    st.TabRounding = 4.0f;
    st.ScrollbarRounding = 4.0f;
    st.WindowBorderSize = 0.0f;
    st.Colors[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.075f, 0.086f, 1.00f);
    st.Colors[ImGuiCol_ChildBg] = ImVec4(0.098f, 0.098f, 0.110f, 1.00f);
    st.Colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.00f, 1.00f, 1.00f, 0.023f);

    static gui::App app;
    g_app = &app;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
    load_fonts();

    // 命令行：第一个非选项参数是文件，--tab 指定初始页签
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            for (int i = 1; i < argc; ++i) {
                const std::string a = wide_to_utf8(argv[i]);
                if (a == "--tab" && i + 1 < argc) {
                    const std::string t = wide_to_utf8(argv[++i]);
                    if (t == "hex") app.pending_tab = 0;
                    else if (t == "params") app.pending_tab = 1;
                    else if (t == "frames") app.pending_tab = 2;
                    else if (t == "preview") app.pending_tab = 3;
                } else if (!a.empty() && a[0] != '-') {
                    app.open_file(a);
                }
            }
            LocalFree(argv);
        }
    }

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (g_SwapChainOccluded && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            Sleep(10);
            continue;
        }
        g_SwapChainOccluded = false;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        app.draw();

        ImGui::Render();
        const float clear[4] = {0.075f, 0.075f, 0.086f, 1.00f};
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        const HRESULT hr = g_pSwapChain->Present(1, 0);
        g_SwapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
    }

    app.shutdown();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

// ---------------------------------------------------------------- D3D helpers
static bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    HRESULT res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                                levels, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
                                                &g_pd3dDevice, &got, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED)
        res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                            levels, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain,
                                            &g_pd3dDevice, &got, &g_pd3dDeviceContext);
    if (res != S_OK) return false;
    CreateRenderTarget();
    return true;
}

static void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

static void CreateRenderTarget() {
    ID3D11Texture2D* back = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    if (back) {
        g_pd3dDevice->CreateRenderTargetView(back, nullptr, &g_mainRenderTargetView);
        back->Release();
    }
}

static void CleanupRenderTarget() {
    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = nullptr; }
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;

    switch (msg) {
        case WM_DROPFILES: {
            HDROP hd = reinterpret_cast<HDROP>(wParam);
            wchar_t path[4096] = {0};
            if (DragQueryFileW(hd, 0, path, 4096) && g_app) g_app->open_file(wide_to_utf8(path));
            DragFinish(hd);
            return 0;
        }
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) return 0;
            g_ResizeWidth = static_cast<UINT>(LOWORD(lParam));
            g_ResizeHeight = static_cast<UINT>(HIWORD(lParam));
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
