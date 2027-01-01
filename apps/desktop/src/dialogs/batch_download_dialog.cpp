#include "dialogs/batch_download_dialog.hpp"

#include "services/completed_file_policy.hpp"
#include "services/download_service.hpp"

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QSet>
#include <QSignalBlocker>
#include <QStringDecoder>
#include <utility>
#include <QStandardPaths>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace falcon::desktop {
namespace {
constexpr int kMaxLinks = 500;
constexpr int kMaxText = 256 * 1024;
enum Column { Name, Group, Target, Result, Columns, };

bool safe_leaf(const QString& leaf)
{
    // A decoded path component must never turn into a second directory or drive.
    static const QRegularExpression invalid(
        QStringLiteral(R"([/\\:*?"<>|\x00-\x1f\x7f]|[. ]$|^(?:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$))"),
        QRegularExpression::CaseInsensitiveOption);
    return !leaf.isEmpty() && leaf.toUtf8().size() <= 255 && !invalid.match(leaf).hasMatch();
}

QString next_name(const QString& name, const QSet<QString>& taken)
{
    const auto dot = name.lastIndexOf('.');
    const auto base = dot > 0 ? name.left(dot) : name;
    const auto suffix = dot > 0 ? name.mid(dot) : QString{};
    auto current = name;
    for (int n = 2; taken.contains(current.toCaseFolded()); ++n)
        current = base + " (" + QString::number(n) + ")" + suffix;
    return current;
}
} // namespace

