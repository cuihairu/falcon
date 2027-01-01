/**
 * @file my_library_page.cpp
 * @brief 我的资源（内置资源管理器）实现
 */

#include "my_library_page.hpp"

#include "services/completed_file_policy.hpp"
#include "services/media_catalog.hpp"
#include "dialogs/media_settings_dialog.hpp"
#include "pages/cinema_page.hpp"

#include <QCheckBox>
#include <QSignalBlocker>
#include <QStackedLayout>
#include "utils/format_utils.hpp"
#include "utils/elevation.hpp"
#include "utils/icon_utils.hpp"
#include "widgets/ui_components.hpp"

#include <QApplication>
#include <QClipboard>
#include <algorithm>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QStyle>
#include <QPushButton>
#include <QScrollArea>
#include <QCryptographicHash>
#include <QSettings>
#include <QUrl>
#include <QVBoxLayout>

namespace falcon::desktop::proto {

namespace {

using media::favorite_paths;
using media::set_favorite;

QString source_host(const std::string& url)
{
    const QUrl parsed(QString::fromStdString(url));
    // Magnet links have no host; the prototype labels the source explicitly.
    if (parsed.scheme().compare(QStringLiteral("magnet"), Qt::CaseInsensitive) == 0)
        return QObject::tr("磁力链接");
    const QString host = parsed.host();
    return host.isEmpty() ? QObject::tr("本地") : host;
}

} // namespace

LibraryCategory library_category_of(const QString& suffix)
{
    using completed_file_policy::Kind;
    switch (completed_file_policy::kind_of(suffix.toStdString())) {
    case Kind::Video: return LibraryCategory::Video;
    case Kind::Software: return LibraryCategory::Software;
    case Kind::Music: return LibraryCategory::Music;
    case Kind::Image: return LibraryCategory::Image;
    case Kind::Archive: return LibraryCategory::Archive;
    case Kind::DiskImage: return LibraryCategory::DiskImage;
    default: return LibraryCategory::Docs;
    }
}

LibraryCategory library_category_for_path(const QString& path)
{
    return library_category_of(QFileInfo(path).fileName());
}

QString library_category_name(LibraryCategory category)
{
    switch (category) {
    case LibraryCategory::Video: return QObject::tr("片库");
    case LibraryCategory::Software: return QObject::tr("软件库");
    case LibraryCategory::Music: return QObject::tr("音乐");
    case LibraryCategory::Docs: return QObject::tr("资料");
    case LibraryCategory::Image: return QObject::tr("图片");
    case LibraryCategory::Archive: return QObject::tr("压缩包");
    case LibraryCategory::DiskImage: return QObject::tr("镜像");
    default: return QObject::tr("全部");
    }
}

MyLibraryPage::MyLibraryPage(QWidget* parent, const QString& storage)
    : QWidget(parent), catalog_(new media::Catalog(this, storage))
{
    setProperty("route", "my-library");
    views_ = new QStackedLayout(this);
    views_->setContentsMargins(0, 0, 0, 0);
    auto* files = new QWidget(this);
    views_->addWidget(files);
    auto* root = new QVBoxLayout(files);
    root->setContentsMargins(24, 22, 24, 24);
    root->setSpacing(14);
    auto* header = ui::page_header(tr("我的资源"), this);
    // UIP-076: search lives on the header's right side, no refresh button,
    // and the categories are soft pill buttons carrying their counts.
    query_ = ui::search_field(tr("搜索资源"), this);
    query_->setMinimumWidth(104);
    query_->setMaximumWidth(240);
    auto* wall = ui::button(tr("片库海报墙"), this, "primaryButton");
    wall->setProperty("btnSm", true);
    header->addWidget(wall);
    connect(wall, &QPushButton::clicked, this, &MyLibraryPage::show_cinema);
    auto* local = new QCheckBox(tr("读取本地 NFO"), this);
    local_nfo_ = local;
    local->setObjectName("libraryReadNfo");
    local->setToolTip(tr("仅在片库查看同名 NFO 中的影片资料，不查询在线服务"));
    local->setChecked(catalog_->local());
    local->hide();
    header->addWidget(local);
    connect(local, &QCheckBox::toggled, catalog_, &media::Catalog::set_local);
    connect(catalog_, &media::Catalog::settings_changed, this, [this] {
        const QSignalBlocker guard(local_nfo_);
        local_nfo_->setChecked(catalog_->local());
    });
    connect(catalog_, &media::Catalog::changed, this, [this] {
        if (category_ == static_cast<int>(LibraryCategory::Video)) rebuild();
    });
    header->addWidget(query_);
    root->addLayout(header);

    // Resource source switches mirror the prototype "资源来源" card. Local
    // downloads and the cinema wall are enabled by default; cloud and storage
    // node indexes stay off until the user connects them on their own pages.
    auto* sources = new QFrame(this);
    sources->setObjectName(QStringLiteral("librarySourceCard"));
    sources->setAttribute(Qt::WA_StyledBackground);
    auto* sources_layout = new QVBoxLayout(sources);
    sources_layout->setContentsMargins(14, 12, 14, 12);
    sources_layout->setSpacing(8);
    auto* sources_head = new QHBoxLayout;
    sources_head->addWidget(ui::label(tr("资源来源"), sources, "rowLabel"));
    sources_head->addStretch(1);
    sources_head->addWidget(ui::label(tr("汇总已接入来源的轻量索引，不同步文件本体"),
                                      sources, "summaryCaption"));
    sources_layout->addLayout(sources_head);
    const struct SourceSpec {
        QString key;
        QString title;
        QString desc;
        bool enabled;
        QString connect_route;
    } source_specs[] = {
        {QStringLiteral("local"), tr("本机已完成"), tr("本机下载目录中的文件"), true, {}},
        {QStringLiteral("cinema"), tr("片库海报墙"), tr("影片、季集与手工资料"), true, {}},
        {QStringLiteral("cloud"), tr("云盘空间"), tr("云端文件索引"), false, QStringLiteral("cloud")},
        {QStringLiteral("devices"), tr("存储节点"), tr("NAS 与路由上的文件索引"),
         false, QStringLiteral("nas-nodes")},
    };
    for (const auto& spec : source_specs) {
        auto* row = new QWidget(sources);
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(0, 0, 0, 0);
        row_layout->setSpacing(8);
        auto* texts = new QVBoxLayout;
        texts->setSpacing(2);
        texts->addWidget(ui::label(spec.title, row, "rowLabel"));
        texts->addWidget(ui::label(spec.desc, row, "summaryCaption"));
        row_layout->addLayout(texts);
        row_layout->addStretch(1);
        if (!spec.connect_route.isEmpty()) {
            auto* connect_button = ui::button(tr("接入"), row, "smButton");
            connect_button->setObjectName(QStringLiteral("librarySourceConnect_") + spec.key);
            connect_button->setAccessibleName(spec.title + tr("接入"));
            connect(connect_button, &QPushButton::clicked, this,
                    [this, route = spec.connect_route] { emit source_connect_requested(route); });
            row_layout->addWidget(connect_button);
        }
        auto* toggle = new QCheckBox(row);
        toggle->setObjectName(QStringLiteral("librarySource_") + spec.key);
        toggle->setAccessibleName(spec.title);
        toggle->setChecked(spec.enabled);
        source_toggles_.insert(spec.key, toggle);
        connect(toggle, &QCheckBox::toggled, this, [this](bool) { rebuild(); });
        row_layout->addWidget(toggle);
        sources_layout->addWidget(row);
    }
    root->addWidget(sources);

    auto* bar = new QWidget(this);
    bar->setObjectName(QStringLiteral("libraryCategoryBar"));
    auto* bar_layout = new QHBoxLayout(bar);
    bar_layout->setContentsMargins(0, 1, 0, 0);
    bar_layout->setSpacing(6);
    tabs_ = new QButtonGroup(this);
    for (int i = 0; i <= static_cast<int>(LibraryCategory::DiskImage); ++i) {
        auto* button = new QPushButton(bar);
        button->setObjectName(QStringLiteral("libraryCategoryButton"));
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        tabs_->addButton(button, i);
        bar_layout->addWidget(button);
    }
    tabs_->button(0)->setChecked(true);
    bar_layout->addStretch(1);
    root->addWidget(bar);
    connect(tabs_, &QButtonGroup::idClicked, this, [this, local](int id) {
        category_ = id;
        const bool video = id == static_cast<int>(LibraryCategory::Video);
        local->setVisible(video && local_downloads_);
        if (video) catalog_->activate();
        rebuild();
    });
    connect(query_, &QLineEdit::textChanged, this, [this](const QString&) { rebuild(); });

    scroll_ = new QScrollArea(this);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setWidgetResizable(true);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* host = new QWidget;
    scroll_->setWidget(host);
    scroll_->viewport()->setAutoFillBackground(false);
    host->setAutoFillBackground(false);
    list_ = new QVBoxLayout(host);
    list_->setContentsMargins(0, 0, 0, 0);
    list_->setAlignment(Qt::AlignTop);
    root->addWidget(scroll_, 1);

    empty_ = new QWidget(this);
    empty_->setObjectName("summaryCard");
    empty_->setAttribute(Qt::WA_StyledBackground);
    elevation::apply(empty_, elevation::Level::Popover);
    auto* layout = new QVBoxLayout(empty_);
    layout->setContentsMargins(24, 36, 24, 36);
    layout->setSpacing(12);
    layout->addStretch();
    empty_icon_ = new QLabel(empty_);
    empty_icon_->setObjectName("emptyStateGlyph");
    empty_icon_->setFixedSize(54, 54);
    empty_icon_->setAlignment(Qt::AlignCenter);
    layout->addWidget(empty_icon_, 0, Qt::AlignHCenter);
    empty_title_ = ui::label({}, empty_, "emptyStateTitle");
    empty_body_ = ui::label({}, empty_, "emptyStateBody");
    empty_body_->setWordWrap(true);
    for (auto* label : {empty_title_, empty_body_}) {
        label->setAlignment(Qt::AlignCenter);
        layout->addWidget(label);
    }
    layout->addStretch();
    root->addWidget(empty_, 1);

    update_category_counts();
    rebuild();
}

void MyLibraryPage::refresh_empty_icon()
{
    const auto icon = query_->text().trimmed().isEmpty() ? icons::Id::Folder : icons::Id::Search;
    empty_icon_->setPixmap(icons::themed(icon, icons::ColorRole::Accent).pixmap(26, 26));
}

void MyLibraryPage::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (empty_icon_ && event->type() == QEvent::StyleChange) refresh_empty_icon();
}

