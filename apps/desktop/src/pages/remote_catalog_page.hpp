/**
 * @file remote_catalog_page.hpp
 * @brief PLUGCAT-002 desktop remote catalog browsing widget
 *
 * Manages official/custom trust roots, browses signed remote catalogs through
 * RemoteCatalogBrowser and renders compatibility status and reasons, publisher,
 * version, license, permissions, release notes and restart requirements.
 * Install is disabled whenever the catalog signature is invalid or expired.
 */
#pragma once

#include <falcon/drives/catalog_release_installer.hpp>
#include <falcon/drives/remote_catalog_browser.hpp>
#include "widgets/ui_components.hpp"

#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

#include <chrono>
#include <ctime>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>

namespace falcon::desktop {

using falcon::drives::CatalogBrowseResult;
using falcon::drives::CatalogReleaseView;
using falcon::drives::CatalogTrustRoot;
using falcon::drives::RemoteCatalogBrowser;
using falcon::drives::catalog_browse_status_name;

inline std::string desktop_catalog_platform()
{
    const QString arch = QSysInfo::currentCpuArchitecture();
    const std::string suffix =
        (arch.contains(QStringLiteral("arm"), Qt::CaseInsensitive) ||
         arch.contains(QStringLiteral("aarch64"), Qt::CaseInsensitive))
            ? "arm64" : "x86_64";
#if defined(Q_OS_WIN)
    return "windows-" + suffix;
#elif defined(Q_OS_MACOS) || defined(Q_OS_DARWIN)
    return "macos-" + suffix;
#else
    return "linux-" + suffix;
#endif
}

inline std::string current_iso_now()
{
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buf[32] = {};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(buf);
}

class RemoteCatalogPage final : public QWidget {
public:
    using FetchFn = RemoteCatalogBrowser::FetchFn;

    using InstallHandler = std::function<void(const falcon::drives::CatalogInstallConfirmation&)>;

    RemoteCatalogPage(std::string trust_store_path,
                      std::string platform,
                      std::string falcon_version,
                      std::uint32_t abi_version,
                      FetchFn fetch,
                      std::string now_iso,
                      InstallHandler install_handler = {},
                      std::string updater_exe = {},
                      QWidget* parent = nullptr)
        : QWidget(parent),
          browser_(std::move(trust_store_path), std::move(fetch), std::move(now_iso)),
          platform_(std::move(platform)),
          falcon_version_(std::move(falcon_version)),
          abi_version_(abi_version),
          install_handler_(std::move(install_handler)),
          updater_exe_(std::move(updater_exe))
    {
        setObjectName("remoteCatalogPage");
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(18, 10, 18, 10);
        root->setSpacing(10);

        auto* intro = ui::label(
            tr("添加官方或自建 catalog trust root 后浏览远程签名目录。签名失败、过期或未授权发布者的目录不会提供可安装条目。"),
            this, "emptyStateBody");
        intro->setWordWrap(true);
        root->addWidget(intro);

        auto* root_card = new QFrame(this);
        root_card->setObjectName("searchFilterCard");
        auto* root_layout = new QVBoxLayout(root_card);
        root_layout->setContentsMargins(14, 8, 14, 8);
        root_layout->setSpacing(6);
        auto* root_header = new QHBoxLayout;
        root_header->addWidget(ui::label(tr("Catalog trust root"), root_card, "sectionTitle"));
        root_header->addStretch();
        auto* add_official = ui::button(tr("添加官方根…"), root_card);
        add_official->setObjectName("addOfficialRootButton");
        auto* add_custom = ui::button(tr("添加自建根…"), root_card);
        add_custom->setObjectName("addCustomRootButton");
        root_header->addWidget(add_official);
        root_header->addWidget(add_custom);
        root_layout->addLayout(root_header);
        roots_list_ = new QVBoxLayout;
        roots_list_->setSpacing(4);
        root_layout->addLayout(roots_list_);
        root->addWidget(root_card);

        connect(add_official, &QPushButton::clicked, this, [this] {
            choose_root_file("official");
        });
        connect(add_custom, &QPushButton::clicked, this, [this] {
            choose_root_file("custom");
        });

        auto* browse_row = new QHBoxLayout;
        url_edit_ = new QLineEdit(this);
        url_edit_->setPlaceholderText(tr("https://example.com/plugin-catalog.json"));
        url_edit_->setObjectName("remoteCatalogUrlEdit");
        auto* browse_button = ui::button(tr("浏览目录"), this);
        browse_button->setObjectName("browseRemoteCatalogButton");
        browse_row->addWidget(url_edit_, 1);
        browse_row->addWidget(browse_button);
        root->addLayout(browse_row);
        connect(browse_button, &QPushButton::clicked, this, [this] {
            browse_url(url_edit_->text().trimmed());
        });

        status_label_ = ui::label({}, this, "emptyStateBody");
        status_label_->setObjectName("remoteCatalogStatus");
        status_label_->setWordWrap(true);
        root->addWidget(status_label_);

        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        auto* body = new QWidget(this);
        results_layout_ = new QVBoxLayout(body);
        results_layout_->setContentsMargins(0, 0, 6, 0);
        results_layout_->setSpacing(8);
        scroll->setWidget(body);
        root->addWidget(scroll, 1);

        std::string load_error;
        if (!browser_.load(load_error)) {
            status_label_->setText(tr("信任根存储不可用：%1")
                                       .arg(QString::fromStdString(load_error)));
        }
        refresh_roots();
    }

