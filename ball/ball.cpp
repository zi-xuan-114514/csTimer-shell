// ScrambleBall.exe —— 独立悬浮打乱球（csTimer 的附属程序）
//   · 窗口：WS_EX_TOOLWINDOW + LAYERED + NOACTIVATE，无任务栏按钮
//   · 打乱：内嵌隐藏 WebView2 跑 csTimer 官方 worker（js/cstimer.js），算法与 csTimer 完全一致
//   · 跟随：仅本窗 = owner 挂到 csTimer 主窗上；全局 = 屏幕工作区 + 置顶
//   · 位置/尺寸/开关存 ball\ball.ini；日志 ball.log

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>
#include <string>
#include <fstream>
#include <filesystem>
#include <WebView2.h>
#include <wrl.h>

#pragma comment(lib, "gdiplus.lib")

using namespace Microsoft::WRL;
namespace fs = std::filesystem;

static const wchar_t* kMainClass = L"CsTimerShellWindow";   // 壳的主窗口类名
static const wchar_t* kBallClass = L"CsTimerBallWindow";
static const int kBallBigW = 380;
static const int kBallBigH = 402;
static const int kBallMargin = 14;
static const int kHotId = 1;

struct ScItem { const wchar_t* label; const wchar_t* type; };
static const ScItem kScItems[] = {
    { L"完整打乱",  L"333" },
    { L"PLL",       L"pll" },
    { L"OLL",       L"oll" },
    { L"F2L 单组",  L"f2l" },
    { L"顶层训练",  L"ll" },
    { L"F2L训练",   L"f2l" },
    { L"简单十字",  L"easyc" },
    { L"简单XCross", L"easyxc" }
};
static const int kScCount = (int)(sizeof(kScItems) / sizeof(kScItems[0]));

// ---------------- 状态 ----------------
static HWND g_ball = nullptr;
static HWND g_main = nullptr;               // csTimer 主窗
static bool g_everHadMain = false;          // 曾经挂上过主窗（之后主窗消失就退出）
static bool g_open = false;
static bool g_global = false;               // false=仅本窗（跟 csTimer），true=全局
static bool g_hotkeyEnabled = true;
static int  g_size = 72;                    // 收起态直径
static int  g_curItem = -1;
static int  g_hoverItem = -1;
static int  g_hoverBtn = -1;
static bool g_hoverBall = false;
static bool g_scrPending = false;
static std::wstring g_scrText;

static bool g_dragging = false;
static bool g_dragMoved = false;
static POINT g_dragStart{};
static POINT g_dragOrigin{};
static int g_offX = -14;
static int g_offY = -14;

static RECT g_rcBall{}, g_rcPanel{}, g_rcClose{}, g_rcAgain{}, g_rcCopy{}, g_rcScr{};
static RECT g_rcScopeWin{}, g_rcScopeAll{}, g_rcHotSw{};
static RECT g_rcChip[kScCount];

static ComPtr<ICoreWebView2> g_wv;
static ComPtr<ICoreWebView2Controller> g_ctrl;

#define GET_X_LPARAM2(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM2(lp) ((int)(short)HIWORD(lp))

// ---------------- 路径 / 日志 / 配置 ----------------
static std::wstring ExeDir() {
    static std::wstring d;
    if (!d.empty()) return d;
    wchar_t p[MAX_PATH]{};
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s = p;
    size_t k = s.find_last_of(L"\\/");
    d = (k == std::wstring::npos) ? s : s.substr(0, k);
    return d;
}