void MyLibraryPage::set_local_downloads(bool enabled)
{
    if (enabled == local_downloads_) return;
    local_downloads_ = enabled;
    local_nfo_->setVisible(enabled && category_ == static_cast<int>(LibraryCategory::Video));
    update_tasks({});
}

QStringList MyLibraryPage::mpv_arguments(const QString& path)
{
    return catalog_->mpv_arguments(path);
}

void MyLibraryPage::show_media_settings()
{
    MediaSettingsDialog dialog(catalog_, this);
    dialog.exec();
}

void MyLibraryPage::set_source_enabled(const QString& source, bool enabled)
{
    if (auto* toggle = source_toggles_.value(source)) toggle->setChecked(enabled);
}

bool MyLibraryPage::source_enabled(const QString& source) const
{
    const auto* toggle = source_toggles_.value(source);
    return toggle && toggle->isChecked();
}

void MyLibraryPage::show_cinema()
{
    if (!cinema_) {
        cinema_ = new CinemaPage(catalog_, this);
        views_->addWidget(cinema_);
        connect(cinema_, &CinemaPage::play_requested, this, &MyLibraryPage::play_requested);
        connect(cinema_, &CinemaPage::back_requested, this, [this] {
            views_->setCurrentIndex(0);
            rebuild();
        });
    }
    views_->setCurrentWidget(cinema_);
}

