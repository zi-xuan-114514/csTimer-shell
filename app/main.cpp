// csTimer 桌面壳：C++ + WebView2
// 用 WebView2 的虚拟主机映射把本地 csTimer 源码目录挂成一个 https 源，
// 不依赖本地 HTTP 服务器，也不需要额外的证书。
//
// 用法：
//   csTimerShell.exe                      -> 自动探测 src\<网站> 并加载
//   csTimerShell.exe --site=csTimer       -> 指定 src\ 下的网站目录
//   csTimerShell.exe --root=D:\path\src   -> 指定源码目录
//   csTimerShell.exe --url=https://...    -> 直接加载远程地址
//   csTimerShell.exe --dev                -> 启动后打开 DevTools
//   csTimerShell.exe --doc=index.html     -> 指定首页文件名
//
// 键位：F12 开 DevTools；Ctrl+Alt+T 切换窗口置顶；F5 / Ctrl+F5 重载页面
// 窗口位置、尺寸、最大化、置顶状态记在 window.ini

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS

#include <windows.h>
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>
#include <gdiplus.h>
#pragma comment(lib, "gdiplus.lib")

#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <string>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

static const wchar_t* kVirtualHost = L"cstimer.local";   // 本地站点根（src\ 整个目录挂成一个主机）
static const int kDefaultW = 1040;
static const int kDefaultH = 720;

static ComPtr<ICoreWebView2Controller> g_controller;
static ComPtr<ICoreWebView2> g_webview;
static HWND g_hwnd = nullptr;

// 悬浮打乱球：原生窗口 + GDI+ 自己画（不额外开 WebView2，省掉一个渲染进程）
static ComPtr<ICoreWebView2Environment> g_env;
static HWND g_ball = nullptr;
static bool g_ballOpen = false;      // 面板展开时窗口变大
static int g_ballSmall = 72;         // 收起态：一颗球（设置页可改 56/72/92）
static bool g_ballEnabled = true;    // 设置页可整体关掉悬浮球
static bool g_ballGlobal = false;    // false=只在本窗口前台时出现；true=全局（主窗失活也不隐藏）
static bool g_hotkeyEnabled = true;  // 是否启用 Ctrl+Space 快捷打乱
static bool g_appActive = true;      // 主窗是否正在前台（WM_ACTIVATEAPP 维护）
static int g_themeMode = 0;          // 0=跟随系统 1=浅色 2=深色（记在 window.ini）
static const int kHotScramble = 1;   // Ctrl+Space 全局热键 ID
static const UINT kCopyDoc = 0x435054; // WM_COPYDATA：第二个实例把 --doc 交给已有实例
static std::wstring g_pendingDoc;    // WebView 还没就绪时先存着要开的页面
static void TriggerScrambleHotkey();
static void RegisterScrambleHotkey(HWND hwnd);
static void SyncHotkey();
static void NotifyConfig();
static void ApplyBallState();
static void OpenDocTab(const std::wstring& rel);
static const int kBallBigW = 380;    // 展开态
static const int kBallBigH = 402;
static const int kBallMargin = 14;
static std::wstring g_exeDir;
static std::wstring g_rootDir;    // 映射根目录（src\；--root 时为其指定目录）
static std::wstring g_uiDir;      // 壳页部署目录（src\_ui）
static std::wstring g_tutDir;     // 教程站目录（src\tutorial）
static std::wstring g_startUrl;   // 最终要导航到的地址
static bool g_openDevToolsWhenReady = false;
static bool g_topmost = false;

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

// ---------------- 窗口状态存取 ----------------
struct WindowState {
    int x = 0, y = 0, w = kDefaultW, h = kDefaultH;
    bool maximized = false;
    bool topmost = false;
    bool valid = false;
};

static std::wstring StatePath() { return g_exeDir + L"\\window.ini"; }

static WindowState LoadState() {
    WindowState st;
    FILE* f = _wfopen(StatePath().c_str(), L"r");
    if (!f) return st;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        int xi = 0, yi = 0, wi = 0, hi = 0, mi = 0, ti = 0, th = 0, bs = 0, hk = 0;
        if (sscanf(line, "x=%d", &xi) == 1) { st.x = xi; continue; }
        if (sscanf(line, "y=%d", &yi) == 1) { st.y = yi; continue; }
        if (sscanf(line, "w=%d", &wi) == 1) { st.w = wi; continue; }
        if (sscanf(line, "h=%d", &hi) == 1) { st.h = hi; continue; }
        if (sscanf(line, "maximized=%d", &mi) == 1) { st.maximized = mi != 0; continue; }
        if (sscanf(line, "topmost=%d", &ti) == 1) { st.topmost = ti != 0; continue; }
        if (sscanf(line, "theme=%d", &th) == 1) { if (th >= 0 && th <= 2) g_themeMode = th; continue; }
        if (sscanf(line, "ballscope=%d", &bs) == 1) { g_ballGlobal = (bs != 0); continue; }
        if (sscanf(line, "hotkey=%d", &hk) == 1) { g_hotkeyEnabled = (hk != 0); continue; }
    }
    fclose(f);

    // 位置合法性：窗口必须和主屏工作区有足够交集，否则回退到居中
    MONITORINFO mi{};
    mi.rcWork = RECT{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    RECT probe{ st.x, st.y, st.x + st.w, st.y + st.h };
    RECT inter{ 0, 0, 0, 0 };
    if (!IntersectRect(&inter, &probe, &mi.rcWork) ||
        (inter.right - inter.left) < 200 || (inter.bottom - inter.top) < 150) {
        return st; // valid 仍为 false，交给调用方居中
    }
    if (st.w < 520) st.w = 520;
    if (st.h < 420) st.h = 420;
    st.valid = true;
    return st;
}

static void SaveState(HWND hwnd, bool topmost) {
    WINDOWPLACEMENT wp{};
    wp.length = sizeof(wp);
    if (!GetWindowPlacement(hwnd, &wp)) return;

    bool maxed = (wp.showCmd == SW_SHOWMAXIMIZED);
    RECT rc = maxed ? wp.rcNormalPosition : wp.rcNormalPosition;
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    FILE* f = _wfopen(StatePath().c_str(), L"w");
    if (!f) return;
    fprintf(f, "x=%d\ny=%d\nw=%d\nh=%d\nmaximized=%d\ntopmost=%d\ntheme=%d\nballscope=%d\nhotkey=%d\n",
            rc.left, rc.top, w, h, maxed ? 1 : 0, topmost ? 1 : 0, g_themeMode,
            g_ballGlobal ? 1 : 0, g_hotkeyEnabled ? 1 : 0);
    fclose(f);
}

