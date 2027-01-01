#include "dialogs/media_details_dialog.hpp"

#include "services/media_lookup.hpp"
#include "services/media_playback.hpp"
#include <QSettings>
#include "utils/format_utils.hpp"
#include "widgets/ui_components.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QPlainTextEdit>
#include <QSpinBox>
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
    match_ = ui::button(tr("在线匹配"), this, "smButton");
    header->addWidget(match_);
    connect(match_, &QPushButton::clicked, this, [this] {
        const auto* item = selected();
        if (item && match_online(*item)) accept();
    });
    connect(catalog_->lookup(), &media::Lookup::state_changed, this, &MediaDetailsDialog::refresh_detail);
    auto* edit = ui::button(tr("编辑资料"), this, "smButton");
    header->addWidget(edit);
    header->addWidget(favorite_);
    connect(edit, &QPushButton::clicked, this, [this] {
        const auto* item = selected();
        if (item && edit_metadata(*item)) accept();
    });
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
    subtitles_ = new QComboBox(this);
    subtitles_->setObjectName("mediaSubtitles");
    subtitles_->setAccessibleName(tr("选择本地字幕"));
    subtitles_->setMaximumWidth(248);
    subtitles_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    subtitles_->setMinimumContentsLength(12);
    select->addWidget(subtitles_);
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
        catalog_->select_subtitle(item->path, subtitles_->currentData().toString());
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
    match_->setEnabled(item && catalog_->lookup()->allowed(*item));
    match_->setToolTip(item ? catalog_->lookup()->denial(*item) : QString{});
    if (!item) return;
    const bool mpv = QSettings().value("playback/player", 0).toInt() == 1;
    play_->setText(mpv && item->resume_seconds > 0
                   ? tr("继续观看 %1").arg(media::position_label(item->resume_seconds)) : tr("播放"));
    const auto previous = subtitles_->currentData();
    subtitles_->clear();
    subtitles_->addItem(mpv ? tr("字幕 · 自动") : tr("字幕由播放器选择"), "");
    for (const auto& path : item->subtitles) subtitles_->addItem(QFileInfo(path).fileName(), path);
    subtitles_->setCurrentIndex(std::max(0, subtitles_->findData(previous)));
    subtitles_->setVisible(!item->subtitles.isEmpty());
    subtitles_->setEnabled(mpv && item->available);
    subtitles_->setToolTip(mpv ? tr("使用 mpv 加载同目录字幕") : tr("偏好设置中选择 mpv 可手动指定字幕"));
    static_cast<ui::ElidedLabel*>(heading_)->set_value(item->title());
    static_cast<ui::ElidedLabel*>(path_)->set_value(QDir::toNativeSeparators(item->path));
    QStringList fields;
    if (!item->edits.title.isEmpty() || !item->edits.plot.isEmpty() || item->edits.year)
        fields << tr("手动编辑");
    if (item->has_nfo) fields << tr("本地 NFO");
    if (!item->match.id.isEmpty()) fields << item->match.provider.toUpper();
    if (fields.isEmpty()) fields << tr("待识别");
    if (!item->edits.collection.isEmpty()) fields << item->edits.collection;
    if (item->edits.locked) fields << tr("已锁定");
    if (!item->caption().isEmpty()) fields << item->caption();
    fields << QFileInfo(item->path).suffix().toUpper() << fmt::bytes(item->bytes);
    if (!item->subtitles.isEmpty()) fields << tr("%1 份本地字幕").arg(item->subtitles.size());
    if (!item->available) fields << tr("文件离线");
    static_cast<ui::ElidedLabel*>(source_)->set_value(fields.join(tr("  ·  ")));
    summary_->setPlainText(item->info.plot.isEmpty() ? tr("暂无简介") : item->info.plot);
    favorite_->setText(media::favorite_paths().contains(item->path) ? tr("★ 已收藏") : tr("☆ 收藏"));
}

