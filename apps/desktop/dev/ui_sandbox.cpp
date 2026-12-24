/**
 * @file ui_sandbox.cpp
 * @brief 离屏 UI 截图沙盒(设计验收/视觉回归工具)
 *
 * QT_QPA_PLATFORM=offscreen 下按主窗布局组装真实组件(TopBar/SideBar/
 * 各页面/StatusBar),注入演示任务数据,亮/暗两主题各截一轮 png。
 * 供无 Qt6/无显示环境的机器验收设计效果,也可挂 CI 出视觉快照。
 *
 * 与真实 MainWindow 的差异:不构造 DownloadService(引擎/网络零副作用),
 * 窗口不是 frameless(截图不需要拖动/缩放);组件、布局参数、样式表
 * 与生产完全一致。
 *
 * 用法:
 *   falcon-ui-sandbox [输出目录]                 全矩阵截图(默认 ./ui_shots)
 *   falcon-ui-sandbox --prototype [output_dir]  Main view screenshots (dark, 1120x720):
 *     warm-console-dark.png  = Current production warm-console dark theme
 *     cold-utility-dark.png  = 冷峻工具感变体(对标 Motrix:更深中性底/
 *                              高对比文字/克制 accent)——token 值仅在本次
 *                              沙盒会话内替换(QSS hex 替换 + QPalette 重建),
 *                              生产 theme_tokens/QSS 零改动
 *   falcon-ui-sandbox --redesign [输出目录]      重设计提案全集(todo UI-RD-001):
 *     三方向(warm 迭代 / cold 迭代 / graphite emerald 自由向)× 亮暗 ×
 *     14 功能面 = 84 张(1200 宽);token 仅在沙盒会话内替换,生产零改动
 *   falcon-ui-sandbox --speed-float [输出目录]   悬浮速度窗走查:
 *     亮暗双主题 × 速度三档(0 / 2MB/s / 15MB/s);mid/fast 档喂任务预览
 *     (标题省略 + 暂停/继续钮 + 进度行),idle 档验证无任务占位
 *   falcon-ui-sandbox --preview [输出目录]       文件预览区走查(todo
 *     CI-UI-SANDBOX-001):FilePreviewWidget 四分派类(image/text/video/
 *     pdf)亮暗双主题各截一张;样例当场生成在输出目录,视频样例需 PATH
 *     上有 ffmpeg(无则截缺失文件的静默降级形态,不伪造帧)
 *   falcon-ui-sandbox --cloud-config [输出目录]  Capture the cloud storage
 *     configuration form at the prototype viewport.
 *   falcon-ui-sandbox --cloud-saved-preview [output_dir] Capture saved cloud
 *     connection cards at the prototype viewport using isolated settings.
 *   falcon-ui-sandbox --discovery-engines [output_dir] Capture the expanded
 *     engine section (resource discovery) in both themes at 1120 wide.
 *
 * @author Falcon Team
 * @date 2026-09-17
 */

#include <QApplication>
#include <QFont>
#include "utils/ui_fonts.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLibraryInfo>
#include <QMenu>
#include <QPalette>
#include <QProcess>
#include <QPushButton>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QSettings>
#include <QPlainTextEdit>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVector>
#include <cstdio>
#include <cstring>

#include "dialogs/add_download_dialog.hpp"
#include "dialogs/file_preview.hpp"
#include "dialogs/flow_dialogs.hpp"
#include "navigation/sidebar.hpp"
#include "pages/cloud_page.hpp"
#include "pages/device_pages.hpp"
#include "pages/social_pages.hpp"
#include "pages/discovery_page.hpp"
#include "pages/download_page.hpp"
#include "pages/upload_page.hpp"
#include "pages/library_page.hpp"
#include "pages/communication_pages.hpp"
#include "pages/download_stats_page.hpp"
#include <QTemporaryDir>
#include "pages/settings_page.hpp"
#include "pages/trash_page.hpp"
#include "services/local_store.hpp"
#include "services/storage_service.hpp"
#include <falcon/task_files/trash_store.hpp>
#include "utils/theme_manager.hpp"
#include "widgets/speed_float_widget.hpp"
#include "widgets/status_bar.hpp"
#include "widgets/top_bar.hpp"
#include "widgets/tray_menu.hpp"
#include "widgets/tray_status.hpp"

#include <rpc/rpc_snapshots.hpp>

#include <ctime>
#include <string>
#include <vector>

// Falcon 组件类均在 falcon::desktop 命名空间
using namespace falcon::desktop;

