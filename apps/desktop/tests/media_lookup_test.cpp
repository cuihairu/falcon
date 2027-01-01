#include "services/media_lookup.hpp"
#include "services/media_catalog.hpp"
#include "dialogs/media_details_dialog.hpp"
#include "dialogs/media_settings_dialog.hpp"
#include <QCheckBox>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTabWidget>
#include <QTimer>

#include <gtest/gtest.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>

#include <algorithm>
#include <cstring>

namespace falcon::desktop::media {
namespace {
class FakeReply final : public QNetworkReply {
public:
    FakeReply(const QNetworkRequest& request, QObject* parent) : QNetworkReply(parent)
    {
        setRequest(request);
        setUrl(request.url());
        open(QIODevice::ReadOnly);
    }
    void abort() override
    {
        aborted = true;
        setError(OperationCanceledError, "aborted");
        setFinished(true);
        emit finished();
    }
    void deliver(QByteArray body, int status = 200)
    {
        body_ = std::move(body);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
        if (status == 429) setRawHeader("Retry-After", "60");
        if (status == 302)
            setAttribute(QNetworkRequest::RedirectionTargetAttribute, QUrl("https://untrusted.invalid"));
        emit readyRead();
        setFinished(true);
        emit finished();
    }
    qint64 bytesAvailable() const override { return body_.size() + QIODevice::bytesAvailable(); }
    bool aborted = false;
protected:
    qint64 readData(char* data, qint64 maximum) override
    {
        const auto size = std::min<qint64>(maximum, body_.size());
        if (!size) return -1;
        std::memcpy(data, body_.constData(), static_cast<std::size_t>(size));
        body_.remove(0, size);
        return size;
    }
private:
    QByteArray body_;
};

class FakeNetwork final : public QNetworkAccessManager {
public:
    QList<QNetworkRequest> requests;
    FakeReply* pending = nullptr;
protected:
    QNetworkReply* createRequest(Operation op, const QNetworkRequest& request, QIODevice*) override
    {
        EXPECT_EQ(op, QNetworkAccessManager::GetOperation);
        requests.append(request);
        pending = new FakeReply(request, this);
        return pending;
    }
};

QByteArray result(const QString& title = "Film", const QString& poster = "/abc.jpg", bool multiple = false)
{
    QJsonArray rows;
    for (int id = 1; id <= (multiple ? 2 : 1); ++id)
        rows.append(QJsonObject{{"title", title}, {"id", id}, {"overview", "Summary"},
                                {"release_date", "2025-02-14"}, {"poster_path", poster}});
    return QJsonDocument(QJsonObject{{"results", rows}, {"total_results", int(rows.size())}}).toJson();
}

bool spin_until(const std::function<bool()>& predicate)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < 4500) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    return predicate();
}

class MediaLookupTest : public ::testing::Test {
protected:
    QTemporaryDir root;
    FakeNetwork transport;
    std::unique_ptr<Catalog> catalog;
    Lookup* service = nullptr;
    QByteArray vault;
    int key_ops = 0;
    QString movies;
    QString home;
    QString video;
    QString private_video;
    Permissions policy;
    Entry file;
    Entry personal;

    QString touch(const QString& path)
    {
        QFile out(path);
        EXPECT_TRUE(out.open(QIODevice::WriteOnly));
        return path;
    }

    void SetUp() override
    {
        QSettings().remove("library");
        ASSERT_TRUE(root.isValid());
        movies = root.filePath("personal-directory");
        home = movies + "/family";
        ASSERT_TRUE(QDir().mkpath(home));
        video = touch(movies + "/Film.2025.1080p.mkv");
        private_video = touch(home + "/Never.Send.2025.mkv");
        catalog = std::make_unique<Catalog>(nullptr, root.filePath("library"), &transport,
                             [this](SecretAction action, const QByteArray& token, SecretResult done) {
            ++key_ops;
            if (action == SecretAction::Write) vault = token;
            if (action == SecretAction::Erase) vault.clear();
            done(true, vault);
        });
        service = catalog->lookup();
        catalog->set_roots({movies, home});
        catalog->set_completed({private_video});
        ASSERT_TRUE(spin_until([&] { return !catalog->busy(); }));
        ASSERT_NE(catalog->find(video), nullptr);
        ASSERT_NE(catalog->find(private_video), nullptr);
        file = *catalog->find(video);
        personal = *catalog->find(private_video);
        policy.enabled = true;
        policy.libraries.insert(path_key(movies));
        policy.libraries.insert(":downloads");
    }