    /// Injectable document entry point for tests and file-based import.
    bool add_root_document(const std::string& root_json,
                           const std::string& source,
                           std::string& error)
    {
        const bool ok = browser_.add_trust_root(root_json, source, error);
        refresh_roots();
        return ok;
    }

    CatalogBrowseResult browse_url(const QString& url_text)
    {
        const std::string url = url_text.toStdString();
        current_catalog_url_ = url;
        const CatalogBrowseResult result =
            browser_.browse(url, platform_, falcon_version_, abi_version_);
        render_result(result);
        return result;
    }

    [[nodiscard]] const RemoteCatalogBrowser& browser() const noexcept {
        return browser_;
    }

    [[nodiscard]] std::string trust_store_path() const noexcept {
        return browser_.trust_store_path();
    }

    [[nodiscard]] falcon::drives::CatalogInstallConfirmation build_confirmation(
        const CatalogReleaseView& rel) const
    {
        falcon::drives::CatalogInstallConfirmation confirmation;
        confirmation.confirmation_id =
            rel.release_id + "-" + rel.artifact_sha256.substr(0, 12) + "-" +
            std::to_string(static_cast<std::uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        confirmation.catalog_url = current_catalog_url_;
        confirmation.catalog_id = rel.catalog_id;
        confirmation.release_id = rel.release_id;
        confirmation.plugin_id = rel.plugin_id;
        confirmation.version = rel.version;
        confirmation.artifact_url = rel.artifact_url;
        confirmation.artifact_sha256 = rel.artifact_sha256;
        confirmation.artifact_length = rel.artifact_length;
        confirmation.permissions = rel.permissions;
        return confirmation;
    }

private:
    void choose_root_file(const std::string& source)
    {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("选择 catalog trust root"), QString(),
            tr("Falcon trust root (*.json)"));
        if (path.isEmpty()) return;
        std::ifstream in(path.toStdString(), std::ios::binary);
        if (!in.is_open()) {
            QMessageBox::warning(this, tr("无法读取"), tr("无法打开所选 trust root 文件。"));
            return;
        }
        std::ostringstream buffer;
        buffer << in.rdbuf();
        std::string error;
        if (!add_root_document(buffer.str(), source, error)) {
            QMessageBox::warning(this, tr("信任根验证失败"),
                                 tr("trust root 被拒绝（%1），未添加。")
                                     .arg(QString::fromStdString(error)));
        }
    }

    void refresh_roots()
    {
        while (roots_list_->count() > 0) {
            auto* item = roots_list_->takeAt(0);
            delete item->widget();
            delete item;
        }
        const auto& roots = browser_.trust_roots();
        if (roots.empty()) {
            roots_list_->addWidget(
                ui::label(tr("尚未配置 trust root"), this, "emptyStateBody"));
            return;
        }
        for (const auto& root : roots) {
            auto* row = new QFrame(this);
            auto* layout = new QHBoxLayout(row);
            layout->setContentsMargins(4, 2, 4, 2);
            const QString label_text = QString::fromStdString(root.root_id) +
                QStringLiteral(" · ") +
                (root.source == "official" ? tr("官方") : tr("自建")) +
                QStringLiteral(" · ") +
                QString::fromStdString(root.root_public_key).left(12);
            layout->addWidget(ui::label(label_text, row));
            layout->addStretch();
            auto* remove = ui::button(tr("移除"), row);
            remove->setObjectName(QStringLiteral("removeRoot_") +
                                  QString::fromStdString(root.root_id));
            connect(remove, &QPushButton::clicked, this, [this, id = root.root_id] {
                std::string error;
                if (!browser_.remove_trust_root(id, error)) {
                    QMessageBox::warning(this, tr("移除失败"),
                                         QString::fromStdString(error));
                    return;
                }
                refresh_roots();
            });
            layout->addWidget(remove);
            roots_list_->addWidget(row);
        }
    }