bool MediaDetailsDialog::edit_metadata(const media::Entry& file)
{
    QDialog editor(this);
    editor.setObjectName("metadataEditor");
    editor.setWindowTitle(tr("编辑影片资料"));
    editor.resize(572, 542);
    auto* root = new QVBoxLayout(&editor);
    root->setContentsMargins(22, 18, 22, 18);
    root->setSpacing(12);
    auto* heading = new ui::ElidedLabel(file.title(), &editor);
    heading->setObjectName("pageTitle");
    heading->setMinimumHeight(34);
    root->addWidget(heading);
    auto* help = ui::label(tr("修改只保存在片库，留空的字段跟随原始资料。不会修改文件或 NFO。"),
                           &editor, "workspaceMeta");
    help->setWordWrap(true);
    root->addWidget(help);
    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setSpacing(10);
    const auto field = [&](const QString& caption, const char* name, const QString& text, int limit) {
        auto* value = new QLineEdit(text, &editor);
        value->setObjectName(name);
        value->setMaxLength(limit);
        form->addRow(caption, value);
        return value;
    };
    const auto& saved = file.edits;
    auto* title = field(tr("显示名称"), "mediaEditTitle", saved.title, 512);
    title->setPlaceholderText(file.title());
    auto* year = new QSpinBox(&editor);
    year->setObjectName("mediaEditYear");
    year->setRange(0, 9999);
    year->setValue(saved.year.value_or(0));
    year->setSpecialValueText(file.info.year ? tr("跟随资料（%1）").arg(*file.info.year) : tr("跟随资料"));
    form->addRow(tr("年份"), year);
    auto* collection = field(tr("合集"), "mediaCollection", saved.collection, 128);
    collection->setPlaceholderText(tr("同一合集可按名称搜索"));
    QLineEdit* versions = nullptr;
    if (file.info.show_title.isEmpty()) {
        versions = field(tr("版本组"), "mediaVersionGroup", saved.version_group, 128);
        versions->setPlaceholderText(tr("同组电影在详情中选择不同版本"));
    }
    auto* plot = new QPlainTextEdit(saved.plot, &editor);
    plot->setObjectName("mediaEditPlot");
    plot->setPlaceholderText(file.info.plot.isEmpty() ? tr("影片简介") : file.info.plot.left(300));
    plot->setMinimumHeight(76);
    form->addRow(tr("简介"), plot);
    auto* art = new QHBoxLayout;
    auto* poster = new ui::ElidedLabel(saved.poster_key.isEmpty() ? tr("跟随资料") : tr("已选自定义海报"), &editor);
    art->addWidget(poster, 1);
    auto* pick = ui::button(tr("选择图片"), &editor, "smButton");
    auto* reset = ui::button(tr("恢复默认"), &editor, "smButton");
    art->addWidget(pick);
    art->addWidget(reset);
    form->addRow(tr("海报"), art);
    root->addLayout(form, 1);
    auto* locked = new QCheckBox(tr("锁定匹配结果，禁止在线替换"), &editor);
    locked->setObjectName("mediaLock");
    locked->setChecked(saved.locked);
    root->addWidget(locked);
    auto* footer = new QHBoxLayout;
    auto* message = ui::label({}, &editor, "workspaceMeta");
    message->setWordWrap(true);
    footer->addWidget(message, 1);
    auto* cancel = ui::button(tr("取消"), &editor, "smButton");
    auto* save = ui::button(tr("保存"), &editor, "primaryButton");
    footer->addWidget(cancel);
    footer->addWidget(save);
    root->addLayout(footer);
    QString artwork_path;
    auto edits = saved;
    connect(pick, &QPushButton::clicked, &editor, [&] {
        const auto image = QFileDialog::getOpenFileName(&editor, tr("选择海报"), {},
                                                        tr("图片 (*.jpg *.jpeg *.png *.webp)"));
        if (image.isEmpty()) return;
        artwork_path = image;
        poster->set_value(QFileInfo(image).fileName());
    });
    connect(reset, &QPushButton::clicked, &editor, [&] {
        artwork_path.clear();
        edits.poster_key.clear();
        poster->set_value(tr("跟随资料"));
    });
    connect(cancel, &QPushButton::clicked, &editor, &QDialog::reject);
    connect(save, &QPushButton::clicked, &editor, [&] {
        edits.title = title->text().trimmed();
        edits.collection = collection->text().trimmed();
        if (versions) edits.version_group = versions->text().trimmed();
        edits.plot = plot->toPlainText().trimmed();
        if (edits.plot.size() > 16384) {
            message->setText(tr("简介最多 16384 个字符"));
            return;
        }
        edits.year.reset();
        if (year->value()) edits.year = year->value();
        edits.locked = locked->isChecked();
        if (catalog_->edit(file, edits, artwork_path)) editor.accept();
        else message->setText(tr("影片已更新，请重新打开详情"));
    });
    return editor.exec() == QDialog::Accepted;
}


