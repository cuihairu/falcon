/**
 * @file settings_page_ai_mcp.cpp
 * @brief 设置页「AI 与 MCP」区块（设计：docs/design/ui-next 同名区块；
 *        协议与边界：docs/developer/mcp-server.md）
 *
 * 定位：Falcon 作为 MCP server 暴露给外部 AI 客户端（Claude Desktop /
 * Claude Code / Cursor 等），桌面端不做内嵌 AI 聊天。本区只做四件事：
 * 谁能连接、现在是否可用、如何接入、AI 能做什么。
 *
 * 如实边界：
 * - mcp.enabled 是 daemon 启动期配置（daemon.json），桌面端只读写文件，
 *   变更重启 falcon-daemon 后生效；不存在运行时热切换接口。
 * - daemon 没有暴露 MCP 运行状态/会话查询 RPC，状态行只呈现「文件中的
 *   配置状态」，不伪造运行中/会话数等实时数据。
 * - 「调用记录」在 ui-next 原型中是演示数据，生产无审计接口，本区不做。
 * @author Falcon Team
 * @date 2026-12-22
 */

#include "settings_page.hpp"
#include "services/mcp_template_policy.hpp"
#include "widgets/mcp_config_preview.hpp"
#include "widgets/ui_components.hpp"

#include <daemon/daemon.hpp>
#include <rpc/json_rpc_client.hpp>

#include <nlohmann/json.hpp>

#include <QClipboard>
#include <QFile>
#include <QDialog>
#include <QScreen>
#include <QTimer>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>

#include <filesystem>
#include <functional>
#include <fstream>
#include <sstream>

namespace falcon::desktop {
namespace {

QPushButton* config_copy_button(ui::McpConfigPreview* preview,
                                 std::function<QString()> secret_provider = {})
{
    auto* button = new QPushButton(QObject::tr("复制配置"), preview->parentWidget());
    auto* reset = new QTimer(button);
    reset->setSingleShot(true);
    const auto restore = [button] { button->setText(QObject::tr("复制配置")); };
    QObject::connect(reset, &QTimer::timeout, button, restore);
    QObject::connect(preview, &QTextEdit::textChanged, button, restore);
    QObject::connect(button, &QPushButton::clicked, preview, [preview, button, reset, secret_provider] {
        const auto text = preview->toPlainText();
        const auto secret = secret_provider ? secret_provider() : QString();
        if (!mcp_template_policy::copy_is_clean(text.toStdString(), secret.toStdString())) {
            button->setText(QObject::tr("复制被拒绝"));
            reset->start(1500);
            return;
        }
        QGuiApplication::clipboard()->setText(text);
        button->setText(QObject::tr("已复制"));
        reset->start(1500);
    });
    return button;
}

/// daemon.json 路径（与 apps/daemon 的 get_default_config_file() 同源：
/// 配置目录 + /daemon.json）
QString daemon_config_path()
{
    return QString::fromStdString(falcon::daemon::get_default_config_dir()) +
           QStringLiteral("/daemon.json");
}

/// 读取 daemon.json 的 mcp.enabled；文件缺失或解析失败按默认 false 处理
/// （与 daemon 缺省一致），读失败不算错误——写时会整文件重建补丁。
bool read_mcp_enabled()
{
    std::ifstream in(daemon_config_path().toStdString());
    if (!in) return false;
    try {
        const auto root = nlohmann::json::parse(in);
        if (root.contains("mcp") && root.at("mcp").is_object() &&
            root.at("mcp").contains("enabled")) {
            return root.at("mcp").at("enabled").get<bool>();
        }
    } catch (const std::exception&) {
        // 配置文件损坏时不阻断设置页；daemon 启动会如实报错
    }
    return false;
}

/// 补丁写入 mcp.enabled，保留文件其余键；文件不存在则新建最小配置。
/// 返回 false 时 error 携带原因。
bool write_mcp_enabled(bool enabled, QString* error)
{
    nlohmann::json root = nlohmann::json::object();
    const QString path = daemon_config_path();
    {
        std::ifstream in(path.toStdString());
        if (in) {
            try {
                root = nlohmann::json::parse(in);
                if (!root.is_object()) root = nlohmann::json::object();
            } catch (const std::exception& e) {
                if (error) *error = QStringLiteral("daemon.json 解析失败：") + e.what();
                return false;
            }
        }
    }
    if (!root.contains("mcp") || !root.at("mcp").is_object())
        root["mcp"] = nlohmann::json::object();
    root["mcp"]["enabled"] = enabled;
    // 桌面可能先于 daemon 运行，配置目录未必存在
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(path.toStdString()).parent_path(), ec);
    std::ofstream out(path.toStdString(), std::ios::trunc);
    if (!out) {
        if (error) *error = QStringLiteral("无法写入 ") + path;
        return false;
    }
    out << root.dump(2) << '\n';
    return true;
}

} // namespace

