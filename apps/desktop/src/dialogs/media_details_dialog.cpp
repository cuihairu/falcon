#include "dialogs/media_details_dialog.hpp"

#include "utils/format_utils.hpp"
#include "widgets/ui_components.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QListWidget>
#include <QSignalBlocker>
#include <QTextBrowser>
#include <QVBoxLayout>

#include <algorithm>
#include <tuple>
#include <utility>

namespace falcon::desktop {

MediaDetailsDialog::MediaDetailsDialog(QList<media::Entry> files, media::Catalog* catalog, QWidget* parent)
    : QDialog(parent), files_(std::move(files)), catalog_(catalog)
{
    setObjectName("mediaDetails");
    const bool show = !files_.isEmpty() && !files_.first().info.show_title.isEmpty();
    setWindowTitle(show ? tr("剧集详情") : tr("电影详情"));
    resize(680, 556);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 20, 24, 20);
    root->setSpacing(12);
    auto* header = new QHBoxLayout;
    heading_ = new ui::ElidedLabel({}, this);
    heading_->setObjectName("pageTitle");
    header->addWidget(heading_, 1);
    favorite_ = ui::button({}, this, "smButton");
    header->addWidget(favorite_);
    root->addLayout(header);
    source_ = new ui::ElidedLabel({}, this);
    source_->setObjectName("workspaceMeta");
    root->addWidget(source_);
    summary_ = new QTextBrowser(this);
    summary_->setObjectName("mediaPlot");
    summary_->setOpenExternalLinks(false);
    summary_->setMinimumHeight(80);
    summary_->setFrameShape(QFrame::NoFrame);
    root->addWidget(summary_, 1);
    auto* select = new QHBoxLayout;
    select->addWidget(ui::label(show ? tr("选集") : tr("文件与版本"), this, "sectionTitle"));
    select->addStretch();
    seasons_ = new QComboBox(this);
    seasons_->setObjectName("mediaSeasons");
    seasons_->setAccessibleName(tr("选择季"));
    seasons_->setVisible(show);
    select->addWidget(seasons_);
    root->addLayout(select);
    if (show) {
        std::stable_sort(files_.begin(), files_.end(), [](const auto& a, const auto& b) {
            return std::tie(a.info.season, a.info.episode, a.path) <
                   std::tie(b.info.season, b.info.episode, b.path);
        });
        for (const auto& item : std::as_const(files_)) {
            const int season = item.info.season.value_or(-1);
            if (seasons_->findData(season) < 0)
                seasons_->addItem(season < 0 ? tr("未分季") : tr("第 %1 季").arg(season), season);
        }
    }
    versions_ = new QListWidget(this);
    versions_->setObjectName("mediaVersions");
    versions_->setAccessibleName(show ? tr("剧集") : tr("影片文件"));
    versions_->setMinimumHeight(90);
    versions_->setTextElideMode(Qt::ElideMiddle);
    root->addWidget(versions_, 2);
    path_ = new ui::ElidedLabel({}, this);
    path_->setObjectName("workspaceMeta");
    root->addWidget(path_);
    auto* actions = new QHBoxLayout;
    auto* copy = ui::button(tr("复制路径"), this, "smButton");
    locate_ = ui::button(tr("打开文件夹"), this, "smButton");
    actions->addWidget(copy);
    actions->addWidget(locate_);
    actions->addStretch();
    auto* close = ui::button(tr("关闭"), this, "smButton");
    actions->addWidget(close);
    play_ = ui::button(tr("播放"), this, "primaryButton");
    actions->addWidget(play_);
    root->addLayout(actions);
    connect(seasons_, &QComboBox::currentIndexChanged, this, &MediaDetailsDialog::refresh_list);
    connect(versions_, &QListWidget::currentRowChanged, this, &MediaDetailsDialog::refresh_detail);
    connect(copy, &QPushButton::clicked, this, [this] {
        if (auto item = selected()) QApplication::clipboard()->setText(item->path);
    });
    connect(favorite_, &QPushButton::clicked, this, [this] {
        if (auto item = selected()) {
            media::set_favorite(item->path, !media::favorite_paths().contains(item->path));
            refresh_detail();
        }
    });
    connect(locate_, &QPushButton::clicked, this, [this] {
        const auto* item = selected();
        if (item && item->available)
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(item->path).absolutePath()));
    });
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(versions_, &QListWidget::itemActivated, play_, &QPushButton::click);
    connect(play_, &QPushButton::clicked, this, [this] {
        const auto* item = selected();
        if (!item || !item->available) return;
        emit play_requested(item->path);
        accept();
    });
    refresh_list();
}

const media::Entry* MediaDetailsDialog::selected() const
{
    auto* row = versions_->currentItem();
    if (!row) return nullptr;
    const int index = row->data(Qt::UserRole).toInt();
    return index < 0 || index >= files_.size() ? nullptr : &files_.at(index);
}

void MediaDetailsDialog::refresh_list()
{
    const QSignalBlocker block(versions_);
    versions_->clear();
    int first_available = -1;
    for (int i = 0; i < files_.size(); ++i) {
        const auto& item = files_.at(i);
        if (seasons_->count() && item.info.season.value_or(-1) != seasons_->currentData().toInt()) continue;
        const QFileInfo info(item.path);
        auto title = info.dir().dirName() + '/' + info.fileName();
        if (seasons_->count()) title.prepend(item.caption() + "    ");
        if (!item.available) title.prepend(tr("离线 · "));
        else if (first_available < 0) first_available = versions_->count();
        auto* row = new QListWidgetItem(title + "    " + fmt::bytes(item.bytes), versions_);
        row->setSizeHint(QSize(0, 34));
        row->setData(Qt::UserRole, i);
        row->setToolTip(item.path.toHtmlEscaped());
    }
    versions_->setCurrentRow(std::max(0, first_available));
    refresh_detail();
}

void MediaDetailsDialog::refresh_detail()
{
    const auto* item = selected();
    play_->setEnabled(item && item->available);
    locate_->setEnabled(item && item->available);
    favorite_->setEnabled(item != nullptr);
    if (!item) return;
    static_cast<ui::ElidedLabel*>(heading_)->set_value(item->title());
    static_cast<ui::ElidedLabel*>(path_)->set_value(QDir::toNativeSeparators(item->path));
    QStringList fields{item->identified ? tr("本地 NFO") : tr("待识别")};
    if (!item->caption().isEmpty()) fields << item->caption();
    fields << QFileInfo(item->path).suffix().toUpper() << fmt::bytes(item->bytes);
    if (!item->available) fields << tr("文件离线");
    static_cast<ui::ElidedLabel*>(source_)->set_value(fields.join(tr("  ·  ")));
    summary_->setPlainText(item->info.plot.isEmpty() ? tr("暂无简介") : item->info.plot);
    favorite_->setText(media::favorite_paths().contains(item->path) ? tr("★ 已收藏") : tr("☆ 收藏"));
}
} // namespace falcon::desktop