namespace {

using falcon::daemon::rpc::TaskSnapshot;

std::vector<TaskSnapshot> demo_tasks()
{
    auto make = [](falcon::TaskId id, const char* url, falcon::TaskStatus status,
                   double progress, std::uint64_t total, std::uint64_t speed,
                   const char* error = "") {
        TaskSnapshot snapshot;
        snapshot.id = id;
        snapshot.url = url;
        const std::string path(url);
        snapshot.output_path = "/home/user/Downloads/" +
                               path.substr(path.find_last_of('/') + 1);
        snapshot.status = status;
        snapshot.progress = progress;
        snapshot.total_bytes = total;
        snapshot.downloaded_bytes = static_cast<std::uint64_t>(total * progress);
        snapshot.speed = speed;
        snapshot.error_message = error;
        if (status == falcon::TaskStatus::Completed) {
            // 完成时刻演示值（固定 epoch，截图可复现）：驱动「完成时间」列
            // 展示 MM-dd HH:mm 短格式（旧记录无 completedAt=空单元格）
            snapshot.completed_at =
                1796600000ULL - static_cast<std::uint64_t>(id) * 43200ULL;
        }
        return snapshot;
    };

    auto make_seeding = [&make](falcon::TaskId id, const char* url,
                                std::uint64_t uploaded, double seconds,
                                bool active) {
        // 做种任务:BT 完成后进入做种阶段(Completed + seed 扩展字段);
        // uploaded/total 直接决定 ratio 展示
        auto snapshot = make(id, url, falcon::TaskStatus::Completed, 1.0,
                             4296000000ULL, 0);
        snapshot.seed_uploaded_bytes = uploaded;
        snapshot.seed_downloaded_bytes = 4296000000ULL;
        snapshot.seed_total_size = 4296000000ULL;
        snapshot.seeded_seconds = seconds;
        snapshot.seeding_active = active;
        return snapshot;
    };

    return {
        make(1, "https://cdn.example.com/media/ubuntu-24.04.3-desktop-amd64.iso",
             falcon::TaskStatus::Downloading, 0.57, 6120000000ULL, 11250000),
        make(2, "https://mirror.example.org/pub/fedora-workstation-live.x86_64.iso",
             falcon::TaskStatus::Downloading, 0.35, 2940000000ULL, 4120000),
        make(3, "https://files.example.net/archives/source-code.tar.gz",
             falcon::TaskStatus::Paused, 0.68, 486000000ULL, 0),
        make(4, "https://dl.example.com/tools/asset-pack-final.zip",
             falcon::TaskStatus::Completed, 1.0, 1240000000ULL, 0),
        make(5, "https://cdn.example.com/videos/season-01.m3u8",
             falcon::TaskStatus::Failed, 0.12, 780000000ULL, 0,
             "HTTP 404 Not Found"),
        // 做种中:ratio 1.20 / 已做种 2时15分
        make_seeding(6, "https://tracker.example.org/torrents/falcon-live-dvd.iso",
                     5155200000ULL, 8100.0, true),
        // 达标已停止:ratio 1.00 / 做种 60 分
        make_seeding(7, "https://tracker.example.org/torrents/podcast-pack.zip",
                     4296000000ULL, 3600.0, false),
    };
}

struct Shell {
    QWidget* root = nullptr;
    QStackedWidget* stack = nullptr;
    DownloadPage* download = nullptr;
    CloudPage* cloud = nullptr;
    TrashPage* trash = nullptr;
};

/// 回收站演示条目（与 MainWindow 实际删除路径写入的记录同构）
std::vector<falcon::TrashEntry> demo_trash_entries()
{
    const std::int64_t now = std::time(nullptr);
    auto entry = [&now](std::uint64_t id, const char* name, std::uint64_t bytes,
                        const char* status, bool in_trash,
                        std::int64_t age_seconds) {
        falcon::TrashEntry e;
        e.id = id;
        e.url = std::string("https://cdn.example.com/media/") + name;
        e.output_path = std::string("/home/user/Downloads/") + name;
        e.file_name = name;
        e.total_bytes = bytes;
        e.status = status;
        e.file_in_trash = in_trash;
        if (in_trash) {
            e.trash_file_path = "/home/user/Downloads/.falcon-trash/"
                                + std::to_string(id) + "_" + name;
        }
        e.deleted_at = now - age_seconds;
        return e;
    };
    return {
        entry(12, "ubuntu-24.04.3-desktop-amd64.iso", 5700000000ULL,
              "completed", true, 3600 * 5),
        entry(9, "project-archive.zip", 4296000000ULL, "completed", true,
              3600 * 49),
        entry(5, "suspended-transfer.bin", 730000000ULL, "cancelled", false,
              3600 * 26),
    };
}

// ---------------------------------------------------------------------------
// 设计原型 B「cold utility」:冷峻工具感暗色变体(对标 Motrix)
//
// 机制:token 值仅在本次沙盒会话内替换——对 ThemeManager 的暗色 QSS 文本
// 做 hex 热冷映射 + checkbox qrc 路径换到 cold 家族变体,再按冷 token
// 重建 QPalette。生产 theme_tokens.hpp / fluent_dark.qss 零改动。
//
// 色板(WCAG AA 实算):window #131519 / card #1b1e24 / text #f5f7fa(17.0:1,
// 高于 warm 的 15.3)/ secondary #98a0ab(6.9:1)/ accent #5b9df5(6.6:1,
// 上文字 #0d1a2b 6.3:1)/ divider #2b3038;danger 语义色两版不变。
//
// 已知边界:图标着色经 icon_utils 的 tokens_for() 解析(生产值),Text 角色
// 暖白 #f2ede8 与冷白 #f5f7fa 在 16px 单色图标上不可辨;Accent 角色图标
// 仅云盘连接钮一处(主视图不出现)——原型对比不受影响。
// ---------------------------------------------------------------------------

/// 暗色 QSS 全部可变 hex 的 热→冷 映射(danger 除外)
struct ColdHexMap {
    const char* warm;
    const char* cold;
    const char* note;
};
const ColdHexMap kColdHexMap[] = {
    {"#16120f", "#131519", "window"},
    {"#221c16", "#1b1e24", "card"},
    {"#3a322a", "#2b3038", "divider"},
    {"#f7f2ec", "#f5f7fa", "text"},
    {"#bcb2a6", "#98a0ab", "text_secondary"},
    {"#756c62", "#5a6169", "text_disabled"},
    {"#2d2620", "#22262d", "控件底(按钮/输入)"},
    {"#4e453c", "#363c45", "控件描边"},
    {"#362e26", "#262b33", "分段钮 checked 底"},
    {"#5a4f44", "#3d444e", "卡片 hover 描边"},
    {"#ffa07a", "#5b9df5", "accent"},
    {"#ffb28c", "#7ab1f8", "accent hover"},
    {"#e0875e", "#4585e0", "accent pressed"},
    {"#27140a", "#0d1a2b", "accent 上文字"},
};

/// QPalette 角色映射镜像 theme_manager.cpp 的 palette_for(token 冷值)
QPalette cold_palette()
{
    QPalette pal;
    const QColor window(0x13, 0x15, 0x19);
    const QColor card(0x1b, 0x1e, 0x24);
    const QColor text(0xf5, 0xf7, 0xfa);
    const QColor text_secondary(0x98, 0xa0, 0xab);
    const QColor text_disabled(0x5a, 0x61, 0x69);
    const QColor accent(0x5b, 0x9d, 0xf5);
    const QColor accent_text(0x0d, 0x1a, 0x2b);
    const QColor divider(0x2b, 0x30, 0x38);
    pal.setColor(QPalette::Window, window);
    pal.setColor(QPalette::WindowText, text);
    pal.setColor(QPalette::Base, card);
    pal.setColor(QPalette::AlternateBase, window);
    pal.setColor(QPalette::Text, text);
    pal.setColor(QPalette::PlaceholderText, text_disabled);
    pal.setColor(QPalette::Button, card);
    pal.setColor(QPalette::ButtonText, text);
    pal.setColor(QPalette::BrightText, text);
    pal.setColor(QPalette::Highlight, accent);
    pal.setColor(QPalette::HighlightedText, accent_text);
    pal.setColor(QPalette::Link, accent);
    pal.setColor(QPalette::ToolTipBase, card);
    pal.setColor(QPalette::ToolTipText, text);
    pal.setColor(QPalette::Light, card);
    pal.setColor(QPalette::Midlight, divider);
    pal.setColor(QPalette::Mid, divider);
    pal.setColor(QPalette::Dark, divider);
    pal.setColor(QPalette::Disabled, QPalette::Window, window);
    pal.setColor(QPalette::Disabled, QPalette::WindowText, text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::Text, text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::Base, window);
    return pal;
}

/// 会话内应用冷色变体:暗色 QSS hex 替换 + checkbox qrc 路径替换
void apply_cold_dark_theme(const QString& dark_qss)
{
    QString qss = dark_qss;
    for (const auto& m : kColdHexMap) {
        qss.replace(QString::fromLatin1(m.warm), QString::fromLatin1(m.cold));
    }
    // checkbox 走 qrc 家族变体(QSS url() 引用)——渲染产物是 warm-dark 路径,
    // 整路径换成 cold-dark 变体即可(B23 后 checkbox 已非 base64 内嵌,hex
    // 替换够不到 SVG 色值;家族变体是独立 SVG 文件,无需 hex 换)
    qss.replace(QStringLiteral(":/icons/checkbox-checked-warm-dark.svg"),
                QStringLiteral(":/icons/checkbox-checked-cold-dark.svg"));
    qss.replace(QStringLiteral(":/icons/checkbox-unchecked-warm-dark.svg"),
                QStringLiteral(":/icons/checkbox-unchecked-cold-dark.svg"));
    qApp->setStyleSheet(qss);
    qApp->setPalette(cold_palette());
}

// ---------------------------------------------------------------------------
// --redesign 模式(todo UI-RD-001,2026-11):重设计提案三方向全集
//
// 与上方 --prototype 单变体的差异:三方向 × 亮暗双主题 × 14 功能面。
// checkbox 随 B23 迁到 qrc 图标、又经 theme_tokens 家族化(12 枚预生成
// SVG 变体),两模式统一为 QSS url() 路径整串切换(prototype 换
// warm→cold;redesign 按方向 slug 换)——生产 icons 是唯一 SVG 源,
// 沙盒不再写会话变体文件。
// 生产 theme_tokens.hpp / 双 QSS / qrc 零改动。
//
// 三方向(色值全部经 WCAG 实算,对比脚本 /tmp/wcag_check.py 口径):
//   A warm console II(迭代):暖中性精修——暗部加深一档、文字对比再抬升
//     (dark text 16.73:1 / accent 于 window 9.37:1),accent 鲑橙家族原样
//     保留(品牌锚点不动);light 暖白微调(text 14.49:1 / accent 4.76:1)。
//   B cold utility II(迭代):冷峻工具感——dark 沿既有原型 B 色板(对标
//     Motrix 的更深中性底 + 克制蓝 accent),补齐全新冷色 light 面
//     (text 14.29:1 / accent #2f6fd0 4.50:1,达标 AA)。
//   C graphite emerald(自由向):近黑石墨中性 + 祖母绿强调,自成一体
//     的 token 体系(非 Motrix/Fluent 复刻;dark accent 于 window 9.78:1)。
//
// 已知边界(如实披露,与 --prototype 同族):① falcon logo SVG 烧入品牌
// 鲑橙 #ffa07a,不随 token(品牌锚点,冷/绿方向保留);② 图标着色经
// icon_utils tokens_for() 取生产值,方向色差不进入单色图标(修复需改
// 生产代码,超出原型铁律);③ rgba 叠加色(alpha 混合)不映射;④ 生产
// unchecked-light 环色 #a29a92 与 disabled 文字 token #a8a29e 是两个值,
// 环色单独映射(方向变体取环色行的映射值)。
// ---------------------------------------------------------------------------

/// QSS 可变 hex 的 热→方向 映射(未命中回落热值——accent 不动的方向零条目)
struct RedesignHexMap {
    const char* warm;
    const char* variant;
    const char* note;
};

// A「warm console II」暗色(danger/accent 家族不变,不进表)
const RedesignHexMap kWarmIiDark[] = {
    {"#1b1714", "#16120f", "window"},
    {"#262019", "#221c16", "card"},
    {"#37302a", "#3a322a", "divider"},
    {"#f2ede8", "#f7f2ec", "text"},
    {"#b5aca3", "#bcb2a6", "text_secondary"},
    {"#6e665e", "#756c62", "text_disabled"},
    {"#312a24", "#2d2620", "控件底(按钮/输入)"},
    {"#4a423a", "#4e453c", "控件描边"},
    {"#3a322b", "#362e26", "分段钮 checked 底"},
    {"#554b41", "#5a4f44", "卡片 hover 描边"},
};
// A「warm console II」亮色(#ffffff 双角色 card/accent_text 均不动)
const RedesignHexMap kWarmIiLight[] = {
    {"#f6f4f1", "#f7f5f2", "window"},
    {"#292524", "#262220", "text"},
    {"#57534e", "#524d47", "text_secondary"},
    {"#a8a29e", "#aaa39c", "text_disabled"},
    {"#a29a92", "#aba49b", "checkbox 描边环"},
    {"#e7e5e4", "#e4e1dc", "divider"},
    {"#dcd7d1", "#d8d3cb", "边框/分隔强"},
    {"#f5f2ee", "#f4f1ec", "hover 底"},
    {"#edeae5", "#eae6df", "控件底"},
    {"#e8e3dd", "#e7e1d9", "primaryButton disabled 底"},
    {"#cac2b9", "#c5bdb2", "卡片 hover 描边"},
};
// B「cold utility II」暗色(与 --prototype 的 kColdHexMap 同值,含 accent 族)
const RedesignHexMap kColdIiDark[] = {
    {"#1b1714", "#131519", "window"},
    {"#262019", "#1b1e24", "card"},
    {"#37302a", "#2b3038", "divider"},
    {"#f2ede8", "#f5f7fa", "text"},
    {"#b5aca3", "#98a0ab", "text_secondary"},
    {"#6e665e", "#5a6169", "text_disabled"},
    {"#312a24", "#22262d", "控件底(按钮/输入)"},
    {"#4a423a", "#363c45", "控件描边"},
    {"#3a322b", "#262b33", "分段钮 checked 底"},
    {"#554b41", "#3d444e", "卡片 hover 描边"},
    {"#ffa07a", "#5b9df5", "accent"},
    {"#ffb28c", "#7ab1f8", "accent hover"},
    {"#e0875e", "#4585e0", "accent pressed"},
    {"#27140a", "#0d1a2b", "accent 上文字"},
};
// B「cold utility II」亮色(全新冷色面;#ffffff 不动)
const RedesignHexMap kColdIiLight[] = {
    {"#f6f4f1", "#f4f6f8", "window"},
    {"#292524", "#1e252c", "text"},
    {"#57534e", "#5c6672", "text_secondary"},
    {"#a8a29e", "#a2abb5", "text_disabled"},
    {"#a29a92", "#a3acb6", "checkbox 描边环"},
    {"#c2410c", "#2f6fd0", "accent"},
    {"#9a3412", "#275cb3", "accent hover"},
    {"#7c2d12", "#1f4c96", "accent pressed"},
    {"#e7e5e4", "#dee3e8", "divider"},
    {"#dcd7d1", "#d2d9e0", "边框/分隔强"},
    {"#f5f2ee", "#eef1f4", "hover 底"},
    {"#edeae5", "#e3e8ed", "控件底"},
    {"#e8e3dd", "#e1e8f0", "primaryButton disabled 底"},
    {"#cac2b9", "#c5ccd4", "卡片 hover 描边"},
};
// C「graphite emerald」暗色(近黑石墨 + 祖母绿)
const RedesignHexMap kGraphiteDark[] = {
    {"#1b1714", "#0f1214", "window"},
    {"#262019", "#161b1e", "card"},
    {"#37302a", "#262d31", "divider"},
    {"#f2ede8", "#eef2f0", "text"},
    {"#b5aca3", "#9ba5a2", "text_secondary"},
    {"#6e665e", "#5d6663", "text_disabled"},
    {"#312a24", "#1d2326", "控件底(按钮/输入)"},
    {"#4a423a", "#333c40", "控件描边"},
    {"#3a322b", "#222a2d", "分段钮 checked 底"},
    {"#554b41", "#3b4449", "卡片 hover 描边"},
    {"#ffa07a", "#34d399", "accent"},
    {"#ffb28c", "#5fe0ae", "accent hover"},
    {"#e0875e", "#1fb07e", "accent pressed"},
    {"#27140a", "#052017", "accent 上文字"},
};
// C「graphite emerald」亮色(冷灰绿白面;#ffffff 不动)
const RedesignHexMap kGraphiteLight[] = {
    {"#f6f4f1", "#f4f7f5", "window"},
    {"#292524", "#1b231f", "text"},
    {"#57534e", "#55605b", "text_secondary"},
    {"#a8a29e", "#a1aaa6", "text_disabled"},
    {"#a29a92", "#a3aca8", "checkbox 描边环"},
    {"#c2410c", "#0b7d59", "accent"},
    {"#9a3412", "#096649", "accent hover"},
    {"#7c2d12", "#064f39", "accent pressed"},
    {"#e7e5e4", "#e0e6e3", "divider"},
    {"#dcd7d1", "#d3ddd8", "边框/分隔强"},
    {"#f5f2ee", "#eef2f0", "hover 底"},
    {"#edeae5", "#e2e9e5", "控件底"},
    {"#e8e3dd", "#dcebe3", "primaryButton disabled 底"},
    {"#cac2b9", "#c2cdc7", "卡片 hover 描边"},
};

struct RedesignDirection {
    const char* slug;       // 输出文件名前缀
    const char* title;      // 提案名(日志用)
    const RedesignHexMap* dark_map;
    std::size_t dark_n;
    const RedesignHexMap* light_map;
    std::size_t light_n;
};
const RedesignDirection kRedesignDirections[] = {
    {"warm", "A warm console II",
     kWarmIiDark, sizeof(kWarmIiDark) / sizeof(kWarmIiDark[0]),
     kWarmIiLight, sizeof(kWarmIiLight) / sizeof(kWarmIiLight[0])},
    {"cold", "B cold utility II",
     kColdIiDark, sizeof(kColdIiDark) / sizeof(kColdIiDark[0]),
     kColdIiLight, sizeof(kColdIiLight) / sizeof(kColdIiLight[0])},
    {"graphite", "C graphite emerald",
     kGraphiteDark, sizeof(kGraphiteDark) / sizeof(kGraphiteDark[0]),
     kGraphiteLight, sizeof(kGraphiteLight) / sizeof(kGraphiteLight[0])},
};

/// 热 hex → 方向 hex;未命中回落热值(accent 不动的方向零条目即零替换)
QString hex_mapped(const RedesignHexMap* map, std::size_t n, const char* warm)
{
    for (std::size_t i = 0; i < n; ++i) {
        if (std::strcmp(map[i].warm, warm) == 0) {
            return QString::fromLatin1(map[i].variant);
        }
    }
    return QString::fromLatin1(warm);
}

/// 方向 QPalette(锚点镜像 theme_manager palette_for,色值经方向映射)
QPalette direction_palette(const RedesignHexMap* map, std::size_t n, bool dark)
{
    const char* window_hex = dark ? "#1b1714" : "#f6f4f1";
    const char* card_hex = dark ? "#262019" : "#ffffff";
    const char* text_hex = dark ? "#f2ede8" : "#292524";
    const char* secondary_hex = dark ? "#b5aca3" : "#57534e";
    const char* disabled_hex = dark ? "#6e665e" : "#a8a29e";
    const char* accent_hex = dark ? "#ffa07a" : "#c2410c";
    const char* accent_text_hex = dark ? "#27140a" : "#ffffff";
    const char* divider_hex = dark ? "#37302a" : "#e7e5e4";
    auto to_color = [&](const char* hex) {
        return QColor(hex_mapped(map, n, hex));
    };
    const QColor window = to_color(window_hex);
    const QColor card = to_color(card_hex);
    const QColor text = to_color(text_hex);
    const QColor text_secondary = to_color(secondary_hex);
    const QColor text_disabled = to_color(disabled_hex);
    const QColor accent = to_color(accent_hex);
    const QColor accent_text = to_color(accent_text_hex);
    const QColor divider = to_color(divider_hex);
    QPalette pal;
    pal.setColor(QPalette::Window, window);
    pal.setColor(QPalette::WindowText, text);
    pal.setColor(QPalette::Base, card);
    pal.setColor(QPalette::AlternateBase, window);
    pal.setColor(QPalette::Text, text);
    pal.setColor(QPalette::PlaceholderText, text_secondary);
    pal.setColor(QPalette::Button, card);
    pal.setColor(QPalette::ButtonText, text);
    pal.setColor(QPalette::BrightText, text);
    pal.setColor(QPalette::Highlight, accent);
    pal.setColor(QPalette::HighlightedText, accent_text);
    pal.setColor(QPalette::Link, accent);
    pal.setColor(QPalette::ToolTipBase, card);
    pal.setColor(QPalette::ToolTipText, text);
    pal.setColor(QPalette::Light, card);
    pal.setColor(QPalette::Midlight, divider);
    pal.setColor(QPalette::Mid, divider);
    pal.setColor(QPalette::Dark, divider);
    pal.setColor(QPalette::Disabled, QPalette::Window, window);
    pal.setColor(QPalette::Disabled, QPalette::WindowText, text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::Text, text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::Base, window);
    return pal;
}

/// 会话内应用方向变体:QSS hex 映射 + checkbox qrc 路径家族切换
void apply_direction_theme(const QString& qss_in, const RedesignHexMap* map,
                           std::size_t n, bool dark, const char* family_key)
{
    QString qss = qss_in;
    for (std::size_t i = 0; i < n; ++i) {
        qss.replace(QString::fromLatin1(map[i].warm),
                    QString::fromLatin1(map[i].variant));
    }
    // B23 起 checkbox 走 qrc 图标,theme_manager 按家族×主题把 {{checkbox_*}}
    // 填成 :/icons/checkbox-*-<family>-<theme>.svg;沙盒以默认 Warm 家族渲
    // 染,整路径替换到方向家族即可(warm 方向恒 no-op;家族变体是预生成
    // SVG,几何同形、色值取方向 token,无需再写会话文件)
    const QString theme_key =
        dark ? QStringLiteral("dark") : QStringLiteral("light");
    qss.replace(
        QStringLiteral(":/icons/checkbox-checked-warm-%1.svg").arg(theme_key),
        QStringLiteral(":/icons/checkbox-checked-%1-%2.svg")
            .arg(QLatin1String(family_key), theme_key));
    qss.replace(
        QStringLiteral(":/icons/checkbox-unchecked-warm-%1.svg").arg(theme_key),
        QStringLiteral(":/icons/checkbox-unchecked-%1-%2.svg")
            .arg(QLatin1String(family_key), theme_key));
    qApp->setStyleSheet(qss);
}

Shell build_shell()
{
    auto* central = new QWidget;
    central->setObjectName("centralWidget");
    auto* root_layout = new QVBoxLayout(central);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);

