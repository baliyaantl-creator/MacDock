#include "pch.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "app/Config.h"
#include "core/Spring.h"
#include "dock/DockLayout.h"
#include "shell/AppResolver.h"
#include "shell/MediaSession.h"
#include "shell/NotificationFeed.h"
#include "shell/SystemAudio.h"
#include "shell/TrayBridge.h"
#include "stage/StageLogic.h"
#include "ui/LaunchpadWidgetLogic.h"
#include "ui/MacAppIcons.h"
#include "ui/MissionControlLayout.h"

namespace {

#define CHECK(expr)                                                                  \
    do {                                                                             \
        if (!(expr)) {                                                               \
            std::fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #expr); \
            std::exit(1);                                                            \
        }                                                                            \
    } while (0)

bool Near(float a, float b, float eps = 1e-3f) {
    return std::fabs(a - b) <= eps;
}

void TestSpringRefreshIndependence() {
    const SpringParams params = SpringParams::FromResponse(0.20f, 0.82f);

    auto simulate = [&](int hz, float totalSec) {
        Spring s{1.0f, 0.0f, 1.65f};
        const float dt = 1.0f / static_cast<float>(hz);
        const int frames = static_cast<int>(std::lround(totalSec * hz));
        for (int i = 0; i < frames; ++i) s.Step(dt, params, 0.0005f);
        return s;
    };

    const Spring s60 = simulate(60, 0.25f);
    const Spring s144 = simulate(144, 0.25f);
    const Spring s240 = simulate(240, 0.25f);
    CHECK(Near(s60.value, s240.value, 0.002f));
    CHECK(Near(s144.value, s240.value, 0.001f));

    Spring sIdle{1.0f, 0.0f, 1.65f};
    bool stillMoving = true;
    for (int i = 0; i < 600; ++i) {
        stillMoving = sIdle.Step(1.0f / 144.0f, params, 0.0005f);
        if (!stillMoving) break;
    }
    CHECK(!stillMoving);
    CHECK(Near(sIdle.value, 1.65f, 1e-4f));
    CHECK(Near(sIdle.velocity, 0.0f, 1e-4f));
}

void TestDockLayoutV31SlotsAndDrag() {
    DockConfig cfg;
    cfg.iconSize = 48.0f;
    cfg.magnification = 1.65f;
    cfg.sigmaIcons = 1.45f;
    cfg.iconSpacing = 8.0f;
    cfg.paddingX = 12.0f;
    cfg.paddingY = 7.0f;
    cfg.bottomMargin = 10.0f;

    const std::vector<DockSlotKind> kinds = {
        DockSlotKind::Launchpad, DockSlotKind::Pinned, DockSlotKind::Pinned, DockSlotKind::Pinned,
        DockSlotKind::Separator, DockSlotKind::Music,  DockSlotKind::Tray,   DockSlotKind::Power,
        DockSlotKind::Trash,
    };
    const std::vector<float> customW = {0, 0, 0, 0, 0, 212.0f, 0, 0, 0};

    const auto centers = DockLayout::ComputeRestCenters(kinds, cfg, customW);
    CHECK(centers.size() == kinds.size());

    const auto targets = DockLayout::ComputeTargetScales(kinds, centers, centers[2], true, cfg);
    CHECK(Near(targets[2], cfg.magnification));
    CHECK(Near(targets[4], 1.0f));

    std::vector<DockSlotInput> inputs(kinds.size());
    for (size_t i = 0; i < kinds.size(); ++i) {
        inputs[i].kind = kinds[i];
        inputs[i].scale = targets[i];
        inputs[i].customWidth = customW[i];
    }

    const float cw = 1600.0f;
    const float ch = 220.0f;
    const DockLayoutResult layout = DockLayout::Compute(inputs, cw, ch, cfg);
    CHECK(Near(layout.plateX + layout.plateWidth * 0.5f, cw * 0.5f));
    CHECK(Near(layout.plateY + layout.plateHeight, ch - cfg.bottomMargin));
    CHECK(layout.items[5].width >= 211.0f);

    for (size_t i = 0; i + 1 < layout.items.size(); ++i) {
        CHECK(layout.items[i + 1].x > layout.items[i].x + layout.items[i].width);
    }

    for (size_t i = 0; i < layout.items.size(); ++i) {
        const int hit = DockLayout::HitTest(layout, layout.items[i].centerX, layout.items[i].centerY);
        if (kinds[i] == DockSlotKind::Separator) CHECK(hit != static_cast<int>(i));
        else CHECK(hit == static_cast<int>(i));
    }

    CHECK(DockLayout::ComputeDragInsertSlot(layout, 0.0f, 3) == 1);
    CHECK(DockLayout::ComputeDragInsertSlot(layout, cw, 3) == 4);
}

void TestDockVerticalOrientations() {
    DockConfig cfg;
    cfg.iconSize = 48.0f;
    cfg.magnification = 1.6f;
    cfg.iconSpacing = 8.0f;
    cfg.paddingX = 12.0f;
    cfg.paddingY = 7.0f;
    cfg.bottomMargin = 10.0f;

    std::vector<DockSlotInput> inputs(4);
    inputs[0].kind = DockSlotKind::Pinned;
    inputs[1].kind = DockSlotKind::Pinned;
    inputs[1].scale = 1.5f;
    inputs[2].kind = DockSlotKind::Separator;
    inputs[3].kind = DockSlotKind::Trash;

    cfg.dockPosition = L"left";
    const DockLayoutResult leftL = DockLayout::Compute(inputs, 220.0f, 1000.0f, cfg);
    CHECK(leftL.orientation == DockOrientation::Left);
    CHECK(Near(leftL.plateX, cfg.bottomMargin));
    CHECK(leftL.items[1].x + leftL.items[1].width > leftL.items[0].x + leftL.items[0].width);
    CHECK(DockLayout::HitTest(leftL, leftL.items[1].centerX, leftL.items[1].centerY) == 1);

    cfg.dockPosition = L"right";
    const DockLayoutResult rightL = DockLayout::Compute(inputs, 220.0f, 1000.0f, cfg);
    CHECK(rightL.orientation == DockOrientation::Right);
    CHECK(Near(rightL.plateX + rightL.plateWidth, 220.0f - cfg.bottomMargin));
    CHECK(rightL.items[1].x < rightL.items[0].x);
    CHECK(DockLayout::HitTest(rightL, rightL.items[1].centerX, rightL.items[1].centerY) == 1);
}

void TestStageManagerLogic() {
    StageSelectionLogic st;
    st.SyncRunningKeys({L"app1", L"app2", L"app3", L"app4"}, L"app1");
    CHECK(st.IsActive(L"app1"));
    CHECK(!st.IsActive(L"app2"));
    CHECK(st.InactiveGroups(5).size() == 3);

    st.ActivateGroup(L"app2", false);
    CHECK(st.IsActive(L"app2"));
    CHECK(!st.IsActive(L"app1"));

    st.ActivateGroup(L"app3", true);
    CHECK(st.IsActive(L"app2"));
    CHECK(st.IsActive(L"app3"));
    CHECK(st.InactiveGroups(5).size() == 2);

    // 拖放悬停自动切换状态机：延时触发、进度曲线、防乒乓屏蔽、滑过不误触
    StageDragHoverLogic drag;
    CHECK(drag.Update(L"app2", 1000).empty());
    CHECK(Near(drag.Progress(1000), 0.0f));
    CHECK(drag.Update(L"app2", 1210).empty());
    CHECK(Near(drag.Progress(1210), 0.5f));
    // 滑过切换到另一张卡片会重置计时，不误触发原卡片
    CHECK(drag.Update(L"app3", 1300).empty());
    CHECK(Near(drag.Progress(1300), 0.0f));
    CHECK(drag.Update(L"app3", 1720) == L"app3");

    // 切换完成后，原槽位出现旧应用 app1，原地不动绝不乒乓切回
    drag.MarkSwitched(L"app1", 1720);
    CHECK(drag.Update(L"app1", 2000).empty());
    CHECK(drag.Update(L"app1", 3500).empty());
    CHECK(Near(drag.Progress(3500), 0.0f));

    // 移到另一张卡片并在冷却后可继续触发切换
    CHECK(drag.Update(L"app4", 2000).empty());  // 处于冷却期内，仅解除 app1 屏蔽但不计时
    CHECK(drag.Update(L"app4", 2400).empty());  // 冷却结束，开始计时
    CHECK(drag.Update(L"app4", 2820) == L"app4");

    // 移出卡片空白后可重新悬停被屏蔽的应用
    drag.MarkSwitched(L"app3", 2820);
    CHECK(drag.Update(L"", 3500).empty());
    CHECK(drag.Update(L"app3", 3600).empty());
    CHECK(drag.Update(L"app3", 4020) == L"app3");
}

void TestMissionControlTilingNonOverlap() {
    for (size_t count : {1u, 2u, 3u, 5u, 9u, 14u}) {
        const auto tiles = MissionControlLayout::ComputeGrid(count, 40.0f, 60.0f, 1200.0f, 700.0f, 18.0f);
        CHECK(tiles.size() == count);
        for (size_t i = 0; i < tiles.size(); ++i) {
            for (size_t j = i + 1; j < tiles.size(); ++j) {
                const bool sepX = (tiles[i].x + tiles[i].w <= tiles[j].x + 0.1f) ||
                                  (tiles[j].x + tiles[j].w <= tiles[i].x + 0.1f);
                const bool sepY = (tiles[i].y + tiles[i].h <= tiles[j].y + 0.1f) ||
                                  (tiles[j].y + tiles[j].h <= tiles[i].y + 0.1f);
                CHECK(sepX || sepY);
            }
        }
    }
}

void TestBounceAndSquashCurve() {
    const BounceSample start = DockLayout::SampleBounce(0.0f, 24.0f, 0.62f);
    CHECK(Near(start.jumpY, 0.0f));
    const BounceSample peak = DockLayout::SampleBounce(0.62f * 0.42f, 24.0f, 0.62f);
    CHECK(peak.jumpY > 23.0f);
    const BounceSample land = DockLayout::SampleBounce(0.62f * 0.92f, 24.0f, 0.62f);
    CHECK(land.scaleX > 1.05f && land.scaleY < 0.95f);
}

void TestAppResolverMatching() {
    const auto settings = AppResolver::ResolveConfigTarget(L"ms-settings:", L"设置");
    CHECK(AppResolver::Matches(
        settings, L"c:\\windows\\immersivecontrolpanel\\systemsettings.exe",
        L"windows.immersivecontrolpanel_cw5n1h2txyewy!microsoft.windows.immersivecontrolpanel"));

    const auto calc = AppResolver::ResolveConfigTarget(
        L"shell:AppsFolder\\Microsoft.WindowsCalculator_8wekyb3d8bbwe!App", L"计算器");
    CHECK(AppResolver::Matches(calc, L"", L"microsoft.windowscalculator_8wekyb3d8bbwe!app"));
    CHECK(!AppResolver::Matches(calc, L"", L"microsoft.paint_8wekyb3d8bbwe!app"));
}

void TestSyncedLyricsParser() {
    const std::wstring lrc =
        L"[00:05.50]第一句歌词\n"
        L"[00:12.00][01:02.25]副歌重复句\n"
        L"[00:20.00]最后一句\n";
    const auto lines = MediaSession::ParseLrc(lrc);
    CHECK(lines.size() == 4);
    CHECK(lines[0].text == L"第一句歌词");
    CHECK(lines[3].timeSec > 62.0);

    std::wstring cur, next;
    MediaSession::PickLyricAt(lines, 14.0, cur, next);
    CHECK(cur == L"副歌重复句");
    CHECK(next == L"最后一句");
}

void TestToastXmlParser() {
    const std::wstring xml =
        L"<toast><visual><binding template=\"ToastGeneric\">"
        L"<text>微信消息 &amp; 提醒</text>"
        L"<text>晚上 8 点一起跑步！</text>"
        L"</binding></visual></toast>";
    std::wstring title, body;
    NotificationFeed::ParseToastXml(xml, title, body);
    CHECK(title == L"微信消息 & 提醒");
    CHECK(body == L"晚上 8 点一起跑步！");
}

void TestMacAppIconsAndV31Features() {
    CHECK(MacAppIcons::Identify(L"explorer.exe", L"文件资源管理器") == MacSystemIconKind::Finder);
    CHECK(MacAppIcons::Identify(L"cmd.exe", L"终端") == MacSystemIconKind::Terminal);
    CHECK(MacAppIcons::Identify(L"notepad.exe", L"记事本") == MacSystemIconKind::Notes);
    CHECK(MacAppIcons::Identify(L"mspaint.exe", L"画图") == MacSystemIconKind::ArtStudio);
    CHECK(MacAppIcons::Identify(L"shell:AppsFolder\\Microsoft.WindowsCalculator_8wekyb3d8bbwe!App",
                                L"计算器") == MacSystemIconKind::Calculator);
    CHECK(MacAppIcons::Identify(L"ms-settings:", L"系统设置") == MacSystemIconKind::SystemSettings);
    CHECK(MacAppIcons::Identify(L"Taskmgr.exe", L"任务管理器") == MacSystemIconKind::ActivityMonitor);
    CHECK(MacAppIcons::Identify(L"C:\\Users\\Demo\\Downloads", L"下载", true) ==
          MacSystemIconKind::DownloadsFolder);
    CHECK(MacAppIcons::Identify(L"shell:RecycleBinFolder", L"废纸篓", false, true, false) ==
          MacSystemIconKind::TrashEmpty);
    CHECK(MacAppIcons::Identify(L"shell:RecycleBinFolder", L"废纸篓", false, true, true) ==
          MacSystemIconKind::TrashFull);

    // 渲染 Finder 图标，确认 WIC + Direct2D 生成有效像素
    const IconBitmap finderBmp = MacAppIcons::Render(MacSystemIconKind::Finder, 128);
    CHECK(!finderBmp.Empty());
    CHECK(finderBmp.width == 128 && finderBmp.height == 128);

    // 测试白色单色托盘模板图标转换与完整真实后台常驻应用枚举（含稳定 pinKey 与原色图标）
    const IconBitmap mono = TrayBridge::MakeMonochromeMenuIcon(finderBmp, true);
    CHECK(!mono.Empty());
    CHECK(mono.width == 128 && mono.height == 128);
    const auto bgApps = TrayBridge::EnumerateBackgroundApps(64);
    for (const auto& a : bgApps) {
        CHECK(!a.pinKey.empty());
        CHECK(!a.name.empty());
    }
    std::printf("Detected %zu live background tray apps.\n", bgApps.size());

    // 测试 v3.2 右侧模块区间拖拽插槽计算
    {
        DockConfig cfg;
        std::vector<DockSlotInput> inputs(7);
        inputs[0].kind = DockSlotKind::Launchpad;
        inputs[1].kind = DockSlotKind::Pinned;
        inputs[2].kind = DockSlotKind::Separator;
        inputs[3].kind = DockSlotKind::Music;
        inputs[3].customWidth = 212.0f;
        inputs[4].kind = DockSlotKind::Stack;
        inputs[5].kind = DockSlotKind::Tray;
        inputs[6].kind = DockSlotKind::Trash;
        const auto layout = DockLayout::Compute(inputs, 1920.0f, 220.0f, cfg);
        const int slotStart = DockLayout::ComputeDragInsertSlotInRange(layout, layout.items[3].centerX - 60.0f, 3, 7);
        const int slotEnd = DockLayout::ComputeDragInsertSlotInRange(layout, layout.items[6].centerX + 60.0f, 3, 7);
        CHECK(slotStart == 3);
        CHECK(slotEnd == 7);
    }

    // 测试电池预计充满时间文案格式化
    BatteryInfo bat{};
    bat.hasBattery = true;
    bat.charging = true;
    bat.acConnected = true;
    bat.percent = 68;
    bat.minutesToFull = 75;
    const std::wstring summary = SystemAudio::FormatBatteryTimeSummary(bat);
    CHECK(summary.find(L"预计充满") != std::wstring::npos);

    // 测试扩充后的 9 款默认桌面小组件（新增桌面启动台）
    const auto defWidgets = DockConfig::DefaultWidgets();
    CHECK(defWidgets.size() == 9);
    CHECK(defWidgets.back().type == L"launchpad");
    CHECK(!defWidgets.back().collapsed);

    // 测试桌面启动台抽屉折叠几何、无重叠布局、动画插值与透明度保底
    {
        const auto expNoPage = LaunchpadWidgetLogic::ComputeHeaderLayout(false, false);
        const auto expPaged = LaunchpadWidgetLogic::ComputeHeaderLayout(false, true);
        const auto col = LaunchpadWidgetLogic::ComputeHeaderLayout(true, true);
        CHECK(expNoPage.prevRect.Empty() && expNoPage.nextRect.Empty());
        CHECK(!expPaged.prevRect.Empty() && !expPaged.nextRect.Empty());
        CHECK(expPaged.titleRect.x + expPaged.titleRect.w < expPaged.countRect.x);
        CHECK(expPaged.countRect.x + expPaged.countRect.w < expPaged.prevRect.x);
        CHECK(expPaged.prevRect.x + expPaged.prevRect.w < expPaged.nextRect.x);
        CHECK(expPaged.nextRect.x + expPaged.nextRect.w < expPaged.toggleRect.x);
        CHECK(expPaged.toggleRect.x + expPaged.toggleRect.w <= LaunchpadWidgetLogic::kWidthDip);

        CHECK(col.prevRect.Empty() && col.nextRect.Empty());
        CHECK(col.countRect.x + col.countRect.w < col.expandHitMinX);
        CHECK(col.expandHitMinX <= col.toggleRect.x);
        CHECK(col.toggleRect.x + col.toggleRect.w <= LaunchpadWidgetLogic::kWidthDip);

        CHECK(Near(LaunchpadWidgetLogic::LerpHeight(384.0f, 46.0f, 0.0f), 384.0f));
        CHECK(Near(LaunchpadWidgetLogic::LerpHeight(384.0f, 46.0f, 1.0f), 46.0f));
        CHECK(LaunchpadWidgetLogic::LerpHeight(384.0f, 46.0f, 0.5f) < 120.0f);
        CHECK(Near(LaunchpadWidgetLogic::CornerRadiusForHeight(46.0f), 22.0f));
        CHECK(Near(LaunchpadWidgetLogic::CornerRadiusForHeight(384.0f), 24.0f));

        CHECK(Near(LaunchpadWidgetLogic::EffectivePlateOpacity(0.0f, false), 0.0f));
        CHECK(LaunchpadWidgetLogic::EffectivePlateOpacity(0.0f, true) >= 0.14f);
        CHECK(Near(LaunchpadWidgetLogic::EffectiveShellOpacity(0.0f, false), 0.0f));
        CHECK(LaunchpadWidgetLogic::EffectiveShellOpacity(0.0f, true) >= 0.35f);
        CHECK(Near(LaunchpadWidgetLogic::EffectivePlateOpacity(0.65f, true), 0.65f));

        // 实时设置必须在配置对象被替换前识别透明度变化，否则更新分支永远不会执行。
        CHECK(!LaunchpadWidgetLogic::OpacityChanged(0.50f, 0.5005f));
        CHECK(LaunchpadWidgetLogic::OpacityChanged(0.50f, 0.65f));
    }
}

}  // namespace

int main() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    TestSpringRefreshIndependence();
    TestDockLayoutV31SlotsAndDrag();
    TestDockVerticalOrientations();
    TestStageManagerLogic();
    TestMissionControlTilingNonOverlap();
    TestBounceAndSquashCurve();
    TestAppResolverMatching();
    TestSyncedLyricsParser();
    TestToastXmlParser();
    TestMacAppIconsAndV31Features();
    if (SUCCEEDED(hr)) CoUninitialize();
    std::printf("All v3.2 LayoutTests passed.\n");
    return 0;
}
