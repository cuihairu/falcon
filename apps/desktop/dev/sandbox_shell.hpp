#pragma once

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
    auto* sniff = new SniffResourcesPage;
    stack->addWidget(sniff);      // 5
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
    QObject::connect(side_bar, &SideBar::pageRequested, stack, [stack, sniff](const QString& route) {
        if (route == "sniff") stack->setCurrentWidget(sniff);
    });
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
