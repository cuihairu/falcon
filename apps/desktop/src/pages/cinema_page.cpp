#include "pages/cinema_page.hpp"

#include "services/media_lookup.hpp"
#include "dialogs/media_details_dialog.hpp"
#include "dialogs/media_settings_dialog.hpp"
#include "widgets/cinema_cover.hpp"
#include "widgets/ui_components.hpp"

#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <utility>

namespace falcon::desktop::proto {
namespace {
constexpr int per_page = 24;
enum Filter { Recent, Movies, Shows, Favorites, Unmatched };

bool in_library(const media::Entry& entry, const QString& root)
{
    if (root.isEmpty()) return true;
    if (root == ":downloads") return entry.downloaded;
    if (root.startsWith(":collection:")) return entry.edits.collection == root.mid(12);
    auto key = media::path_key(root);
    if (!key.endsWith('/')) key += '/';
    return media::path_key(entry.path).startsWith(key);
}

QList<QList<media::Entry>> group_files(const QList<media::Entry>& files, const QString& root,
                                      int filter, const QString& search)
{
    const auto stars = media::favorite_paths();
    const QSet<QString> favorites(stars.cbegin(), stars.cend());
    QList<QList<media::Entry>> groups;
    QHash<QString, int> index;
    QSet<QString> visible;
    for (const auto& entry : files) {
        if (!in_library(entry, root)) continue;
        if (filter == Shows && entry.info.show_title.isEmpty()) continue;
        if (filter == Movies && !entry.info.show_title.isEmpty()) continue;
        if (filter == Unmatched && entry.identified) continue;
        const auto key = entry.group_key();
        if (!index.contains(key)) {
            index.insert(key, groups.size());
            groups.append(QList<media::Entry>{});
        }
        auto& versions = groups[index.value(key)];
        if (entry.available && !versions.isEmpty() && !versions.first().available)
            versions.prepend(entry);
        else
            versions.append(entry);
        if (entry.matches(search) && (filter != Favorites || favorites.contains(entry.path)))
            visible.insert(key);
    }
    groups.erase(std::remove_if(groups.begin(), groups.end(), [&](const auto& group) {
        return !visible.contains(group.first().group_key());
    }), groups.end());
    return groups;
}
} // namespace

CinemaPage::CinemaPage(media::Catalog* catalog, QWidget* parent)
    : QWidget(parent), catalog_(catalog)
{
    setObjectName("cinemaPage");
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 17, 20, 16);
    root->setSpacing(12);
    auto* header = ui::page_header(tr("片库"), this);
    auto* back = ui::button(tr("‹ 我的资源"), this, "smButton");
    back->setAccessibleName(tr("返回我的资源"));
    header->insertWidget(0, back);
    connect(back, &QPushButton::clicked, this, &CinemaPage::back_requested);
    search_ = ui::search_field(tr("搜索片名、年份或文件"), this);
    search_->setMaximumWidth(215);
    search_->setMinimumWidth(125);
    header->addWidget(search_);
    auto* settings = ui::button(tr("刮削设置"), this, "smButton");
    header->addWidget(settings);
    root->addLayout(header);
    connect(settings, &QPushButton::clicked, this, &CinemaPage::show_settings);

    auto* options = new QHBoxLayout;
    options->setSpacing(5);
    filters_ = new QButtonGroup(this);
    for (const auto& text : {tr("推荐"), tr("电影"), tr("电视剧"), tr("收藏"), tr("待识别")}) {
        auto* tab = ui::button(text, this, "libraryCategoryButton");
        tab->setCheckable(true);
        filters_->addButton(tab, filters_->buttons().size());
        options->addWidget(tab);
    }
    filters_->button(Recent)->setChecked(true);
    options->addStretch();
    scan_ = ui::button(tr("重新扫描"), this, "smButton");
    options->addWidget(scan_);
    library_ = new QComboBox(this);
    library_->setObjectName("cinemaLibraries");
    library_->setAccessibleName(tr("筛选媒体库"));
    library_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    library_->setMinimumContentsLength(6);
    library_->setMaximumWidth(160);
    refresh_libraries();
    options->addWidget(library_);
    root->addLayout(options);

