#pragma once

#include <QWidget>

#include "services/lan_resource_policy.hpp"

class QComboBox;
class QVBoxLayout;

namespace falcon::desktop {

/** LAN-005 局域网资源页。
 *
 * 页面只展示 evaluate_lan_resource_access() 判定为可见的公告；远程任务控制
 * 不在此页暴露，仍等待 NAS-014 的可信设备身份与远端链路。
 */
class LanResourcesPage final : public QWidget {
    Q_OBJECT
public:
    explicit LanResourcesPage(QWidget* parent = nullptr);

    void set_viewer_context(const LanResourceViewer& viewer);
    LanResourceViewer viewer_context() const { return viewer_; }

signals:
    void download_requested(const QString& url);
    void locate_requested(const QString& path);

private:
    void refresh();
    void publish();
    void revoke(const QString& id);

    QComboBox* networks_ = nullptr;
    QVBoxLayout* list_ = nullptr;
    LanResourceViewer viewer_;
};

} // namespace falcon::desktop