bool MediaDetailsDialog::match_online(const media::Entry& file)
{
    auto* service = catalog_->lookup();
    QDialog picker(this);
    picker.setObjectName("mediaMatcher");
    picker.setWindowTitle(tr("选择匹配结果"));
    picker.resize(620, 484);
    auto* layout = new QVBoxLayout(&picker);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(12);
    layout->addWidget(ui::label(tr("在 TMDB 查找"), &picker, "pageTitle"));
    auto* help = ui::label(tr("仅发送下方的片名、年份和类型，确认后保存所选资料。"), &picker, "workspaceMeta");
    help->setWordWrap(true);
    layout->addWidget(help);
    auto* entry = new QHBoxLayout;
    auto* title = new QLineEdit(media::Lookup::suggestion(file), &picker);
    title->setMaxLength(128);
    title->setObjectName("metadataKeyword");
    title->setAccessibleName(tr("片名"));
    entry->addWidget(title, 1);
    auto* year = new QSpinBox(&picker);
    year->setRange(0, 9999);
    year->setSpecialValueText(tr("不限年份"));
    year->setAccessibleName(tr("年份"));
    year->setValue(media::Lookup::release_year(file).value_or(0));
    entry->addWidget(year);
    auto* kind = new QComboBox(&picker);
    kind->setAccessibleName(tr("类型"));
    kind->addItems({tr("电影"), tr("电视剧")});
    kind->setCurrentIndex(file.info.show_title.isEmpty() ? 0 : 1);
    entry->addWidget(kind);
    auto* search = ui::button(tr("搜索"), &picker, "smButton");
    search->setAutoDefault(true);
    search->setDefault(true);
    entry->addWidget(search);
    layout->addLayout(entry);
    auto* list = new QListWidget(&picker);
    list->setObjectName("mediaVersions");
    list->setAccessibleName(tr("候选影片"));
    layout->addWidget(list, 1);
    auto* plot = new QTextBrowser(&picker);
    plot->setOpenExternalLinks(false);
    plot->setMaximumHeight(105);
    plot->setPlaceholderText(tr("选择候选影片查看简介"));
    layout->addWidget(plot);
    auto* footer = new QHBoxLayout;
    auto* status = ui::label(service->denial(file), &picker, "workspaceMeta");
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    footer->addWidget(status, 1);
    auto* cancel = ui::button(tr("取消"), &picker, "smButton");
    auto* confirm = ui::button(tr("使用所选资料"), &picker, "primaryButton");
    confirm->setEnabled(false);
    footer->addWidget(cancel);
    footer->addWidget(confirm);
    layout->addLayout(footer);
    auto controls = [=](bool enabled) {
        for (auto* control : {static_cast<QWidget*>(title), static_cast<QWidget*>(year),
                              static_cast<QWidget*>(kind), static_cast<QWidget*>(search)})
            control->setEnabled(enabled);
    };
    connect(cancel, &QPushButton::clicked, &picker, &QDialog::reject);
    connect(search, &QPushButton::clicked, &picker, [&] {
        list->clear();
        plot->clear();
        confirm->setEnabled(false);
        if (!service->search(file, title->text(), year->value(), kind->currentIndex() == 1)) {
            const auto reason = service->denial(file);
            status->setText(reason.isEmpty() ? tr("请检查片名，或等当前请求完成再搜索。") : reason);
            return;
        }
        status->setText(tr("正在查询…"));
        controls(false);
    });
    connect(service, &media::Lookup::results_ready, &picker, [&](const QString& path) {
        if (path != file.path) return;
        controls(true);
        for (const auto& candidate : service->candidates()) {
            const auto& match = candidate.match;
            const auto year_text = match.year ? QString::number(*match.year) : tr("年份未知");
            auto* row = new QListWidgetItem(tr("%1   ·   %2    TMDB #%3").arg(match.title, year_text, match.id), list);
            row->setSizeHint(QSize(0, 36));
        }
        status->setText(list->count() ? tr("请选择正确的作品") : tr("未找到匹配，请调整片名或年份"));
    });
    connect(list, &QListWidget::currentRowChanged, &picker, [&](int row) {
        const bool valid = row >= 0 && row < service->candidates().size();
        confirm->setEnabled(valid);
        plot->setPlainText(valid ? service->candidates().at(row).match.plot : QString{});
    });
    connect(service, &media::Lookup::failed, &picker, [&](const QString& path, const QString& reason) {
        if (path != file.path) return;
        list->clear();
        list->setEnabled(true);
        controls(true);
        status->setText(reason);
    });
    connect(service, &media::Lookup::applied, &picker, [&](const QString& path) {
        if (path == file.path) picker.accept();
    });
    connect(confirm, &QPushButton::clicked, &picker, [&] {
        confirm->setEnabled(false);
        list->setEnabled(false);
        controls(false);
        status->setText(tr("正在应用…"));
        if (service->choose(file, list->currentRow())) return;
        status->setText(tr("资料或权限已变化，请重新查询"));
        list->setEnabled(true);
        controls(true);
    });
    const int result = picker.exec();
    service->stop_manual();
    return result == QDialog::Accepted;
}

} // namespace falcon::desktop