    void TearDown() override
    {
        catalog.reset();
        QSettings().remove("library");
    }
};

TEST_F(MediaLookupTest, OptInIsPerLibraryAndRevocationInvalidatesPendingReply)
{
    EXPECT_EQ(key_ops, 0);
    EXPECT_FALSE(service->search(file, "Film", 2025, false));
    service->configure(policy);
    EXPECT_FALSE(service->ready());
    EXPECT_FALSE(service->search(file, "Film", 2025, false));
    service->configure(policy, "secret.test.value");
    EXPECT_TRUE(service->ready());
    EXPECT_FALSE(service->search(personal, "Never Send", 2025, false));
    EXPECT_FALSE(service->search(file, video, 2025, false));
    EXPECT_FALSE(service->search(file, "https://unexpected.invalid", 2025, false));
    EXPECT_TRUE(transport.requests.isEmpty());
    ASSERT_TRUE(service->search(file, "Film", 2025, false));
    ASSERT_EQ(transport.requests.size(), 1);
    const auto request = transport.requests.first();
    EXPECT_EQ(request.url().host(), "api.themoviedb.org");
    EXPECT_EQ(request.url().scheme(), "https");
    EXPECT_EQ(request.rawHeader("Authorization"), "Bearer secret.test.value");
    EXPECT_EQ(QUrlQuery(request.url()).queryItemValue("query"), "Film");
    EXPECT_FALSE(request.url().toString().contains("personal-directory"));
    EXPECT_FALSE(request.url().toString().contains("secret"));
    EXPECT_FALSE(request.url().toString().contains("mkv"));
    EXPECT_EQ(request.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt(),
              QNetworkRequest::ManualRedirectPolicy);
    const auto settings = QSettings().allKeys();
    for (const auto& key : settings)
        EXPECT_FALSE(QSettings().value(key).toString().contains("secret.test.value"));
    auto* pending = transport.pending;
    service->configure({});
    EXPECT_TRUE(pending->aborted);
    pending->deliver(result());
    EXPECT_TRUE(service->candidates().isEmpty());
    EXPECT_FALSE(service->choose(file, 0));
    EXPECT_FALSE(catalog->find(video)->identified);
    EXPECT_TRUE(QSettings().value("library/approvedRoots").toStringList().isEmpty());
    service->forget();
    EXPECT_TRUE(vault.isEmpty());
}

TEST_F(MediaLookupTest, RequiresExplicitChoiceAndNeverSendsBearerToImageHost)
{
    policy.images = true;
    service->configure(policy, "token");
    EXPECT_EQ(Lookup::suggestion(file), "Film");
    EXPECT_EQ(Lookup::release_year(file).value_or(-1), 2025);
    ASSERT_TRUE(service->search(file, "Film", 2025, false));
    transport.pending->deliver(result("Film", "/abc.jpg", true));
    ASSERT_EQ(service->candidates().size(), 2);
    EXPECT_FALSE(catalog->find(video)->identified);
    ASSERT_TRUE(service->choose(file, 1));
    ASSERT_EQ(transport.requests.size(), 2);
    EXPECT_EQ(transport.requests.last().url().host(), "image.tmdb.org");
    EXPECT_FALSE(transport.requests.last().hasRawHeader("Authorization"));
    QImage image(40, 60, QImage::Format_RGB32);
    image.fill(Qt::green);
    QBuffer encoded;
    ASSERT_TRUE(encoded.open(QIODevice::WriteOnly));
    ASSERT_TRUE(image.save(&encoded, "PNG"));
    transport.pending->deliver(encoded.data());
    ASSERT_TRUE(spin_until([&] { return !catalog->busy(); }));
    const auto updated = *catalog->find(video);
    EXPECT_EQ(updated.match.id, "2");
    EXPECT_TRUE(updated.match.manual);
    EXPECT_EQ(updated.info.plot, "Summary");
    EXPECT_EQ(load_poster(catalog->storage(), updated.poster_key).size(), image.size());
    auto fields = updated.edits;
    fields.locked = true;
    ASSERT_TRUE(catalog->edit(updated, fields));
    ASSERT_TRUE(spin_until([&] { return !catalog->busy(); }));
    EXPECT_FALSE(service->search(updated, "Film", 2025, false));
    EXPECT_EQ(transport.requests.size(), 2);
}