    scroll_ = new QScrollArea(this);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setWidgetResizable(true);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* host = new QWidget;
    scroll_->setWidget(host);
    host->setAutoFillBackground(false);
    scroll_->viewport()->setAutoFillBackground(false);
    content_ = new QVBoxLayout(host);
    content_->setContentsMargins(0, 0, 2, 0);
    content_->setSpacing(14);
    root->addWidget(scroll_, 1);
    connect(catalog_, &media::Catalog::changed, this, [this] {
        refresh_libraries();
        rebuild();
    });
    connect(catalog_, &media::Catalog::settings_changed, this, [this] {
        refresh_libraries();
        change_filter();
    });
    connect(catalog_, &media::Catalog::state_changed, this, &CinemaPage::refresh_state);
    connect(catalog_->lookup(), &media::Lookup::state_changed, this, &CinemaPage::refresh_state);
    connect(scan_, &QPushButton::clicked, this, [this] {
        if (catalog_->busy()) catalog_->cancel();
        else catalog_->rescan(true);
    });
    connect(library_, &QComboBox::currentIndexChanged, this, &CinemaPage::change_filter);
    connect(search_, &QLineEdit::textChanged, this, &CinemaPage::change_filter);
    connect(filters_, &QButtonGroup::idClicked, this, &CinemaPage::change_filter);
    connect(scroll_->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this] {
        QTimer::singleShot(0, this, &CinemaPage::layout_tiles);
    });
    rebuild();
    catalog_->activate();
}

CinemaPage::~CinemaPage()
{
    if (cancelled_) cancelled_->store(true);
}

void CinemaPage::refresh_libraries()
{
    const auto selected = library_->currentData();
    const QSignalBlocker block(library_);
    library_->clear();
    library_->addItem(tr("全部片库"), "");
    library_->addItem(tr("下载完成"), ":downloads");
    for (const auto& root : catalog_->roots()) {
        auto name = QDir(root).dirName();
        if (name.isEmpty() || library_->findText(name) >= 0) name = QDir::toNativeSeparators(root);
        library_->addItem(name, root);
        library_->setItemData(library_->count() - 1, root.toHtmlEscaped(), Qt::ToolTipRole);
    }
    QSet<QString> collections;
    for (const auto& file : catalog_->snapshot().files)
        if (!file.edits.collection.isEmpty()) collections.insert(file.edits.collection);
    auto names = collections.values();
    std::sort(names.begin(), names.end());
    for (const auto& name : std::as_const(names))
        library_->addItem(tr("合集 · %1").arg(name), ":collection:" + name);
    library_->setCurrentIndex(std::max(0, library_->findData(selected)));
}

void CinemaPage::refresh_state()
{
    scan_->setText(catalog_->busy() ? tr("取消扫描") : tr("重新扫描"));
    if (!state_) return;
    const auto& result = catalog_->snapshot();
    QString status;
    if (catalog_->busy()) status = tr("正在扫描…");
    else if (!result.error.isEmpty()) status = result.error;
    else if (result.cancelled) status = tr("扫描已取消");
    else if (!result.offline_roots.isEmpty()) status = tr("%1 个目录离线").arg(result.offline_roots.size());
    else if (catalog_->lookup()->permissions().enabled) status = catalog_->lookup()->status();
    else status = catalog_->local() ? tr("在线刮削已关闭") : tr("本地与在线识别均已关闭");
    state_->set_value(status);
    state_->setToolTip(result.offline_roots.isEmpty() ? status
                                                    : result.offline_roots.join('\n').toHtmlEscaped());
}

void CinemaPage::change_filter()
{
    page_ = 0;
    scroll_->verticalScrollBar()->setValue(0);
    rebuild();
}