QString SettingsPage::mcp_endpoint() const
{
    QString base = daemon_url_edit_ ? daemon_url_edit_->text().trimmed() : QString();
    if (base.isEmpty()) base = QStringLiteral("http://127.0.0.1:6800/jsonrpc");
    if (base.endsWith(QStringLiteral("/jsonrpc"))) base.chop(8);
    while (base.endsWith(QLatin1Char('/'))) base.chop(1);
    return base + QStringLiteral("/mcp");
}

void SettingsPage::refresh_ai_mcp_status()
{
    const bool daemon_on = daemon_enabled_checkbox_ && daemon_enabled_checkbox_->isChecked();
    const bool configured = mcp_enabled_checkbox_ && mcp_enabled_checkbox_->isChecked();
    if (mcp_status_label_) {
        QString text;
        if (!daemon_on) {
            text = tr("未启用 Daemon 模式——MCP 服务由 falcon-daemon 提供，"
                      "请先在「网络连接」中启用并配置 Daemon 连接。");
        } else {
            text = configured
                ? tr("目标配置：已启用（重启 falcon-daemon 后生效）")
                : tr("目标配置：未启用（重启 falcon-daemon 后生效）");
            if (daemon_secret_edit_ && daemon_secret_edit_->text().isEmpty())
                text += tr("；未配置 RPC 密钥，/mcp 将拒绝所有请求");
        }
        mcp_status_label_->setText(text);
    }
    if (mcp_endpoint_edit_) mcp_endpoint_edit_->setText(mcp_endpoint());
    if (mcp_secret_echo_) {
        const QString secret = daemon_secret_edit_ ? daemon_secret_edit_->text() : QString();
        mcp_secret_echo_->setText(secret);
        mcp_secret_echo_->setPlaceholderText(tr("未配置 RPC 密钥"));
    }
    if (mcp_test_button_) mcp_test_button_->setEnabled(daemon_on);
    if (mcp_goto_network_button_) mcp_goto_network_button_->setVisible(!daemon_on);
    update_mcp_config_preview();
}

void SettingsPage::update_mcp_config_preview()
{
    if (!mcp_config_preview_ || !mcp_client_combo_) return;
    QString base = mcp_endpoint();
    base.chop(4); // 去 /mcp，stdio 包装器 falcon-mcp 取 RPC 根地址
    const QString secret_ph = tr("<你的 RPC 密钥>");
    QString text;
    switch (mcp_client_combo_->currentIndex()) {
    case 1: // Claude Code
        text = QStringLiteral(
            "claude mcp add --transport stdio falcon -- falcon-mcp "
            "--rpc-url %1 --secret \"%2\"").arg(base, secret_ph);
        break;
    case 3: // 通用 MCP 客户端（Streamable HTTP 直连，经 Bearer 鉴权）
        text = QString::fromStdString(nlohmann::ordered_json{
            {"name", "falcon"}, {"transport", "streamable-http"},
            {"url", mcp_endpoint().toStdString()},
            {"headers", {{"Authorization", "Bearer " + secret_ph.toStdString()}}}
        }.dump(4));
        break;
    default: // Claude Desktop / Cursor（stdio 包装器，JSON 同构）
        nlohmann::ordered_json config;
        config["mcpServers"]["falcon"] = {
            {"command", "falcon-mcp"},
            {"args", {"--rpc-url", base.toStdString(), "--secret", secret_ph.toStdString()}}
        };
        text = QString::fromStdString(config.dump(4));
        break;
    }
    const bool json = mcp_client_combo_->currentIndex() != 1;
    mcp_config_preview_->set_config(text, json);
    if (mcp_template_label_) {
        mcp_template_label_->setText(QString::fromStdString(
            mcp_template_policy::template_notice(
                mcp_template_policy::has_placeholder(text.toStdString()))));
    }
}