    void render_result(const CatalogBrowseResult& result)
    {
        while (results_layout_->count() > 0) {
            auto* item = results_layout_->takeAt(0);
            delete item->widget();
            delete item;
        }
        if (!result.install_allowed()) {
            status_label_->setText(
                tr("目录不可用（%1 / %2）：%3。安装已禁止。")
                    .arg(QString::fromStdString(
                        catalog_browse_status_name(result.status)))
                    .arg(QString::fromStdString(result.reason_code))
                    .arg(QString::fromStdString(result.message)));
            return;
        }
        status_label_->setText(
            tr("目录 %1 已验证，发布者 %2，共 %3 个版本。")
                .arg(QString::fromStdString(result.catalog_id))
                .arg(QString::fromStdString(result.publisher_id))
                .arg(result.releases.size()));

        for (const auto& rel : result.releases) {
            auto* card = new QFrame(this);
            card->setObjectName("searchFilterCard");
            auto* layout = new QVBoxLayout(card);
            layout->setContentsMargins(14, 8, 14, 8);
            layout->setSpacing(4);
            auto* title_row = new QHBoxLayout;
            title_row->addWidget(ui::label(
                QString::fromStdString(rel.plugin_id) + QStringLiteral(" ") +
                    QString::fromStdString(rel.version),
                card, "sectionTitle"));
            title_row->addStretch();
            title_row->addWidget(ui::label(
                rel.compatible ? tr("兼容") : tr("不兼容：%1").arg(QString::fromStdString(rel.compatibility_reason)),
                card, "pluginTag"));
            layout->addLayout(title_row);
            layout->addWidget(ui::label(
                tr("发布者：%1 · 版本：%2 · 许可：%3 · 渠道：%4")
                    .arg(QString::fromStdString(rel.publisher_id))
                    .arg(QString::fromStdString(rel.release_id))
                    .arg(QString::fromStdString(rel.license))
                    .arg(QString::fromStdString(rel.channel)),
                card, "emptyStateBody"));
            layout->addWidget(ui::label(
                tr("权限：%1").arg(rel.permissions.empty()
                                      ? tr("无")
                                      : QString::fromStdString(
                                            [&] {
                                                std::string joined;
                                                for (const auto& p : rel.permissions) {
                                                    if (!joined.empty()) joined += ", ";
                                                    joined += p;
                                                }
                                                return joined;
                                            }())),
                card, "emptyStateBody"));
            auto* notes = ui::label(
                tr("更新说明：%1")
                    .arg(rel.release_notes.empty()
                             ? tr("无")
                             : QString::fromStdString(rel.release_notes)),
                card, "emptyStateBody");
            notes->setWordWrap(true);
            layout->addWidget(notes);
            if (rel.restart_required) {
                layout->addWidget(ui::label(tr("安装后需重启应用生效"), card, "emptyStateBody"));
            }
            if (rel.compatible) {
                auto* install = ui::button(tr("选择安装（独立 updater）"), card);
                install->setObjectName(QStringLiteral("remoteInstall_") +
                                       QString::fromStdString(rel.release_id));
                connect(install, &QPushButton::clicked, this, [this, rel] {
                    confirm_and_install(rel);
                });
                layout->addWidget(install);
            }
            results_layout_->addWidget(card);
        }
    }