void CinemaPage::rebuild()
{
    if (cancelled_) cancelled_->store(true);
    covers_.clear();
    tiles_ = nullptr;
    ui::clear_layout(content_);
    QWidget* host = scroll_->widget();
    const auto filter = filters_->checkedId();
    const auto term = search_->text().trimmed();
    const auto groups = group_files(catalog_->snapshot().files, library_->currentData().toString(), filter, term);
    const int count = static_cast<int>(groups.size());
    const int pages = (count + per_page - 1) / per_page;
    page_ = std::clamp(page_, 0, std::max(0, pages - 1));
    int next_variant = 0;
    const auto make_cover = [&](const QList<media::Entry>& group, bool banner) {
        auto* cover = new CinemaCover(group.first(), banner, static_cast<int>(group.size()),
                                     banner ? 0 : next_variant++, host);
        covers_.append(cover);
        connect(cover, &QAbstractButton::clicked, this, [this, group] { open_details(group); });
        return cover;
    };
    const bool home = filter == Recent && page_ == 0 && term.isEmpty();
    if (home && !groups.isEmpty()) {
        const auto& group = groups.first();
        auto* feature = make_cover(group, true);
        auto* star = ui::button({}, feature, "smButton");
        const auto path = group.first().path;
        auto sync = [star, path] {
            star->setText(media::favorite_paths().contains(path) ? tr("★ 已收藏") : tr("☆ 收藏"));
        };
        sync();
        star->setGeometry(117, feature->height() - 59, 87, 34);
        connect(star, &QPushButton::clicked, this, [path, sync] {
            media::set_favorite(path, !media::favorite_paths().contains(path));
            sync();
        });
        content_->addWidget(feature);
    }
    auto* caption = new QHBoxLayout;
    const auto heading = home ? tr("最近入库") : tr("筛选结果");
    caption->addWidget(ui::label(tr("%1 · %2").arg(heading).arg(count), host, "sectionTitle"));
    state_ = new ui::ElidedLabel({}, host);
    state_->setObjectName("workspaceMeta");
    state_->setAlignment(Qt::AlignVCenter | Qt::AlignRight);
    caption->addWidget(state_, 1);
    content_->addLayout(caption);
    refresh_state();

    if (count == 0) {
        const bool empty = catalog_->snapshot().files.isEmpty();
        content_->addStretch();
        auto* title = ui::label(empty ? tr("片库还没有影片") : tr("没有匹配的影片"), host, "emptyStateTitle");
        auto* help = ui::label(empty ? tr("添加本机影片目录，或等待视频下载完成。原文件会保留在原处。")
                                     : tr("试着切换片库或清除筛选条件。"), host, "emptyStateBody");
        help->setWordWrap(true);
        for (auto* label : {title, help}) {
            label->setAlignment(Qt::AlignCenter);
            content_->addWidget(label);
        }
        auto* action = ui::button(empty ? tr("管理片库目录") : tr("清除筛选"), host, "primaryButton");
        content_->addWidget(action, 0, Qt::AlignHCenter);
        connect(action, &QPushButton::clicked, this, [this, empty] {
            if (empty) show_settings();
            else {
                const QSignalBlocker a(search_), b(library_);
                search_->clear();
                library_->setCurrentIndex(0);
                filters_->button(Recent)->setChecked(true);
                change_filter();
            }
        });
    } else {
        tiles_ = new QGridLayout;
        tiles_->setHorizontalSpacing(13);
        tiles_->setVerticalSpacing(14);
        content_->addLayout(tiles_);
        for (int i = page_ * per_page; i < std::min(count, (page_ + 1) * per_page); ++i)
            make_cover(groups.at(i), false);
        layout_tiles();
    }
    if (pages > 1) {
        auto* footer = new QHBoxLayout;
        auto* previous = ui::button(tr("上一页"), host, "smButton");
        auto* next = ui::button(tr("下一页"), host, "smButton");
        previous->setEnabled(page_ > 0);
        next->setEnabled(page_ + 1 < pages);
        footer->addStretch();
        footer->addWidget(previous);
        footer->addWidget(ui::label(tr("%1 / %2").arg(page_ + 1).arg(pages), host));
        footer->addWidget(next);
        footer->addStretch();
        content_->addLayout(footer);
        const auto turn = [this](int increment) {
            page_ += increment;
            scroll_->verticalScrollBar()->setValue(0);
            rebuild();
        };
        connect(previous, &QPushButton::clicked, this, [turn] { turn(-1); });
        connect(next, &QPushButton::clicked, this, [turn] { turn(1); });
    }
    content_->addStretch();
    load_art();
}