static void ApplyTopmost(bool on) {
    g_topmost = on;
    if (!g_hwnd) return;
    SetWindowPos(g_hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void ToggleTopmost() {
    ApplyTopmost(!g_topmost);
    Log("置顶: %s", g_topmost ? "on" : "off");
}

// ---------------- 参数 ----------------
struct Options {
    std::wstring root;
    std::wstring url;
    std::wstring doc;
    std::wstring site;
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
        else if (token.rfind(L"--site=", 0) == 0) o.site = strip(token.substr(7));
        else if (token == L"--dev")               o.dev = true;
    }
    return o;
}

// ---------------- 窗口 ----------------
static void BallReposition();   // 前置声明（悬浮球定义在下方）

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        if (g_controller) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            g_controller->put_Bounds(rc);
        }
        if (g_ball) {
            if (wp == SIZE_MINIMIZED || !g_ballEnabled || (!g_ballGlobal && !g_appActive))
                ShowWindow(g_ball, SW_HIDE);
            else { ShowWindow(g_ball, SW_SHOWNA); BallReposition(); }
        }
        return 0;

    case WM_MOVE:
        BallReposition();
        return 0;

    case WM_ACTIVATEAPP:
        g_appActive = (wp != 0);
        // 默认只在 csTimer 是前台时露球，避免挡到别的程序；选了“全局”就一直挂着
        if (g_ball && g_ballEnabled) {
            if (wp || g_ballGlobal) ShowWindow(g_ball, SW_SHOWNA);
            else ShowWindow(g_ball, SW_HIDE);
        }
        // 快捷键：全局球要能跨程序用，就常驻占用；仅本窗时只在 csTimer 前台占用
        SyncHotkey();
        return DefWindowProcW(hwnd, msg, wp, lp);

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

    case WM_CLOSE:
        SaveState(hwnd, g_topmost);
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_COPYDATA: {
        auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lp);
        if (cds && cds->dwData == kCopyDoc && cds->lpData && cds->cbData > sizeof(wchar_t)) {
            size_t n = cds->cbData / sizeof(wchar_t);
            std::wstring rel(reinterpret_cast<const wchar_t*>(cds->lpData), n);
            while (!rel.empty() && (rel.back() == L'\0' || rel.back() == L'\r' || rel.back() == L'\n'))
                rel.pop_back();
            Log("其它实例要开会话页面: %ls", rel.c_str());
            OpenDocTab(rel);
            return TRUE;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    case WM_HOTKEY:
        if (wp == kHotScramble) TriggerScrambleHotkey();
        return 0;

    case WM_DESTROY:
        UnregisterHotKey(hwnd, kHotScramble);
        if (g_ball) {
            DestroyWindow(g_ball);
            g_ball = nullptr;
        }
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

static void CreateMainWindow(const WindowState& st) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(24, 26, 31));
    wc.lpszClassName = L"CsTimerShellWindow";

    HICON icon = static_cast<HICON>(
        LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0,
                   LR_DEFAULTSIZE | LR_SHARED));
    wc.hIcon = icon;
    wc.hIconSm = icon;
    RegisterClassExW(&wc);

    int w = st.w, h = st.h;
    int x = st.x, y = st.y;
    if (!st.valid) {
        w = kDefaultW;
        h = kDefaultH;
        x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
        y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    }

    g_hwnd = CreateWindowExW(
        st.topmost ? WS_EX_TOPMOST : 0,
        wc.lpszClassName, L"csTimer",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, w, h, nullptr, nullptr, wc.hInstance, nullptr);

    if (!g_hwnd) {
        Log("CreateWindowExW 失败: %lu", GetLastError());
        MessageBoxW(nullptr, L"创建窗口失败。", L"csTimer", MB_ICONERROR);
        return;
    }

    if (icon) {
        SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
    }

    if (st.valid && st.maximized) {
        ShowWindow(g_hwnd, SW_SHOWMAXIMIZED);
    }

    // Ctrl+Space 再抽一条打乱：全局热键（输入法占着这个组合时会降级到 Ctrl+Shift+Space）
    SyncHotkey();
}

// ---------------- 悬浮打乱球（原生 GDI+ 绘制，不额外开 WebView2） ----------------
#define GET_X_LPARAM2(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM2(lp) ((int)(short)HIWORD(lp))

struct ScItem { const wchar_t* label; const wchar_t* type; };
static const ScItem kScItems[] = {
    { L"完整打乱", L"333" },
    { L"PLL", L"pll" },
    { L"OLL", L"oll" },
    { L"F2L 单组", L"f2l" },
    { L"顶层训练", L"ll" },
    { L"F2L训练", L"f2l" },
    { L"简单十字", L"easyc" },
    { L"简单XCross", L"easyxc" }
};
static const int kScCount = (int)(sizeof(kScItems) / sizeof(kScItems[0]));

static int g_curItem = -1;
static int g_hoverItem = -1;
static int g_hoverBtn = -1;          // 0=再来一个 1=复制 2=关闭
static bool g_hoverBall = false;
static bool g_scrPending = false;
static std::wstring g_scrText;

// 拖拽：按住球拖动整个小球窗口，松手后把位置记成"相对主窗右下角"的偏移
static bool g_dragging = false;
static bool g_dragMoved = false;
static POINT g_dragStart{};
static POINT g_dragOrigin{};
static int g_ballOffX = -14;
static int g_ballOffY = -14;

static RECT g_rcBall{}, g_rcPanel{}, g_rcClose{}, g_rcAgain{}, g_rcCopy{}, g_rcScr{};
static RECT g_rcScopeWin{}, g_rcScopeAll{}, g_rcHotSw{};
static RECT g_rcChip[kScCount];

static void NotifyBallPos();
static void BallReposition();
static void BallRedraw(HWND hwnd);
static void SetBallOpen(HWND hwnd, bool open);
static void RequestScramble(const std::wstring& type);
static void ApplyBallState();

static Gdiplus::Font* FontPx(float px, bool bold) {
    return new Gdiplus::Font(L"Microsoft YaHei UI", px,
                             bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                             Gdiplus::UnitPixel);
}

static int EstimateTextW(const std::wstring& s, float px, bool bold) {
    int w = 0;
    for (wchar_t c : s) {
        if (c == L' ') w += 4;
        else if (c < 128) w += (bold ? 8 : 7);
        else w += (int)(px * (bold ? 1.05f : 1.0f));
    }
    return w;
}

static void FillRoundRect(Gdiplus::Graphics& g, const RECT& r, float rad,
                          Gdiplus::Color fill, Gdiplus::Color border) {
    Gdiplus::GraphicsPath path;
    float x = (float)r.left, y = (float)r.top;
    float w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
    float d = rad * 2;
    if (d > w) d = w;
    if (d > h) d = h;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
    Gdiplus::SolidBrush br(fill);
    g.FillPath(&br, &path);
    if (border.GetA() > 0) {
        Gdiplus::Pen pen(border, 1.0f);
        g.DrawPath(&pen, &path);
    }
}

