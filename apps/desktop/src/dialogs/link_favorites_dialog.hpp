/**
 * @file link_favorites_dialog.hpp
 * @brief 链接收藏库对话框（todo UI-DL-010）
 *
 * 可浏览的收藏链接列表：查看全部收藏、移除单条、再次打开（重新下载）。
 * 收藏数据经 QSettings 持久化，跨重启保持。
 */

#pragma once

#include <QDialog>
#include <QListWidget>
#include <QStringList>

class QPushButton;

namespace falcon::desktop {

class LinkFavoritesDialog : public QDialog
{
    Q_OBJECT

public:
    explicit LinkFavoritesDialog(QWidget* parent = nullptr);

    // ---- 收藏存取（QSettings「favorites/links」，菜单与测试共用） ----
    /// 读全部收藏链接（插入序；重启保持）
    static QStringList load_favorites();
    /// 全量覆写收藏列表并落盘
    static void save_favorites(const QStringList& urls);
    /// 加入收藏（已存在则去重不重复添加）；返回是否发生新增
    static bool add_favorite(const QString& url);

    /// 移除当前选中项（无选中则忽略；移除后立即落盘）
    void remove_selected();
    /// 对当前选中项发出 redownload_requested（无选中则忽略）
    void redownload_selected();

signals:
    /// 再次打开收藏的链接（todo UI-DL-010；@p output_dir 恒空串 =
    /// 默认下载目录，与 UI-DL-008 重新下载同链路）
    void redownload_requested(const QString& url, const QString& output_dir);

private:
    void reload();

    QListWidget* list_;
    QPushButton* redownload_button_;
    QPushButton* remove_button_;
};

} // namespace falcon::desktop
