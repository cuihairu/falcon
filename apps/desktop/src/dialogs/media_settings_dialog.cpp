#include "dialogs/media_settings_dialog.hpp"

#include "services/media_catalog.hpp"
#include "widgets/ui_components.hpp"

#include <QDir>
#include <QFileDialog>
#include <QListWidget>
#include <QVBoxLayout>

namespace falcon::desktop {

MediaSettingsDialog::MediaSettingsDialog(media::Catalog* catalog, QWidget* parent)
    : QDialog(parent), catalog_(catalog)
{
    setObjectName("mediaSettings");
    setWindowTitle(tr("媒体库 · 元数据与刮削"));
    resize(620, 486);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(12);
    layout->addWidget(ui::label(tr("媒体库"), this, "pageTitle"));
    auto* local_row = new QHBoxLayout;
    local_row->addWidget(ui::label(tr("本地识别"), this, "sectionTitle"));
    local_row->addStretch();
    local_ = new ui::SwitchButton({}, this);
    local_->setObjectName("mediaLocalMetadata");
    local_->setAccessibleName(tr("本地识别"));
    local_->setChecked(catalog_->local());
    local_row->addWidget(local_);
    layout->addLayout(local_row);
    auto* help = ui::label(tr("读取影片旁的 NFO 和海报。已完成的本机视频会自动入库，原文件和做种路径保持不变。"),
                           this, "workspaceMeta");
    help->setWordWrap(true);
    layout->addWidget(help);

    auto* folders = new QHBoxLayout;
    folders->addWidget(ui::label(tr("额外扫描目录"), this, "sectionTitle"));
    folders->addStretch();
    auto* add = ui::button(tr("添加目录"), this, "smButton");
    auto* remove = ui::button(tr("移出片库"), this, "smButton");
    folders->addWidget(add);
    folders->addWidget(remove);
    layout->addLayout(folders);
    roots_ = new QListWidget(this);
    roots_->setObjectName("mediaFolders");
    roots_->setAccessibleName(tr("额外扫描目录"));
    roots_->setTextElideMode(Qt::ElideMiddle);
    roots_->setMinimumHeight(80);
    layout->addWidget(roots_, 1);
    auto insert = [this](const QString& path) {
        auto* row = new QListWidgetItem(QDir::toNativeSeparators(path), roots_);
        row->setToolTip(path.toHtmlEscaped());
        row->setData(Qt::UserRole, path);
        row->setSizeHint(QSize(0, 34));
    };
    for (const auto& root : catalog_->roots()) insert(root);
    remove->setEnabled(false);
    connect(roots_, &QListWidget::currentRowChanged, this, [remove](int i) { remove->setEnabled(i >= 0); });
    connect(add, &QPushButton::clicked, this, [this, insert] {
        const auto path = QFileDialog::getExistingDirectory(this, tr("添加片库目录"));
        if (path.isEmpty()) return;
        for (int i = 0; i < roots_->count(); ++i) {
            if (media::path_key(roots_->item(i)->data(Qt::UserRole).toString()) == media::path_key(path)) {
                roots_->setCurrentRow(i);
                return;
            }
        }
        insert(path);
        roots_->setCurrentRow(roots_->count() - 1);
    });
    connect(remove, &QPushButton::clicked, this, [this] { delete roots_->takeItem(roots_->currentRow()); });
    auto* note = ui::label(tr("包含子目录。移出片库只取消索引，不会删除视频。"), this, "workspaceMeta");
    note->setWordWrap(true);
    layout->addWidget(note);

    auto* footer = new QHBoxLayout;
    auto* clear = ui::button(tr("清除缩略图缓存"), this, "smButton");
    clear->setToolTip(tr("清除片库生成的缩略图，重新扫描时会按需生成。"));
    footer->addWidget(clear);
    footer->addStretch();
    auto* cancel = ui::button(tr("取消"), this, "smButton");
    auto* save = ui::button(tr("保存"), this, "primaryButton");
    footer->addWidget(cancel);
    footer->addWidget(save);
    layout->addLayout(footer);
    connect(clear, &QPushButton::clicked, this, [this, clear] {
        catalog_->clear_art();
        clear->setEnabled(false);
        clear->setText(tr("已提交清理"));
    });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(save, &QPushButton::clicked, this, [this] {
        QStringList folders;
        for (int i = 0; i < roots_->count(); ++i)
            folders << roots_->item(i)->data(Qt::UserRole).toString();
        catalog_->set_roots(folders);
        catalog_->set_local(local_->isChecked());
        accept();
    });
}

} // namespace falcon::desktop