static void DrawTextLine(Gdiplus::Graphics& g, const std::wstring& s, const RECT& r,
                         Gdiplus::Color color, float px, bool bold,
                         Gdiplus::StringAlignment align = Gdiplus::StringAlignmentNear) {
    Gdiplus::Font* f = FontPx(px, bold);
    Gdiplus::SolidBrush br(color);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(align);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    g.DrawString(s.c_str(), (INT)s.size(), f, Gdiplus::RectF((float)r.left, (float)r.top,
                 (float)(r.right - r.left), (float)(r.bottom - r.top)), &fmt, &br);
    delete f;
}

static void BallLayout(int w, int h) {
    SetRect(&g_rcBall, w - 10 - (g_ballSmall - 20), h - 10 - (g_ballSmall - 20), w - 10, h - 10);
    SetRect(&g_rcPanel, 8, 8, w - 8, h - 74);
    SetRect(&g_rcClose, g_rcPanel.right - 34, g_rcPanel.top + 7,
            g_rcPanel.right - 10, g_rcPanel.top + 31);

    int left = g_rcPanel.left + 12, right = g_rcPanel.right - 12;
    int x = left, y = g_rcPanel.top + 38;
    const int hgt = 26, gap = 6;
    for (int i = 0; i < kScCount; i++) {
        int cw = EstimateTextW(kScItems[i].label, 12.5f, false) + 20;
        if (x + cw > right && x > left) { x = left; y += hgt + gap; }
        SetRect(&g_rcChip[i], x, y, x + cw, y + hgt);
        x += cw + gap;
    }
    int scrTop = y + hgt + 10;

    int btnTop = g_rcPanel.bottom - 38;
    int rowHotTop = btnTop - 8 - 26;
    int rowScopeTop = rowHotTop - 6 - 26;
    SetRect(&g_rcScr, left, scrTop, right, rowScopeTop - 8);

    // 第一行左：范围（右侧两段按钮）
    int allW = EstimateTextW(L"全局", 12.5f, false) + 18;
    int winW = EstimateTextW(L"仅本窗", 12.5f, false) + 18;
    SetRect(&g_rcScopeAll, right - allW, rowScopeTop, right, rowScopeTop + 26);
    SetRect(&g_rcScopeWin, right - allW - 6 - winW, rowScopeTop, right - allW - 6, rowScopeTop + 26);

    // 第二行右：Ctrl+Space 开关
    SetRect(&g_rcHotSw, right - 44, rowHotTop + 1, right, rowHotTop + 25);

    int btnW = (right - left - 8) / 2;
    SetRect(&g_rcAgain, left, btnTop, left + btnW, g_rcPanel.bottom - 10);
    SetRect(&g_rcCopy, left + btnW + 8, btnTop, right, g_rcPanel.bottom - 10);
}

static void DrawBallIcon(Gdiplus::Graphics& g) {
    RECT r = g_rcBall;
    float cx = (float)((r.left + r.right) / 2), cy = (float)((r.top + r.bottom) / 2);

    // 球体：径向渐变
    Gdiplus::GraphicsPath circle;
    circle.AddEllipse((float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top));
    Gdiplus::PathGradientBrush pg(&circle);
    pg.SetCenterPoint(Gdiplus::PointF(cx - 12.0f, cy - 14.0f));
    pg.SetCenterColor(Gdiplus::Color(255, 116, 130, 158));
    Gdiplus::Color surround[1] = { Gdiplus::Color(255, 28, 32, 42) };
    int n = 1;
    pg.SetSurroundColors(surround, &n);
    g.FillPath(&pg, &circle);

    Gdiplus::Pen rim(Gdiplus::Color(36, 255, 255, 255), 1.0f);
    g.DrawPath(&rim, &circle);

    // 中间一颗小立方体
    float s = 9.0f;
    Gdiplus::PointF top(cx, cy - s * 1.15f);
    Gdiplus::PointF l(cx - s, cy - s * 0.45f);
    Gdiplus::PointF r2(cx + s, cy - s * 0.45f);
    Gdiplus::PointF c(cx, cy + 0.05f);
    Gdiplus::PointF lb(cx - s, cy + s * 0.7f);
    Gdiplus::PointF rb(cx + s, cy + s * 0.7f);
    Gdiplus::PointF b(cx, cy + s * 1.3f);

    Gdiplus::PointF fTop[4] = { top, r2, c, l };
    Gdiplus::PointF fLeft[4] = { l, c, b, lb };
    Gdiplus::PointF fRight[4] = { c, r2, rb, b };

    Gdiplus::SolidBrush brTop(Gdiplus::Color(255, 250, 252, 255));
    Gdiplus::SolidBrush brLeft(Gdiplus::Color(255, 176, 185, 204));
    Gdiplus::SolidBrush brRight(Gdiplus::Color(255, 132, 142, 163));
    g.FillPolygon(&brTop, fTop, 4);
    g.FillPolygon(&brLeft, fLeft, 4);
    g.FillPolygon(&brRight, fRight, 4);
}