    // 布局与 MainWindow::setup_ui 保持一致:顶栏 + (侧栏|内容) + 状态栏
    auto* top_bar = new TopBar;
    root_layout->addWidget(top_bar);

    auto* body = new QHBoxLayout;
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    auto* side_bar = new SideBar;
    top_bar->set_sidebar_width(side_bar->width());
    body->addWidget(side_bar);

    auto* stack = new QStackedWidget;
    // Hidden pages must not resize the requested screenshot viewport.
    stack->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    auto* download = new DownloadPage;
    auto* cloud = new CloudPage;
    auto* discovery = new DiscoveryPage;
    auto* trash = new TrashPage;
    auto* settings = new SettingsPage;
    stack->addWidget(download);   // 0
    stack->addWidget(cloud);      // 1
    stack->addWidget(discovery);  // 2
    stack->addWidget(trash);      // 3
    stack->addWidget(settings);   // 4
    body->addWidget(stack, 1);
    root_layout->addLayout(body, 1);

    auto* status_bar = new StatusBar;
    root_layout->addWidget(status_bar);

    // 侧栏接线(照 main_window 的真实语义):下载 tab 各自带视图模式
    QObject::connect(side_bar, &SideBar::downloadingTabClicked, stack, [stack, download] {
        stack->setCurrentIndex(0);
        download->set_view_mode(DownloadViewMode::Downloading);
    });
    QObject::connect(side_bar, &SideBar::completedTabClicked, stack, [stack, download] {
        stack->setCurrentIndex(0);
        download->set_view_mode(DownloadViewMode::Completed);
    });
    QObject::connect(side_bar, &SideBar::cloudClicked,
                     stack, [stack] { stack->setCurrentIndex(1); });
    QObject::connect(side_bar, &SideBar::discoveryClicked,
                     stack, [stack] { stack->setCurrentIndex(2); });
    QObject::connect(side_bar, &SideBar::trashClicked,
                     stack, [stack] { stack->setCurrentIndex(3); });
    QObject::connect(side_bar, &SideBar::settingsClicked,
                     stack, [stack] { stack->setCurrentIndex(4); });

    Shell shell;
    shell.root = central;
    shell.stack = stack;
    shell.download = download;
    shell.cloud = cloud;
    shell.trash = trash;
    return shell;
}

} // namespace

