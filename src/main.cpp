// csTimer 桌面壳：C++ + WebView2
// 用 WebView2 的虚拟主机映射把本地 csTimer 源码目录挂成一个 https 源，
// 不依赖本地 HTTP 服务器，也不需要额外的证书。
//
// 用法：
//   csTimerShell.exe                      -> 自动探测 cstimer-src\src 并加载
//   csTimerShell.exe --root=D:\path\src   -> 指定源码目录
//   csTimerShell.exe --url=https://...    -> 直接加载远程地址
//   csTimerShell.exe --dev                -> 启动后打开 DevTools
//   csTimerShell.exe --doc=index.html     -> 指定首页文件名
//
// 键位：F12 打开 DevTools，Ctrl+F5 重载（改完源码后刷新即可生效）

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS

#include <windows.h>
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <string>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

static const wchar_t* kVirtualHost = L"cstimer.local";

static ComPtr<ICoreWebView2Controller> g_controller;
static ComPtr<ICoreWebView2> g_webview;
static HWND g_hwnd = nullptr;
static std::wstring g_exeDir;
static std::wstring g_rootDir;       // 被挂载的源码目录
static std::wstring g_startUrl;      // 最终要导航到的地址
static std::wstring g_remoteUrl;     // --url 指定时走远程，不挂载本地目录
static bool g_openDevToolsWhenReady = false;

// ---------------- 日志 ----------------
static void Log(const char* fmt, ...) {
    std::wstring path = g_exeDir.empty() ? L"shell.log" : (g_exeDir + L"\\shell.log");
    FILE* f = _wfopen(path.c_str(), L"a");
    if (!f) return;
    va_list args;
    va_start(args, fmt);
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    vfprintf(f, fmt, args);
    fprintf(f, "\n");
    va_end(args);
    fclose(f);
}

// ---------------- 参数 ----------------
struct Options {
    std::wstring root;
    std::wstring url;
    std::wstring doc;
    bool dev = false;
};

static Options ParseArgs(const std::wstring& cmdLine) {
    Options o;
    size_t pos = 0;
    while (pos < cmdLine.size()) {
        while (pos < cmdLine.size() && cmdLine[pos] == L' ') ++pos;
        size_t end = cmdLine.find(L' ', pos);
        std::wstring token = cmdLine.substr(pos, (end == std::wstring::npos ? cmdLine.size() : end) - pos);
        pos = (end == std::wstring::npos) ? cmdLine.size() : end + 1;
        if (token.empty()) continue;

        auto strip = [](std::wstring s) {
            if (s.size() >= 2 && (s.front() == L'"' || s.front() == L'\'') && s.back() == s.front())
                return s.substr(1, s.size() - 2);
            return s;
        };

        if (token.rfind(L"--root=", 0) == 0)      o.root = strip(token.substr(7));
        else if (token.rfind(L"--url=", 0) == 0)  o.url = strip(token.substr(6));
        else if (token.rfind(L"--doc=", 0) == 0)  o.doc = strip(token.substr(6));
        else if (token == L"--dev")               o.dev = true;
    }
    return o;
}

// ---------------- 窗口 ----------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        if (g_controller) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            g_controller->put_Bounds(rc);
        }
        return 0;

    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        mmi->ptMinTrackSize.x = 520;
        mmi->ptMinTrackSize.y = 420;
        return 0;
    }

    case WM_DPICHANGED: {
        auto* suggested = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }

    case WM_SETFOCUS:
        if (g_controller) g_controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_F12 && g_webview) {
            g_webview->OpenDevToolsWindow();
            return 0;
        }
        break;

    case WM_DESTROY:
        if (g_controller) {
            g_controller->Close();
            g_controller.Reset();
        }
        g_webview.Reset();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void CreateMainWindow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(24, 26, 31));
    wc.lpszClassName = L"CsTimerShellWindow";
    RegisterClassExW(&wc);

    int w = 1040, h = 720;
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int x = (sw - w) / 2, y = (sh - h) / 2;

    g_hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"csTimer",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, w, h, nullptr, nullptr, wc.hInstance, nullptr);

    if (!g_hwnd) {
        Log("CreateWindowExW 失败: %lu", GetLastError());
        MessageBoxW(nullptr, L"创建窗口失败。", L"csTimer", MB_ICONERROR);
    }
}

