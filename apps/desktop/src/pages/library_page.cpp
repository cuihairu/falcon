#include "library_page.hpp"
#include "widgets/ui_components.hpp"
#include "dialogs/link_favorites_dialog.hpp"
#include "services/local_store.hpp"
#include "utils/format_utils.hpp"

#include <algorithm>
#include <QFileInfo>
#include <QPlainTextEdit>
#include <QSet>
#include <QCheckBox>
#include <QComboBox>
#include <QClipboard>
#include <QGuiApplication>
#include <QDate>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QMessageBox>
#include <QDateEdit>
#include <QScrollArea>
#include <QSettings>
#include <QUrl>
#include <QUuid>

namespace falcon::desktop {
namespace {
using Item = QVariantMap;

template<class F>
void action(QHBoxLayout* row, const QString& title, F callback, const char* style = "downloadBatchButton")
{
    // create with parent owned by layout to avoid parentless top-level window reparented and hidden
    auto* button = ui::button(title, row ? row->parentWidget() : nullptr, style);
    row->addWidget(button);
    QObject::connect(button, &QPushButton::clicked, button, callback);
}

QVBoxLayout* panel(QWidget* parent)
{
    auto* frame = new QWidget(parent);
    frame->setObjectName("searchFilterCard");
    frame->setAttribute(Qt::WA_StyledBackground);
    auto* box = new QVBoxLayout(frame);
    box->setContentsMargins(16, 14, 16, 14);
    box->setSpacing(10);
    return box;
}

void caption(QHBoxLayout* line, const QString& title, const QString& subtitle)
{
    auto* box = new QVBoxLayout;
    box->setSpacing(4);
    for (const auto& text : {title, subtitle}) {
        auto* label = new ui::ElidedLabel(text);
        label->setObjectName(box->count() ? "workspaceMeta" : "workspaceStrong");
        box->addWidget(label);
    }
    line->addLayout(box, 1);
}

QStringList values(const QString& key) { return QSettings().value(key).toStringList(); }
QStringList categories()
{
    // Prototype catalog.js category set and order.
    return {QObject::tr("操作系统"), QObject::tr("开发工具"), QObject::tr("设计素材"),
            QObject::tr("文档"), QObject::tr("其他")};
}
QString field(const Item& item, const QString& key) { return item.value(key).toString(); }
/// Reserved key mapping the local user into the author directory (UIP-062);
/// records keep the empty-author convention for own entries.
const char* kSelfAuthorKey = "library/self";
int visible_resource_count(const QString& scope, const QString& author)
{
    int count = 0;
    for (const auto& v : QSettings().value(scope + "items").toList()) {
        const auto item = v.toMap();
        if (field(item, "author") != author) continue;
        if (field(item, "state") != QLatin1String("published")) continue;
        if (!item.value("listed").toBool()) continue;
        ++count;
    }
    return count;
}
QMap<QString, QString> authors(const QString& scope)
{
    QMap<QString, QString> names;
    names.insert(QString::fromLatin1(kSelfAuthorKey),
                 QSettings().value(scope + "nickname", QObject::tr("Falcon 用户")).toString());
    for (const auto& user : LocalStore::instance().friends()) names.insert(user.id, user.name);
    for (const auto& id : values(scope + "following")) {
        if (!names.contains(id)) names.insert(id, id);
    }
    for (const auto& value : QSettings().value(scope + "items").toList()) {
        const auto record = value.toMap();
        if (record.value("listed").toBool() && !field(record, "author").isEmpty())
            names.insert(field(record, "author"), field(record, "name"));
    }
    return names;
}
} // namespace

LibraryPage::LibraryPage(QWidget* parent) : QWidget(parent), root_(new QVBoxLayout(this))
{
    root_->setContentsMargins(24, 22, 24, 18);
    root_->setSpacing(14);
}

void LibraryPage::set_identity(const QString& id, const QString& name)
{
    const auto next = "library/" + (id.isEmpty() ? QString("guest") : QString(id.toUtf8().toHex())) + "/";
    const bool changed = scope_ != next;
    scope_ = next;
    name_ = name;
    if (!route_.isEmpty() && (changed || isVisible())) open(route_, changed ? QString() : author_);
    refresh_counts();
}

void LibraryPage::refresh_counts()
{
    emit counts_changed(values(scope_ + "following").size(), values(scope_ + "stars").size()
                        + values("favorites/paths").size() + LinkFavoritesDialog::load_favorites().size());
}

void LibraryPage::toggle(const QString& key, const QString& value)
{
    auto list = values(key);
    if (!list.removeAll(value)) list.prepend(value);
    QSettings().setValue(key, list);
    refresh_counts();
    if (list_) render();
    else open(route_, author_);
}

void LibraryPage::open(const QString& route, const QString& author, int section)
{
    route_ = route;
    author_ = author;
    section_ = section;
    setProperty("route", route);
    setProperty("author", author);
    ui::clear_layout(root_);
    query_ = nullptr;
    category_ = sort_ = nullptr;
    const QMap<QString, QString> titles{{"share-management", tr("分享管理")}, {"favorites", tr("我的收藏")},
        {"following", tr("我的关注")}, {"profile", author.isEmpty() ? tr("我的主页") : tr("用户主页")},
        {"catalog", tr("公开资源与用户")}};
    auto header_title = titles.value(route);
    if (route == "profile" && author.isEmpty() && visitor_ != 0)
        header_title = tr("访客预览");
    auto* header = ui::page_header(header_title, this);
    root_->addLayout(header);
    QStringList tabs;
    if (route == "catalog" || route == "share-management") {
        if (route == "catalog") {
            action(header, tr("我的关注"), [this] { emit navigate_requested(QStringLiteral("following"), {}, 0); });
            action(header, tr("我的收藏"), [this] { emit navigate_requested(QStringLiteral("favorites"), {}, 0); });
            tabs = {tr("公开资源"), tr("搜索用户"), tr("关注动态")};
        } else {
            tabs = {tr("已发布"), tr("分享链接"), tr("资源合集"), tr("草稿箱"), tr("已撤销或过期")};
        }
        action(header, tr("我的主页"), [this] { emit navigate_requested(QStringLiteral("profile"), {}, 0); });
        if (route == "share-management") {
            action(header, tr("新建合集"), [this] {
                const auto title = QInputDialog::getText(this, tr("新建合集"), tr("合集名称")).trimmed();
                auto groups = values(scope_ + "groups");
                if (title.isEmpty() || groups.contains(title)) return;
                groups.append(title);
                QSettings().setValue(scope_ + "groups", groups);
                render();
            });
        }
        action(header, tr("发布资源"), [this] { publish({}); }, "primaryButton");
    } else if (route == "profile") {
        auto* profile = panel(this);
        root_->addWidget(profile->parentWidget());
        auto* line = new QHBoxLayout;
        profile->addLayout(line);
        profile->parentWidget()->setMinimumHeight(138);
        const auto name = author.isEmpty() ? (name_.isEmpty() ? tr("Falcon 用户") : name_) :
                          authors(scope_).value(author, author);
        line->addWidget(ui::file_mark(name.left(1), this, 56));
        // Others' sub-line is an explicit ID, never a fabricated bio.
        caption(line, name, author.isEmpty()
                                   ? QSettings().value(scope_ + "bio", tr("还没有填写介绍")).toString()
                                   : tr("ID: %1").arg(author));
        if (author.isEmpty() && visitor_ == 0) {
            // Own view offers the perspective preview (prototype #previewAs).
            auto* preview = new QComboBox(this);
            preview->setObjectName(QStringLiteral("previewAs"));
            preview->addItems({tr("本人视角"), tr("陌生人视角"), tr("本地好友")});
            connect(preview, &QComboBox::currentIndexChanged, this, [this](int index) {
                visitor_ = index;
                open(QStringLiteral("profile"));
            });
            line->addWidget(preview);
            action(line, tr("编辑主页"), [this] {
                // Profile form (prototype catalog.js): nickname, website, bio
                // and the searchable switch, persisted to the profile scope.
                QDialog dialog(this);
                dialog.setObjectName("editProfileDialog");
                dialog.setWindowTitle(tr("编辑主页"));
                auto* form = new QFormLayout(&dialog);
                auto* nickname = new QLineEdit(name_, &dialog);
                nickname->setObjectName("editProfileNickname");
                auto* site = new QLineEdit(QSettings().value(scope_ + "site").toString(), &dialog);
                site->setObjectName("editProfileSite");
                auto* bio = new QPlainTextEdit(QSettings().value(scope_ + "bio").toString(), &dialog);
                bio->setObjectName("editProfileBio");
                auto* searchable = new QCheckBox(tr("允许被公开搜索"), &dialog);
                searchable->setObjectName("editProfileSearchable");
                searchable->setChecked(QSettings().value(scope_ + "searchable", true).toBool());
                form->addRow(tr("昵称"), nickname);
                form->addRow(tr("网站"), site);
                form->addRow(tr("简介"), bio);
                form->addRow(QString(), searchable);
                auto* buttons = new QDialogButtonBox(
                    QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
                QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
                QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
                form->addRow(buttons);
                if (dialog.exec() == QDialog::Accepted) {
                    const auto trimmed = nickname->text().trimmed();
                    if (!trimmed.isEmpty()) {
                        name_ = trimmed;
                        QSettings().setValue(scope_ + "nickname", trimmed);
                    }
                    QSettings().setValue(scope_ + "site", site->text().trimmed());
                    QSettings().setValue(scope_ + "bio", bio->toPlainText().trimmed());
                    QSettings().setValue(scope_ + "searchable", searchable->isChecked());
                    open("profile");
                }
            });
            action(line, tr("发布资源"), [this] { publish({}); }, "primaryButton");
        } else if (author.isEmpty()) {
            // Preview hides the edit entries and offers the way back.
            action(line, tr("退出预览"),
                   [this] { visitor_ = 0; open(QStringLiteral("profile")); }, "primaryButton");
        } else {
            // Other's profile: primary "message" action, prototype catalog.js.
            action(line, tr("发消息"), [this, author] { emit chat_requested(author); }, "primaryButton");
            action(line, values(scope_ + "following").contains(author) ? tr("取消关注") : tr("关注"),
                   [this, author] { toggle(scope_ + "following", author); open("profile", author); });
            action(line, tr("返回目录"), [this] { open("catalog"); });
        }
        tabs = {tr("资源"), tr("资源合集"), tr("关于")};
    } else {
        action(header, route == "favorites" ? tr("浏览公开资源") : tr("发现用户"),
               [this, route] {
                   emit navigate_requested(QStringLiteral("catalog"), {},
                                           route == "following" ? 1 : 0);
               });
        if (route == "following") tabs = {tr("关注的人"), tr("关注动态")};
    }
    if (!tabs.isEmpty()) {
        auto* group = new QButtonGroup;
        auto* host = ui::tabs(group, tabs, this, false,
                              "libraryTabBar", "libraryTabButton");
        group->setParent(host);
        group->setObjectName("libraryTabs");
        if (auto* tab = group->button(section_)) tab->setChecked(true);
        root_->addWidget(host, 0, Qt::AlignLeft);
        connect(group, &QButtonGroup::idClicked, this, [this](int id) { section_ = id; render(); });
    }
    auto* controls = new QHBoxLayout;
    root_->addLayout(controls);
    query_ = ui::search_field(route == "following" ? tr("搜索昵称、用户名或 Falcon ID") : tr("搜索资源、标签或用户"), this);
    controls->addWidget(query_, 1);
    connect(query_, &QLineEdit::textChanged, this, &LibraryPage::render);
    if (route != "following") {
        for (auto** combo : {&category_, &sort_}) {
            *combo = new QComboBox(this);
            (*combo)->setObjectName("workspaceCombo");
            (*combo)->setFixedHeight(32);
            controls->addWidget(*combo);
        }
        category_->addItem(tr("全部分类"));
        category_->addItems(categories());
        sort_->addItems({tr("最新发布"), tr("名称排序")});
        for (auto* combo : {category_, sort_})
            connect(combo, &QComboBox::currentIndexChanged, this, &LibraryPage::render);
    }
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("gridScrollArea");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* body = new QWidget;
    list_ = new QVBoxLayout(body);
    list_->setContentsMargins(0, 0, 0, 0);
    list_->setSpacing(10);
    scroll->setWidget(body);
    root_->addWidget(scroll, 1);
    render();
    refresh_counts();
    emit route_changed(route);
}

void LibraryPage::render()
{
    ui::clear_layout(list_);
    const auto term = query_->text().trimmed();
    const bool people = (route_ == "following" && section_ == 0) || (route_ == "catalog" && section_ == 1);
    const bool manage = route_ == "share-management";
    const bool groups = (manage && section_ == 2) || (route_ == "profile" && section_ == 1);
    const bool about = route_ == "profile" && section_ == 2;
    query_->setVisible(!about);
    if (category_) {
        category_->setVisible(!people && !about && !groups);
        sort_->setVisible(!people && !about && !groups);
    }
    const auto followed = values(scope_ + "following");
    if (people) {
        const auto names = authors(scope_);
        const bool self_searchable = QSettings().value(scope_ + "searchable", true).toBool();
        for (auto it = names.cbegin(); it != names.cend(); ++it) {
            const auto id = it.key();
            const bool is_self = id == QLatin1String(kSelfAuthorKey);
            // Own profile page stays directly reachable; the searchable flag
            // only removes the directory row (prototype searchable filter).
            if (is_self && !self_searchable) continue;
            const bool active = followed.contains(id);
            if ((!active && route_ == "following") || !(it.value() + id).contains(term, Qt::CaseInsensitive)) continue;
            auto* box = panel(this);
            list_->addWidget(box->parentWidget());
            auto* line = new QHBoxLayout;
            box->addLayout(line);
            line->addWidget(ui::file_mark(it.value().left(1), this));
            // Visible-resource count per prototype user card.
            caption(line, it.value(),
                    tr("%1 个可见资源").arg(
                        visible_resource_count(scope_, is_self ? QString() : id)));
            if (!is_self)
                action(line, active ? tr("取消关注") : tr("关注"), [this, id] { toggle(scope_ + "following", id); }, "quietAction");
            action(line, tr("查看主页"), [this, is_self, id] { open("profile", is_self ? QString() : id); });
        }
    } else if (about) {
        if (author_.isEmpty()) {
            // Own about: bio, website, ID and the visible-resource/collection
            // counts computed from items (prototype hero + about).
            auto* bio_label = ui::label(
                QSettings().value(scope_ + "bio", tr("还没有填写介绍")).toString(), this);
            bio_label->setObjectName("profileAboutBio");
            bio_label->setWordWrap(true);
            list_->addWidget(bio_label);
            const QString site = QSettings().value(scope_ + "site").toString();
            if (!site.isEmpty()) {
                auto* site_label = ui::label(tr("网站：%1").arg(site), this);
                site_label->setObjectName("profileAboutSite");
                site_label->setWordWrap(true);
                list_->addWidget(site_label);
            }
            int resources = 0;
            QSet<QString> collections;
            for (const auto& v : QSettings().value(scope_ + "items").toList()) {
                const auto item = v.toMap();
                if (field(item, "state") != QLatin1String("published")
                    || !item.value("listed").toBool()) continue;
                if (field(item, "author").isEmpty()) ++resources;
                if (!field(item, "group").isEmpty()) collections.insert(field(item, "group"));
            }
            auto* counts_label = ui::label(
                tr("%1 个可见资源 · %2 个合集").arg(resources).arg(collections.size()), this);
            counts_label->setObjectName("profileAboutCounts");
            counts_label->setWordWrap(true);
            list_->addWidget(counts_label);
        } else {
            auto* label = ui::label(tr("Falcon ID · %1").arg(author_), this);
            label->setWordWrap(true);
            list_->addWidget(label);
        }
    } else {
        QList<Item> rows;
        const auto stars = values(scope_ + "stars");
        for (const auto& v : QSettings().value(scope_ + "items").toList()) {
            const auto item = v.toMap();
            const auto author = field(item, "author");
            const auto state = field(item, "state");
            if (manage) {
                if (!author.isEmpty()) continue;
                // UIP-056: filter first 5 tabs by scope and expiry (aligned with prototype catalog.js);
                // legacy records without scope map to public/private per existing listed flag for compatibility
                const QString item_scope = field(item, "scope").isEmpty()
                    ? (item.value("listed").toBool() ? QStringLiteral("public")
                                                     : QStringLiteral("private"))
                    : field(item, "scope");
                const QString until = field(item, "until");
                const QString today = QDate::currentDate().toString(Qt::ISODate);
                const bool date_valid = until.isEmpty() || until >= today;
                if (section_ == 3) {
                    if (state != QLatin1String("draft")) continue;
                } else if (section_ == 1) {
                    if (state != QLatin1String("published") || !date_valid
                        || item_scope != QLatin1String("link")) continue;
                } else if (section_ == 4) {
                    const bool expired = state == QLatin1String("published") && !date_valid;
                    if (state != QLatin1String("withdrawn") && !expired) continue;
                } else if (section_ == 0) {
                    if (state != QLatin1String("published") || !date_valid
                        || item_scope == QLatin1String("link")) continue;
                } else {
                    if (state != QLatin1String("published") || !date_valid) continue;
                }
            } else if (route_ == "favorites") {
                // UIP-058: favorites page only shows items still in published state; withdrawn items never linger
                if (!stars.contains(field(item, "id")) || state != "published") continue;
            } else {
                if (state != "published" || !item.value("listed").toBool()) continue;
                if (route_ == "profile" && author != author_) continue;
                // Visitor preview only shows published, publicly listed items.
                if (route_ == "profile" && author_.isEmpty() && visitor_ != 0) {
                    if (state != QLatin1String("published")
                        || !item.value("listed").toBool()) continue;
                }
                if ((route_ == "following" || (route_ == "catalog" && section_ == 2)) && !followed.contains(author)) continue;
            }
            rows.append(item);
        }
        if (route_ == "favorites") {
            for (const auto& link : LinkFavoritesDialog::load_favorites()) {
                const QUrl url(link);
                rows.append(Item{{"title", url.fileName().isEmpty() ? url.host() : url.fileName()},
                                 {"url", link}, {"description", url.host()}, {"key", "favorites/links"}, {"category", tr("其他")}});
            }
            for (const auto& path : values("favorites/paths"))
                rows.append(Item{{"title", QFileInfo(path).fileName()}, {"path", path}, {"description", path},
                                 {"key", "favorites/paths"}, {"category", tr("其他")}});
        }
        if (groups) {
            QMap<QString, int> counts;
            if (manage) for (const auto& name : values(scope_ + "groups")) counts.insert(name, 0);
            for (const auto& item : rows) if (!field(item, "group").isEmpty()) ++counts[field(item, "group")];
            for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
                if (!it.key().contains(term, Qt::CaseInsensitive)) continue;
                auto* box = panel(this);
                list_->addWidget(box->parentWidget());
                box->addWidget(ui::label(tr("%1   ·   %2 个资源").arg(it.key()).arg(it.value()), this, "workspaceStrong"));
                for (const auto& item : rows) if (field(item, "group") == it.key()) box->addWidget(card(item, true));
            }
        } else {
            if (sort_ && sort_->currentIndex() == 1)
                std::sort(rows.begin(), rows.end(), [](const Item& a, const Item& b) {
                    return field(a, "title").localeAwareCompare(field(b, "title")) < 0;
                });
            QHBoxLayout* line = nullptr;
            for (const auto& item : rows) {
                if (category_ && category_->currentIndex() && field(item, "category") != category_->currentText()) continue;
                if (!(field(item,"title") + field(item,"tags") + field(item,"name") + field(item,"description")).contains(term, Qt::CaseInsensitive)) continue;
                if (manage) {
                    auto* c = card(item, true);
                    list_->addWidget(c);
                    c->setVisible(true);
                } else {
                    if (!line || line->count() == 2) { line = new QHBoxLayout; list_->addLayout(line); }
                    auto* c = card(item, false);
                    line->addWidget(c, 1);
                    c->setVisible(true);
                }
            }
            if (line && line->count() == 1) line->addStretch(1);
        }
    }
    const bool empty_result = list_->count() == 0;
    if (empty_result) {
        auto* empty = ui::label(term.isEmpty() ? tr("暂无内容") : tr("没有匹配的结果"), this, "workspaceEmpty");
        empty->setAlignment(Qt::AlignCenter);
        empty->setMinimumHeight(112);
        empty->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        list_->addWidget(empty, 1);
    }
    list_->addWidget(ui::label(tr("本地预览 · 发布和关注仅在此设备生效，未上传文件。"), this, "workspaceMeta"));
    if (!empty_result) list_->addStretch();
}

QWidget* LibraryPage::card(const Item& item, bool compact)
{
    auto* box = panel(this);
    auto* line = new QHBoxLayout;
    box->addLayout(line);
    const auto title = field(item, "title");
    const auto path = field(item, "path");
    const auto id = field(item, "id");
    const auto url = field(item, "url");
    line->addWidget(ui::file_mark(QFileInfo(title).suffix(), this, 44));
    caption(line, title, field(item, "category") + "  ·  " + (compact ?
        (item.value("listed").toBool() ? tr("公开") : tr("仅自己")) : field(item, "date")));
    if (compact && route_ == "share-management") {
        // UIP-057: management sub-line "size . scope . state" (prototype catalog.js)
        const QString scope_key = field(item, "scope");
        const QString scope_label = scope_key == QLatin1String("link") ? tr("链接")
            : scope_key == QLatin1String("group") ? tr("分享组")
            : scope_key == QLatin1String("private") ? tr("仅自己") : tr("公开");
        const QString until = field(item, "until");
        const bool expired = field(item, "state") == QLatin1String("published")
            && !until.isEmpty() && until < QDate::currentDate().toString(Qt::ISODate);
        const QString state_text = expired ? tr("已过期")
            : field(item, "state") == QLatin1String("draft") ? tr("草稿")
            : field(item, "state") == QLatin1String("withdrawn") ? tr("已撤销") : tr("已发布");
        QStringList sub_parts{scope_label, state_text};
        if (!field(item, "size").isEmpty()) sub_parts.prepend(field(item, "size"));
        auto* sub = ui::label(sub_parts.join(QStringLiteral(" · ")), this, "workspaceMeta");
        sub->setObjectName("shareScopeLine");
        box->addWidget(sub);
        // Valid link shares get a copy action; without a filled URL the button
        // stays disabled with a hint rather than inventing one.
        if (scope_key == QLatin1String("link")
            && field(item, "state") == QLatin1String("published")) {
            const QString url = field(item, "url");
            auto* copy = ui::button(tr("复制链接"), this, "smButton");
            copy->setObjectName("copyShareLinkButton");
            copy->setEnabled(!url.isEmpty());
            if (url.isEmpty()) copy->setToolTip(tr("先在编辑中填写分享链接"));
            line->addWidget(copy);
            connect(copy, &QPushButton::clicked, this,
                    [this, url] { QGuiApplication::clipboard()->setText(url); });
        }
        // UIP-058: compact share-management card gets Detail entry; withdraw requires confirm and cleans favorites
        action(line, tr("详情"), [this, item] { detail(item); }, "quietAction");
        action(line, tr("编辑"), [this, item] { edit(item); });
        if (field(item, "state") == "published") action(line, tr("撤销"), [this, item] {
            const QString prompt = tr("确定撤销分享「%1」吗？撤销后分享链接将立即失效，"
                                      "他人无法再访问，相关收藏也会移除。").arg(field(item, "title"));
            if (!confirm_withdraw(prompt)) return;
            auto updated = item;
            updated["state"] = "withdrawn";
            updated["listed"] = false;
            save_record(updated);
            auto stars = values(scope_ + "stars");
            stars.removeAll(field(item, "id"));
            QSettings().setValue(scope_ + "stars", stars);
            refresh_counts();
            render();
        }, "quietAction");
    } else {
        auto* description = new ui::ElidedLabel(field(item, "description"), this);
        description->setMinimumHeight(32);
        description->setObjectName("bodyText");
        box->addWidget(description);
        description->setVisible(!compact);
        auto* footer = new QHBoxLayout;
        box->addLayout(footer);
        if (!compact && !field(item, "name").isEmpty()) {
            action(footer, field(item, "name").left(12), [this, item] { open("profile", field(item, "author")); }, "quietAction");
        }
        if (!compact) action(footer, tr("详情"), [this, item] { detail(item); }, "quietAction");
        footer->addStretch();
        const auto key = id.isEmpty() ? field(item, "key") : scope_ + "stars";
        const auto value = id.isEmpty() ? (url.isEmpty() ? path : url) : id;
        const bool starred = values(key).contains(value);
        auto* star_btn = ui::button(starred ? tr("★ 取消收藏") : tr("☆ 收藏"), box->parentWidget(), "sourceAction");
        star_btn->setVisible(true);
        footer->addWidget(star_btn);
        connect(star_btn, &QPushButton::clicked, star_btn, [this, key, value, star_btn]() {
            if (list_) {
                toggle(key, value);
            } else {
                // UIP-059: in detail state toggle favorite storage and button text in place instead of toggle() rebuilding route back to list
                auto list = values(key);
                if (!list.removeAll(value)) list.prepend(value);
                QSettings().setValue(key, list);
                refresh_counts();
                star_btn->setText(values(key).contains(value) ? tr("★ 取消收藏") : tr("☆ 收藏"));
            }
        });
        if (!url.isEmpty()) action(footer, tr("下载"), [this, url] { emit download_requested(url); }, "primaryButton");
        else if (!path.isEmpty()) action(footer, tr("打开目录"), [this, path] { emit locate_requested(path); });
    }
    return box->parentWidget();
}

void LibraryPage::detail(const Item& item)
{
    list_ = nullptr;
    // UIP-059: record back context (route/author/section/search query) and sync route property
    const auto back = route_;
    const auto author = author_;
    const int back_section = section_;
    const auto back_query = query_ ? query_->text() : QString();
    setProperty("back_route", back);
    setProperty("back_author", author);
    setProperty("back_section", back_section);
    setProperty("back_query", back_query);
    setProperty("route", QStringLiteral("resource"));
    ui::clear_layout(root_);
    auto* header = ui::page_header(tr("资源详情"), this);
    root_->addLayout(header);
    action(header, tr("返回"), [this, back, author, back_section, back_query] {
        open(back, author, back_section);
        if (!back_query.isEmpty() && query_) query_->setText(back_query);
        emit route_changed(back);
    });
    // new child items added to an already-visible root_ layout do not get WA_WState_Visible automatically;
    // explicitly setVisible(true) per layer so detail page controls are truly visible (do not touch description rows intentionally hidden)
    for (int i = 0; i < header->count(); ++i) {
        if (auto* w = header->itemAt(i)->widget()) w->setVisible(true);
    }
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("gridScrollArea");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    root_->addWidget(scroll, 1);
    scroll->setVisible(true);
    auto* body = new QWidget;
    scroll->setWidget(body);
    body->setVisible(true);
    auto* content = new QVBoxLayout(body);
    content->setContentsMargins(0, 0, 0, 0);
    content->setSpacing(14);
    // card() creates panel(this) under page first; adding into scroll area body reparents and Qt hides it,
    // must show explicitly so detail page top resource card (with in-place star button) is truly visible
    if (auto* item_card = card(item, true)) {
        content->addWidget(item_card);
        item_card->setVisible(true);
    }
    auto* box = panel(body);
    content->addWidget(box->parentWidget());
    box->addWidget(ui::label(tr("资源介绍"), this, "workspaceStrong"));
    auto* description = ui::label(field(item, "description"), this);
    description->setWordWrap(true);
    box->addWidget(description);
    // Tags as muted chips, prototype catalog.js tag row.
    if (!field(item, "tags").isEmpty()) {
        auto* tag_row = new QHBoxLayout;
        box->addLayout(tag_row);
        const auto tags = field(item, "tags").split(
            QStringLiteral(","), Qt::SkipEmptyParts);
        for (const QString& tag : tags) {
            auto* chip = ui::label(tag.trimmed(), this, "nodeTag");
            chip->setProperty("tagRole", QStringLiteral("cap-muted"));
            tag_row->addWidget(chip);
        }
        tag_row->addStretch();
    }
    // Actions: own entries can be edited in place, others get a star toggle;
    // a filled URL offers the primary download action.
    const bool own_item = field(item, "author").isEmpty();
    auto* actions = new QHBoxLayout;
    box->addLayout(actions);
    if (own_item) {
        action(actions, tr("编辑发布"), [this, item] { edit(item); }, "primaryButton");
    } else {
        const bool starred = values(scope_ + "stars").contains(field(item, "id"));
        action(actions, starred ? tr("取消收藏") : tr("收藏"),
               [this, item] {
                   toggle(scope_ + "stars", field(item, "id"));
                   refresh_counts();
                   render();
               });
    }
    if (!field(item, "url").isEmpty()) {
        action(actions, tr("新建下载"),
               [this, item] { emit download_requested(field(item, "url")); }, "primaryButton");
    }
    auto* line = new QHBoxLayout;
    box->addLayout(line);
    if (!field(item, "id").isEmpty())
        action(line, tr("作者主页"), [this, item] { open("profile", field(item, "author")); });
    line->addStretch();

    // File & source card: file name with a readable size, or the URL source.
    auto* source_box = panel(body);
    content->addWidget(source_box->parentWidget());
    source_box->addWidget(ui::label(tr("文件与来源"), this, "workspaceStrong"));
    if (!field(item, "path").isEmpty()) {
        const QFileInfo info(field(item, "path"));
        const QString size_text = info.exists() ? falcon::desktop::fmt::bytes(static_cast<std::uint64_t>(qMax<qint64>(0, info.size())))
                                                : tr("本地未找到该文件");
        auto* file_line = ui::label(
            tr("%1 · %2").arg(info.fileName(), size_text), this);
        file_line->setObjectName("shareFileLine");
        source_box->addWidget(file_line);
    }
    if (!field(item, "url").isEmpty()) {
        auto* source_line = ui::label(tr("来源链接：%1").arg(field(item, "url")), this);
        source_line->setObjectName("shareSourceLine");
        source_box->addWidget(source_line);
    }

    // Other published public resources from the same author.
    auto* others_box = panel(body);
    content->addWidget(others_box->parentWidget());
    others_box->addWidget(ui::label(tr("发布者的其他资源"), this, "workspaceStrong"));
    int others = 0;
    for (const auto& v : QSettings().value(scope_ + "items").toList()) {
        const auto other = v.toMap();
        if (field(other, "author") != field(item, "author")) continue;
        if (field(other, "id") == field(item, "id")) continue;
        if (field(other, "state") != QLatin1String("published")) continue;
        if (!other.value("listed").toBool()) continue;
        if (++others > 6) break;
        auto* other_row = ui::label(field(other, "title"), this);
        other_row->setObjectName("shareOtherResource");
        others_box->addWidget(other_row);
    }
    if (others == 0) {
        others_box->addWidget(ui::label(tr("暂无其他资源"), this, "workspaceMeta"));
    }
    content->addStretch();
    emit route_changed("resource");
}

void LibraryPage::set_visitor_mode(int mode)
{
    visitor_ = qBound(0, mode, 2);
    if (!route_.isEmpty()) open(route_, author_, section_);
}

void LibraryPage::set_confirm_withdraw_for_test(std::function<bool(const QString& prompt)> handler)
{
    confirm_withdraw_handler_ = std::move(handler);
}

bool LibraryPage::confirm_withdraw(const QString& prompt)
{
    if (confirm_withdraw_handler_) return confirm_withdraw_handler_(prompt);
    return QMessageBox::warning(this, tr("确认撤销分享"), prompt,
                                QMessageBox::Yes | QMessageBox::No,
                                QMessageBox::No) == QMessageBox::Yes;
}

void LibraryPage::publish(const QString& path)
{
    edit({{"path", path}, {"title", QFileInfo(path).fileName()}});
}

void LibraryPage::save_record(const Item& record)
{
    QSettings settings;
    auto rows = settings.value(scope_ + "items").toList();
    rows.removeIf([&](const QVariant& v) { return v.toMap().value("id") == record.value("id"); });
    rows.prepend(record);
    settings.setValue(scope_ + "items", rows);
}

void LibraryPage::edit(Item record)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("发布资源 · 本地预览"));
    dialog.setMinimumWidth(480);
    auto* form = new QFormLayout(&dialog);
    auto* title = new QLineEdit(field(record, "title"));
    auto* path = new QLineEdit(field(record, "path"));
    path->setReadOnly(true);
    auto* file = new QHBoxLayout;
    file->addWidget(path);
    action(file, tr("选择文件"), [&] {
        const auto picked = QFileDialog::getOpenFileName(&dialog);
        if (picked.isEmpty()) return;
        path->setText(picked);
        if (title->text().isEmpty()) title->setText(QFileInfo(picked).fileName());
    });
    form->addRow(tr("本地文件"), file);
    auto* url = new QLineEdit(field(record, "url"));
    url->setPlaceholderText(tr("可选，填写公开下载链接"));
    form->addRow(tr("资源链接"), url);
    form->addRow(tr("标题"), title);
    auto* description = new QPlainTextEdit(field(record, "description"));
    description->setMaximumHeight(100);
    form->addRow(tr("资源介绍"), description);
    auto* tags = new QLineEdit(field(record, "tags"));
    form->addRow(tr("标签"), tags);
    auto* category = new QComboBox;
    category->addItems(categories());
    const QString record_category = field(record, "category");
    // Records written before the category set changed (e.g. 影音) keep their
    // value instead of silently snapping to the first entry.
    if (!record_category.isEmpty() && category->findText(record_category) < 0)
        category->addItem(record_category);
    category->setCurrentText(record_category);
    form->addRow(tr("分类"), category);
    auto* group = new QComboBox;
    group->addItem(tr("不加入合集"));
    group->addItems(values(scope_ + "groups"));
    group->setCurrentText(field(record, "group"));
    form->addRow(tr("资源合集"), group);
    auto* listed = new QCheckBox(tr("在本机公开目录和个人主页中展示"));
    listed->setChecked(record.value("listed").toBool());
    form->addRow(listed);

    // UIP-056: visibility scope (default private) and expiry date (default permanent)
    auto* scope_combo = new QComboBox(&dialog);
    scope_combo->setObjectName(QStringLiteral("editScopeCombo"));
    scope_combo->addItem(tr("仅自己"), QStringLiteral("private"));
    scope_combo->addItem(tr("公开"), QStringLiteral("public"));
    scope_combo->addItem(tr("仅链接"), QStringLiteral("link"));
    const QString initial_scope = field(record, "scope").isEmpty()
        ? (record.value("listed").toBool() ? QStringLiteral("public") : QStringLiteral("private"))
        : field(record, "scope");
    {
        int idx = scope_combo->findData(initial_scope);
        // new record (no scope and no listed) defaults to private
        if (!record.contains(QStringLiteral("scope")) && !record.contains(QStringLiteral("listed"))) {
            idx = scope_combo->findData(QStringLiteral("private"));
        }
        scope_combo->setCurrentIndex(qMax(0, idx));
    }
    form->addRow(tr("可见范围"), scope_combo);

    auto* until_row = new QHBoxLayout;
    auto* permanent = new QCheckBox(tr("永久"), &dialog);
    permanent->setObjectName(QStringLiteral("editUntilPermanent"));
    permanent->setChecked(field(record, "until").isEmpty());
    auto* until_date = new QDateEdit(&dialog);
    until_date->setObjectName(QStringLiteral("editUntilDate"));
    until_date->setCalendarPopup(true);
    until_date->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    const QDate initial_date = field(record, "until").isEmpty()
        ? QDate::currentDate().addDays(7)
        : QDate::fromString(field(record, "until"), Qt::ISODate);
    until_date->setDate(initial_date.isValid() ? initial_date : QDate::currentDate().addDays(7));
    until_date->setMinimumDate(QDate::currentDate());
    until_date->setEnabled(!permanent->isChecked());
    until_row->addWidget(permanent);
    until_row->addWidget(until_date, 1);
    form->addRow(tr("有效期至"), until_row);

    const auto sync_scope_listed = [listed, scope_combo]() {
        const QString s = scope_combo->currentData().toString();
        if (s == QLatin1String("private") || s == QLatin1String("link")) {
            listed->setChecked(false);
            listed->setEnabled(false);
        } else {
            listed->setEnabled(true);
        }
    };
    QObject::connect(scope_combo, &QComboBox::currentIndexChanged, &dialog,
                     [sync_scope_listed](int) { sync_scope_listed(); });
    sync_scope_listed();
    QObject::connect(permanent, &QCheckBox::toggled, &dialog, [until_date](bool on) {
        until_date->setEnabled(!on);
    });
    form->addRow(ui::label(tr("仅保存到本机，不会上传文件或创建联网分享链接。"), &dialog, "workspaceMeta"));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto* draft = buttons->addButton(tr("保存草稿"), QDialogButtonBox::ActionRole);
    auto* publish = buttons->addButton(tr("发布预览"), QDialogButtonBox::AcceptRole);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(draft, &QPushButton::clicked, &dialog, [&dialog] { dialog.done(2); });
    const auto validate = [=] {
        draft->setEnabled(!title->text().trimmed().isEmpty());
        const QUrl link(url->text().trimmed());
        publish->setEnabled(draft->isEnabled() && (link.isEmpty() ? !path->text().isEmpty() :
            link.isValid() && !link.host().isEmpty() && link.userInfo().isEmpty() &&
            (link.scheme() == "http" || link.scheme() == "https")));
    };
    for (auto* input : {title, path, url}) connect(input, &QLineEdit::textChanged, &dialog, validate);
    validate();
    form->addRow(buttons);
    const auto scope = scope_;
    const int result = dialog.exec();
    if (!result || scope_ != scope) return;
    if (!record.contains("id")) record["id"] = QUuid::createUuid().toString();
    record["title"] = title->text().trimmed();
    record["name"] = name_.isEmpty() ? tr("Falcon 用户") : name_;
    record["description"] = description->toPlainText();
    record["category"] = category->currentText();
    record["tags"] = tags->text();
    record["group"] = group->currentIndex() ? group->currentText() : QString();
    record["path"] = path->text();
    record["url"] = url->text().trimmed();
    record["date"] = QDate::currentDate().toString(Qt::ISODate);
    record["scope"] = scope_combo->currentData().toString();
    record["until"] = permanent->isChecked() ? QString()
                                              : until_date->date().toString(Qt::ISODate);
    record["listed"] = (record["scope"].toString() == QLatin1String("public")
                        && listed->isChecked()) && result == 1;
    record["state"] = result == 1 ? "published" : "draft";
    save_record(record);
    const int next_tab = result != 1 ? 3
        : (record["scope"].toString() == QLatin1String("link") ? 1 : 0);
    open("share-management", {}, next_tab);
}

} // namespace falcon::desktop