    void confirm_and_install(const CatalogReleaseView& rel)
    {
        QString permissions;
        for (const auto& p : rel.permissions) {
            if (!permissions.isEmpty()) permissions += QStringLiteral(", ");
            permissions += QString::fromStdString(p);
        }
        QMessageBox dialog(this);
        dialog.setWindowTitle(tr("确认安装插件"));
        dialog.setText(tr("目录 %1 的版本 %2 已通过签名与兼容性验证。确认安装在隔离区校验并由独立 updater 暂存？")
                           .arg(QString::fromStdString(rel.catalog_id))
                           .arg(QString::fromStdString(rel.release_id)));
        dialog.setDetailedText(
            tr("插件：%1 %2\n发布者：%3\nSHA-256：%4\n长度：%5 字节\n权限：%6\n安装后重启：%7\n工件：%8")
                .arg(QString::fromStdString(rel.plugin_id))
                .arg(QString::fromStdString(rel.version))
                .arg(QString::fromStdString(rel.publisher_id))
                .arg(QString::fromStdString(rel.artifact_sha256))
                .arg(rel.artifact_length)
                .arg(permissions.isEmpty() ? tr("无") : permissions)
                .arg(rel.restart_required ? tr("是") : tr("否"))
                .arg(QString::fromStdString(rel.artifact_url)));
        dialog.setStandardButtons(QMessageBox::Ok | QMessageBox::Cancel);
        if (dialog.exec() != QMessageBox::Ok) return;

        const auto confirmation = build_confirmation(rel);
        if (install_handler_) {
            install_handler_(confirmation);
            return;
        }
        if (updater_exe_.empty()) {
            QMessageBox::warning(this, tr("缺少 updater"),
                                 tr("未找到 falcon-market-updater，安装已取消。"));
            return;
        }
        const QString confirmation_path =
            QDir::tempPath() + QStringLiteral("/falcon-confirm-") +
            QString::fromStdString(confirmation.confirmation_id) +
            QStringLiteral(".json");
        {
            std::ofstream out(confirmation_path.toStdString(), std::ios::binary | std::ios::trunc);
            if (!out) {
                QMessageBox::warning(this, tr("无法保存确认"), tr("无法写入确认文件。"));
                return;
            }
            out << falcon::drives::serialize_confirmation(confirmation);
        }
        auto* process = new QProcess(this);
        QStringList arguments{
            QStringLiteral("--install-release"),
            QStringLiteral("--catalog"), QString::fromStdString(current_catalog_url_),
            QStringLiteral("--trust-roots"), QString::fromStdString(trust_store_path()),
            QStringLiteral("--confirmation"), confirmation_path,
            QStringLiteral("--plugins-dir"),
            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("falcon/plugins")),
            QStringLiteral("--falcon-version"), QString::fromStdString(falcon_version_),
            QStringLiteral("--now"), QString::fromStdString(current_iso_now()),
        };
        connect(process, &QProcess::finished, this,
                [this, process, confirmation_path, rel](int code, QProcess::ExitStatus) {
                    const QString output = QString::fromUtf8(process->readAllStandardOutput());
                    QFile::remove(confirmation_path);
                    process->deleteLater();
                    if (code == 0) {
                        QMessageBox::information(
                            this, tr("安装完成"),
                            tr("版本 %1 已通过校验并暂存，重启应用后生效。\n%2")
                                .arg(QString::fromStdString(rel.version)).arg(output));
                    } else {
                        QMessageBox::warning(
                            this, tr("安装失败"),
                            tr("活动版本未改变，插件代码未执行（退出码 %1）。\n%2")
                                .arg(code).arg(output));
                    }
                });
        process->start(QString::fromStdString(updater_exe_), arguments);
        if (!process->waitForStarted(3000)) {
            QFile::remove(confirmation_path);
            process->deleteLater();
            QMessageBox::warning(this, tr("无法启动 updater"),
                                 tr("独立 updater 启动失败，活动版本未改变。"));
        }
    }

    RemoteCatalogBrowser browser_;
    std::string platform_;
    std::string falcon_version_;
    std::uint32_t abi_version_;
    InstallHandler install_handler_;
    std::string updater_exe_;
    std::string current_catalog_url_;
    QVBoxLayout* roots_list_ = nullptr;
    QVBoxLayout* results_layout_ = nullptr;
    QLineEdit* url_edit_ = nullptr;
    QLabel* status_label_ = nullptr;
};

/// Real Qt network fetcher injected by the production desktop page.
inline RemoteCatalogBrowser::FetchFn make_qt_catalog_fetch(
    QNetworkAccessManager* nam,
    int timeout_ms = 10000)
{
    return [nam, timeout_ms](const std::string& url,
                             std::string& body,
                             std::string& error) {
        if (nam == nullptr) {
            error = "network_unavailable";
            return false;
        }
        QNetworkRequest request(QUrl(QString::fromStdString(url)));
        request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Falcon/1.0"));
        QNetworkReply* reply = nam->get(request);
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        timer.start(timeout_ms);
        loop.exec();
        if (!reply->isFinished()) {
            reply->abort();
            reply->deleteLater();
            error = "catalog_fetch_timeout";
            return false;
        }
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status != 200) {
            error = std::string("http_status:") + std::to_string(status);
            reply->deleteLater();
            return false;
        }
        body = reply->readAll().toStdString();
        reply->deleteLater();
        return true;
    };
}

} // namespace falcon::desktop