void CinemaPage::layout_tiles()
{
    if (!tiles_) return;
    const int width = std::max(200, scroll_->viewport()->width() - 2);
    // Keep the six-cover shelf visible in a narrow desktop content area.
    // Large windows fit more columns once they would exceed 175 px each.
    if (!covers_.isEmpty() && covers_.first()->objectName() == "cinemaFeature") {
        auto* feature = covers_.first();
        feature->setFixedHeight(height() < 570 ? 169 : 188);
        if (auto* star = feature->findChild<QPushButton*>()) star->move(117, feature->height() - 59);
    }
    const int columns = width < 660 ? std::max(2, (width + 13) / 116)
                                    : std::clamp((width + 13) / 157, 6, 10);
    const int tile_width = (width + 13) / columns - 13;
    if (columns != columns_ || tiles_->count() == 0) {
        for (int i = 0; i < columns_; ++i) tiles_->setColumnStretch(i, 0);
        columns_ = columns;
        while (auto* item = tiles_->takeAt(0)) delete item;
        int n = 0;
        for (auto* tile : covers_) {
            if (tile->objectName() == "cinemaFeature") continue;
            tiles_->addWidget(tile, n / columns, n % columns);
            ++n;
        }
        for (int i = 0; i < columns_; ++i) tiles_->setColumnStretch(i, 1);
    }
    for (auto* tile : covers_)
        if (tile->objectName() == "cinemaTile") tile->setFixedHeight(tile_width * 7 / 5 + 50);
}

void CinemaPage::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    QTimer::singleShot(0, this, &CinemaPage::layout_tiles);
}

void CinemaPage::load_art()
{
    QSet<QString> keys;
    for (auto* cover : covers_) {
        if (cover->key().isEmpty()) continue;
        keys.insert(cover->key());
        if (art_.contains(cover->key())) cover->set_art(art_.value(cover->key()));
    }
    for (auto it = art_.begin(); it != art_.end();) {
        if (!keys.contains(it.key())) it = art_.erase(it);
        else {
            keys.remove(it.key());
            ++it;
        }
    }
    if (keys.isEmpty()) return;
    using Images = QHash<QString, QImage>;
    auto* watcher = new QFutureWatcher<Images>(this);
    cancelled_ = std::make_shared<std::atomic<bool>>(false);
    const auto cancelled = cancelled_;
    connect(watcher, &QFutureWatcher<Images>::finished, this, [this, watcher, cancelled] {
        watcher->deleteLater();
        if (cancelled->load()) return;
        art_.insert(watcher->result());
        for (auto* cover : covers_) cover->set_art(art_.value(cover->key()));
    });
    const auto storage = catalog_->storage();
    watcher->setFuture(QtConcurrent::run([storage, keys, cancelled] {
        Images images;
        for (const auto& key : keys) {
            if (cancelled->load()) break;
            const auto image = media::load_poster(storage, key);
            if (!image.isNull()) images.insert(key, image);
        }
        return images;
    }));
}

void CinemaPage::show_settings()
{
    MediaSettingsDialog dialog(catalog_, this);
    dialog.exec();
}

void CinemaPage::open_details(const QList<media::Entry>& files)
{
    MediaDetailsDialog dialog(files, catalog_, this);
    connect(&dialog, &MediaDetailsDialog::play_requested, this, &CinemaPage::play_requested);
    dialog.exec();
    rebuild();
}

} // namespace falcon::desktop::proto
