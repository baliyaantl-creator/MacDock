#include <cstdio>
#include <cstdlib>

#include "dock/DockVisibility.h"
#include "shell/FullscreenGeometry.h"

#ifdef _WIN32
#include <windows.h>
#include "shell/FullscreenDetector.h"
#endif

namespace {

#define CHECK(expr)                                                                  \
    do {                                                                             \
        if (!(expr)) {                                                               \
            std::fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #expr); \
            std::exit(1);                                                            \
        }                                                                            \
    } while (0)

void TestMonitorCoverage() {
    using namespace FullscreenGeometry;
    struct Rect { int left, top, right, bottom; };
    const Rect monitor{-2560, -240, 0, 1200};
    const Style game{true, true, false};
    CHECK(CoversMonitor(monitor, monitor, game));
    CHECK(CoversMonitor(Rect{-2559, -240, -2, 1199}, monitor, game));
    CHECK(!CoversMonitor(Rect{-2560, -212, 0, 1200}, monitor, game)); // 预留顶部工作区
    CHECK(!CoversMonitor(Rect{-2560, -240, 0, 1152}, monitor, game));
    CHECK(!CoversMonitor(Rect{0, 0, 1920, 1080}, monitor, game));
    CHECK(!CoversMonitor(monitor, monitor, Style{true, false, true}));  // 常规最大化
    CHECK(!CoversMonitor(monitor, monitor, Style{true, false, false})); // 自绘标题栏
    CHECK(!CoversMonitor(monitor, monitor, Style{true, true, true}));   // 有框弹窗
    CHECK(CoversMonitor(monitor, monitor, Style{false, true, false}));
    CHECK(CoversMonitor(monitor, monitor, Style{false, false, true}));  // F11 客户区铺满
}

#ifdef _WIN32
void TestWin32ClientCoverage() {
    // 使用隐藏窗口，按系统实际分配的客户区模拟显示器，无需桌面焦点或特定分辨率。
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_MAXIMIZE,
                                0, 0, 800, 600, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(hwnd && IsZoomed(hwnd));
    RECT client{};
    POINT origin{};
    CHECK(GetClientRect(hwnd, &client) && ClientToScreen(hwnd, &origin));
    OffsetRect(&client, origin.x, origin.y);
    CHECK(FullscreenDetector::CoversMonitor(hwnd, client, client));
    RECT monitor = client;
    monitor.top -= 28;
    CHECK(!FullscreenDetector::CoversMonitor(hwnd, monitor, monitor)); // 外框铺满，客户区不足
    DestroyWindow(hwnd);
}
#endif

void TestEdgeReveal() {
    DockVisibility dock;
    CHECK(dock.ShouldShow(false));
    CHECK(!dock.RequestReveal());
    dock.SetOcclusion(false, true);
    CHECK(!dock.ShouldShow(false));
    CHECK(dock.RequestReveal());
    CHECK(!dock.RevealDue(0.10f, 0.12f));

    // 倒计时中切到游戏。重复触边、拖放及菜单保活都不得唤出。
    dock.SetOcclusion(true, true);
    CHECK(dock.FullscreenHidden() && !dock.Pending());
    for (int i = 0; i < 10; ++i) {
        CHECK(!dock.RequestReveal());
        CHECK(!dock.RevealDue(0.26f, 0.12f));
        CHECK(!dock.Reveal());
        CHECK(!dock.ShouldShow(true));
    }

    // 切回被遮挡的桌面时恢复智能隐藏，重新计时并允许触边。
    dock.SetOcclusion(false, true);
    CHECK(!dock.FullscreenHidden() && !dock.ShouldShow(false));
    CHECK(dock.RequestReveal());
    CHECK(!dock.RevealDue(0.05f, 0.12f));
    CHECK(dock.RevealDue(0.08f, 0.12f));
    CHECK(dock.Reveal() && dock.ShouldShow(false));
    CHECK(dock.StepCooldown(0.20f, false));
    CHECK(!dock.StepCooldown(0.15f, false));
    CHECK(!dock.ShouldShow(false));

    // 触边已生效时切回游戏，清除已唤出状态。退出后无普通遮挡。
    CHECK(dock.RequestReveal() && dock.RevealDue(0.01f, 0.0f) && dock.Reveal());
    dock.SetOcclusion(true, false);
    CHECK(!dock.Revealed() && !dock.ShouldShow(false));
    dock.SetOcclusion(false, false);
    CHECK(dock.ShouldShow(false));

    dock.BeginHideAfterLaunch();
    CHECK(dock.WantsHide() && dock.Revealed());
    dock.SetOcclusion(true, false);
    CHECK(!dock.ShouldShow(true));
    dock.SetOcclusion(false, false);
    CHECK(!dock.WantsHide() && dock.ShouldShow(false));
}

}  // namespace

int main() {
    TestMonitorCoverage();
#ifdef _WIN32
    TestWin32ClientCoverage();
#endif
    TestEdgeReveal();
    std::puts("FullscreenTests passed.");
}