// ---------------- WebView2 初始化 ----------------
static HRESULT InitWebView() {
    std::wstring userDataDir = g_exeDir + L"\\userdata";
    CreateDirectoryW(userDataDir.c_str(), nullptr);

    ComPtr<CoreWebView2EnvironmentOptions> opts = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (opts) {
        // 让 csTimer 的观察提示音 / 语音可以在无交互时播放
        opts->put_AdditionalBrowserArguments(L"--autoplay-policy=no-user-gesture-required");
    }

    ComPtr<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> envHandler =
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [userDataDir](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(hr) || !env) {
                    Log("创建 WebView2 环境失败: 0x%08X", static_cast<unsigned>(hr));
                    MessageBoxW(nullptr,
                                L"无法创建 WebView2 环境。\n请确认系统已安装 WebView2 Runtime。",
                                L"csTimer", MB_ICONERROR);
                    return hr;
                }

                ComPtr<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> ctrlHandler =
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [](HRESULT hr2, ICoreWebView2Controller* ctrl) -> HRESULT {
                            if (FAILED(hr2) || !ctrl) {
                                Log("创建 WebView2 控制器失败: 0x%08X", static_cast<unsigned>(hr2));
                                return hr2;
                            }
                            g_controller = ctrl;
                            g_controller->get_CoreWebView2(&g_webview);

                            ComPtr<ICoreWebView2Settings> settings;
                            if (SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_AreDevToolsEnabled(TRUE);
                                settings->put_AreDefaultContextMenusEnabled(TRUE);
                                settings->put_IsZoomControlEnabled(FALSE);
                                settings->put_IsScriptEnabled(TRUE);
                            }

                            // 深色底，避免首帧白闪
                            ComPtr<ICoreWebView2Controller2> ctrl2;
                            if (SUCCEEDED(g_controller.As(&ctrl2))) {
                                COREWEBVIEW2_COLOR bg{ 0, 0, 0, 255 };
                                ctrl2->put_DefaultBackgroundColor(bg);
                            }

                            RECT rc;
                            GetClientRect(g_hwnd, &rc);
                            g_controller->put_Bounds(rc);
                            g_controller->put_IsVisible(TRUE);

                            // 把本地目录挂成 https 虚拟主机，避免 Chromium 对 http 的 HTTPS 升级
                            if (!g_rootDir.empty()) {
                                ComPtr<ICoreWebView2_3> wv3;
                                if (SUCCEEDED(g_webview.As(&wv3))) {
                                    HRESULT mhr = wv3->SetVirtualHostNameToFolderMapping(
                                        kVirtualHost, g_rootDir.c_str(),
                                        COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                                    if (FAILED(mhr)) {
                                        Log("目录映射失败: 0x%08X", static_cast<unsigned>(mhr));
                                    } else {
                                        Log("已映射: https://%ls/  ->  %ls", kVirtualHost, g_rootDir.c_str());
                                    }
                                }
                            }

                            g_webview->Navigate(g_startUrl.c_str());
                            Log("已导航到: %ls", g_startUrl.c_str());

                            // 诊断用：导航状态 + 一次性回读 DOM
                            ComPtr<ICoreWebView2NavigationCompletedEventHandler> navDone =
                                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                    [](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                                        BOOL ok = FALSE;
                                        args->get_IsSuccess(&ok);
                                        COREWEBVIEW2_WEB_ERROR_STATUS st = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
                                        args->get_WebErrorStatus(&st);
                                        Log("导航完成: success=%d webError=%d", ok ? 1 : 0, static_cast<int>(st));

                                        sender->ExecuteScript(
                                            L"document.title + ' | ' + (document.body ? document.body.innerText.slice(0,100).replace(/\\s+/g,' ') : 'no-body')",
                                            Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                                                [](HRESULT, LPCWSTR result) -> HRESULT {
                                                    Log("DOM: %ls", result ? result : L"(null)");
                                                    return S_OK;
                                                }).Get());
                                        return S_OK;
                                    }).Get();
                            g_webview->add_NavigationCompleted(navDone.Get(), nullptr);

                            if (g_openDevToolsWhenReady) {
                                g_webview->OpenDevToolsWindow();
                            }
                            return S_OK;
                        });

                env->CreateCoreWebView2Controller(g_hwnd, ctrlHandler.Get());
                return S_OK;
            });

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, userDataDir.c_str(),
        opts ? static_cast<ICoreWebView2EnvironmentOptions*>(opts.Get()) : nullptr,
        envHandler.Get());

    if (FAILED(hr)) {
        Log("CreateCoreWebView2EnvironmentWithOptions 失败: 0x%08X", static_cast<unsigned>(hr));
    }
    return hr;
}

// ---------------- 入口 ----------------
int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR lpCmdLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    wchar_t modulePath[MAX_PATH];
    GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
    g_exeDir = fs::path(modulePath).parent_path().wstring();

    Options opt = ParseArgs(lpCmdLine ? lpCmdLine : L"");
    g_openDevToolsWhenReady = opt.dev;

    if (!opt.url.empty()) {
        g_remoteUrl = opt.url;
        g_startUrl = opt.url;
        Log("加载远程地址，未挂载本地目录");
    } else {
        // 目录探测顺序：命令行 > 程序同目录 web\ > 同级 cstimer-src\src
        std::wstring root = opt.root;
        if (root.empty()) {
            std::wstring a = g_exeDir + L"\\web";
            std::wstring b = g_exeDir + L"\\..\\cstimer-src\\src";
            if (fs::is_directory(a)) root = a;
            else if (fs::is_directory(b)) root = b;
        }

        if (!root.empty() && fs::is_directory(root)) {
            g_rootDir = fs::absolute(root).wstring();
            std::wstring doc = opt.doc;
            if (doc.empty()) {
                doc = fs::exists(g_rootDir + L"\\index.local.html") ? L"index.local.html" : L"index.html";
            }
            g_startUrl = std::wstring(L"https://") + kVirtualHost + L"/" + doc;
            Log("本地源码目录: %ls", g_rootDir.c_str());
        } else {
            g_startUrl = L"https://cstimer.net/src/";
            Log("未找到本地源码目录，改用线上源码版");
        }
    }

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        Log("CoInitializeEx 失败");
        return 1;
    }

    CreateMainWindow();
    if (!g_hwnd) return 1;
    if (FAILED(InitWebView())) return 1;

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return 0;
}
