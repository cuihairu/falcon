#include "dialogs/media_settings_dialog.hpp"

#include "services/media_catalog.hpp"
#include "services/media_lookup.hpp"
#include "widgets/ui_components.hpp"

#include <QDir>
#include <QFileDialog>
#include <QListWidget>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

namespace falcon::desktop {

namespace {
class OnlinePanel final : public QWidget {
public:
    OnlinePanel(media::Lookup* lookup, QWidget* parent)
        : QWidget(parent), lookup_(lookup)
    {
        setObjectName("onlineMetadata");
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(15, 12, 15, 12);
        root->setSpacing(10);
        auto* start = new QHBoxLayout;
        start->addWidget(ui::label(tr("在线刮削 · TMDB"), this, "sectionTitle"));
        start->addStretch();
        enabled_ = new ui::SwitchButton(this);
        enabled_->setObjectName("mediaEnableOnline");
        enabled_->setAccessibleName(tr("在线刮削"));
        enabled_->setChecked(lookup_->permissions().enabled);
        start->addWidget(enabled_);
        root->addLayout(start);
        auto* explanation = ui::label(
            tr("只向 TMDB 查询已勾选片库的片名、年份和类型。不会发送文件路径、下载链接或播放记录。"
               "关闭即停止请求并清空授权，已发请求无法撤回。"), this, "workspaceMeta");
        explanation->setWordWrap(true);
        root->addWidget(explanation);
        auto* access = new QHBoxLayout;
        token_ = new QLineEdit(this);
        token_->setObjectName("mediaToken");
        token_->setAccessibleName(tr("TMDB API 读访问令牌"));
        token_->setPlaceholderText(tr("API Read Access Token，留空沿用系统凭据"));
        token_->setEchoMode(QLineEdit::Password);
        token_->setMaxLength(4096);
        token_->setInputMethodHints(Qt::ImhHiddenText | Qt::ImhNoPredictiveText | Qt::ImhSensitiveData);
        access->addWidget(token_, 1);
        auto* erase = ui::button(tr("删除凭据"), this, "smButton");
        access->addWidget(erase);
        root->addLayout(access);
        auto* modes = new QHBoxLayout;
        automatic_ = new QCheckBox(tr("入库时自动匹配"), this);
        automatic_->setObjectName("mediaAutomatic");
        automatic_->setToolTip(tr("只自动匹配有年份的新影片，片名和年份唯一吻合时才写入。"));
        automatic_->setChecked(lookup_->permissions().automatic);
        images_ = new QCheckBox(tr("下载在线海报"), this);
        images_->setObjectName("mediaImages");
        images_->setChecked(lookup_->permissions().images);
        modes->addWidget(automatic_);
        modes->addWidget(images_);
        modes->addStretch();
        root->addLayout(modes);
        root->addWidget(ui::label(tr("允许联网的片库"), this, "sectionTitle"));
        scopes_ = new QListWidget(this);
        scopes_->setObjectName("mediaScopes");
        scopes_->setAccessibleName(tr("授权片库"));
        scopes_->setTextElideMode(Qt::ElideMiddle);
        scopes_->setMinimumHeight(94);
        root->addWidget(scopes_, 1);
        auto* state = ui::label({}, this, "workspaceMeta");
        state->setWordWrap(true);
        root->addWidget(state);
        auto refresh = [this, erase, state] {
            const bool enabled = enabled_->isChecked();
            token_->setEnabled(enabled && !lookup_->saving());
            erase->setEnabled(!lookup_->saving());
            automatic_->setEnabled(enabled);
            images_->setEnabled(enabled);
            scopes_->setEnabled(enabled);
            state->setText(lookup_->status());
        };
        connect(lookup_, &media::Lookup::state_changed, this, refresh);
        connect(enabled_, &QCheckBox::toggled, this, [this, refresh](bool checked) {
            if (!checked) {
                lookup_->configure({});
                token_->clear();
                automatic_->setChecked(false);
                images_->setChecked(false);
                const QSignalBlocker guard(scopes_);
                for (int i = 0; i < scopes_->count(); ++i)
                    scopes_->item(i)->setCheckState(Qt::Unchecked);
            }
            refresh();
        });
        // Removing a grant revokes in-flight work immediately. Newly
        // selected libraries do not send anything until Save.
        connect(scopes_, &QListWidget::itemChanged, this, [this](QListWidgetItem* row) {
            if (row->checkState() != Qt::Unchecked) return;
            auto policy = lookup_->permissions();
            if (policy.libraries.remove(row->data(Qt::UserRole).toString()))
                lookup_->configure(policy);
        });
        connect(automatic_, &QCheckBox::toggled, this, [this](bool on) {
            auto policy = lookup_->permissions();
            if (!on && policy.automatic) {
                policy.automatic = false;
                lookup_->configure(policy);
            }
        });
        connect(images_, &QCheckBox::toggled, this, [this](bool on) {
            auto policy = lookup_->permissions();
            if (!on && policy.images) {
                policy.images = false;
                lookup_->configure(policy);
            }
        });
        connect(erase, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(this, tr("删除 TMDB 凭据"),
                                      tr("关闭联网并从系统凭据库中删除 TMDB 令牌？"),
                                      QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
                return;
            enabled_->setChecked(false);
            lookup_->forget();
        });
        refresh();
    }