bool MyLibraryPage::matches(const QString& path, const QString& term) const
{
    if (term.isEmpty() || QFileInfo(path).fileName().contains(term, Qt::CaseInsensitive)) return true;
    if (!local_downloads_ || category_ != static_cast<int>(LibraryCategory::Video)) return false;
    const auto* entry = catalog_->find(path);
    return entry && entry->matches(term);
}

void MyLibraryPage::update_tasks(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks)
{
    std::vector<falcon::daemon::rpc::TaskSnapshot> next;
    next.reserve(tasks.size());
    QStringList videos;
    for (const auto& task : tasks) {
        if (task.status == falcon::TaskStatus::Completed && !task.output_path.empty()) {
            next.push_back(task);
            if (local_downloads_) {
                const auto path = QString::fromStdString(task.output_path);
                if (library_category_for_path(path) == LibraryCategory::Video) videos.append(path);
            }
        }
    }

    catalog_->set_completed(std::move(videos));
    // UIP-075: compute lightweight fingerprint of visible rows + favorites version on poll; if identical only sync data and skip rebuild,
    // avoid rebuilding row widgets every 500ms causing hover/focus loss and dropped clicks between mousePress and Release.
    const QString term = query_ ? query_->text().trimmed() : QString();
    QStringList sig;
    for (const auto& task : next) {
        const QString path = QString::fromStdString(task.output_path);
        const auto category = library_category_for_path(path);
        if (category_ != 0 && static_cast<int>(category) != category_) continue;
        if (!matches(path, term)) continue;
        sig << QStringLiteral("%1|%2|%3|%4|%5")
                   .arg(qulonglong(task.id))
                   .arg(QString::fromStdString(task.output_path))
                   .arg(qulonglong(task.total_bytes))
                   .arg(task.completed_at ? static_cast<qlonglong>(*task.completed_at) : 0)
                   .arg(static_cast<int>(task.status));
    }
    const QByteArray raw = (sig.join(QLatin1Char('\n')) + QLatin1String("\n--fav--\n")
                            + favorite_paths().join(QLatin1Char('\n'))).toUtf8();
    const QString fingerprint = QString::fromLatin1(
        QCryptographicHash::hash(raw, QCryptographicHash::Sha1).toHex());
    const bool unchanged = (property("fingerprint").toString() == fingerprint);
    completed_ = std::move(next);
    // Counts follow the unfiltered completed set, so a search term never
    // shrinks them.
    update_category_counts();
    if (unchanged) {
        return;
    }
    setProperty("fingerprint", fingerprint);
    rebuild();
}