TEST_F(MediaLookupTest, RedirectLargeReplyAndRateLimitDoNotCreateEntries)
{
    service->configure(policy, "token");
    ASSERT_TRUE(service->search(file, "Film", 2025, false));
    transport.pending->deliver("redirect", 302);
    EXPECT_TRUE(service->candidates().isEmpty());
    EXPECT_EQ(transport.requests.size(), 1);
    ASSERT_TRUE(service->search(file, "Film", 2025, false));
    transport.pending->deliver(QByteArray(1024 * 1024 + 1, 'x'));
    EXPECT_TRUE(service->candidates().isEmpty());
    ASSERT_TRUE(service->search(file, "Film", 2025, false));
    transport.pending->deliver("slow down", 429);
    EXPECT_FALSE(service->search(file, "Film", 2025, false));
    EXPECT_EQ(transport.requests.size(), 3);
    EXPECT_FALSE(catalog->find(video)->identified);
}

TEST_F(MediaLookupTest, MaliciousImageLocationAndDisabledArtworkNeverFetch)
{
    policy.images = true;
    service->configure(policy, "token");
    ASSERT_TRUE(service->search(file, "A + B", 0, false));
    transport.pending->deliver(result("Film", "https://other.invalid/private.jpg"));
    ASSERT_TRUE(service->choose(file, 0));
    EXPECT_EQ(transport.requests.size(), 1);
    ASSERT_TRUE(spin_until([&] { return !catalog->busy(); }));
    policy.images = false;
    service->configure(policy);
    const auto current = *catalog->find(video);
    ASSERT_TRUE(service->search(current, "Film", 2025, false));
    transport.pending->deliver(result());
    ASSERT_TRUE(service->choose(current, 0));
    EXPECT_EQ(transport.requests.size(), 2);
    ASSERT_TRUE(spin_until([&] { return !catalog->busy(); }));
    EXPECT_TRUE(catalog->find(video)->poster_key.isEmpty());
}

TEST_F(MediaLookupTest, AutomaticMatchingOnlyAcceptsUniqueExactNewFiles)
{
    policy.automatic = true;
    service->configure(policy, "token");
    EXPECT_TRUE(transport.requests.isEmpty());
    const auto unknown = touch(movies + "/Two.2024.mkv");
    touch(home + "/Private.2024.mkv");
    touch(movies + "/MissingYear.mkv");
    catalog->rescan();
    ASSERT_TRUE(spin_until([&] { return transport.requests.size() == 1; }));
    EXPECT_EQ(QUrlQuery(transport.requests.first().url()).queryItemValue("query"), "Two");
    transport.pending->deliver(result("Two", "", true));
    EXPECT_FALSE(catalog->find(unknown)->identified);
    const auto exact = touch(movies + "/Correct.2025.mkv");
    catalog->rescan();
    ASSERT_TRUE(spin_until([&] { return transport.requests.size() == 2; }));
    EXPECT_EQ(QUrlQuery(transport.requests.last().url()).queryItemValue("query"), "Correct");
    transport.pending->deliver(result("Correct"));
    ASSERT_TRUE(spin_until([&] { return !catalog->busy(); }));
    ASSERT_NE(catalog->find(exact), nullptr);
    EXPECT_TRUE(catalog->find(exact)->identified);
    EXPECT_FALSE(catalog->find(exact)->match.manual);
    EXPECT_EQ(transport.requests.size(), 2);
    EXPECT_FALSE(catalog->find(unknown)->identified);
}

TEST_F(MediaLookupTest, ChangingLibraryOrRevokingImagePermissionDropsLateResult)
{
    policy.images = true;
    service->configure(policy, "token");
    ASSERT_TRUE(service->search(file, "Film", 2025, false));
    transport.pending->deliver(result());
    ASSERT_TRUE(service->choose(file, 0));
    auto* image = transport.pending;
    policy.images = false;
    service->configure(policy);
    EXPECT_TRUE(image->aborted);
    image->deliver("late");
    EXPECT_FALSE(catalog->find(video)->identified);
    ASSERT_TRUE(service->search(file, "Film", 2025, false));
    auto* pending = transport.pending;
    catalog->set_roots({home});
    EXPECT_TRUE(pending->aborted);
    EXPECT_FALSE(service->permissions().libraries.contains(path_key(movies)));
    ASSERT_TRUE(spin_until([&] { return !catalog->busy(); }));
    EXPECT_EQ(catalog->find(video), nullptr);
}