static void Log(const wchar_t* fmt, ...) {
    wchar_t buf[1024]{};
    va_list ap; va_start(ap, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    std::wstring line;
    wchar_t head[64];
    _snwprintf_s(head, _TRUNCATE, L"[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    line = head; line += buf; line += L"\n";
    FILE* f = _wfopen((ExeDir() + L"\\ball.log").c_str(), L"a, ccs=UTF-8");
    if (f) { fwprintf(f, L"%ls", line.c_str()); fclose(f); }
}

static void LoadIni() {
    std::ifstream in(ExeDir() + L"\\ball\\ball.ini");
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        int n = atoi(v.c_str());
        if (k == "size") g_size = n;
        else if (k == "scope") g_global = (n != 0);
        else if (k == "hotkey") g_hotkeyEnabled = (n != 0);
        else if (k == "ox") g_offX = n;
        else if (k == "oy") g_offY = n;
        else if (k == "item") g_curItem = n;
    }
}

static void SaveIni() {
    fs::create_directories(ExeDir() + L"\\ball");
    std::ofstream out(ExeDir() + L"\\ball\\ball.ini");
    if (!out) return;
    out << "size=" << g_size << "\n"
        << "scope=" << (g_global ? 1 : 0) << "\n"
        << "hotkey=" << (g_hotkeyEnabled ? 1 : 0) << "\n"
        << "ox=" << g_offX << "\n"
        << "oy=" << g_offY << "\n"
        << "item=" << g_curItem << "\n";
}

// ---------------- GDI+ 绘制 ----------------
static void BallRedraw(HWND hwnd);
static void BallReposition();
static void ApplyBallState();
static void SyncHotkey();
static void RequestScramble(const std::wstring& type);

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
    SetRect(&g_rcBall, w - 10 - (g_size - 20), h - 10 - (g_size - 20), w - 10, h - 10);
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

    int allW = EstimateTextW(L"全局", 12.5f, false) + 18;
    int winW = EstimateTextW(L"仅本窗", 12.5f, false) + 18;
    SetRect(&g_rcScopeAll, right - allW, rowScopeTop, right, rowScopeTop + 26);
    SetRect(&g_rcScopeWin, right - allW - 6 - winW, rowScopeTop, right - allW - 6, rowScopeTop + 26);
    SetRect(&g_rcHotSw, right - 44, rowHotTop + 1, right, rowHotTop + 25);

    int btnW = (right - left - 8) / 2;
    SetRect(&g_rcAgain, left, btnTop, left + btnW, g_rcPanel.bottom - 10);
    SetRect(&g_rcCopy, left + btnW + 8, btnTop, right, g_rcPanel.bottom - 10);
}

static void DrawBallIcon(Gdiplus::Graphics& g) {
    RECT r = g_rcBall;
    float cx = (float)((r.left + r.right) / 2), cy = (float)((r.top + r.bottom) / 2);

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
    seg(g_rcScopeWin, L"仅本窗", !g_global);
    seg(g_rcScopeAll, L"全局", g_global);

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
    bmi.bmiHeader.biHeight = -h;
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
            if (g_open) DrawPanel(g);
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
    if (!UpdateLayeredWindow(hwnd, screen, &dst, &size, mem, &src, 0, &blend, ULW_ALPHA))
        Log(L"UpdateLayeredWindow 失败: %lu", GetLastError());

    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

// ---------------- 打乱（隐藏 WebView2 跑 csTimer 官方 worker） ----------------
static void RequestScramble(const std::wstring& type) {
    g_scrPending = true;
    g_scrText.clear();
    BallRedraw(g_ball);
    if (!g_wv) {
        g_scrPending = false;
        g_scrText = L"打乱器还在启动，稍等再点";
        BallRedraw(g_ball);
        return;
    }
    std::wstring js = L"try{__gen('" + type + L"')}catch(e){chrome.webview.postMessage({k:'err',t:''+e})}";
    g_wv->ExecuteScript(js.c_str(), nullptr);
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

static void InitScrambleWebView() {
    std::wstring ud = ExeDir() + L"\\ball\\userdata";
    fs::create_directories(ud);

    CreateCoreWebView2EnvironmentWithOptions(nullptr, ud.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(hr) || !env) { Log(L"WebView2 环境创建失败: 0x%08X", (unsigned)hr); return hr; }

                HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"",
                                            WS_POPUP, -4000, -4000, 8, 8,
                                            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
                if (!host) { Log(L"打乱宿主窗口创建失败"); return E_FAIL; }
                ShowWindow(host, SW_SHOWNA);

                env->CreateCoreWebView2Controller(host,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [](HRESULT hr2, ICoreWebView2Controller* c) -> HRESULT {
                            if (FAILED(hr2) || !c) { Log(L"WebView2 控制器创建失败: 0x%08X", (unsigned)hr2); return hr2; }
                            g_ctrl = c;
                            RECT b{ 0, 0, 8, 8 };
                            g_ctrl->put_Bounds(b);
                            g_ctrl->get_CoreWebView2(&g_wv);

                            ComPtr<ICoreWebView2_3> wv3;
                            if (SUCCEEDED(g_wv.As(&wv3))) {
                                std::wstring dir = ExeDir() + L"\\ball\\scramble";
                                wv3->SetVirtualHostNameToFolderMapping(
                                    L"ball.local", dir.c_str(),
                                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                                Log(L"打乱目录已映射: %ls", dir.c_str());
                            }

                            g_wv->add_WebMessageReceived(
                                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                    [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* a) -> HRESULT {
                                        LPWSTR json = nullptr;
                                        if (FAILED(a->get_WebMessageAsJson(&json)) || !json) return S_OK;
                                        std::wstring m = json;
                                        CoTaskMemFree(json);

                                        if (m.find(L"\"ready\"") != std::wstring::npos) {
                                            Log(L"打乱器就绪");
                                        } else if (m.find(L"\"scr\"") != std::wstring::npos) {
                                            std::wstring t;
                                            size_t p = m.find(L"\"t\":\"");
                                            if (p != std::wstring::npos) {
                                                t = m.substr(p + 5);
                                                size_t e = t.rfind(L"\"}");
                                                if (e != std::wstring::npos) t = t.substr(0, e);
                                                std::wstring out;
                                                for (size_t i = 0; i < t.size(); i++) {
                                                    if (t[i] == L'\\' && i + 1 < t.size()) { i++; out += t[i]; }
                                                    else out += t[i];
                                                }
                                                t = out;
                                            }
                                            g_scrText = t.empty() ? L"（没拿到打乱）" : t;
                                            g_scrPending = false;
                                            BallRedraw(g_ball);
                                        }
                                        return S_OK;
                                    }).Get(), nullptr);

                            g_wv->Navigate(L"https://ball.local/scramble.html");
                            Log(L"打乱页面已加载");
                            return S_OK;
                        }).Get());
                return S_OK;
            }).Get());
}