QWidget* MyLibraryPage::make_row(const falcon::daemon::rpc::TaskSnapshot& task,
                                 const std::vector<std::string>& all_paths,
                                 const QStringList& favorites)
{
    const QString path = QString::fromStdString(task.output_path);
    const QFileInfo info(path);
    const QString suffix = info.suffix().toLower();
    const auto category = library_category_for_path(path);
    const QString shown_name = QString::fromStdString(
        completed_file_policy::display_name(task.output_path, all_paths));

    auto* row = new QWidget(this);
    row->setObjectName("libraryRow");
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(6);

    layout->addWidget(ui::file_mark(suffix, row, 36));
    layout->addSpacing(6);

    auto* text = new QVBoxLayout;
    text->setSpacing(2);
    auto* name = new ui::ElidedLabel(shown_name, row);
    name->setObjectName("sectionTitle");
    name->setToolTip(path);  // 完整路径可查阅
    text->addWidget(name);
    if (local_downloads_ && category_ == static_cast<int>(LibraryCategory::Video)) {
        const auto* entry = catalog_->find(path);
        if (entry && entry->identified) {
            auto title = entry->title();
            if (!entry->caption().isEmpty()) title += " · " + entry->caption();
            name->set_value(title + QStringLiteral("  ·  ") + shown_name);
            name->setToolTip(path);
        }
    }
    QString meta = fmt::bytes(task.total_bytes) + QStringLiteral(" · ")
        + library_category_name(category) + QStringLiteral(" · ") + source_host(task.url);
    if (task.seeding_active || task.upload_active) {
        meta += tr(" · 做种中");
    }
    if (task.completed_at) {
        meta += tr(" · %1 完成").arg(
            QDateTime::fromSecsSinceEpoch(static_cast<qint64>(*task.completed_at))
                .toString("MM-dd HH:mm"));
    }
    auto* meta_label = new ui::ElidedLabel(meta, row);
    meta_label->setObjectName("workspaceMeta");
    text->addWidget(meta_label);
    layout->addLayout(text, 1);

    // 片库/音乐带播放按钮（复用设置页「播放」组的播放器选择）
    if (category == LibraryCategory::Video || category == LibraryCategory::Music) {
        auto* play = ui::button(tr("播放"), row, "smButton");
        play->setToolTip(tr("用设置的播放器播放"));
        connect(play, &QPushButton::clicked, this, [this, path] { emit play_requested(path); });
        layout->addWidget(play);
    }

    auto* locate = ui::button(tr("打开文件夹"), row, "libraryGhostAction");
    locate->setToolTip(tr("打开文件夹：%1").arg(QFileInfo(path).absolutePath()));
    connect(locate, &QPushButton::clicked, this, [path] {
        // QDesktopServices 打开所在目录（Explorer/Finder 选中由平台决定）
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
    });
    layout->addWidget(locate);

    auto* copy_path = ui::button(tr("复制路径"), row, "copyLibraryPathButton");
    copy_path->setToolTip(path);
    connect(copy_path, &QPushButton::clicked, this, [path] {
        if (auto* clipboard = QApplication::clipboard()) clipboard->setText(path);
    });
    layout->addWidget(copy_path);

    const bool favorited = favorites.contains(path);
    auto* star = ui::button(favorited ? tr("★") : tr("☆"), row, "libraryStarButton");
    star->setProperty("favorited", favorited);
    star->setToolTip(favorited ? tr("取消收藏") : tr("收藏"));
    connect(star, &QPushButton::clicked, this, [this, star, path] {
        const bool on = !favorite_paths().contains(path);
        set_favorite(path, on);
        star->setText(on ? tr("★") : tr("☆"));
        star->setProperty("favorited", on);
        star->setToolTip(on ? tr("取消收藏") : tr("收藏"));
        // Property-based QSS needs a re-polish to repaint the accent colour.
        star->style()->unpolish(star);
        star->style()->polish(star);
    });
    layout->addWidget(star);
    return row;
}