void SettingsPage::on_mcp_test_connection()
{
    if (!mcp_test_button_ || !mcp_test_result_) return;
    mcp_test_button_->setEnabled(false);
    mcp_test_result_->setText(tr("测试中…"));

    falcon::daemon::rpc::JsonRpcClientConfig config;
    config.url = daemon_url_edit_->text().trimmed().toStdString();
    if (config.url.empty()) config.url = "http://127.0.0.1:6800/jsonrpc";
    config.secret = daemon_secret_edit_->text().toStdString();
    config.timeout_seconds = 3;

    auto* watcher = new QFutureWatcher<std::pair<bool, QString>>(this);
    connect(watcher, &QFutureWatcher<std::pair<bool, QString>>::finished, this,
            [this, watcher] {
                const auto [ok, info] = watcher->result();
                mcp_test_result_->setText(ok ? tr("连接成功：%1").arg(info)
                                             : tr("连接失败：%1").arg(info));
                mcp_test_button_->setEnabled(
                    daemon_enabled_checkbox_ && daemon_enabled_checkbox_->isChecked());
                watcher->deleteLater();
            });
    watcher->setFuture(QtConcurrent::run([config]() -> std::pair<bool, QString> {
        falcon::daemon::rpc::JsonRpcClient client(config);
        falcon::daemon::rpc::JsonRpcError err;
        const auto result = client.call("falcon.daemon.version", nlohmann::json::array(), &err);
        if (!result) {
            return {false, QString::fromStdString(
                               err.message.empty() ? "daemon 不可达" : err.message)};
        }
        return {true, QString::fromStdString(result->dump())};
    }));
}

bool SettingsPage::apply_ai_mcp_settings(QString* error)
{
    if (!mcp_enabled_checkbox_) return true;
    return write_mcp_enabled(mcp_enabled_checkbox_->isChecked(), error);
}

bool SettingsPage::is_mcp_enabled() const
{
    return mcp_enabled_checkbox_ && mcp_enabled_checkbox_->isChecked();
}

void SettingsPage::set_mcp_enabled(bool enabled)
{
    if (mcp_enabled_checkbox_) mcp_enabled_checkbox_->setChecked(enabled);
}

QString SettingsPage::get_mcp_endpoint() const
{
    return mcp_endpoint_edit_ ? mcp_endpoint_edit_->text() : QString();
}

QString SettingsPage::get_mcp_status_text() const
{
    return mcp_status_label_ ? mcp_status_label_->text() : QString();
}

bool SettingsPage::apply_mcp_settings(QString* error)
{
    return apply_ai_mcp_settings(error);
}