int main(int argc, char** argv)
{
    // 必须先于 QApplication;无显示环境下纯软件渲染。Qt 的开发构建会优先
    // 从可执行文件旁的 platforms/ 加载插件；CMake 不会把 qoffscreen 插件
    // 自动复制到该目录（通常只有 qwindowsd.dll），导致 offscreen 初始化
    // 失败。默认明确指向当前 Qt 安装的插件目录，尊重调用者显式覆盖。
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM_PLUGIN_PATH")) {
        const QString plugin_path =
            QDir(QLibraryInfo::path(QLibraryInfo::PluginsPath))
                .filePath(QStringLiteral("platforms"));
        qputenv("QT_QPA_PLATFORM_PLUGIN_PATH", plugin_path.toLocal8Bit());
    }
    // 尊重调用者覆盖：Qt 安装未附带 qoffscreen 时（仅 qwindows），可用
    // QT_QPA_PLATFORM=windows 在真机桌面上截图。
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);

    // Match the production app's bundled font setup so offscreen captures
    // render Chinese text with the same glyphs as the actual desktop UI.
    falcon::desktop::install_ui_fonts(app);

    // --prototype <目录>:主视图设计原型两版;否则全矩阵截图
    bool prototype_mode = false;
    bool redesign_mode = false;
    bool speed_float_mode = false;
    bool preview_mode = false;
    bool cloud_config_mode = false;
    bool cloud_saved_preview_mode = false;
    bool discovery_engines_mode = false;
    bool nas_nodes_mode = false;
    bool nas_web_mode = false;
    bool task_detail_mode = false;
    bool add_task_mode = false;
    bool add_node_mode = false;
    bool tray_windows_mode = false;
    bool pair_flow_mode = false;
    bool login_flow_mode = false;
    bool ctx_menus_mode = false;
    bool airdrop_mode = false;
    bool cross_device_mode = false;
    bool friends_mode = false;
    bool account_mode = false;
    bool share_groups_mode = false;
    bool share_records_mode = false;
    QString out_dir = QStringLiteral("ui_shots");
    const bool ui_next_mode = argc > 1 && qstrcmp(argv[1], "--ui-next") == 0;
    if (ui_next_mode) {
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2]) : QStringLiteral("ui_next_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--prototype") == 0) {
        prototype_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_prototypes");
    } else if (argc > 1 && qstrcmp(argv[1], "--redesign") == 0) {
        redesign_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_redesign");
    } else if (argc > 1 && qstrcmp(argv[1], "--speed-float") == 0) {
        speed_float_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("speed_float_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--preview") == 0) {
        preview_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_preview_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--cloud-config") == 0) {
        cloud_config_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_cloud_config_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--cloud-saved-preview") == 0) {
        cloud_saved_preview_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_cloud_saved_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--discovery-engines") == 0) {
        discovery_engines_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_discovery_engines_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--task-detail") == 0) {
        task_detail_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_task_detail_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--add-task") == 0) {
        add_task_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_add_task_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--add-node") == 0) {
        add_node_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_add_node_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--tray-windows") == 0) {
        tray_windows_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_tray_windows_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--pair-flow") == 0) {
        pair_flow_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_pair_flow_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--login-flow") == 0) {
        login_flow_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_login_flow_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--ctx-menus") == 0) {
        ctx_menus_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_ctx_menus_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--airdrop") == 0) {
        airdrop_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_airdrop_shots");
        // 隔空传送页设计为零夹具依赖（设备/记录空态）：隔离配置根，
        // 空态渲染不随本机 LocalStore 残留数据漂移
    } else if (argc > 1 && qstrcmp(argv[1], "--cross-device") == 0) {
        cross_device_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_cross_device_shots");
        // 跨设备页读 LocalStore sync_settings/paired_devices：隔离配置根，
        // 本机卡 + 空态「暂无已配对设备」渲染不随本机残留数据漂移
    } else if (argc > 1 && qstrcmp(argv[1], "--friends") == 0) {
        friends_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_friends_shots");
        // 好友夹具按名去重但好友请求仍会跨轮累积：统一隔离（同 account）
    } else if (argc > 1 && qstrcmp(argv[1], "--account") == 0) {
        account_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_account_shots");
        // 资料/设备/好友/组/记录都存 LocalStore.json：配置根指到输出目录，
        // 夹具不落真实用户配置（须在首个 LocalStore::instance() 前设置）
    } else if (argc > 1 && qstrcmp(argv[1], "--share-groups") == 0) {
        share_groups_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_share_groups_shots");
        // 分享组存 LocalStore.json：配置根指到输出目录（同 account 模式，
        // 须在首个 LocalStore::instance() 前设置）
    } else if (argc > 1 && qstrcmp(argv[1], "--share-records") == 0) {
        share_records_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_share_records_shots");
        // 分享记录存 LocalStore.json：配置根指到输出目录（同 share-groups
        // 模式，须在首个 LocalStore::instance() 前设置）
    } else if (argc > 1 && qstrcmp(argv[1], "--nas-nodes") == 0) {
        nas_nodes_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_nas_nodes_shots");
        // NAS 节点存 LocalStore.json（AppConfigLocation）：把配置根指到
        // 输出目录，夹具节点不落真实用户配置。须在首个 LocalStore::
        // instance() 调用前设置，本分支在 build_shell 之前完成
    } else if (argc > 1 && qstrcmp(argv[1], "--nas-web") == 0) {
        nas_web_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_nas_web_shots");
        // NAS 节点存 LocalStore.json：配置根指到输出目录，夹具节点不落
        // 真实用户配置。须在首个 LocalStore::instance() 调用前设置，本
        // 分支在 build_shell 之前完成
    } else if (argc > 1) {
        out_dir = QString::fromLocal8Bit(argv[1]);
    }
    if (!QDir().mkpath(out_dir)) {
        std::fprintf(stderr, "cannot create output dir: %s\n",
                     qPrintable(out_dir));
        return 1;
    }

    QTemporaryDir config(QDir(out_dir).absoluteFilePath(QStringLiteral(".sandbox-XXXXXX")));
    if (!config.isValid()) return 1;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    LocalStore::instance(config.path());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
    app.setOrganizationName(QStringLiteral("FalconTeam"));
    app.setApplicationName(QStringLiteral("Falcon"));

    if (speed_float_mode) {
        // 悬浮速度窗走查:B21/B22 重构后的紧凑横条。布局无动画,帧推进
        // 只为让布局/省略号稳定;mid/fast 档喂任务预览(长文件名触发
        // 省略 + 暂停/继续钮 + 进度行),idle 档验证无任务占位形态。
        struct SpeedCase {
            const char* tag;
            std::uint64_t speed;
            int tasks;
            bool with_task;
            double progress;
        };
        const SpeedCase speed_cases[] = {
            {"idle", 0, 0, false, 0.0},
            {"mid", 2ULL * 1024 * 1024, 3, true, 0.42},
            {"fast", 15ULL * 1024 * 1024, 5, true, 0.87},
        };
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const auto pump = [&app](int frames) {
            for (int i = 0; i < frames; ++i) {
                app.processEvents();
                QThread::msleep(16);
            }
        };
        for (const ThemeType theme_type : themes) {
            SpeedFloatWidget float_widget;
            float_widget.apply_theme(theme_type);
            float_widget.set_show_active_tasks(true);
            float_widget.set_show_total_progress(true);
            float_widget.move(40, 40);
            float_widget.show();
            pump(6);
            for (const auto& speed_case : speed_cases) {
                SpeedFloatWidget::Stats st;
                st.download_speed = speed_case.speed;
                st.active_tasks = speed_case.tasks;
                st.overall_progress =
                    speed_case.speed > 0 ? speed_case.progress : -1.0;
                float_widget.update_stats(st);
                if (speed_case.with_task) {
                    SpeedFloatWidget::TaskPreview tp;
                    tp.has_task = true;
                    tp.task_id = 1;
                    tp.running = speed_case.speed > 0;
                    tp.url = QStringLiteral("https://example.com/falcon/"
                                            "speed-float-preview.bin");
                    tp.file_name = QStringLiteral(
                        "speed_float_preview_very_long_file_name.bin");
                    tp.directory = QStringLiteral("/tmp");
                    tp.progress = speed_case.progress;
                    float_widget.update_task_preview(tp);
                } else {
                    float_widget.update_task_preview({});
                }
                pump(8);
                const QString prefix = out_dir + "/"
                    + (theme_type == ThemeType::Light ? "light" : "dark")
                    + "_" + speed_case.tag + ".png";
                float_widget.grab().save(prefix);
                std::printf("saved %s\n", qPrintable(prefix));
                // 同档再抓展开态（速度条可见），供 ui-next 原型对齐走查
                if (auto* capsule = float_widget.findChild<QToolButton*>(
                        QStringLiteral("floatCompactButton"))) {
                    capsule->setChecked(true);
                    pump(8);
                    const QString exp = out_dir + "/"
                        + (theme_type == ThemeType::Light ? "light" : "dark")
                        + "_" + speed_case.tag + "_expanded.png";
                    float_widget.grab().save(exp);
                    std::printf("saved %s\n", qPrintable(exp));
                    capsule->setChecked(false);
                    pump(4);
                }
            }
        }
        return 0;
    }

    if (preview_mode) {
        // FilePreviewWidget 离屏走查(todo CI-UI-SANDBOX-001):沙盒与
        // 桌面主程序共用同一 SOURCES,file_preview.cpp 需要 Qt6::Multimedia
        // ——本模式跑通即证明沙盒构建面真覆盖该依赖。图片/文本/PDF 同步
        // 成形即截;视频抓帧异步(offscreen 下 QMediaPlayer 走 FFmpeg
        // 解码后端,不依赖显示服务),按 isVisible 轮询到首帧或超时自隐;
        // 样例当场生成在输出目录(工具自有目录,预览只读语义零额外写盘)
        const QString image_path = out_dir + "/preview_image.png";
        QImage image(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                image.setPixel(x, y, qRgb(x % 256, y % 256, 0x40));
            }
        }
        image.save(image_path, "PNG");

        const QString text_path = out_dir + "/preview_text.txt";
        {
            QFile text_file(text_path);
            text_file.open(QIODevice::WriteOnly | QIODevice::Text);
            for (int i = 1; i <= 24; ++i) {
                text_file.write(
                    QStringLiteral("line %1: falcon preview sample 双语样例\n")
                        .arg(i, 2, 10, QLatin1Char('0'))
                        .toUtf8());
            }
        }

        // PDF:不渲染(用户拍板不引 QtPdf)——最小合法头即够分派与出「打开」
        const QString pdf_path = out_dir + "/preview_doc.pdf";
        {
            QFile pdf_file(pdf_path);
            pdf_file.open(QIODevice::WriteOnly);
            pdf_file.write("%PDF-1.4\n"
                            "1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n"
                            "trailer<</Root 1 0 R>>\n%%EOF\n");
        }

        // 视频样例(可选):PATH 上有 ffmpeg 才生成;缺 ffmpeg 用不存在的
        // 路径构造,截「静默降级 = 整件隐藏」形态(不伪造帧)
        const QString video_path = out_dir + "/preview_clip.mp4";
        const QString ffmpeg = QStandardPaths::findExecutable("ffmpeg");
        if (!ffmpeg.isEmpty()) {
            QProcess proc;
            proc.start(ffmpeg,
                       {"-y", "-hide_banner", "-loglevel", "error", "-f",
                        "lavfi", "-i",
                        "testsrc2=duration=1:size=320x240:rate=10",
                        "-pix_fmt", "yuv420p", "-c:v", "libx264", video_path});
            if (!proc.waitForFinished(30000)
                || !QFileInfo::exists(video_path)) {
                std::printf("ffmpeg failed; video case degrades to "
                            "missing-file shape\n");
            }
        } else {
            std::printf("no ffmpeg on PATH; video case degrades to "
                        "missing-file shape\n");
        }

        const QList<QPair<QString, QString>> preview_cases = {
            {image_path, "image"},
            {text_path, "text"},
            {pdf_path, "pdf"},
            {video_path, "video"},
        };

        ThemeManager theme;
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        for (const ThemeType theme_type : themes) {
            theme.set_theme(theme_type);
            const QString theme_tag =
                theme_type == ThemeType::Light ? "light" : "dark";
            for (const auto& preview_case : preview_cases) {
                FilePreviewWidget preview(preview_case.first);
                for (int i = 0; i < 8; ++i) {
                    app.processEvents();
                    app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                }
                if (preview_case.second == "video") {
                    // 首帧是异步的:轮询到整件可见(或超时后自隐)再截
                    for (int i = 0; i < 120 && !preview.isVisible(); ++i) {
                        app.processEvents();
                        QThread::msleep(30);
                    }
                }
                const QString shot = out_dir + "/" + theme_tag + "_preview_"
                    + preview_case.second + ".png";
                if (!preview.grab().save(shot)) {
                    std::fprintf(stderr, "failed to save %s\n",
                                 qPrintable(shot));
                    continue;
                }
                std::printf("saved %s (visible=%d kind=%d)\n",
                            qPrintable(shot),
                            preview.isVisible() ? 1 : 0,
                            static_cast<int>(preview.kind()));
            }
        }
        return 0;
    }

    if (cloud_saved_preview_mode) {
        QSettings settings;
        settings.beginGroup(QStringLiteral("CloudStorage"));
        settings.beginWriteArray(QStringLiteral("configs"), 2);
        settings.setArrayIndex(0);
        settings.setValue(QStringLiteral("name"), QStringLiteral("Tencent COS"));
        settings.setValue(QStringLiteral("protocol"), QStringLiteral("s3"));
        settings.setValue(QStringLiteral("endpoint"),
                          QStringLiteral("cos.ap-guangzhou.myqcloud.com"));
        settings.setValue(QStringLiteral("region"), QStringLiteral("ap-guangzhou"));
        settings.setArrayIndex(1);
        settings.setValue(QStringLiteral("name"), QStringLiteral("飞牛 NAS · 书房"));
        settings.setValue(QStringLiteral("protocol"), QStringLiteral("webdav"));
        settings.setValue(QStringLiteral("endpoint"),
                          QStringLiteral("192.168.1.20:5005"));
        settings.endArray();
        settings.endGroup();
    }

    ThemeManager theme;

    // --settings-shots <目录>：逐个设置分组截图（行式布局/分隔线/分段器底纹验收）
    if (argc > 1 && qstrcmp(argv[1], "--settings-shots") == 0) {
        const QString out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                                         : QStringLiteral("settings_shots");
        QDir().mkpath(out_dir);
        theme.set_theme(ThemeType::Light);
        auto* page = new SettingsPage;
        page->resize(1120, 720);
        page->show();
        qApp->processEvents();
        int index = 0;
        const auto nav_buttons = page->findChildren<QPushButton*>();
        for (auto* b : nav_buttons) {
            if (!b->isCheckable()) continue;
            b->click();
            qApp->processEvents();
            page->grab().save(out_dir + QStringLiteral("/%1_%2.png")
                                  .arg(index++, 2, 10, QLatin1Char('0')).arg(b->text()));
        }
        return 0;
    }

    Shell shell = build_shell();
    // Size matrix: the 1120x720 prototype viewport and the 960x640 minimum.
    struct SizeCase { int w; int h; const char* tag; };
    const SizeCase size_cases[] = {{1120, 720, "1120"}, {960, 640, "960"}};

    // 添加下载对话框:主窗之外的最高频交互面,此前从未进截图验收
    const auto snap_add_dialog = [&](const QString& name) {
        UrlInfo info;
        info.protocol = UrlProtocol::HTTPS;
        info.original_url = info.decoded_url =
            "https://cdn.example.com/media/ubuntu-24.04.3-desktop-amd64.iso";
        info.file_name = "ubuntu-24.04.3-desktop-amd64.iso";
        info.file_size = "5.7 GB";
        info.is_valid = true;
        AddDownloadDialog dialog(info);
        dialog.resize(600, 450);
        dialog.show();
        for (int i = 0; i < 8; ++i) {
            app.processEvents();
            app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
        }
        const QString path = out_dir + "/" + name + ".png";
        if (!dialog.grab().save(path)) {
            std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
            return;
        }
        std::printf("saved %s\n", qPrintable(path));
    };

    // 托盘菜单:走 widgets/tray_menu 生产装配代码(与 MainWindow 同一份
    // 项集/文案/图标),空钩子不触发副作用;QMenu 自动继承 qApp 样式表。
    // 旧实现手搓三项(显示主窗口/分隔线/退出)与生产 9 项不符,已弃
    const auto snap_tray_menu = [&](const QString& name) {
        QMenu* menu = build_tray_menu(nullptr, TrayMenuHooks{}, true, true);
        menu->ensurePolished();
        menu->show();
        for (int i = 0; i < 8; ++i) {
            app.processEvents();
            app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
        }
        const QString path = out_dir + "/" + name + ".png";
        if (!menu->grab().save(path)) {
            std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
        } else {
            std::printf("saved %s\n", qPrintable(path));
        }
        menu->hide();
        delete menu;
    };

    shell.download->update_tasks(demo_tasks());
    shell.trash->set_entries(demo_trash_entries());
    if (auto* status = shell.root->findChild<StatusBar*>()) {
        status->set_download_speed(15370000);
        status->set_task_counts(2, 1);
        status->hide();
    }
    if (auto* side = shell.root->findChild<SideBar*>()) {
        side->set_rates("14.7 MB/s", "2.33 MB/s");
        side->set_upload_count(5);

        side->set_download_count(4);
    }

    const auto snap = [&](const QString& name) {
        shell.root->show();
        // 布局/样式 polish 与延迟渲染需要若干轮事件循环
        for (int i = 0; i < 8; ++i) {
            app.processEvents();
            app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
        }
        // 本沙盒从不进入 app.exec()：DeferredDelete 事件在同层
        // processEvents() 中不会被投递（仅在返回更低层事件循环或此处
        // 显式冲刷时才清理），网格视图 deleteLater() 摘除的旧卡片会
        // 以孤儿形态残留在截图里——显式冲刷后再抓帧
        app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const QString path = out_dir + "/" + name + ".png";
        if (!shell.root->grab().save(path)) {
            std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
            return;
        }
        std::printf("saved %s\n", qPrintable(path));
    };

    // Navigate through the real sidebar buttons so page signals and checked state stay in sync.
    const auto nav_tabs = shell.root->findChildren<QPushButton*>("navTab");
    const auto go = [&nav_tabs, &shell](const QString& label) {
        for (auto* button : nav_tabs) {
            if (button->text() == label) {
                shell.root->findChild<SideBar*>()->activate_page(button->property("screen").toString());
                return;
            }
        }
        std::fprintf(stderr, "navigation tab not found: %s\n", qPrintable(label));
    };

    if (ui_next_mode) {
        auto* side = shell.root->findChild<SideBar*>();
        auto* top = shell.root->findChild<TopBar*>();
        auto* uploads = new UploadPage(false);
        auto* history = new UploadPage(true);
        auto examples = demo_tasks();
        examples[0].url = "p2sp://example.invalid/ubuntu.iso";
        examples[0].upload_active = examples[1].upload_active = true;
        examples[0].num_connections = 4;
        examples[0].upload_speed = 786432;
        examples[1].url = "magnet:?xt=urn:btih:example";
        examples[1].num_connections = 2;
        examples[1].upload_speed = 393216;
        examples[5].upload_active = true;
        examples[5].upload_speed = 1258291;
        examples[5].num_connections = 6;
        examples[6].seed_stop_reason = "limit_reached";
        for (int i = 0; i < 2; ++i) {
            auto copy = examples[5];
            copy.id = 10 + i;
            copy.output_path = i ? "dataset-sample.zip" : "blender-4.3-windows-x64.zip";
            copy.upload_active = false;
            copy.upload_speed = 0;
            copy.num_connections = 0;
            examples.push_back(copy);
        }
        uploads->set_tasks(examples);
        history->set_tasks(examples);
        auto* stats = new DownloadStatsPage;
        auto historical = examples;
        for (int i = 0; i < 7; ++i) {
            auto task = examples[i];
            task.status = falcon::TaskStatus::Completed;
            task.completed_at = QDateTime::currentSecsSinceEpoch() - i * 86400;
            task.total_bytes = quint64(512 + ((i * 853) % 2000)) * 1024 * 1024;
            historical.push_back(task);
        }
        stats->set_tasks(historical);
        auto* library = new LibraryPage;
        auto* messages = new MessagesPage;
        QObject::connect(messages, &MessagesPage::unread_changed, top, &TopBar::set_unread_count);
        QObject::connect(messages, &MessagesPage::unread_changed, side, &SideBar::set_unread_count);
        QObject::connect(library, &LibraryPage::counts_changed, side, [side](int following, int favorites) {
            side->set_count("following", following);
            side->set_count("favorites", favorites);
        });
        QSettings data;
        const QString base = "library/guest/";
        data.setValue(base + "following", QStringList{"100101", "100086"});
        data.setValue(base + "stars", QStringList{"ubuntu", "kit"});
        data.setValue(base + "bio", "记录常用的开源工具和使用笔记。");
        QVariantList items;
        const auto resource = [&items](QString id, QString name, QString author, QString title,
                                       QString type, QString intro) {
            items.append(QVariantMap{{"id", id}, {"name", name}, {"author", author}, {"title", title},
                {"state", "published"}, {"listed", true}, {"description", intro}, {"category", type},
                {"url", "https://example.invalid/" + id}, {"date", "2026-12-18"}});
        };
        resource("ubuntu", "zhang", "100086", "Ubuntu 24.04 LTS 桌面版.iso", "操作系统", "适用于 64 位电脑的长期支持版，包含系统安装说明。");
        resource("kit", "chen", "100101", "Blender 创作工具.zip", "开发工具", "用于建模、材质和渲染的桌面工具。");
        resource("debian", "zhang", "100086", "Debian 服务器安装镜像.iso", "操作系统", "精简网络安装镜像，安装过程中需要联网获取软件包。");
        resource("manual", "Falcon 用户", "", "Falcon 使用手册.pdf", "文档", "包含下载任务、上传限速和局域网传送的操作说明。");
        data.setValue(base + "items", items);
        auto& store = LocalStore::instance();
        auto profile = store.profile();
        profile.logged_in = true;
        profile.nickname = "Falcon 用户";
        store.save_profile(profile);
        store.add_friend({"100086", "zhang", 2});
        store.add_friend({"100101", "chen", 1});
        store.add_friend_request({"100111", "lin", "通过匹配码请求添加"});
        store.add_share_group({"group1", "家庭共享", {"100086", "100101"}, 3});
        store.add_share_record({"record1", "项目资料.zip", "zhang", "好友直传", "completed", "156 MB", QDateTime::currentSecsSinceEpoch()});
        store.add_paired_device({"laptop", "我的 MacBook", "macOS"});
        store.add_paired_device({"phone", "书房手机", "iOS"});
        NasNode node;
        node.id = "test-nas";
        node.name = "书房 NAS";
        node.protocol = "WebDAV";
        node.endpoint = "https://example.invalid";
        store.add_nas_node(node);
        const QList<QPair<QString, QWidget*>> pages = {
            {"catalog", library}, {"resource", library}, {"share-management", library},
            {"following", library}, {"favorites", library}, {"profile", library},
            {"messages", messages}, {"nearby", new NearbyPage},
            {"download-card", shell.download}, {"download-table", shell.download},
            {"completed", shell.download}, {"recycle", shell.trash}, {"uploading", uploads},
            {"upload-history", history}, {"download-stats", stats},
            {"discovery", shell.stack->widget(2)}, {"cloud", shell.cloud},
            {"settings", shell.stack->widget(4)}, {"cross-device", new proto::CrossDevicePage},
            {"nas-nodes", new proto::NasNodesPage}, {"nas-web", new proto::NasWebPage},
            {"airdrop", new proto::AirdropPage}, {"account", new proto::AccountPage},
            {"friends", new proto::FriendsPage}, {"share-groups", new proto::ShareGroupsPage},
            {"share-records", new proto::ShareRecordsPage}
        };
        for (const auto& page : pages) {
            if (shell.stack->indexOf(page.second) < 0) shell.stack->addWidget(page.second);
        }
        for (auto mode : {ThemeType::Light, ThemeType::Dark}) {
            const bool light = mode == ThemeType::Light;
            theme.set_theme(mode);
            shell.root->resize(light ? QSize(1120, 720) : QSize(960, 640));
            for (const auto& pair : pages) {
                const auto& key = pair.first;
                const bool signed_in = key == "account" || key == "friends" || key == "messages" || key == "profile";
                top->set_account_state(true, signed_in);
                side->set_signed_in(signed_in);
                for (auto* header : side->findChildren<QPushButton*>("navSection")) {
                    header->setChecked(header->text() == "我的下载" || header->text() == "我的上传");
                }
                if (pair.second == library) {
                    library->open(key == "resource" ? "catalog" : key);
                    if (key == "resource") {
                        shell.stack->setCurrentWidget(library);
                        QApplication::processEvents();
                        for (auto* button : library->findChildren<QPushButton*>()) {
                            if (button->text() == "详情" && button->isVisibleTo(library)) { button->click(); break; }
                        }
                    }
                }
                if (pair.second == messages) {
                    messages->reset();
                    messages->set_contacts({{"100086", "zhang", true}, {"100098", "wang", false}, {"100101", "chen", true}});
                    messages->receive("100086", "你上次提到的镜像找到了吗？");
                    messages->receive("100101", "分享权限已更新。");
                }
                side->select_page(key == "catalog" || key == "resource" ? "discovery" :
                                  key == "download-table" || key == "download-stats" ? "download-card" :
                                  key == "nas-web" ? "nas-nodes" : key);
                if (pair.second == shell.download) {
                    shell.download->set_view_mode(key == "completed" ? DownloadViewMode::Completed
                                                                     : DownloadViewMode::Downloading);
                    shell.download->set_display_style(key == "download-card" ? TaskDisplayStyle::Grid
                                                                              : TaskDisplayStyle::Table);
                }
                shell.stack->setCurrentWidget(pair.second);
                if (pair.second == messages) {
                    messages->findChild<QPlainTextEdit*>()->setPlainText("找到了，晚些时候发给你。");
                    for (auto* button : messages->findChildren<QPushButton*>())
                        if (button->text() == "发送") button->click();
                    messages->receive("100086", "晚些时候可以发我那个文件吗？");
                }
                if (QApplication::focusWidget()) QApplication::focusWidget()->clearFocus();
                snap(key + (light ? "" : "-dark"));
            }
        }
        delete shell.root;
        return 0;
    }

    if (cloud_config_mode) {
        shell.root->resize(1120, 720);
        theme.set_theme(ThemeType::Light);
        go(QStringLiteral("云盘空间"));
        bool opened = false;
        for (auto* button : shell.cloud->findChildren<QPushButton*>()) {
            if (button->text() == QStringLiteral("添加云存储")) {
                button->click();
                opened = true;
                break;
            }
        }
        if (!opened) {
            std::fprintf(stderr, "cloud storage action was not found\n");
            delete shell.root;
            return 1;
        }
        snap(QStringLiteral("cloud_config_light_1120"));
        shell.root->resize(960, 640);
        snap(QStringLiteral("cloud_config_light_960"));
        delete shell.root;
        return 0;
    }

    if (cloud_saved_preview_mode) {
        shell.root->resize(1120, 720);
        theme.set_theme(ThemeType::Light);
        go(QStringLiteral("云盘空间"));
        snap(QStringLiteral("cloud_saved_light_1120"));
        shell.root->resize(960, 640);
        snap(QStringLiteral("cloud_saved_light_960"));
        delete shell.root;
        return 0;
    }

    if (discovery_engines_mode) {
        // 引擎折叠区展开态走查(UI-RD-002 差异 13):点摘要行展开,亮暗各一张。
        // 主题切换后「折叠再展开」一次,让箭头 pixmap 按当前主题色重绘
        // (icons::themed 取调用时刻的主题 token)。
        shell.root->resize(1120, 720);
        go(QStringLiteral("资源发现"));
        auto* engines_summary =
            shell.root->findChild<QPushButton*>(QStringLiteral("engineSummary"));
        if (engines_summary == nullptr) {
            std::fprintf(stderr, "engine summary row was not found\n");
            delete shell.root;
            return 1;
        }
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        for (int i = 0; i < 2; ++i) {
            theme.set_theme(themes[i]);
            // 第一轮从折叠态单击展开；第二轮先收起再展开，使箭头按暗色重绘
            const int clicks = i == 0 ? 1 : 2;
            for (int c = 0; c < clicks; ++c) {
                engines_summary->click();
                app.processEvents();
            }
            // 展开在 toggled 处理器里同步 activate+重排，抓帧前仍要把布局
            // 事件跑完，否则截图停在过渡帧
            for (int k = 0; k < 8; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
            snap(QStringLiteral("discovery_engines_") + QString::fromLatin1(tags[i])
                 + QStringLiteral("_1120"));
        }
        delete shell.root;
        return 0;
    }

    if (nas_nodes_mode) {
        // NAS 与路由页走查(UI-RD-002 差异 19/20/21):节点卡 .tag 软底徽标
        // + .n-ico 主题图标 + .n-foot 卡内操作行,亮暗各一张。节点卡图标
        // 位图取调用时刻主题 token,切主题后 refresh() 重建再抓帧。
        LocalStore& store = LocalStore::instance();
        for (const NasNode& node : store.nas_nodes()) {
            store.remove_nas_node(node.id);
        }
        auto demo_node = [](const char* id, const char* name,
                            const char* protocol, const char* endpoint,
                            const QStringList& caps, bool online) {
            NasNode n;
            n.id = QString::fromLatin1(id);
            n.name = QString::fromUtf8(name);
            n.protocol = QString::fromLatin1(protocol);
            n.endpoint = QString::fromLatin1(endpoint);
            n.added_at = 1760000000;
            n.capabilities = caps;
            n.online = online;
            return n;
        };
        store.add_nas_node(demo_node("fnos", "飞牛 NAS · 书房", "WebDAV",
                                     "http://192.168.1.20:5005",
                                     QStringList() << "SMB3" << "原生包", true));
        store.add_nas_node(demo_node("openwrt", "OpenWrt 路由", "FalconDaemon",
                                     "http://192.168.1.1:6800",
                                     QStringList() << "Samba" << "原生包", true));
        store.add_nas_node(demo_node("syno", "群晖 DS220+", "SFTP",
                                     "http://192.168.1.30:22",
                                     QStringList() << "WebDAV" << "SFTP", false));
        auto* nas = new proto::NasNodesPage(
            nullptr, QSharedPointer<StorageService>::create());
        nas->resize(1120, 720);
        nas->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        theme.set_theme(ThemeType::Light);
        nas->refresh();
        pump(8);
        nas->grab().save(out_dir + "/nas_nodes_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/nas_nodes_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        nas->refresh();
        pump(8);
        nas->grab().save(out_dir + "/nas_nodes_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/nas_nodes_dark_1120.png"));
        delete nas;
        return 0;
    }

    if (nas_web_mode) {
        // NAS Web 管理页走查(ui-next nas-web, UI-RD-002):生产形态=
        // 本地预览(节点/配对统计 + 节点表 + 打开真实控制台钮),亮暗各
        // 一张。夹具节点与 --nas-nodes 同套,配对设备留空(隔离配置
        // 确定性),不点击打开控制台钮(QDesktopServices 无副作用)。
        LocalStore& store = LocalStore::instance();
        for (const NasNode& node : store.nas_nodes()) {
            store.remove_nas_node(node.id);
        }
        auto demo_node = [](const char* id, const char* name,
                            const char* protocol, const char* endpoint,
                            const QStringList& caps, bool online) {
            NasNode n;
            n.id = QString::fromLatin1(id);
            n.name = QString::fromUtf8(name);
            n.protocol = QString::fromLatin1(protocol);
            n.endpoint = QString::fromLatin1(endpoint);
            n.added_at = 1760000000;
            n.capabilities = caps;
            n.online = online;
            return n;
        };
        store.add_nas_node(demo_node("fnos", "飞牛 NAS · 书房", "WebDAV",
                                     "http://192.168.1.20:5005",
                                     QStringList() << "SMB3" << "原生包", true));
        store.add_nas_node(demo_node("openwrt", "OpenWrt 路由", "FalconDaemon",
                                     "http://192.168.1.1:6800",
                                     QStringList() << "Samba" << "原生包", true));
        store.add_nas_node(demo_node("syno", "群晖 DS220+", "SFTP",
                                     "http://192.168.1.30:22",
                                     QStringList() << "WebDAV" << "SFTP", false));
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        const auto pump = [&app](int rounds) {
            for (int i = 0; i < rounds; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        auto* nas_web = new proto::NasWebPage(nullptr);
        nas_web->resize(1120, 720);
        nas_web->show();
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            nas_web->refresh();
            pump(8);
            nas_web->grab().save(out_dir + "/nas_web_" + QString::fromLatin1(tags[t])
                                              + "_1120.png");
            std::printf("saved nas_web_%s_1120\n", tags[t]);
        }
        delete nas_web;
        return 0;
    }

    if (task_detail_mode) {
        // 任务详情弹层走查(024-task-detail):副标题 名字·状态·速度·剩余,
        // 数量格人类可读 + 百分比,底部「完成」主色。夹具对齐原型屏21
        // 量级(400 MB / 47.3 MB 已下载 / 2.7 MB/s → 12% / 剩余 2分11秒)。
        // 校验格展示的是结果快照(通过/失败),下载中无结果 → 「—」,
        // 原型「校验中」是进行时形态,快照模型暂无此状态。
        falcon::daemon::rpc::TaskSnapshot snapshot;
        snapshot.url = "https://example.com/UGitSetup(1).exe";
        snapshot.output_path = "/home/user/Downloads/UGitSetup(1).exe";
        snapshot.status = falcon::TaskStatus::Downloading;
        snapshot.total_bytes = 419430400;      // 400 MB
        snapshot.downloaded_bytes = 49593139;  // ≈47.3 MB
        snapshot.speed = 2831155;              // ≈2.7 MB/s
        proto::TaskDetailDialog dialog(snapshot, nullptr);
        dialog.resize(560, 420);
        dialog.show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        theme.set_theme(ThemeType::Light);
        pump(8);
        dialog.grab().save(out_dir + "/task_detail_light_560.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/task_detail_light_560.png"));
        theme.set_theme(ThemeType::Dark);
        pump(8);
        dialog.grab().save(out_dir + "/task_detail_dark_560.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/task_detail_dark_560.png"));
        return 0;
    }

    if (add_task_mode) {
        // 添加下载任务弹层走查(ui-next add-task, UI-RD-002):hero 标题+
        // 副行、URL 组(协议小字+输入)、保存组(文件名/路径+浏览)、高级组
        // (连接数/做种份额比/做种时长 不限时/User Agent/Referer/Cookies),
        // 底部 取消/开始下载。夹具=原型演示 URL 的解析态(剪贴板/IPC 直达
        // 路径,URL 只读展示、文件名/路径/参数全默认值),亮暗各一张。
        // 主题必须先于弹层构造套用:QSS 度量(sizeHint 的 QSS 盒)只在
        // 部件按带样式的 style polish 后生效,构造期测量才真实——生产
        // 程序启动即套主题,沙盒此处先行对齐(曾因无样式构造测得 586,
        // 首拍后套样式内容胀到 670,Referer/Cookies 被裁)。
        theme.set_theme(ThemeType::Light);
        const UrlInfo info = UrlDetector::parse_url(QStringLiteral(
            "https://cdn.example.com/media/ubuntu-24.04.3-desktop-amd64.iso"));
        AddDownloadDialog dialog(info, nullptr);
        dialog.show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        // 走查需全内容入镜(对齐原型整弹层形态):offscreen 虚拟屏只有
        // 720 高,构造期按屏幕钳高(setMaximumHeight+resize)弹层进滚动
        // 态、Referer/Cookies 行被裁。此处解除钳制后按 内容高+主边距+
        // 间距+页脚 重新撑高(公式镜像 add_download_dialog.cpp 构造期;
        // 高度取 sizeHint/minimumSizeHint 较大者,QSS 盒只在
        // minimumSizeHint 里,与构造期同口径)。resize 后必须再泵:
        // widgetResizable 的内容几何是异步 LayoutRequest,不泵就 grab
        // 会拿到旧布局(首拍即中)。
        dialog.setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        auto* dialog_scroll = dialog.findChild<QScrollArea*>();
        auto* dialog_start = dialog.findChild<QPushButton*>("primaryButton");
        if (dialog_scroll && dialog_scroll->widget() && dialog_start) {
            const int content_hint = qMax(
                dialog_scroll->widget()->sizeHint().height(),
                dialog_scroll->widget()->minimumSizeHint().height());
            const int full_height = content_hint + 18 * 2 + 14
                                    + dialog_start->sizeHint().height();
            dialog.resize(560, full_height);
            pump(8);
        }
        dialog.grab().save(out_dir + "/add_task_light.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/add_task_light.png"));
        theme.set_theme(ThemeType::Dark);
        pump(8);
        // 暗色重套样式后度量可能随 repolish 再变:同口径再撑一次
        if (dialog_scroll && dialog_scroll->widget() && dialog_start) {
            const int content_hint = qMax(
                dialog_scroll->widget()->sizeHint().height(),
                dialog_scroll->widget()->minimumSizeHint().height());
            const int full_height = content_hint + 18 * 2 + 14
                                    + dialog_start->sizeHint().height();
            if (dialog.height() < full_height) {
                dialog.resize(560, full_height);
                pump(8);
            }
        }
        dialog.grab().save(out_dir + "/add_task_dark.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/add_task_dark.png"));
        return 0;
    }

    if (add_node_mode) {
        // 添加存储节点弹层走查(ui-next add-node, UI-RD-002):hero 标题+
        // 副行、预设组(预设钮行 + 连接参数组(名称/协议/Endpoint/AK/
        // SK/区域 Bucket 网格),底部 取消/测试连接(ghost)/保存配置
        // (primary)。夹具=自定义空态(原型演示同态,预设行 7 枚生产预设),
        // 主题先于弹层构造套用(QSS 度量 polish 依赖,同 add-task 教训),
        // 全内容入镜故解除构造期 560x480 钳制后按内容高重撑。亮暗各一张。
        theme.set_theme(ThemeType::Light);
        proto::AddNodeDialog dialog(nullptr);
        dialog.show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        dialog.setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        auto* dialog_scroll = dialog.findChild<QScrollArea*>();
        auto* dialog_save = dialog.findChild<QPushButton*>("primaryButton");
        if (dialog_scroll && dialog_scroll->widget() && dialog_save) {
            const int content_hint = qMax(
                dialog_scroll->widget()->sizeHint().height(),
                dialog_scroll->widget()->minimumSizeHint().height());
            const int full_height = content_hint + 20 * 2 + 12
                                    + dialog_save->sizeHint().height();
            dialog.resize(560, full_height);
            pump(8);
        }
        dialog.grab().save(out_dir + "/add_node_light.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/add_node_light.png"));
        theme.set_theme(ThemeType::Dark);
        pump(8);
        if (dialog_scroll && dialog_scroll->widget() && dialog_save) {
            const int content_hint = qMax(
                dialog_scroll->widget()->sizeHint().height(),
                dialog_scroll->widget()->minimumSizeHint().height());
            const int full_height = content_hint + 20 * 2 + 12
                                    + dialog_save->sizeHint().height();
            if (dialog.height() < full_height) {
                dialog.resize(560, full_height);
                pump(8);
            }
        }
        dialog.grab().save(out_dir + "/add_node_dark.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/add_node_dark.png"));
        return 0;
    }

    if (login_flow_mode) {
        // 登录/编辑资料两弹层走查(ui-next login / edit-profile,
        // UI-RD-002):初始态弹层各一张(登录=空输入;编辑资料=隔离配置
        // 默认资料,夹具确定性),亮暗各两。
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        const auto pump = [&app](int rounds) {
            for (int i = 0; i < rounds; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            const QString tag = QString::fromLatin1(tags[t]);

            AccountClient client;
            proto::LoginDialog login;
            login.set_account_client(&client);
            login.show();
            pump(8);
            login.grab().save(out_dir + "/login_" + tag + ".png");
            std::printf("saved login_%s\n", tags[t]);

            proto::EditProfileDialog profile;
            profile.show();
            pump(8);
            profile.grab().save(out_dir + "/edit_profile_" + tag + ".png");
            std::printf("saved edit_profile_%s\n", tags[t]);
        }
        return 0;
    }

    if (pair_flow_mode) {
        // 传送码两弹层走查(ui-next show-code / pair-code, UI-RD-002):
        // ① ShowCodeDialog(注入 provider 固定码,免本地码库随机)②
        // PairCodeDialog 扫码档 ③ PairCodeDialog 手输档(点分段第二钮,
        // 同生产 set_manual_mode 路径)。亮暗各三张。
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        const auto pump = [&app](int rounds) {
            for (int i = 0; i < rounds; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            const QString tag = QString::fromLatin1(tags[t]);

            // ① 展示传送码:provider 注入固定码 + 刷新,倒计时定格满值
            {
                proto::ShowCodeDialog show_code;
                show_code.set_code_provider(
                    [](QString*) { return QStringLiteral("482 913"); });
                show_code.refresh_code();
                show_code.show();
                pump(8);
                show_code.grab().save(out_dir + "/show_code_" + tag + ".png");
                std::printf("saved show_code_%s\n", tags[t]);
            }

            // ②③ 配对弹层两档
            proto::PairCodeDialog pair_code;
            pair_code.show();
            pump(8);
            pair_code.grab().save(out_dir + "/pair_code_scan_" + tag + ".png");
            std::printf("saved pair_code_scan_%s\n", tags[t]);
            auto buttons =
                pair_code.findChildren<QPushButton*>(QStringLiteral("viewSegmentButton"));
            if (buttons.size() == 2) {
                buttons.at(1)->click();
                pump(6);
            }
            pair_code.grab().save(out_dir + "/pair_code_manual_" + tag + ".png");
            std::printf("saved pair_code_manual_%s\n", tags[t]);
        }
        return 0;
    }

    if (tray_windows_mode) {
        // Windows 系统托盘走查(ui-next tray-windows, UI-RD-002):三块——
        // ① 托盘右键菜单(走 widgets/tray_menu 生产装配,两勾选项均勾选
        // 以显勾形态)② 图标状态四态(widgets/tray_status:空闲/下载中/
        // 暂停/有完成,徽标蓝/琥珀/绿,空闲无徽标)③ 悬浮速度窗两态
        // (setCompact 胶囊 ↔ 详情卡,同 --speed-float 喂数惯例)。亮暗各一套。
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        const auto pump = [&app](int rounds) {
            for (int i = 0; i < rounds; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            const QString tag = QString::fromLatin1(tags[t]);

            // ① 托盘右键菜单:生产装配同一份代码,空钩子不触发副作用
            QMenu* tray_menu = build_tray_menu(nullptr, TrayMenuHooks{},
                                               true, true);
            tray_menu->ensurePolished();
            tray_menu->show();
            pump(8);
            tray_menu->grab().save(out_dir + "/tray_menu_" + tag + ".png");
            std::printf("saved tray_menu_%s\n", tags[t]);
            tray_menu->hide();
            delete tray_menu;

            // ② 图标状态四态
            {
                QFrame panel;
                panel.setObjectName("trayIconPanel");
                panel.setStyleSheet(
                    QStringLiteral(
                        "QFrame#trayIconPanel{background:%1;border:1px solid %2;}"
                        "QLabel{background:transparent;border:none;}")
                        .arg(t == 0 ? QStringLiteral("#f6f4f1")
                                    : QStringLiteral("#16120f"),
                             t == 0 ? QStringLiteral("#dcd7d1")
                                    : QStringLiteral("#3a3129")));
                auto* row = new QHBoxLayout(&panel);
                row->setContentsMargins(16, 14, 16, 14);
                row->setSpacing(20);
                const struct {
                    TrayActivity activity;
                    const char* label;
                } states[] = {
                    {TrayActivity::Idle, "空闲"},
                    {TrayActivity::Downloading, "下载中"},
                    {TrayActivity::Paused, "暂停"},
                    {TrayActivity::Completed, "有完成"},
                };
                for (const auto& st : states) {
                    auto* cell = new QVBoxLayout();
                    auto* icon = new QLabel();
                    icon->setPixmap(tray_icon(st.activity, 40).pixmap(40, 40));
                    auto* label = new QLabel(QString::fromUtf8(st.label));
                    label->setAlignment(Qt::AlignHCenter);
                    label->setStyleSheet(QStringLiteral(
                        "color:%1;font-size:11px;background:transparent;")
                        .arg(t == 0 ? QStringLiteral("#57534e")
                                    : QStringLiteral("#a8a29e")));
                    cell->addWidget(icon);
                    cell->addWidget(label);
                    cell->addStretch(1);
                    row->addLayout(cell);
                }
                panel.resize(360, 96);
                panel.show();
                pump(6);
                panel.grab().save(out_dir + "/tray_icons_" + tag + ".png");
                std::printf("saved tray_icons_%s\n", tags[t]);
            }

            // ③ 悬浮速度窗两态
            for (const bool compact : {true, false}) {
                SpeedFloatWidget float_widget;
                float_widget.apply_theme(themes[t]);
                float_widget.setCompact(compact);
                float_widget.set_show_active_tasks(true);
                float_widget.set_show_total_progress(true);
                SpeedFloatWidget::Stats st;
                st.download_speed = compact ? 3880000 : 15310000;
                st.upload_speed = 1258291;
                st.active_tasks = 4;
                st.overall_progress = 0.57;
                float_widget.update_stats(st);
                SpeedFloatWidget::TaskPreview tp;
                tp.has_task = true;
                tp.task_id = 1;
                tp.running = true;
                tp.url = QStringLiteral("https://cdn.example.com/media/ubuntu-24.04.3-desktop-amd64.iso");
                tp.file_name = QStringLiteral("ubuntu-24.04.3-desktop-amd64.iso");
                tp.directory = QStringLiteral("/home/user/Downloads");
                tp.progress = 0.57;
                float_widget.update_task_preview(tp);
                float_widget.show();
                pump(8);
                const QString name =
                    out_dir + "/speed_float_" + (compact ? "compact" : "card")
                    + "_" + tag + ".png";
                float_widget.grab().save(name);
                std::printf("saved %s\n", qPrintable(name));
            }
        }
        return 0;
    }

    if (ctx_menus_mode) {
        // 右键菜单两屏走查(ui-next task-context-menu / completed-context-menu,
        // UI-RD-002):装配/exec 分离的 build_task_context_menu 直接返回 QMenu,
        // show + 泵事件后抓帧——下载中单选菜单(暂停下载/彻底删除置灰)、
        // 已完成单选菜单(打开文件/重命名/全选)、已完成多选批量菜单
        // (全选/取消全选/删除选中),亮暗各三张。QMenu 继承 qApp 样式表
        // (同托盘菜单抓帧惯例),主题切换后重建菜单。
        auto* page = new DownloadPage(nullptr);
        page->set_display_style(TaskDisplayStyle::Table);
        page->resize(1120, 720);
        page->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        auto* table = page->findChild<QTableWidget*>("taskTable");
        const auto row_of = [table](std::uint64_t id) -> int {
            for (int row = 0; row < table->rowCount(); ++row) {
                auto* item = table->item(row, 0);
                if (item && item->data(Qt::UserRole).toULongLong() == id) {
                    return row;
                }
            }
            return -1;
        };
        const auto snap_menu = [&](QMenu* menu, const QString& name) {
            if (!menu) {
                std::fprintf(stderr, "no menu for %s\n", qPrintable(name));
                return;
            }
            menu->ensurePolished();
            menu->show();
            pump(8);
            const QString path = out_dir + "/" + name + ".png";
            if (!menu->grab().save(path)) {
                std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
            } else {
                std::printf("saved %s\n", qPrintable(path));
            }
            menu->hide();
            delete menu;
        };
        const auto snap_trio = [&](const QString& tag) {
            // 下载中单选:任务 1(Downloading;视图过滤掉 Completed 行)
            page->set_view_mode(DownloadViewMode::Downloading);
            page->update_tasks(demo_tasks());
            pump(8);
            snap_menu(page->build_task_context_menu(row_of(1)),
                      "task_ctx_menu_" + tag);
            // 已完成单选:任务 4(视图过滤后仅 4/6/7 三行)
            page->set_view_mode(DownloadViewMode::Completed);
            pump(8);
            snap_menu(page->build_task_context_menu(row_of(4)),
                      "completed_ctx_menu_" + tag);
            // 已完成多选:选中 4/6 两行命中批量菜单
            table->selectionModel()->select(
                table->model()->index(row_of(4), 0),
                QItemSelectionModel::Select | QItemSelectionModel::Rows);
            table->selectionModel()->select(
                table->model()->index(row_of(6), 0),
                QItemSelectionModel::Select | QItemSelectionModel::Rows);
            snap_menu(page->build_task_context_menu(row_of(4)),
                      "completed_ctx_batch_" + tag);
            table->selectionModel()->clearSelection();
        };
        page->update_tasks(demo_tasks());
        pump(8);
        theme.set_theme(ThemeType::Light);
        snap_trio("light_1120");
        theme.set_theme(ThemeType::Dark);
        snap_trio("dark_1120");
        delete page;
        return 0;
    }

    if (airdrop_mode) {
        // 隔空传送页走查(UI-RD-002 airdrop 屏):发送双卡 .a-ico 图标盘 +
        // 尾端 chevron、好友信息卡文案、接收方/传送/最近传送三节,亮暗各一张。
        // airdrop 页无边夹具依赖(设备/记录为空态),theme 切换后 refresh()
        // 重建位图图标(action_card/node_card 均为调用时刻主题位图)。
        auto* airdrop = new proto::AirdropPage();
        airdrop->resize(1120, 720);
        airdrop->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        theme.set_theme(ThemeType::Light);
        airdrop->refresh();
        pump(8);
        airdrop->grab().save(out_dir + "/airdrop_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/airdrop_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        airdrop->refresh();
        pump(8);
        airdrop->grab().save(out_dir + "/airdrop_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/airdrop_dark_1120.png"));
        delete airdrop;
        return 0;
    }

    if (cross_device_mode) {
        // 跨设备页走查(UI-RD-002 cross-device 屏):同步内容节(5 开关) +
        // 我的设备节(本机卡 + 已配对卡 + 三步 flow) + 隔空传送节(双卡
        // .a-ico 图标盘 + 尾端 chevron)。本机卡 foot 为生产真值(码按需
        // 生成,不摆假码),亮暗各一张。
        auto* cross = new proto::CrossDevicePage();
        // 原型 cross-device 屏是长文档(页头 + 通知 + 同步内容 + 我的设备
        // + 隔空传送 四块):主档同 1120×720 视口口径(与各轮一致),另出
        // 一张同宽拉高的全内容档——双卡落在 720 折下,不拉高无从核对;
        // 宽度不变则布局不变,滚动位置恒 0,拉高只是同屏多露内容。
        cross->resize(1120, 720);
        cross->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            cross->refresh();
            pump(8);
            cross->resize(1120, 720);
            pump(8);
            const QString main =
                out_dir + "/cross_device_" + QString::fromLatin1(tags[t])
                + "_1120.png";
            cross->grab().save(main);
            std::printf("saved %s\n", qPrintable(main));
            cross->resize(1120, 1240);
            pump(8);
            const QString full =
                out_dir + "/cross_device_" + QString::fromLatin1(tags[t])
                + "_1120x1240.png";
            cross->grab().save(full);
            std::printf("saved %s\n", qPrintable(full));
        }
        delete cross;
        return 0;
    }

    if (friends_mode) {
        // 好友页走查(UI-RD-002 friends 屏):.avatar 首字母头像盘、
        // .friend-row(.btn.sm 行内钮 + 行分隔线末行免除)、节头两行
        // (h3 + tiny 副行),亮暗各一张。夹具对齐原型演示数据
        // (lin 请求 + zhang/wang/chen 三好友)。
        LocalStore& store = LocalStore::instance();
        for (const Friend& item : store.friends()) {
            store.remove_friend(item.id);
        }
        for (const FriendRequest& request : store.friend_requests()) {
            store.resolve_friend_request(request.id, false);
        }
        FriendRequest req;
        req.id = QStringLiteral("req-lin");
        req.name = QStringLiteral("lin");
        req.message = QStringLiteral("通过匹配码请求添加");
        req.created_at = 1760000000;
        store.add_friend_request(req);
        const auto demo_friend = [](const char* id, const char* name,
                                    int devices, const char* note) {
            Friend item;
            item.id = QString::fromLatin1(id);
            item.name = QString::fromUtf8(name);
            item.device_count = devices;
            item.note = QString::fromUtf8(note);
            item.added_at = 1760000000;
            return item;
        };
        store.add_friend(demo_friend("fr-zhang", "zhang", 2,
                                     "最近传送 3 天前"));
        store.add_friend(demo_friend("fr-wang", "wang", 1,
                                     "最近传送 昨天"));
        store.add_friend(demo_friend("fr-chen", "chen", 3,
                                     "在 1 个分享组中"));
        auto* friends = new proto::FriendsPage();
        friends->resize(1120, 720);
        friends->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        theme.set_theme(ThemeType::Light);
        friends->refresh();
        pump(8);
        friends->grab().save(out_dir + "/friends_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/friends_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        friends->refresh();
        pump(8);
        friends->grab().save(out_dir + "/friends_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/friends_dark_1120.png"));
        delete friends;
        return 0;
    }

    if (account_mode) {
        // 账号页走查(UI-RD-002 account 屏):.avatar.lg 资料头像、
        // .profile-stats 纯文本统计列、.flow .step 三段芯片步,亮暗各一张。
        // 夹具对齐原型演示数据量级(3 设备/3 好友/2 组/12 记录)。
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        profile.id = QStringLiteral("8f2c9a1d");
        profile.nickname = QStringLiteral("Falcon 用户");
        profile.phone = QStringLiteral("138****0000");
        profile.logged_in = false;
        profile.updated_at = 1760000000;
        store.save_profile(profile);
        for (int i = 0; i < 3; ++i) {
            PairedDevice device;
            device.id = QStringLiteral("dev-%1").arg(i);
            device.name = QStringLiteral("我的设备 %1").arg(i + 1);
            device.platform = QStringLiteral("linux");
            device.code = QStringLiteral("60%1 42%1").arg(i);
            device.paired_at = 1760000000;
            device.online = i == 0;
            store.add_paired_device(device);
        }
        const char* friend_names[] = {"zhang", "wang", "chen"};
        for (int i = 0; i < 3; ++i) {
            Friend item;
            item.id = QStringLiteral("fr-%1").arg(i);
            item.name = QString::fromUtf8(friend_names[i]);
            item.device_count = i + 1;
            item.note = QStringLiteral("最近传送 %1 天前").arg(i + 1);
            item.added_at = 1760000000;
            store.add_friend(item);
        }
        const char* group_names[] = {"项目组", "家人"};
        for (int i = 0; i < 2; ++i) {
            ShareGroup group;
            group.id = QStringLiteral("sg-%1").arg(i);
            group.name = QString::fromUtf8(group_names[i]);
            group.device_count = 2 + i;
            group.active = true;
            group.created_at = 1760000000;
            store.add_share_group(group);
        }
        const char* record_targets[] = {"我的笔记本", "zhang"};
        for (int i = 0; i < 12; ++i) {
            ShareRecord record;
            record.id = QStringLiteral("sr-%1").arg(i);
            record.content = QStringLiteral("安装包-%1.zip").arg(i);
            record.target = QString::fromUtf8(record_targets[i % 2]);
            record.method = QStringLiteral("我的设备");
            record.status = QStringLiteral("completed");
            record.size = QStringLiteral("156 MB");
            record.created_at = 1760000000 + i;
            store.add_share_record(record);
        }
        auto* account = new proto::AccountPage();
        account->resize(1120, 720);
        account->show();
        const auto pump_account = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump_account(8);
        theme.set_theme(ThemeType::Light);
        account->refresh();
        pump_account(8);
        account->grab().save(out_dir + "/account_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/account_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        account->refresh();
        pump_account(8);
        account->grab().save(out_dir + "/account_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/account_dark_1120.png"));
        delete account;
        return 0;
    }

    if (share_groups_mode) {
        // 分享组页走查(UI-RD-002 share-groups 屏):.group-card(图标盘 +
        // 活跃 tag.ok + 成员 chips + 删除钮)、两列网格、组内设备区,
        // 亮暗各一张。夹具对齐原型演示数据量级(2 组 / 3 设备)。
        LocalStore& store = LocalStore::instance();
        for (const ShareGroup& group : store.share_groups()) {
            store.remove_share_group(group.id);
        }
        for (const PairedDevice& device : store.paired_devices()) {
            store.remove_paired_device(device.id);
        }
        LocalProfile profile;
        profile.id = QStringLiteral("8f2c9a1d");
        profile.nickname = QStringLiteral("我");
        profile.phone = QStringLiteral("138****0000");
        profile.logged_in = false;
        profile.updated_at = 1760000000;
        store.save_profile(profile);
        for (int i = 0; i < 3; ++i) {
            PairedDevice device;
            device.id = QStringLiteral("dev-%1").arg(i);
            device.name = QStringLiteral("我的设备 %1").arg(i + 1);
            device.platform = QStringLiteral("linux");
            device.code = QStringLiteral("60%1 42%1").arg(i);
            device.paired_at = 1760000000;
            device.online = i == 0;
            store.add_paired_device(device);
        }
        const struct {
            const char* name;
            const char* members[4];
            int member_count;
            int devices;
        } demo_groups[] = {
            {"家庭共享", {"我", "zhang", "wang", "chen"}, 4, 6},
            {"项目组", {"我", "chen"}, 2, 4},
        };
        for (int i = 0; i < 2; ++i) {
            ShareGroup group;
            group.id = QStringLiteral("sg-%1").arg(i);
            group.name = QString::fromUtf8(demo_groups[i].name);
            for (int m = 0; m < demo_groups[i].member_count; ++m) {
                group.members << QString::fromUtf8(demo_groups[i].members[m]);
            }
            group.device_count = demo_groups[i].devices;
            group.active = true;
            group.created_at = 1760000000;
            store.add_share_group(group);
        }
        auto* groups = new proto::ShareGroupsPage();
        groups->resize(1120, 720);
        groups->show();
        const auto pump_groups = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump_groups(8);
        theme.set_theme(ThemeType::Light);
        groups->refresh();
        pump_groups(8);
        groups->grab().save(out_dir + "/share_groups_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/share_groups_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        groups->refresh();
        pump_groups(8);
        groups->grab().save(out_dir + "/share_groups_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/share_groups_dark_1120.png"));
        delete groups;
        return 0;
    }

    if (share_records_mode) {
        // 分享记录页走查(UI-RD-002 share-records 屏):节头两行 + .segmented
        // 分段选择、五列表格(内容/对象/方式/时间/状态)、notice,亮暗各一张。
        // 夹具对齐原型演示数据量级(3 条:直传/分组/一次性码)。
        LocalStore& store = LocalStore::instance();
        store.clear_share_records();
        const struct {
            const char* content;
            const char* target;
            const char* method;
            const char* status;
            const char* size;
            qint64 age_days;
        } demo_records[] = {
            {"项目资料归档.zip", "zhang", "好友直传", "completed", "156 MB", 1},
            {"Ubuntu 24.04.iso", "家庭共享", "分组同步", "completed", "2.8 GB", 3},
            {"设计稿-v2.fig", "一次性码", "一次性码", "canceled", "84 MB", 5},
        };
        for (const auto& demo : demo_records) {
            ShareRecord record;
            record.id = QStringLiteral("sr-%1").arg(demo.age_days);
            record.content = QString::fromUtf8(demo.content);
            record.target = QString::fromUtf8(demo.target);
            record.method = QString::fromUtf8(demo.method);
            record.status = QString::fromUtf8(demo.status);
            record.size = QString::fromUtf8(demo.size);
            record.created_at = 1760000000 - demo.age_days * 86400;
            store.add_share_record(record);
        }
        auto* records = new proto::ShareRecordsPage();
        records->resize(1120, 720);
        records->show();
        const auto pump_records = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump_records(8);
        theme.set_theme(ThemeType::Light);
        records->refresh();
        pump_records(8);
        records->grab().save(out_dir + "/share_records_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/share_records_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        records->refresh();
        pump_records(8);
        records->grab().save(out_dir + "/share_records_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/share_records_dark_1120.png"));
        delete records;
        return 0;
    }

    const auto shoot_all = [&](const QString& suffix) {
        go(QStringLiteral("下载任务"));
        shell.download->set_display_style(TaskDisplayStyle::Table);
        snap("download_table_" + suffix);
        shell.download->set_display_style(TaskDisplayStyle::Grid);
        snap("download_grid_" + suffix);
        shell.download->set_display_style(TaskDisplayStyle::Table);
        go(QStringLiteral("已完成"));
        snap("download_completed_" + suffix);
        shell.download->toggle_display_style();
        snap("download_completed_grid_" + suffix);
        shell.download->toggle_display_style();
        go(QStringLiteral("云盘空间"));
        snap("cloud_" + suffix);
        go(QStringLiteral("资源发现"));
        snap("discovery_" + suffix);
        go(QStringLiteral("回收站"));
        snap("trash_" + suffix);
        go(QStringLiteral("偏好设置"));
        snap("settings_" + suffix);
        // 设置组特写(做种/回收站/关于与更新组在滚动区折叠线以下,整窗截图看不到)
        for (auto* box : shell.root->findChildren<QGroupBox*>()) {
            const QString title = box->title();
            QString tag;
            if (title.contains(QString::fromUtf8("做种"))) {
                tag = "settings_seeding";
            } else if (title.contains(QString::fromUtf8("回收站"))) {
                tag = "settings_trash";
            } else if (title.contains(QString::fromUtf8("资源搜索"))) {
                tag = "settings_search";
            } else if (title.contains(QString::fromUtf8("关于与更新"))) {
                tag = "settings_about";
            } else {
                continue;
            }
            const QString path = out_dir + "/" + tag + "_" + suffix + ".png";
            if (!box->grab().save(path)) {
                std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
            } else {
                std::printf("saved %s\n", qPrintable(path));
            }
        }
        snap_add_dialog("add_dialog_" + suffix);
    };

    if (redesign_mode) {
        // 重设计提案全集:三方向 × 亮暗 × 14 功能面(1200 宽;960 挤压不在
        // 本单范围)。token 替换只发生在沙盒会话内,生产主题文件零触碰。
        shell.root->resize(1200, 800);
        for (const auto& dir : kRedesignDirections) {
            for (int t = 0; t < 2; ++t) {
                const bool dark = t == 1;
                const ThemeType theme_type = dark ? ThemeType::Dark : ThemeType::Light;
                theme.set_theme(theme_type);
                const RedesignHexMap* map = dark ? dir.dark_map : dir.light_map;
                const std::size_t n = dark ? dir.dark_n : dir.light_n;
                // checkbox 图标直接切 qrc 家族变体(色值即方向 token,见
                // apply_direction_theme 注释),不再写会话 SVG 文件
                apply_direction_theme(theme.stylesheet(theme_type), map, n,
                                      dark, dir.slug);
                qApp->setPalette(direction_palette(map, n, dark));
                const QString suffix = QString::fromLatin1(dir.slug) + "_"
                    + (dark ? QStringLiteral("dark") : QStringLiteral("light"));
                std::printf("=== redesign %s ===\n", dir.title);
                shoot_all(suffix);
                snap_tray_menu(QStringLiteral("tray_menu_") + suffix);
            }
        }
        delete shell.root;
        return 0;
    } else if (prototype_mode) {
        // Match the prototype viewport and its first-screen downloading table.
        shell.root->resize(1120, 720);
        theme.set_theme(ThemeType::Dark);
        go(QStringLiteral("下载任务"));
        snap(QStringLiteral("warm-console-dark"));
        // 变体 B:会话内 token 替换,生产主题文件零触碰
        apply_cold_dark_theme(theme.stylesheet(ThemeType::Dark));
        snap(QStringLiteral("cold-utility-dark"));
    } else {
        for (const auto& sz : size_cases) {
            shell.root->resize(sz.w, sz.h);
            theme.set_theme(ThemeType::Light);
            shoot_all(QString("light_") + sz.tag);
            theme.set_theme(ThemeType::Dark);
            shoot_all(QString("dark_") + sz.tag);
        }
    }

    delete shell.root;
    return 0;
}