void MyLibraryPage::update_category_counts()
{
    if (!tabs_) return;
    const int count = static_cast<int>(LibraryCategory::DiskImage) + 1;
    QVector<int> counts(count, 0);
    for (const auto& task : completed_) {
        ++counts[0];
        const int category = static_cast<int>(
            library_category_for_path(QString::fromStdString(task.output_path)));
        if (category > 0 && category < count) ++counts[category];
    }
    for (int i = 0; i < count; ++i) {
        auto* button = tabs_->button(i);
        if (!button) continue;
        button->setText(QStringLiteral("%1 %2")
                            .arg(library_category_name(static_cast<LibraryCategory>(i)))
                            .arg(counts[i]));
    }
}

void MyLibraryPage::rebuild()
{
    if (!list_) return;
    ui::clear_layout(list_);
    const QString term = query_ ? query_->text().trimmed() : QString();
    const auto favorites = favorite_paths();
    std::vector<std::string> all_paths;
    all_paths.reserve(completed_.size());
    for (const auto& item : completed_) all_paths.push_back(item.output_path);
    std::vector<falcon::daemon::rpc::TaskSnapshot> rows;
    for (const auto& task : completed_) {
        const QString path = QString::fromStdString(task.output_path);
        const auto category = library_category_for_path(path);
        if (category_ != 0 && static_cast<int>(category) != category_) continue;
        const bool cinema_source = category == LibraryCategory::Video;
        const QString source_key = cinema_source ? QStringLiteral("cinema")
                                                 : QStringLiteral("local");
        if (!source_enabled(source_key)) continue;
        if (!matches(path, term)) continue;
        rows.push_back(task);
    }
    // 已完成按完成时间倒序（同秒按任务 ID 稳定回退），并保留做种状态展示
    std::stable_sort(rows.begin(), rows.end(),
                     [](const falcon::daemon::rpc::TaskSnapshot& a,
                        const falcon::daemon::rpc::TaskSnapshot& b) {
                         const qint64 ta = a.completed_at ? *a.completed_at : 0;
                         const qint64 tb = b.completed_at ? *b.completed_at : 0;
                         if (ta != tb) return ta > tb;
                         return a.id > b.id;
                     });
    empty_->setVisible(rows.empty());
    scroll_->setVisible(!rows.empty());
    if (!rows.empty()) {
        // One shared section card; a divider separates rows but never trails
        // the last one (prototype .section-card rows).
        auto* card = new QFrame(this);
        card->setObjectName("searchFilterCard");
        auto* card_layout = new QVBoxLayout(card);
        card_layout->setContentsMargins(0, 0, 0, 0);
        card_layout->setSpacing(0);
        for (size_t i = 0; i < rows.size(); ++i) {
            if (i > 0) {
                auto* divider = new QFrame(card);
                divider->setObjectName("settingsRowSeparator");
                divider->setFixedHeight(1);
                card_layout->addWidget(divider);
            }
            card_layout->addWidget(make_row(rows[i], all_paths, favorites));
        }
        list_->addWidget(card);
    } else {
        refresh_empty_icon();
        if (!term.isEmpty()) {
            empty_title_->setText(tr("没有匹配的资源"));
            empty_body_->setText(tr("换个关键词，或清空搜索框查看当前分类。"));
        } else if (!source_enabled(QStringLiteral("local")) &&
                   !source_enabled(QStringLiteral("cinema"))) {
            empty_title_->setText(tr("请至少开启一个资源来源"));
            empty_body_->setText(tr("在上方「资源来源」中开启本机已完成或片库海报墙。"));
        } else if (category_ != 0) {
            empty_title_->setText(tr("此分类暂无资源"));
            empty_body_->setText(tr("选择「全部」查看其他已下载的文件。"));
        } else {
            empty_title_->setText(tr("还没有资源"));
            empty_body_->setText(tr("下载完成后，文件会按类型自动归类到这里。"));
        }
    }
}

} // namespace falcon::desktop::proto
