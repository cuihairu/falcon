/**
 * @file link_favorites_dialog.cpp
 * @brief 链接收藏库对话框实现（todo UI-DL-010）
 */

#include "link_favorites_dialog.hpp"

#include <QHBoxLayout>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>

namespace falcon::desktop {
namespace {

/// QSettings 键：收藏的下载链接（QStringList，插入序；与文件收藏
/// favorites/paths 分键存放）
const char kSettingsKey[] = "favorites/links";

} // namespace

QStringList LinkFavoritesDialog::load_favorites()
{
    QSettings settings;
    return settings.value(QLatin1String(kSettingsKey)).toStringList();
}

void LinkFavoritesDialog::save_favorites(const QStringList& urls)
{
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsKey), urls);
    settings.sync();
}

bool LinkFavoritesDialog::add_favorite(const QString& url)
{
    if (url.isEmpty()) {
        return false;
    }
    QStringList favorites = load_favorites();
    if (favorites.contains(url)) {
        return false;
    }
    favorites.append(url);
    save_favorites(favorites);
    return true;
}

LinkFavoritesDialog::LinkFavoritesDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("链接收藏库"));
    resize(520, 380);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 16, 18, 16);
    layout->setSpacing(10);

    list_ = new QListWidget(this);
    list_->setAlternatingRowColors(true);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    // 再次打开 = 双击（与按钮同动作）
    connect(list_, &QListWidget::itemDoubleClicked, this,
            [this]() { redownload_selected(); });
    // 选中状态驱动按钮可用性
    connect(list_, &QListWidget::itemSelectionChanged, this, [this]() {
        const bool has = list_->currentItem() != nullptr;
        redownload_button_->setEnabled(has);
        remove_button_->setEnabled(has);
    });
    layout->addWidget(list_, 1);

    auto* buttons = new QHBoxLayout();
    redownload_button_ = new QPushButton(tr("再次下载"), this);
    redownload_button_->setEnabled(false);
    connect(redownload_button_, &QPushButton::clicked, this,
            [this]() { redownload_selected(); });
    buttons->addWidget(redownload_button_);

    remove_button_ = new QPushButton(tr("移除"), this);
    remove_button_->setEnabled(false);
    connect(remove_button_, &QPushButton::clicked, this,
            [this]() { remove_selected(); });
    buttons->addWidget(remove_button_);

    buttons->addStretch(1);
    auto* close_button = new QPushButton(tr("关闭"), this);
    connect(close_button, &QPushButton::clicked, this, &QDialog::accept);
    buttons->addWidget(close_button);
    layout->addLayout(buttons);

    reload();
}

void LinkFavoritesDialog::reload()
{
    list_->clear();
    list_->addItems(load_favorites());
}

void LinkFavoritesDialog::remove_selected()
{
    auto* item = list_->currentItem();
    if (!item) {
        return;
    }
    QStringList favorites = load_favorites();
    favorites.removeAll(item->text());
    save_favorites(favorites);
    delete item;
}

void LinkFavoritesDialog::redownload_selected()
{
    auto* item = list_->currentItem();
    if (!item) {
        return;
    }
    const QString url = item->text();
    if (!url.isEmpty()) {
        emit redownload_requested(url, QString());
    }
}

} // namespace falcon::desktop