BatchDownloadDialog::BatchDownloadDialog(DownloadService* service, falcon::DownloadOptions defaults,
                                         const QStringList& urls, QWidget* parent)
    : QDialog(parent), service_(service), defaults_(std::move(defaults))
{
    setWindowTitle(tr("批量添加"));
    const QSize available = screen()->availableGeometry().size() - QSize(32, 72);
    resize(QSize(820, 580).boundedTo(available));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 16, 20, 16);
    layout->setSpacing(10);
    auto* header = new QHBoxLayout;
    auto* title = new QLabel(windowTitle(), this);
    title->setObjectName("heroTitle");
    header->addWidget(title);
    header->addStretch();
    load_ = new QPushButton(tr("导入文本…"), this);
    header->addWidget(load_);
    layout->addLayout(header);
    auto* help = new QLabel(tr("每行一个 HTTP、HTTPS 或 FTP 链接，最多 500 条。仅提交勾选项，不继承单项的 Cookie 和来源地址。"), this);
    help->setWordWrap(true);
    help->setObjectName("cardInfoLabel");
    layout->addWidget(help);
    input_ = new QPlainTextEdit(this);
    input_->setObjectName("batchLinks");
    input_->setAccessibleName(tr("下载地址"));
    input_->setPlaceholderText("https://example.org/file.zip");
    input_->setMaximumHeight(108);
    input_->setPlainText(urls.join('\n'));
    layout->addWidget(input_);
    auto* path = new QHBoxLayout;
    path->addWidget(new QLabel(tr("保存到"), this));
    directory_ = new QLineEdit(QString::fromStdString(defaults_.output_directory), this);
    if (directory_->text().isEmpty() || directory_->text() == ".")
        directory_->setText(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
    directory_->setObjectName("batchDirectory");
    directory_->setAccessibleName(tr("保存目录"));
    path->addWidget(directory_, 1);
    auto* browse = new QPushButton(tr("浏览…"), this);
    path->addWidget(browse);
    groups_ = new QComboBox(this);
    groups_->setObjectName("batchGroup");
    groups_->setAccessibleName(tr("按类型筛选"));
    path->addWidget(groups_);
    layout->addLayout(path);
    table_ = new QTableWidget(0, Columns, this);
    table_->setObjectName("batchPreview");
    table_->setHorizontalHeaderLabels({tr("文件名"), tr("类型"), tr("目标路径"), tr("结果")});
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setWordWrap(false);
    table_->setTextElideMode(Qt::ElideMiddle);
    table_->verticalHeader()->setDefaultSectionSize(34);
    table_->horizontalHeader()->setMinimumSectionSize(74);
    table_->horizontalHeader()->setSectionResizeMode(Name, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(Target, QHeaderView::Stretch);
    table_->setColumnWidth(Group, 80);
    table_->setColumnWidth(Result, 170);
    layout->addWidget(table_, 1);
    selected_path_ = new QLineEdit(this);
    selected_path_->setObjectName("batchSelectedPath");
    selected_path_->setAccessibleName(tr("选中项的完整保存路径"));
    selected_path_->setReadOnly(true);
    selected_path_->setPlaceholderText(tr("选择一行查看完整路径"));
    layout->addWidget(selected_path_);
    connect(table_, &QTableWidget::currentCellChanged, this, [this](int row) {
        const auto* cell = row < 0 ? nullptr : table_->item(row, Target);
        selected_path_->setText(cell ? cell->text() : QString{});
    });
    auto* footer = new QHBoxLayout;
    summary_ = new QLabel(this);
    summary_->setObjectName("batchSummary");
    summary_->setTextFormat(Qt::PlainText);
    summary_->setWordWrap(true);
    footer->addWidget(summary_, 1);
    close_ = new QPushButton(tr("取消"), this);
    submit_ = new QPushButton(this);
    submit_->setObjectName("primaryButton");
    submit_->setDefault(true);
    footer->addWidget(close_);
    footer->addWidget(submit_);
    layout->addLayout(footer);

    connect(browse, &QPushButton::clicked, this, [this] {
        const auto dir = QFileDialog::getExistingDirectory(this, tr("保存目录"), directory_->text());
        if (!dir.isEmpty()) directory_->setText(dir);
    });
    connect(input_, &QPlainTextEdit::textChanged, this, &BatchDownloadDialog::preview);
    connect(directory_, &QLineEdit::textChanged, this, [this] {
        if (submitted_ || items_.isEmpty()) return;
        // The destination changes paths only. Re-parsing here also reset
        // the user's exclusions and accidentally submitted other groups.
        const QSignalBlocker guard(table_);
        const QDir dir(directory_->text().trimmed());
        for (int row = 0; row < items_.size(); ++row) {
            const auto& item = items_.at(row);
            if (item.state != State::Ready) continue;
            const auto path = QDir::toNativeSeparators(dir.filePath(item.filename));
            auto* target = table_->item(row, Target);
            target->setText(path);
            target->setToolTip(path.toHtmlEscaped());
            if (row == table_->currentRow()) selected_path_->setText(path);
        }
        update_count();
    });
    connect(table_, &QTableWidget::itemChanged, this, &BatchDownloadDialog::update_count);
    connect(groups_, &QComboBox::currentTextChanged, this, [this](const QString& key) {
        int first = -1;
        for (int row = 0; row < items_.size(); ++row) {
            table_->setRowHidden(row, groups_->currentIndex() > 0 && items_[row].group != key);
            if (first < 0 && !table_->isRowHidden(row)) first = row;
        }
        if (first >= 0) table_->setCurrentCell(first, Name);
        update_count();
    });
    connect(load_, &QPushButton::clicked, this, &BatchDownloadDialog::load_text);
    connect(close_, &QPushButton::clicked, this, &BatchDownloadDialog::reject);
    connect(submit_, &QPushButton::clicked, this, [this, browse] {
        browse->setEnabled(false);
        start();
    });
    if (service) {
        connect(service, &DownloadService::tracked_add_finished,
                this, &BatchDownloadDialog::complete, Qt::QueuedConnection);
        connect(service, &QObject::destroyed, this, [this] {
            queue_.clear();
            if (active_ >= 0) complete(ticket_, false, 0, tr("服务已断开，请核对任务"), true);
            submit_->setEnabled(false);
        });
    }
    preview();
}

void BatchDownloadDialog::load_text()
{
    const auto file_name = QFileDialog::getOpenFileName(this, tr("导入 UTF-8 链接文件"), {}, tr("文本文件 (*.txt)"));
    if (file_name.isEmpty()) return;
    QFile file(file_name);
    if (!file.open(QIODevice::ReadOnly)) {
        summary_->setText(tr("无法读取文件"));
        return;
    }
    const auto content = file.read(kMaxText + 1);
    QStringDecoder utf8(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString text = utf8.decode(content);
    if (content.size() > kMaxText || file.error() != QFile::NoError || !file.atEnd()
        || utf8.hasError() || content.contains('\0')) {
        summary_->setText(tr("请选择不超过 256 KiB 的 UTF-8 文本文件"));
        return;
    }
    input_->setPlainText(text);
}

void BatchDownloadDialog::preview()
{
    if (submitted_) return;
    QSignalBlocker block_table(table_);
    QSignalBlocker filters(groups_);
    const auto previous_group = groups_->currentText();
    QSet<QString> excluded;
    for (int row = 0; row < items_.size(); ++row)
        if (items_.at(row).state == State::Ready && table_->item(row, Name)->checkState() == Qt::Unchecked)
            excluded.insert(items_.at(row).url);
    table_->setRowCount(0);
    selected_path_->clear();
    groups_->clear();
    groups_->addItem(tr("全部类型"));
    items_.clear();
    const auto text = input_->toPlainText();
    if (text.size() > kMaxText || text.toUtf8().size() > kMaxText) {
        summary_->setText(tr("输入超过 256 KiB，请拆分后再添加"));
        submit_->setEnabled(false);
        return;
    }
    const auto lines = text.split('\n', Qt::SkipEmptyParts);
    if (lines.size() > kMaxLinks) {
        summary_->setText(tr("最多 500 条链接，请拆分后再添加"));
        submit_->setEnabled(false);
        return;
    }
    const QDir dir(directory_->text().trimmed());
    QSet<QString> seen;
    QSet<QString> taken;
    for (const QString& line : lines) {
        const auto url = line.trimmed();
        if (url.isEmpty()) continue;
        const QUrl parsed(url, QUrl::StrictMode);
        const auto protocol = parsed.scheme();
        // Split the encoded path before decoding so %2F cannot become a silent separator.
        const auto leaf = QUrl::fromPercentEncoding(parsed.fileName(QUrl::FullyEncoded).toUtf8());
        const auto filename = leaf.isEmpty() ? QStringLiteral("download") : leaf;
        QString problem;
        if (!parsed.isValid() || parsed.host().isEmpty() || !parsed.userInfo().isEmpty()
            || (protocol != "http" && protocol != "https" && protocol != "ftp")) {
            problem = tr("无效地址或协议不支持");
        } else if (seen.contains(url)) {
            problem = tr("重复链接");
        } else if (!safe_leaf(filename)) {
            problem = tr("文件名无效");
        }
        seen.insert(url);
        const auto proposed = problem.isEmpty() ? next_name(filename, taken) : QString{};
        if (problem.isEmpty() && !safe_leaf(proposed)) problem = tr("文件名过长");
        const bool valid = problem.isEmpty();
        if (valid) taken.insert(proposed.toCaseFolded());
        const QString type = valid ? QString::fromUtf8(completed_file_policy::kind_label(
            completed_file_policy::kind_of(proposed.toStdString()))) : tr("已排除");
        if (groups_->findText(type) < 0) groups_->addItem(type);
        const int row = table_->rowCount();
        items_.push_back({url, proposed, type, valid ? State::Ready : State::Rejected});
        table_->insertRow(row);
        auto* name = new QTableWidgetItem(valid ? proposed : filename.left(100));
        if (valid) name->setCheckState(excluded.contains(url) ? Qt::Unchecked : Qt::Checked);
        else name->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
        name->setToolTip(parsed.host().toHtmlEscaped());
        table_->setItem(row, Name, name);
        table_->setItem(row, Group, new QTableWidgetItem(type));
        const auto target = valid ? QDir::toNativeSeparators(dir.filePath(proposed)) : QStringLiteral("—");
        auto* location = new QTableWidgetItem(target);
        location->setToolTip(target.toHtmlEscaped());
        table_->setItem(row, Target, location);
        table_->setItem(row, Result, new QTableWidgetItem(
            valid ? (proposed == filename ? tr("待添加") : tr("同名，已编号")) : problem));
    }
    block_table.unblock();
    if (!items_.empty()) table_->setCurrentCell(0, Name);
    filters.unblock();
    const int group = groups_->findText(previous_group);
    if (group > 0) groups_->setCurrentIndex(group);
    update_count();
}

void BatchDownloadDialog::update_count()
{
    if (active_ >= 0) return;
    int selected = 0, created = 0, failed = 0, unknown = 0;
    for (int row = 0; row < items_.size(); ++row) {
        const auto state = items_.at(row).state;
        if (state == State::Created) ++created;
        if (state == State::Failed) ++failed;
        if (state == State::Unconfirmed) ++unknown;
        if (!table_->isRowHidden(row) && (state == State::Ready || state == State::Failed)
            && table_->item(row, Name)->checkState() == Qt::Checked) ++selected;
    }
    const auto dir = directory_->text().trimmed();
    const bool valid_dir = !dir.isEmpty() && QDir::isAbsolutePath(dir) && !dir.startsWith(':');
    if (!valid_dir) summary_->setText(tr("请填写绝对保存目录"));
    else if (submitted_)
        summary_->setText(tr("已创建 %1 · 失败 %2 · 待核对 %3").arg(created).arg(failed).arg(unknown));
    else summary_->setText(tr("共 %1 项 · 仅提交当前分组的勾选项").arg(items_.size()));
    submit_->setText(submitted_ ? tr("重试失败项 (%1)").arg(selected) : tr("添加 %1 项").arg(selected));
    submit_->setEnabled(service_ && valid_dir && selected > 0);
}

void BatchDownloadDialog::start()
{
    if (active_ >= 0 || !service_) return;
    QSignalBlocker block_table(table_);
    for (int row = 0; row < items_.size(); ++row) {
        auto& item = items_[row];
        if (item.state != State::Ready && item.state != State::Failed) continue;
        auto* name = table_->item(row, Name);
        if (table_->isRowHidden(row) || name->checkState() != Qt::Checked) {
            if (item.state == State::Ready) {
                item.state = State::Skipped;
                table_->item(row, Result)->setText(tr("未选择"));
                name->setFlags(name->flags() & ~Qt::ItemIsUserCheckable);
                name->setCheckState(Qt::Unchecked);
            }
            continue;
        }
        queue_.append(row);
    }
    submitted_ = true;
    submit_->setEnabled(false);
    close_->setText(tr("停止提交"));
    input_->setReadOnly(true);
    directory_->setReadOnly(true);
    load_->setEnabled(false);
    groups_->setEnabled(false);
    table_->setEnabled(false);
    send_next();
}

void BatchDownloadDialog::send_next()
{
    if (!service_ || queue_.isEmpty()) {
        active_ = -1;
        close_->setText(tr("关闭"));
        close_->setEnabled(true);
        table_->setEnabled(true);
        groups_->setEnabled(true);
        update_count();
        return;
    }
    active_ = queue_.takeFirst();
    auto& item = items_[active_];
    item.state = State::Sending;
    table_->item(active_, Result)->setText(tr("正在提交"));
    summary_->setText(tr("正在提交第 %1 项 · 还剩 %2 项").arg(active_ + 1).arg(queue_.size()));
    // Only transfer policy is shared. Never inherit single-link credentials,
    // cookies, checksums, protocol overrides or mirrors from another request.
    falcon::DownloadOptions options;
    options.max_connections = defaults_.max_connections;
    options.speed_limit = defaults_.speed_limit;
    options.timeout_seconds = defaults_.timeout_seconds;
    options.max_retries = defaults_.max_retries;
    options.seed_ratio = defaults_.seed_ratio;
    options.seed_time_minutes = defaults_.seed_time_minutes;
    options.output_directory = directory_->text().trimmed().toStdString();
    options.output_filename = item.filename.toStdString();
    options.overwrite_existing = false;
    options.auto_file_renaming = false;
    ticket_ = service_->add_tracked_task(item.url, options);
}

void BatchDownloadDialog::complete(quint64 ticket, bool created, quint64 id,
                                   const QString& error, bool unknown)
{
    if (ticket != ticket_ || active_ < 0) return;
    QSignalBlocker block_table(table_);
    auto& item = items_[active_];
    item.state = unknown ? State::Unconfirmed : created ? State::Created : State::Failed;
    auto* name = table_->item(active_, Name);
    if (item.state != State::Failed) {
        name->setCheckState(Qt::Unchecked);
        name->setFlags(name->flags() & ~Qt::ItemIsUserCheckable);
    }
    auto* result = table_->item(active_, Result);
    result->setText(item.state == State::Created ? tr("已创建 #%1").arg(id) : error);
    result->setToolTip(result->text().toHtmlEscaped());
    send_next();
}

void BatchDownloadDialog::reject()
{
    if (active_ < 0) {
        QDialog::reject();
        return;
    }
    for (int row : std::as_const(queue_)) {
        items_[row].state = State::Skipped;
        table_->item(row, Result)->setText(tr("已停止，未提交"));
        auto* name = table_->item(row, Name);
        name->setCheckState(Qt::Unchecked);
        name->setFlags(name->flags() & ~Qt::ItemIsUserCheckable);
    }
    queue_.clear();
    close_->setEnabled(false);
    summary_->setText(tr("已停止后续提交，等待当前任务的回执…"));
}
} // namespace falcon::desktop