    void sync_roots(QListWidget* roots)
    {
        auto allowed = scopes_->count() ? selection() : lookup_->permissions().libraries;
        const QSignalBlocker guard(scopes_);
        scopes_->clear();
        auto add = [this, &allowed](const QString& key, const QString& title) {
            auto* row = new QListWidgetItem(title, scopes_);
            row->setData(Qt::UserRole, key);
            row->setToolTip(title.toHtmlEscaped());
            row->setCheckState(allowed.contains(key) ? Qt::Checked : Qt::Unchecked);
            row->setSizeHint(QSize(0, 32));
        };
        add(":downloads", tr("本机下载完成的影片"));
        for (int i = 0; i < roots->count(); ++i) {
            const auto path = roots->item(i)->data(Qt::UserRole).toString();
            add(media::path_key(path), QDir::toNativeSeparators(path));
        }
    }

    void save()
    {
        media::Permissions policy;
        policy.enabled = enabled_->isChecked();
        policy.automatic = automatic_->isChecked();
        policy.images = images_->isChecked();
        policy.libraries = selection();
        const auto& existing = lookup_->permissions();
        if (!token_->text().isEmpty() || policy.enabled != existing.enabled
            || policy.automatic != existing.automatic || policy.images != existing.images
            || policy.libraries != existing.libraries)
            lookup_->configure(policy, token_->text().trimmed().toUtf8());
        token_->clear();
    }

private:
    QSet<QString> selection() const
    {
        QSet<QString> result;
        for (int i = 0; i < scopes_->count(); ++i)
            if (scopes_->item(i)->checkState() == Qt::Checked)
                result.insert(scopes_->item(i)->data(Qt::UserRole).toString());
        return result;
    }

    media::Lookup* lookup_;
    QCheckBox* enabled_ = nullptr;
    QLineEdit* token_ = nullptr;
    QListWidget* scopes_ = nullptr;
    QCheckBox* automatic_ = nullptr;
    QCheckBox* images_ = nullptr;
};
} // namespace

MediaSettingsDialog::MediaSettingsDialog(media::Catalog* catalog, QWidget* parent)
    : QDialog(parent), catalog_(catalog)
{
    setObjectName("mediaSettings");
    setWindowTitle(tr("媒体库 · 元数据与刮削"));
    resize(654, 585);
    auto* shell = new QVBoxLayout(this);
    shell->setContentsMargins(22, 18, 22, 18);
    shell->setSpacing(12);
    shell->addWidget(ui::label(tr("媒体库"), this, "pageTitle"));
    auto* tabs = new QTabWidget(this);
    tabs->setObjectName("metadataTabs");
    tabs->tabBar()->setObjectName("metadataTabBar");
    tabs->setDocumentMode(true);
    tabs->tabBar()->setExpanding(false);
    auto* offline = new QWidget(tabs);
    auto* online = new OnlinePanel(catalog_->lookup(), tabs);
    tabs->addTab(offline, tr("片库与本地识别"));
    tabs->addTab(online, tr("在线刮削"));
    shell->addWidget(tabs, 1);
    auto* layout = new QVBoxLayout(offline);
    layout->setContentsMargins(15, 12, 15, 12);
    layout->setSpacing(12);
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
    auto* empty = ui::label(tr("尚未添加其他目录\n选择「添加目录」来导入本机已有的影片。"),
                            offline, "workspaceMeta");
    empty->setAlignment(Qt::AlignCenter);
    empty->setWordWrap(true);
    layout->addWidget(empty, 1);
    auto refresh = [this, empty] {
        roots_->setVisible(roots_->count() > 0);
        empty->setVisible(roots_->count() == 0);
    };
    connect(roots_->model(), &QAbstractItemModel::rowsInserted, this, refresh);
    connect(roots_->model(), &QAbstractItemModel::rowsRemoved, this, refresh);
    refresh();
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
    shell->addLayout(footer);
    online->sync_roots(roots_);
    connect(tabs, &QTabWidget::currentChanged, this, [this, online](int) { online->sync_roots(roots_); });
    connect(clear, &QPushButton::clicked, this, [this, clear] {
        catalog_->clear_art();
        clear->setEnabled(false);
        clear->setText(tr("已提交清理"));
    });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(save, &QPushButton::clicked, this, [this, online] {
        online->sync_roots(roots_);
        QStringList folders;
        for (int i = 0; i < roots_->count(); ++i)
            folders << roots_->item(i)->data(Qt::UserRole).toString();
        catalog_->set_roots(folders);
        catalog_->set_local(local_->isChecked());
        online->save();
        accept();
    });
}

} // namespace falcon::desktop