// ---------------- 定位 / 显隐 / 热键 ----------------
static void SetBallOpen(HWND hwnd, bool open) {
    if (g_open == open) return;
    g_open = open;
    BallReposition();
    BallRedraw(hwnd);
}

static void BallBaseRect(RECT& base) {
    if (g_global) {
        MONITORINFO mi{};
        HMONITOR mon = MonitorFromWindow(g_ball ? g_ball : nullptr, MONITOR_DEFAULTTONEAREST);
        if (mon && GetMonitorInfoW(mon, &mi)) { base = mi.rcWork; return; }
        RECT wa{ 0, 0, 1920, 1080 };
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        base = wa;
        return;
    }
    RECT rc{};
    base = RECT{ 0, 0, 0, 0 };
    if (!g_main || !IsWindow(g_main) || !GetClientRect(g_main, &rc)) return;
    POINT tl{ 0, 0 }, br{ rc.right, rc.bottom };
    ClientToScreen(g_main, &tl);
    ClientToScreen(g_main, &br);
    base.left = tl.x; base.top = tl.y; base.right = br.x; base.bottom = br.y;
}

static void ApplyBallTopmost() {
    if (!g_ball) return;
    SetWindowPos(g_ball, g_global ? HWND_TOPMOST : HWND_NOTOPMOST,
                 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    // 仅本窗：owner 挂到 csTimer 主窗；全局：脱离 owner，独立置顶
    SetWindowLongPtrW(g_ball, GWLP_HWNDPARENT,
                      g_global ? 0 : (LONG_PTR)g_main);
}

static void BallReposition() {
    if (!g_ball) return;
    RECT base{};
    BallBaseRect(base);
    if (base.right <= base.left) return;

    int w = g_open ? kBallBigW : g_size;
    int h = g_open ? kBallBigH : g_size;

    int ox = g_offX, oy = g_offY;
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

static void ApplyBallState() {
    if (!g_ball) return;
    bool show = g_global || (g_main && IsWindow(g_main) && IsWindowVisible(g_main));
    if (show) {
        ShowWindow(g_ball, SW_SHOWNA);
        BallReposition();
        BallRedraw(g_ball);
    } else {
        ShowWindow(g_ball, SW_HIDE);
    }
}

static void RegisterScrambleHotkey(HWND hwnd) {
    UnregisterHotKey(hwnd, kHotId);
    if (!g_hotkeyEnabled) return;
    if (RegisterHotKey(hwnd, kHotId, MOD_CONTROL, VK_SPACE)) { Log(L"热键 Ctrl+Space 已注册"); return; }
    if (RegisterHotKey(hwnd, kHotId, MOD_CONTROL | MOD_SHIFT, VK_SPACE)) { Log(L"热键降级为 Ctrl+Shift+Space"); return; }
    Log(L"热键注册失败 (err %lu)", GetLastError());
}

static void SyncHotkey() {
    if (!g_ball) return;
    RegisterScrambleHotkey(g_ball);
}

static void TriggerHotkey() {
    if (!g_ball) return;
    if (g_curItem < 0 || g_curItem >= kScCount) g_curItem = 0;
    if (!g_open) SetBallOpen(g_ball, true);
    if (!g_global && g_main) ShowWindow(g_main, SW_SHOWNOACTIVATE);   // 球在就把它带出来
    RequestScramble(kScItems[g_curItem].type);
}

static void Tick() {
    HWND m = FindWindowW(kMainClass, nullptr);
    if (m != g_main) {
        g_main = m;
        if (m) {
            g_everHadMain = true;
            Log(L"检测到 csTimer 主窗: %p", (void*)m);
        }
        ApplyBallTopmost();
        ApplyBallState();
    }
    if (g_main && !IsWindow(g_main)) g_main = nullptr;
    if (!g_main && g_everHadMain) {
        Log(L"csTimer 已退出，球随之退出");
        if (g_ball) DestroyWindow(g_ball);   // 触发 WM_DESTROY → 退出消息循环
        return;
    }
    if (!g_global && g_main) BallReposition();   // 跟随主窗
}

static void SetScope(bool global) {
    if (g_global == global) return;
    g_global = global;
    ApplyBallTopmost();
    ApplyBallState();
    SyncHotkey();
    SaveIni();
    Log(L"悬浮球范围: %ls", global ? L"全局" : L"仅本窗口");
}

static void SetHotkeyOn(bool on) {
    if (g_hotkeyEnabled == on) return;
    g_hotkeyEnabled = on;
    SyncHotkey();
    SaveIni();
    BallRedraw(g_ball);
    Log(L"快捷打乱: %ls", on ? L"on" : L"off");
}

static LRESULT CALLBACK BallWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_LBUTTONDOWN: {
        POINT pt{ GET_X_LPARAM2(lp), GET_Y_LPARAM2(lp) };
        if (!PtInRect(&g_rcBall, pt)) return 0;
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
                g_offX = wr.right - base.right;
                g_offY = wr.bottom - base.bottom;
                BallReposition();
                BallRedraw(hwnd);
                SaveIni();
                return 0;
            }
            if (PtInRect(&g_rcBall, pt)) { SetBallOpen(hwnd, !g_open); return 0; }
        }
        if (PtInRect(&g_rcBall, pt)) { SetBallOpen(hwnd, !g_open); return 0; }
        if (!g_open) return 0;
        if (PtInRect(&g_rcClose, pt)) { SetBallOpen(hwnd, false); return 0; }
        if (PtInRect(&g_rcScopeWin, pt)) { SetScope(false); return 0; }
        if (PtInRect(&g_rcScopeAll, pt)) { SetScope(true); return 0; }
        if (PtInRect(&g_rcHotSw, pt)) { SetHotkeyOn(!g_hotkeyEnabled); return 0; }
        for (int i = 0; i < kScCount; i++) {
            if (PtInRect(&g_rcChip[i], pt)) {
                g_curItem = i;
                SaveIni();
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
        if (g_open) {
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

    case WM_HOTKEY:
        if (wp == kHotId) TriggerHotkey();
        return 0;

    case WM_TIMER:
        if (wp == 1) Tick();
        return 0;

    case WM_SIZE:
        BallRedraw(hwnd);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        UnregisterHotKey(hwnd, kHotId);
        g_ball = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void CreateBall() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = BallWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kBallClass;
    RegisterClassExW(&wc);

    RECT base{};
    BallBaseRect(base);
    int x = base.right - kBallMargin - g_size;
    int y = base.bottom - kBallMargin - g_size;

    g_ball = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"", WS_POPUP,
        x, y, g_size, g_size, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_ball) { Log(L"悬浮球窗口创建失败: %lu", GetLastError()); return; }

    Log(L"球窗口已创建");
    ApplyBallTopmost();
    ApplyBallState();
    BallReposition();
    BallRedraw(g_ball);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    Gdiplus::GdiplusStartupInput gi;
    ULONG_PTR tok = 0;
    Gdiplus::GdiplusStartup(&tok, &gi, nullptr);

    // 单实例：已有球在跑就直接退出
    HANDLE mtx = CreateMutexW(nullptr, TRUE, L"Local\\ScrambleBallSingleInstance");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
        Log(L"已有实例在运行，退出");
        return 0;
    }

    LoadIni();
    if (g_size < 44 || g_size > 128) g_size = 72;
    if (g_curItem < 0 || g_curItem >= kScCount) g_curItem = 0;

    g_main = FindWindowW(kMainClass, nullptr);
    if (g_main) g_everHadMain = true;
    Log(L"启动，主窗 %p，范围 %ls", (void*)g_main, g_global ? L"全局" : L"仅本窗");

    CreateBall();
    InitScrambleWebView();
    SyncHotkey();
    if (g_ball) SetTimer(g_ball, 1, 500, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_wv.Reset();
    g_ctrl.Reset();
    Gdiplus::GdiplusShutdown(tok);
    CoUninitialize();
    return 0;
}