QPushButton* button(QWidget& window, const QString& name)
{
    for (auto* control : window.findChildren<QPushButton*>())
        if (control->text() == name) return control;
    return nullptr;
}

TEST_F(MediaLookupTest, SettingsUseKeychainAndRevokeImmediatelyOnSwitchOff)
{
    MediaSettingsDialog dialog(catalog.get());
    dialog.show();
    auto* tabs = dialog.findChild<QTabWidget*>("metadataTabs");
    auto* enabled = dialog.findChild<QCheckBox*>("mediaEnableOnline");
    auto* token = dialog.findChild<QLineEdit*>("mediaToken");
    auto* scopes = dialog.findChild<QListWidget*>("mediaScopes");
    auto* save = button(dialog, "保存");
    ASSERT_TRUE(tabs && enabled && token && scopes && save);
    tabs->setCurrentIndex(1);
    EXPECT_FALSE(enabled->isChecked());
    EXPECT_FALSE(scopes->isEnabled());
    EXPECT_EQ(token->echoMode(), QLineEdit::Password);
    enabled->setChecked(true);
    ASSERT_EQ(scopes->count(), 3);
    token->setText("fake-keychain-secret");
    for (int i = 0; i < scopes->count(); ++i) {
        auto* item = scopes->item(i);
        EXPECT_EQ(item->checkState(), Qt::Unchecked);
        if (item->data(Qt::UserRole).toString() == path_key(movies))
            item->setCheckState(Qt::Checked);
    }
    EXPECT_FALSE(service->ready());
    EXPECT_TRUE(transport.requests.isEmpty());
    save->click();
    ASSERT_EQ(vault, "fake-keychain-secret");
    EXPECT_TRUE(token->text().isEmpty());
    ASSERT_TRUE(service->search(file, "Film", 2025, false));
    EXPECT_FALSE(service->allowed(personal));

    MediaSettingsDialog reopen(catalog.get());
    auto* master = reopen.findChild<QCheckBox*>("mediaEnableOnline");
    ASSERT_TRUE(master);
    ASSERT_TRUE(master->isChecked());
    master->setChecked(false);
    EXPECT_TRUE(transport.pending->aborted);
    reopen.reject();
    EXPECT_FALSE(service->ready());
    EXPECT_TRUE(service->permissions().libraries.isEmpty());
    EXPECT_EQ(vault, "fake-keychain-secret");
}

TEST_F(MediaLookupTest, DetailsNeverAutoSubmitAndWriteOnlyChosenResult)
{
    service->configure(policy, "token");
    MediaDetailsDialog details({file}, catalog.get());
    details.show();
    auto* match = button(details, "在线匹配");
    ASSERT_TRUE(match && match->isEnabled());
    QTimer::singleShot(0, &details, [&] {
        auto* picker = details.findChild<QDialog*>("mediaMatcher");
        if (!picker) {
            ADD_FAILURE();
            return;
        }
        auto* submit = button(*picker, "搜索");
        auto* list = picker->findChild<QListWidget*>("mediaVersions");
        auto* select = button(*picker, "使用所选资料");
        auto* keyword = picker->findChild<QLineEdit*>("metadataKeyword");
        if (!submit || !list || !select || !keyword) {
            ADD_FAILURE();
            picker->reject();
            return;
        }
        EXPECT_EQ(keyword->text(), "Film");
        EXPECT_TRUE(transport.requests.isEmpty());
        submit->click();
        if (!transport.pending) {
            ADD_FAILURE();
            picker->reject();
            return;
        }
        transport.pending->deliver(result("Film", "/test.png", true));
        EXPECT_FALSE(select->isEnabled());
        EXPECT_EQ(list->count(), 2);
        list->setCurrentRow(1);
        EXPECT_TRUE(select->isEnabled());
        select->click();
        if (picker->isVisible()) picker->reject();
    });
    match->click();
    ASSERT_TRUE(spin_until([&] { return !catalog->busy(); }));
    ASSERT_NE(catalog->find(video), nullptr);
    EXPECT_EQ(catalog->find(video)->match.id, "2");
    EXPECT_EQ(transport.requests.size(), 1);
}

} // namespace
} // namespace falcon::desktop::media