QWidget* SettingsPage::create_ai_mcp_section_widget()
{
    auto* group = new QGroupBox(tr("AI 与 MCP"), this);
    group->setObjectName("aiMcpSection");
    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(12);
    layout->setContentsMargins(16, 8, 16, 16);

    auto* intro = new QLabel(
        tr("让 Claude Desktop、Claude Code、Cursor 等外部 AI 客户端通过 MCP 管理 "
           "Falcon；Falcon 不提供内嵌 AI 聊天。"), group);
    intro->setWordWrap(true);
    intro->setObjectName("emptyStateBody");
    layout->addWidget(intro);

    mcp_status_label_ = new QLabel(group);
    mcp_status_label_->setWordWrap(true);
    mcp_status_label_->setObjectName("mcpStatus");
    mcp_status_label_->setProperty("class", "emptyStateBody");
    layout->addWidget(mcp_status_label_);

    mcp_goto_network_button_ = new QPushButton(tr("前往网络连接"), group);
    mcp_goto_network_button_->setObjectName("mcpGoNetwork");
    mcp_goto_network_button_->setCursor(Qt::PointingHandCursor);
    connect(mcp_goto_network_button_, &QPushButton::clicked,
            this, &SettingsPage::show_connection_settings);
    auto* shortcuts = new QHBoxLayout;
    shortcuts->addWidget(mcp_goto_network_button_);
    shortcuts->addStretch(1);
    layout->addLayout(shortcuts);

    auto* form = new QFormLayout;
    form->setSpacing(12);
    form->setLabelAlignment(Qt::AlignRight);
    layout->addLayout(form);

    // 启动期配置：写 daemon.json，重启 falcon-daemon 后生效（无热切换接口）
    mcp_enabled_checkbox_ = new ui::SwitchButton(
        tr("启用 MCP（重启 falcon-daemon 后生效）"), group);
    mcp_enabled_checkbox_->setObjectName("mcpEnabled");
    form->addRow(new QLabel(tr("MCP 服务"), group), mcp_enabled_checkbox_);

    mcp_endpoint_edit_ = new QLineEdit(group);
    mcp_endpoint_edit_->setReadOnly(true);
    mcp_endpoint_edit_->setObjectName("mcpEndpoint");
    form->addRow(new QLabel(tr("MCP 地址"), group), mcp_endpoint_edit_);

    // 与 Daemon RPC 密钥同源（/mcp 复用 Bearer 鉴权，不引入第二套凭据）
    mcp_secret_echo_ = new QLineEdit(group);
    mcp_secret_echo_->setReadOnly(true);
    mcp_secret_echo_->setEchoMode(QLineEdit::Password);
    mcp_secret_echo_->setObjectName("mcpSecretEcho");
    form->addRow(new QLabel(tr("访问令牌"), group), mcp_secret_echo_);

    // 客户端接入配置（README 同款片段 + 一键复制；密钥用占位符不落剪贴板）
    auto* client_row = new QWidget(group);
    auto* client_layout = new QHBoxLayout(client_row);
    client_layout->setContentsMargins(0, 0, 0, 0);
    mcp_client_combo_ = new QComboBox(client_row);
    mcp_client_combo_->setObjectName("mcpClientCombo");
    mcp_client_combo_->addItems({tr("Claude Desktop"), tr("Claude Code"),
                                 tr("Cursor"), tr("通用 MCP 客户端")});
    client_layout->addWidget(mcp_client_combo_, 1);
    form->addRow(new QLabel(tr("客户端接入"), group), client_row);

    mcp_config_preview_ = new ui::McpConfigPreview(group, true);
    mcp_config_preview_->setObjectName("mcpConfigPreview");
    auto* toolbar = new QHBoxLayout;
    auto* format = new QLabel(group);
    const auto update_format = [this, format] {
        format->setText(mcp_client_combo_->currentIndex() == 1 ? tr("命令行") : tr("JSON 配置"));
    };
    update_format();
    connect(mcp_client_combo_, &QComboBox::currentIndexChanged, format, update_format);
    toolbar->addWidget(format);
    mcp_template_label_ = new QLabel(group);
    mcp_template_label_->setObjectName("mcpTemplateBadge");
    toolbar->addWidget(mcp_template_label_, 1);
    auto* expand = new QPushButton(tr("放大查看"), group);
    expand->setObjectName("quietAction");
    toolbar->addWidget(expand);
    const auto secret_provider = [this] {
        return daemon_secret_edit_ ? daemon_secret_edit_->text() : QString();
    };
    toolbar->addWidget(config_copy_button(mcp_config_preview_, secret_provider));
    form->addRow(toolbar);
    form->addRow(mcp_config_preview_);
    connect(expand, &QPushButton::clicked, this, [this, format, secret_provider] {
        QDialog dialog(this, Qt::Dialog | Qt::WindowMaximizeButtonHint | Qt::WindowCloseButtonHint);
        dialog.setWindowTitle(mcp_client_combo_->currentText() + " · " + format->text());
        auto* box = new QVBoxLayout(&dialog);
        auto* preview = new ui::McpConfigPreview(&dialog);
        preview->set_config(mcp_config_preview_->toPlainText(), mcp_client_combo_->currentIndex() != 1);
        auto* actions = new QHBoxLayout;
        actions->addWidget(new QLabel(dialog.windowTitle(), &dialog), 1);
        actions->addWidget(config_copy_button(preview, secret_provider));
        box->addLayout(actions);
        box->addWidget(preview, 1);
        dialog.resize(QSize(920, 620).boundedTo(screen()->availableGeometry().size() * 0.9));
        dialog.exec();
    });

    // 21 个工具（与 apps/daemon/src/rpc/mcp_server.cpp 的 kTools 白名单一致：
    // 任务与下载 10、全局设置与做种 3、设备与传送 8）
    auto* tools_label = new QLabel(
        tr("AI 可用工具 21 个：任务与下载 10 · 全局设置与做种 3 · 设备与传送 8。"
           "删除任务、暂停全部等高风险工具带 destructiveHint，由 AI 客户端向用户确认。"),
        group);
    tools_label->setWordWrap(true);
    tools_label->setObjectName("emptyStateBody");
    form->addRow(QString(), tools_label);

    auto* test_row = new QWidget(group);
    auto* test_layout = new QHBoxLayout(test_row);
    test_layout->setContentsMargins(0, 0, 0, 0);
    mcp_test_button_ = new QPushButton(tr("测试连接"), test_row);
    mcp_test_button_->setObjectName("mcpTestConnection");
    mcp_test_result_ = new QLabel(test_row);
    mcp_test_result_->setWordWrap(true);
    mcp_test_result_->setObjectName("mcpTestResult");
    test_layout->addWidget(mcp_test_button_);
    test_layout->addWidget(mcp_test_result_, 1);
    form->addRow(QString(), test_row);

    // UIP-012: toggling switch writes daemon.json immediately (no waiting for Apply); rollback and warn on write failure
    connect(mcp_enabled_checkbox_, &QCheckBox::toggled,
            this, [this](bool checked) {
                QString error;
                if (!apply_ai_mcp_settings(&error)) {
                    const QSignalBlocker blocker(mcp_enabled_checkbox_);
                    mcp_enabled_checkbox_->setChecked(!checked);
                    refresh_ai_mcp_status();
                    QMessageBox::warning(this, tr("AI 与 MCP"),
                                         tr("写入 daemon.json 失败：%1").arg(error));
                    return;
                }
                refresh_ai_mcp_status();
            });
    connect(mcp_client_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { update_mcp_config_preview(); });
    connect(mcp_test_button_, &QPushButton::clicked,
            this, &SettingsPage::on_mcp_test_connection);

    // 初始状态：配置来自 daemon.json；显示参数联动现有 daemon 设置项
    mcp_enabled_checkbox_->setChecked(read_mcp_enabled());
    if (daemon_enabled_checkbox_) {
        connect(daemon_enabled_checkbox_, &QCheckBox::toggled,
                this, [this](bool) { refresh_ai_mcp_status(); });
    }
    if (daemon_url_edit_) {
        connect(daemon_url_edit_, &QLineEdit::textChanged,
                this, [this](const QString&) { refresh_ai_mcp_status(); });
    }
    if (daemon_secret_edit_) {
        connect(daemon_secret_edit_, &QLineEdit::textChanged,
                this, [this](const QString&) { refresh_ai_mcp_status(); });
    }
    refresh_ai_mcp_status();
    return group;
}

} // namespace falcon::desktop