static void DrawPanel(Gdiplus::Graphics& g) {
    FillRoundRect(g, g_rcPanel, 14.0f,
                  Gdiplus::Color(246, 23, 25, 31),
                  Gdiplus::Color(26, 255, 255, 255));

    RECT title{ g_rcPanel.left + 14, g_rcPanel.top + 6, g_rcClose.left - 6, g_rcClose.bottom };
    DrawTextLine(g, L"打乱生成", title, Gdiplus::Color(255, 150, 158, 173), 12.5f, false);

    FillRoundRect(g, g_rcClose, 11.0f,
                  Gdiplus::Color(g_hoverBtn == 2 ? 40 : 18, 255, 255, 255),
                  Gdiplus::Color(0, 0, 0, 0));
    DrawTextLine(g, L"✕", g_rcClose, Gdiplus::Color(255, 205, 211, 222), 12.0f, false,
                 Gdiplus::StringAlignmentCenter);

    for (int i = 0; i < kScCount; i++) {
        bool on = (i == g_curItem);
        bool hov = (i == g_hoverItem);
        Gdiplus::Color fill = on ? Gdiplus::Color(255, 61, 101, 255)
                                 : Gdiplus::Color(hov ? 28 : 13, 255, 255, 255);
        Gdiplus::Color border = on ? Gdiplus::Color(255, 109, 147, 255)
                                   : Gdiplus::Color(hov ? 46 : 26, 255, 255, 255);
        FillRoundRect(g, g_rcChip[i], 9.0f, fill, border);
        DrawTextLine(g, kScItems[i].label, g_rcChip[i],
                     on ? Gdiplus::Color(255, 255, 255, 255) : Gdiplus::Color(255, 222, 226, 235),
                     12.5f, false, Gdiplus::StringAlignmentCenter);
    }

    FillRoundRect(g, g_rcScr, 11.0f,
                  Gdiplus::Color(90, 0, 0, 0),
                  Gdiplus::Color(16, 255, 255, 255));

    RECT inner{ g_rcScr.left + 10, g_rcScr.top + 8, g_rcScr.right - 10, g_rcScr.bottom - 8 };
    if (g_scrPending) {
        DrawTextLine(g, L"生成中…", inner, Gdiplus::Color(255, 111, 118, 134), 13.0f, false);
    } else if (g_scrText.empty()) {
        DrawTextLine(g, L"点上面的类别抽一条", inner, Gdiplus::Color(255, 111, 118, 134), 13.0f, false);
    } else {
        Gdiplus::Font* f = new Gdiplus::Font(L"Consolas", 16.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush br(Gdiplus::Color(255, 238, 241, 247));
        Gdiplus::StringFormat fmt;
        fmt.SetAlignment(Gdiplus::StringAlignmentNear);
        fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
        g.DrawString(g_scrText.c_str(), (INT)g_scrText.size(), f,
                     Gdiplus::RectF((float)inner.left, (float)inner.top,
                                    (float)(inner.right - inner.left), (float)(inner.bottom - inner.top)),
                     &fmt, &br);
        delete f;
    }

    // ---- 设置两行：球的范围 / 快捷打乱 ----
    int pleft = g_rcPanel.left + 12;

    RECT labA{ pleft, g_rcScopeWin.top, g_rcScopeWin.left - 8, g_rcScopeWin.bottom };
    DrawTextLine(g, L"悬浮球范围", labA, Gdiplus::Color(255, 150, 158, 173), 12.5f, false);

    RECT labB{ pleft, g_rcHotSw.top, g_rcHotSw.left - 8, g_rcHotSw.bottom };
    DrawTextLine(g, L"快捷打乱 Ctrl+Space", labB, Gdiplus::Color(255, 150, 158, 173), 12.5f, false);

    auto seg = [&](const RECT& r, const wchar_t* s, bool on) {
        FillRoundRect(g, r, 8.0f,
                      on ? Gdiplus::Color(255, 61, 101, 255) : Gdiplus::Color(13, 255, 255, 255),
                      on ? Gdiplus::Color(255, 109, 147, 255) : Gdiplus::Color(26, 255, 255, 255));
        DrawTextLine(g, s, r,
                     on ? Gdiplus::Color(255, 255, 255, 255) : Gdiplus::Color(255, 200, 206, 218),
                     12.0f, false, Gdiplus::StringAlignmentCenter);
    };
    seg(g_rcScopeWin, L"仅本窗", !g_ballGlobal);
    seg(g_rcScopeAll, L"全局", g_ballGlobal);

    FillRoundRect(g, g_rcHotSw, 12.0f,
                  g_hotkeyEnabled ? Gdiplus::Color(255, 61, 101, 255) : Gdiplus::Color(255, 43, 48, 59),
                  g_hotkeyEnabled ? Gdiplus::Color(255, 109, 147, 255) : Gdiplus::Color(255, 52, 59, 73));
    int kd = g_rcHotSw.bottom - g_rcHotSw.top - 4;
    RECT knob = g_rcHotSw;
    knob.top += 2; knob.bottom -= 2;
    if (g_hotkeyEnabled) { knob.left = g_rcHotSw.right - kd - 2; knob.right = g_rcHotSw.right - 2; }
    else                { knob.left = g_rcHotSw.left + 2; knob.right = g_rcHotSw.left + kd + 2; }
    FillRoundRect(g, knob, kd / 2.0f, Gdiplus::Color(255, 223, 228, 238), Gdiplus::Color(0, 0, 0, 0));

    FillRoundRect(g, g_rcAgain, 10.0f,
                  Gdiplus::Color(255, 61, 101, 255), Gdiplus::Color(255, 109, 147, 255));
    DrawTextLine(g, L"再来一个", g_rcAgain, Gdiplus::Color(255, 255, 255, 255), 13.0f, false,
                 Gdiplus::StringAlignmentCenter);

    FillRoundRect(g, g_rcCopy, 10.0f,
                  Gdiplus::Color(g_hoverBtn == 1 ? 34 : 16, 255, 255, 255),
                  Gdiplus::Color(26, 255, 255, 255));
    DrawTextLine(g, L"复制", g_rcCopy, Gdiplus::Color(255, 222, 226, 235), 13.0f, false,
                 Gdiplus::StringAlignmentCenter);
}

static void BallRedraw(HWND hwnd) {
    if (!hwnd) return;
    RECT rc;
    if (!GetClientRect(hwnd, &rc)) return;
    int w = rc.right, h = rc.bottom;
    if (w <= 0 || h <= 0) return;
    BallLayout(w, h);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;               // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    if (!screen) return;
    HDC mem = CreateCompatibleDC(screen);
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) { DeleteDC(mem); ReleaseDC(nullptr, screen); return; }
    HGDIOBJ old = SelectObject(mem, dib);

    {
        Gdiplus::Bitmap canvas(w, h, PixelFormat32bppPARGB);
        {
            Gdiplus::Graphics g(&canvas);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
            g.Clear(Gdiplus::Color(0, 0, 0, 0));

            if (g_ballOpen) DrawPanel(g);
            DrawBallIcon(g);
        }
        Gdiplus::Rect lr(0, 0, w, h);
        Gdiplus::BitmapData bd;
        if (canvas.LockBits(&lr, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &bd) == Gdiplus::Ok) {
            for (int y = 0; y < h; y++) {
                memcpy((BYTE*)bits + (size_t)y * w * 4, (BYTE*)bd.Scan0 + (size_t)y * bd.Stride, (size_t)w * 4);
            }
            canvas.UnlockBits(&bd);
        }
    }

    RECT wr;
    GetWindowRect(hwnd, &wr);
    POINT dst{ wr.left, wr.top };
    POINT src{ 0, 0 };
    SIZE size{ w, h };
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    BOOL ulwOk = UpdateLayeredWindow(hwnd, screen, &dst, &size, mem, &src, 0, &blend, ULW_ALPHA);
    if (!ulwOk) Log("悬浮球 UpdateLayeredWindow 失败: %lu", GetLastError());

    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

// 在页面里借用 csTimer 自带的打乱器（Worker）生成，再回传
static void RequestScramble(const std::wstring& type) {
    g_scrPending = true;
    g_scrText.clear();
    BallRedraw(g_ball);
    if (!g_webview) return;

    std::wstring js =
        L"(function(){"
        L" if(!window.__scrW){"
        L"  window.__scrW=new Worker('js/cstimer.js');"
        L"  window.__scrW.onmessage=function(e){var d=e.data;"
        L"   if(d&&d[1]==='scramble'){chrome.webview.postMessage({k:'scr',t:(''+d[2]).trim()});}};"
        L" }"
        L" window.__scrW.postMessage([1,'scramble',['" + type +
        L"',0,null,0,null]]);"
        L"})()";
    g_webview->ExecuteScript(js.c_str(), nullptr);
}

// 已有实例收到第二个进程的 --doc：交给 shell 的 addTab 开一个标签
static void OpenDocTab(const std::wstring& rel) {
    if (!g_webview) { g_pendingDoc = rel; return; }
    std::wstring esc;
    for (wchar_t ch : rel) {
        if (ch == L'\\' || ch == L'\'') esc += L'\\';
        esc += ch;
    }
    std::wstring js = L"try{if(window.addTab)addTab('" + esc + L"');}catch(e){}";
    g_webview->ExecuteScript(js.c_str(), nullptr);
}

// Ctrl+Space 再抽一条打乱；被输入法占用时降级到 Ctrl+Shift+Space
static void RegisterScrambleHotkey(HWND hwnd) {
    UnregisterHotKey(hwnd, kHotScramble);
    if (!g_hotkeyEnabled) { Log("热键已关闭，不注册"); return; }
    if (RegisterHotKey(hwnd, kHotScramble, MOD_CONTROL, VK_SPACE)) {
        Log("热键 Ctrl+Space 已注册");
        return;
    }
    if (RegisterHotKey(hwnd, kHotScramble, MOD_CONTROL | MOD_SHIFT, VK_SPACE)) {
        Log("热键降级为 Ctrl+Shift+Space");
        return;
    }
    Log("热键注册失败 (err %lu)", GetLastError());
}

// 按当前设置同步热键：开关开 + (全局球 或 本窗在前台) = 占用；否则释放
static void SyncHotkey() {
    if (!g_hwnd) return;
    if (g_hotkeyEnabled && (g_appActive || g_ballGlobal)) RegisterScrambleHotkey(g_hwnd);
    else UnregisterHotKey(g_hwnd, kHotScramble);
}

// Ctrl+Space：按当前选中的类别直接再抽一条打乱（球收着就先展开）
static void TriggerScrambleHotkey() {
    if (!g_ball) return;
    if (!g_ballEnabled) {
        g_ballEnabled = true;          // 快捷键是明确动作：把球露出来给人看结果
        ApplyBallState();
    }
    if (g_curItem < 0 || g_curItem >= kScCount) g_curItem = 0;   // 没选过就用第一条（完整打乱）
    if (!g_ballOpen) SetBallOpen(g_ball, true);
    RequestScramble(kScItems[g_curItem].type);
}

static void CopyScramble() {
    if (g_scrText.empty()) return;
    if (!OpenClipboard(g_ball)) return;
    EmptyClipboard();
    size_t bytes = (g_scrText.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        void* p = GlobalLock(mem);
        if (p) {
            memcpy(p, g_scrText.c_str(), bytes);
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        }
    }
    CloseClipboard();
}

static void SetBallOpen(HWND hwnd, bool open) {
    if (g_ballOpen == open) return;
    g_ballOpen = open;
    BallReposition();
    RECT rc;
    GetClientRect(hwnd, &rc);
    BallRedraw(hwnd);
}

// 球的定位基准：仅本窗 = 主窗客户区；全局 = 屏幕工作区（扣掉任务栏）
static void BallBaseRect(RECT& base) {
    if (g_ballGlobal) {
        MONITORINFO mi{};
        HMONITOR mon = MonitorFromWindow(g_ball ? g_ball : g_hwnd, MONITOR_DEFAULTTONEAREST);
        if (mon && GetMonitorInfoW(mon, &mi)) { base = mi.rcWork; return; }
        RECT wa{ 0, 0, 1920, 1080 };
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        base = wa;
        return;
    }
    RECT rc{};
    base = RECT{ 0, 0, 0, 0 };
    if (!g_hwnd || !GetClientRect(g_hwnd, &rc)) return;
    POINT tl{ 0, 0 }, br{ rc.right, rc.bottom };
    ClientToScreen(g_hwnd, &tl);
    ClientToScreen(g_hwnd, &br);
    base.left = tl.x; base.top = tl.y; base.right = br.x; base.bottom = br.y;
}

// 全局模式必须置顶，否则切到别的程序就被盖住，“全局”等于没开
static void ApplyBallTopmost() {
    if (!g_ball) return;
    SetWindowPos(g_ball, g_ballGlobal ? HWND_TOPMOST : HWND_NOTOPMOST,
                 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static void BallReposition() {
    if (!g_ball || !g_hwnd) return;
    RECT base{};
    BallBaseRect(base);

    int w = g_ballOpen ? kBallBigW : g_ballSmall;
    int h = g_ballOpen ? kBallBigH : g_ballSmall;

    // 右下角相对基准的偏移（拖过就是用户自己的位置），并夹在基准矩形内
    int ox = g_ballOffX, oy = g_ballOffY;
    int minOx = -(base.right - base.left - w - 8);
    int minOy = -(base.bottom - base.top - h - 8);
    if (minOx > -8) minOx = -8;
    if (minOy > -8) minOy = -8;
    if (ox > -8) ox = -8;
    if (oy > -8) oy = -8;
    if (ox < minOx) ox = minOx;
    if (oy < minOy) oy = minOy;

    POINT p{ base.right + ox - w, base.bottom + oy - h };
    SetWindowPos(g_ball, HWND_TOP, p.x, p.y, w, h,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static void SetBallScope(bool global) {
    if (g_ballGlobal == global) return;
    g_ballGlobal = global;
    ApplyBallTopmost();
    ApplyBallState();
    SyncHotkey();
    SaveState(g_hwnd, g_topmost);
    NotifyConfig();
    Log("悬浮球范围: %s", global ? "全局" : "仅本窗口");
}

static void SetHotkey(bool on) {
    if (g_hotkeyEnabled == on) return;
    g_hotkeyEnabled = on;
    SyncHotkey();
    SaveState(g_hwnd, g_topmost);
    NotifyConfig();
    BallRedraw(g_ball);
    Log("快捷打乱: %s", on ? "on" : "off");
}

static LRESULT CALLBACK BallWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;      // 点球不抢主窗焦点

    case WM_LBUTTONDOWN: {
        POINT pt{ GET_X_LPARAM2(lp), GET_Y_LPARAM2(lp) };
        if (!PtInRect(&g_rcBall, pt)) return 0;     // 只有球本身能拖，面板不跟着乱动
        g_dragging = true;
        g_dragMoved = false;
        GetCursorPos(&g_dragStart);
        RECT wr;
        GetWindowRect(hwnd, &wr);
        g_dragOrigin.x = wr.left;
        g_dragOrigin.y = wr.top;
        SetCapture(hwnd);
        return 0;
    }

    case WM_LBUTTONUP: {
        POINT pt{ GET_X_LPARAM2(lp), GET_Y_LPARAM2(lp) };
        if (g_dragging) {
            g_dragging = false;
            ReleaseCapture();
            if (g_dragMoved) {
                RECT wr;
                GetWindowRect(hwnd, &wr);
                RECT base{};
                BallBaseRect(base);
                g_ballOffX = wr.right - base.right;
                g_ballOffY = wr.bottom - base.bottom;
                BallReposition();                 // 顺便夹回窗口内
                BallRedraw(hwnd);
                NotifyBallPos();                  // 让页面记住位置
                return 0;
            }
            // 没拖动 → 当成单击
            if (PtInRect(&g_rcBall, pt)) {
                SetBallOpen(hwnd, !g_ballOpen);
                return 0;
            }
        }
        if (PtInRect(&g_rcBall, pt)) {
            SetBallOpen(hwnd, !g_ballOpen);
            return 0;
        }
        if (!g_ballOpen) return 0;
        if (PtInRect(&g_rcClose, pt)) { SetBallOpen(hwnd, false); return 0; }
        if (PtInRect(&g_rcScopeWin, pt)) { SetBallScope(false); return 0; }
        if (PtInRect(&g_rcScopeAll, pt)) { SetBallScope(true); return 0; }
        if (PtInRect(&g_rcHotSw, pt)) { SetHotkey(!g_hotkeyEnabled); return 0; }
        for (int i = 0; i < kScCount; i++) {
            if (PtInRect(&g_rcChip[i], pt)) {
                g_curItem = i;
                RequestScramble(kScItems[i].type);
                return 0;
            }
        }
        if (PtInRect(&g_rcAgain, pt)) {
            if (g_curItem >= 0) RequestScramble(kScItems[g_curItem].type);
            else { g_scrPending = false; g_scrText = L"先选一个类别"; BallRedraw(hwnd); }
            return 0;
        }
        if (PtInRect(&g_rcCopy, pt)) { CopyScramble(); return 0; }
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (g_dragging) {
            POINT cp;
            GetCursorPos(&cp);
            int dx = cp.x - g_dragStart.x;
            int dy = cp.y - g_dragStart.y;
            if (!g_dragMoved && (dx > 3 || dx < -3 || dy > 3 || dy < -3)) g_dragMoved = true;
            if (g_dragMoved) {
                SetWindowPos(hwnd, HWND_TOP, g_dragOrigin.x + dx, g_dragOrigin.y + dy, 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            }
            return 0;
        }

        POINT pt{ GET_X_LPARAM2(lp), GET_Y_LPARAM2(lp) };
        bool hoverBall = PtInRect(&g_rcBall, pt) != 0;
        int hoverItem = -1, hoverBtn = -1;
        if (g_ballOpen) {
            for (int i = 0; i < kScCount; i++) if (PtInRect(&g_rcChip[i], pt)) hoverItem = i;
            if (PtInRect(&g_rcClose, pt)) hoverBtn = 2;
            else if (PtInRect(&g_rcCopy, pt)) hoverBtn = 1;
            else if (PtInRect(&g_rcAgain, pt)) hoverBtn = 0;
        }
        if (hoverBall != g_hoverBall || hoverItem != g_hoverItem || hoverBtn != g_hoverBtn) {
            g_hoverBall = hoverBall;
            g_hoverItem = hoverItem;
            g_hoverBtn = hoverBtn;
            BallRedraw(hwnd);
        }
        SetCursor(hoverBall ? LoadCursorW(nullptr, IDC_SIZEALL)
                            : (hoverItem >= 0 || hoverBtn >= 0 ? LoadCursorW(nullptr, IDC_HAND)
                                                               : LoadCursorW(nullptr, IDC_ARROW)));
        return 0;
    }

    case WM_DESTROY:
        g_ball = nullptr;
        return 0;

    case WM_SIZE:
        BallRedraw(hwnd);      // 展开/收起后按新尺寸重画
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void CreateBallWindow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = BallWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"CsTimerBallWindow";
    wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);

    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    POINT p{ rc.right - kBallMargin, rc.bottom - kBallMargin };
    ClientToScreen(g_hwnd, &p);

    int x = p.x - g_ballSmall, y = p.y - g_ballSmall;
    g_ball = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"", WS_POPUP,
        x, y, g_ballSmall, g_ballSmall,
        g_hwnd,                       // owner = 主窗口：只压在本窗口上
        nullptr, wc.hInstance, nullptr);
    if (!g_ball) {
        Log("悬浮球窗口创建失败: %lu", GetLastError());
        return;
    }
    ShowWindow(g_ball, SW_SHOWNA);
    ApplyBallTopmost();
    BallReposition();
    BallRedraw(g_ball);
}

// ---------------- 外观主题：深色 / 浅色 / 跟随系统 ----------------
static void ApplyTheme() {
    COREWEBVIEW2_PREFERRED_COLOR_SCHEME scheme = COREWEBVIEW2_PREFERRED_COLOR_SCHEME_AUTO;
    if (g_themeMode == 1) scheme = COREWEBVIEW2_PREFERRED_COLOR_SCHEME_LIGHT;
    else if (g_themeMode == 2) scheme = COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK;

    if (g_webview) {
        ComPtr<ICoreWebView2_13> wv13;
        if (SUCCEEDED(g_webview.As(&wv13)) && wv13) {
            ComPtr<ICoreWebView2Profile> prof;
            if (SUCCEEDED(wv13->get_Profile(&prof)) && prof) {
                prof->put_PreferredColorScheme(scheme);
            }
        }
    }
    // 浅色模式下把 WebView 默认底色也换掉，避免加载瞬间黑闪
    if (g_controller) {
        ComPtr<ICoreWebView2Controller2> ctrl2;
        if (SUCCEEDED(g_controller.As(&ctrl2))) {
            COREWEBVIEW2_COLOR bg = (g_themeMode == 1)
                ? COREWEBVIEW2_COLOR{ 255, 255, 255, 255 }
                : COREWEBVIEW2_COLOR{ 0, 0, 0, 255 };
            ctrl2->put_DefaultBackgroundColor(bg);
        }
    }
}

// ---------------- 页面消息：打乱 / 悬浮球设置 ----------------
static int PickInt(const std::wstring& json, const wchar_t* key, int defVal) {
    std::wstring pat = L"\"" + std::wstring(key) + L"\":";
    size_t p = json.find(pat);
    if (p == std::wstring::npos) return defVal;
    p += pat.size();
    while (p < json.size() && (json[p] == L' ' || json[p] == L'\t')) p++;
    bool neg = false;
    if (p < json.size() && json[p] == L'-') { neg = true; p++; }
    int v = 0, digits = 0;
    while (p < json.size() && json[p] >= L'0' && json[p] <= L'9') {
        v = v * 10 + (int)(json[p] - L'0'); p++; digits++;
    }
    if (!digits) return defVal;
    return neg ? -v : v;
}

static void ApplyBallState() {
    if (!g_ball) return;
    if (g_ballEnabled && (g_appActive || g_ballGlobal)) {
        ShowWindow(g_ball, SW_SHOWNA);
        BallReposition();
        BallRedraw(g_ball);
    } else {
        ShowWindow(g_ball, SW_HIDE);
    }
}

static void NotifyBallPos() {
    if (!g_webview) return;
    wchar_t buf[160];
    swprintf(buf, 160, L"{\"k\":\"ballPos\",\"ox\":%d,\"oy\":%d}", g_ballOffX, g_ballOffY);
    g_webview->PostWebMessageAsJson(buf);
}

// 把两个开关的当前值回给页面，让设置页跟着刷新
static void NotifyConfig() {
    if (!g_webview) return;
    wchar_t buf[160];
    swprintf(buf, 160, L"{\"k\":\"cfg\",\"ballScope\":%d,\"hotkey\":%d}",
             g_ballGlobal ? 1 : 0, g_hotkeyEnabled ? 1 : 0);
    g_webview->PostWebMessageAsJson(buf);
}

static void HandlePageMessage(const std::wstring& json) {
    // 外观主题：0=跟随系统 1=浅色 2=深色
    if (json.find(L"\"k\":\"theme\"") != std::wstring::npos) {
        int v = PickInt(json, L"v", g_themeMode);
        if (v >= 0 && v <= 2) {
            g_themeMode = v;
            ApplyTheme();
            SaveState(g_hwnd, g_topmost);
        }
        return;
    }
    if (json.find(L"\"k\":\"scrGen\"") != std::wstring::npos) {
        TriggerScrambleHotkey();
        return;
    }
    if (json.find(L"\"k\":\"cfgReq\"") != std::wstring::npos) {
        NotifyConfig();
        return;
    }
    if (json.find(L"\"k\":\"scr\"") != std::wstring::npos) {
        std::wstring txt;
        size_t p = json.find(L"\"t\":\"");
        if (p != std::wstring::npos) {
            txt = json.substr(p + 5);
            size_t e = txt.rfind(L"\"}");
            if (e != std::wstring::npos) txt = txt.substr(0, e);
        }
        g_scrText = txt.empty() ? L"（没拿到打乱）" : txt;
        g_scrPending = false;
        BallRedraw(g_ball);
        return;
    }
    if (json.find(L"\"k\":\"ball\"") != std::wstring::npos) {
        int on = PickInt(json, L"on", 1);
        int size = PickInt(json, L"size", g_ballSmall);
        if (size >= 44 && size <= 128) g_ballSmall = size;
        g_ballEnabled = (on != 0);
        ApplyBallState();
        return;
    }
    if (json.find(L"\"k\":\"ballScope\"") != std::wstring::npos) {
        int v = PickInt(json, L"v", g_ballGlobal ? 1 : 0);
        g_ballGlobal = (v != 0);
        ApplyBallTopmost();
        ApplyBallState();
        SyncHotkey();
        SaveState(g_hwnd, g_topmost);
        Log("悬浮球范围: %s", g_ballGlobal ? "全局" : "仅本窗口");
        return;
    }
    if (json.find(L"\"k\":\"hotkey\"") != std::wstring::npos) {
        int on = PickInt(json, L"on", g_hotkeyEnabled ? 1 : 0);
        g_hotkeyEnabled = (on != 0);
        SyncHotkey();
        SaveState(g_hwnd, g_topmost);
        Log("快捷打乱: %s", g_hotkeyEnabled ? "on" : "off");
        return;
    }
    if (json.find(L"\"k\":\"ballPos\"") != std::wstring::npos) {
        g_ballOffX = PickInt(json, L"ox", g_ballOffX);
        g_ballOffY = PickInt(json, L"oy", g_ballOffY);
        BallReposition();
        return;
    }

    // 页面已经活着（能发消息），把启动瞬间攒下来的会话页面补开
    if (!g_pendingDoc.empty()) {
        std::wstring rel = g_pendingDoc;
        g_pendingDoc.clear();
        OpenDocTab(rel);
    }
}

// ---------------- WebView2 初始化 ----------------
static HRESULT InitWebView() {
    std::wstring userDataDir = g_exeDir + L"\\userdata";
    CreateDirectoryW(userDataDir.c_str(), nullptr);

    // 建环境之前定初色，避免启动首帧跟记忆里的主题打架
    if (g_themeMode == 1) SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_COLOR_SCHEME", L"light");
    else if (g_themeMode == 2) SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_COLOR_SCHEME", L"dark");
    else SetEnvironmentVariableW(L"WEBVIEW2_DEFAULT_COLOR_SCHEME", nullptr);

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
                g_env = env;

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

                // 页面 → 原生：打乱结果、悬浮球设置、位置
                            ComPtr<ICoreWebView2WebMessageReceivedEventHandler> pageMsg =
                                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                        LPWSTR raw = nullptr;
                                        args->get_WebMessageAsJson(&raw);
                                        std::wstring json = raw ? raw : L"";
                                        if (raw) CoTaskMemFree(raw);
                                        HandlePageMessage(json);
                                        return S_OK;
                                    }).Get();
                            g_webview->add_WebMessageReceived(pageMsg.Get(), nullptr);
                            ApplyTheme();   // 先按 window.ini 里的记忆落一次，页面加载后再由设置页纠偏

                            // 深色底，避免首帧白闪
                            ComPtr<ICoreWebView2Controller2> ctrl2;
                            if (SUCCEEDED(g_controller.As(&ctrl2))) {
                                COREWEBVIEW2_COLOR bg{ 0, 0, 0, 255 };
                                ctrl2->put_DefaultBackgroundColor(bg);
                            }

                            // 焦点在页面里时，F12 / Ctrl+Alt+T 由这里截获
                            ComPtr<ICoreWebView2AcceleratorKeyPressedEventHandler> accel =
                                Callback<ICoreWebView2AcceleratorKeyPressedEventHandler>(
                                    [](ICoreWebView2Controller*, ICoreWebView2AcceleratorKeyPressedEventArgs* args) -> HRESULT {
                                        COREWEBVIEW2_KEY_EVENT_KIND kind =
                                            COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN;
                                        args->get_KeyEventKind(&kind);
                                        if (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN &&
                                            kind != COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN) {
                                            return S_OK;
                                        }
                                        UINT vk = 0;
                                        args->get_VirtualKey(&vk);
                                        if (vk == VK_F12 && g_webview) {
                                            g_webview->OpenDevToolsWindow();
                                            args->put_Handled(TRUE);
                                        } else if (vk == VK_SPACE && (GetKeyState(VK_CONTROL) & 0x8000) &&
                                                   !(GetKeyState(VK_MENU) & 0x8000)) {
                                            // Ctrl+Space：按当前类别再抽一条打乱
                                            TriggerScrambleHotkey();
                                            args->put_Handled(TRUE);
                                        } else if (vk == 'T' && (GetKeyState(VK_CONTROL) & 0x8000) &&
                                                   (GetKeyState(VK_MENU) & 0x8000)) {
                                            // Ctrl+Alt+T 置顶；Ctrl+T 让给页面（新建标签）
                                            ToggleTopmost();
                                            args->put_Handled(TRUE);
                                        }
                                        return S_OK;
                                    }).Get();
                            g_controller->add_AcceleratorKeyPressed(accel.Get(), nullptr);

                            RECT rc;
                            GetClientRect(g_hwnd, &rc);
                            g_controller->put_Bounds(rc);
                            g_controller->put_IsVisible(TRUE);

                            // 悬浮打乱球（原生窗口，只在本地源码模式出现）
                            if (!g_rootDir.empty()) CreateBallWindow();

                            // 把本地目录挂成 https 虚拟主机，避免 Chromium 对 http 的 HTTPS 升级
                            // 整个 src\ 挂到一个主机下：同源才能共享 localStorage（浏览器会对跨站 iframe 做存储分区）
                            if (!g_rootDir.empty()) {
                                ComPtr<ICoreWebView2_3> wv3;
                                if (SUCCEEDED(g_webview.As(&wv3))) {
                                    HRESULT mhr = wv3->SetVirtualHostNameToFolderMapping(
                                        kVirtualHost, g_rootDir.c_str(),
                                        COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                                    if (FAILED(mhr)) Log("目录映射失败: 0x%08X", static_cast<unsigned>(mhr));
                                    else Log("已映射: https://%ls/  ->  %ls", kVirtualHost, g_rootDir.c_str());
                                }
                            }

                            g_webview->Navigate(g_startUrl.c_str());
                            Log("已导航到: %ls", g_startUrl.c_str());

                            ComPtr<ICoreWebView2NavigationCompletedEventHandler> navDone =
                                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                    [](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                                        BOOL ok = FALSE;
                                        args->get_IsSuccess(&ok);
                                        COREWEBVIEW2_WEB_ERROR_STATUS st = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
                                        args->get_WebErrorStatus(&st);
                                        if (!ok) Log("导航失败: webError=%d", static_cast<int>(st));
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

    Gdiplus::GdiplusStartupInput gdipInput;
    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartup(&gdipToken, &gdipInput, nullptr);

    wchar_t modulePath[MAX_PATH];
    GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
    g_exeDir = fs::path(modulePath).parent_path().wstring();

    Options opt = ParseArgs(lpCmdLine ? lpCmdLine : L"");
    g_openDevToolsWhenReady = opt.dev;

    // ---- 单实例：第二个进程只负责叫醒已有窗口，避免 userdata 被占用后黑屏 ----
    HANDLE singleMutex = CreateMutexW(nullptr, TRUE, L"Local\\CsTimerShell_SingleInstance");
    bool alreadyRunning = (singleMutex && GetLastError() == ERROR_ALREADY_EXISTS);
    if (alreadyRunning) {
        HWND exist = nullptr;
        for (int i = 0; i < 25 && !exist; i++) {   // 首启时窗口可能还没建出来
            exist = FindWindowW(L"CsTimerShellWindow", nullptr);
            if (!exist) Sleep(150);
        }
        if (exist) {
            if (IsIconic(exist)) ShowWindow(exist, SW_RESTORE);
            else ShowWindow(exist, SW_SHOW);
            SetForegroundWindow(exist);
            Log("已有实例在跑，激活它的窗口后退出");
            if (!opt.doc.empty()) {
                std::wstring rel = opt.doc;
                COPYDATASTRUCT cds{};
                cds.dwData = kCopyDoc;
                cds.cbData = (DWORD)((rel.size() + 1) * sizeof(wchar_t));
                cds.lpData = (void*)rel.c_str();
                SendMessageW(exist, WM_COPYDATA, 0, (LPARAM)&cds);
            }
        } else {
            Log("已有实例在跑，但没找到它的窗口");
        }
        if (singleMutex) CloseHandle(singleMutex);
        return 0;
    }

    WindowState st = LoadState();
    g_topmost = st.topmost;

    if (!opt.url.empty()) {
        g_startUrl = opt.url;
        Log("加载远程地址，未挂载本地目录");
    } else {
        // 本地模式：整个 src\ 挂到 cstimer.local 一个主机下，站点用子目录区分
        //   /csTimer/  -> src\csTimer     /tutorial/ -> src\tutorial     /_ui/ -> 壳页
        std::wstring srcRoot  = g_exeDir + L"\\src";
        std::wstring siteName = opt.site.empty() ? L"csTimer" : opt.site;
        std::wstring siteDir  = srcRoot + L"\\" + siteName;
        std::wstring mountRoot, docDir, dbgPrefix;

        if (!opt.root.empty() && fs::is_directory(opt.root)) {
            mountRoot = opt.root; docDir = opt.root; dbgPrefix = L"";        // --root：指定目录即根
        } else if (fs::is_directory(siteDir)) {
            mountRoot = srcRoot; docDir = siteDir; dbgPrefix = L"\\" + siteName;  // 新布局
            g_uiDir  = srcRoot + L"\\_ui";
            g_tutDir = srcRoot + L"\\tutorial";
        } else if (fs::is_directory(g_exeDir + L"\\web")) {
            mountRoot = g_exeDir + L"\\web"; docDir = mountRoot; dbgPrefix = L"";
        } else if (fs::is_directory(g_exeDir + L"\\..\\cstimer-src\\src")) {
            mountRoot = g_exeDir + L"\\..\\cstimer-src\\src"; docDir = mountRoot; dbgPrefix = L"";
        }

        if (!mountRoot.empty()) {
            g_rootDir = fs::absolute(mountRoot).wstring();
            std::wstring doc = opt.doc;
            bool hasShellUi = !g_uiDir.empty() && fs::is_directory(g_uiDir) && fs::exists(g_uiDir + L"\\shell.html");
            if (doc.empty() && hasShellUi) {
                g_startUrl = std::wstring(L"https://") + kVirtualHost + L"/_ui/shell.html";
            } else {
                if (doc.empty()) {
                    if (fs::exists(docDir + L"\\index.local.html")) doc = L"index.local.html";
                    else if (fs::exists(docDir + L"\\shell.html")) doc = L"shell.html";
                    else doc = L"index.html";
                }
                g_startUrl = std::wstring(L"https://") + kVirtualHost + dbgPrefix + L"/" + doc;
            }
            Log("映射根: %ls  站点: %ls", g_rootDir.c_str(), docDir.c_str());
        } else {
            g_startUrl = L"https://cstimer.net/src/";
            Log("未找到本地源码目录，改用线上源码版");
        }
    }

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        Log("CoInitializeEx 失败");
        return 1;
    }

    CreateMainWindow(st);
    if (!g_hwnd) return 1;
    if (FAILED(InitWebView())) return 1;

    if (!(st.valid && st.maximized)) {
        ShowWindow(g_hwnd, SW_SHOW);
        UpdateWindow(g_hwnd);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    Gdiplus::GdiplusShutdown(gdipToken);
    return 0;
}

