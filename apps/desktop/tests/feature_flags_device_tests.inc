namespace {
void flush_deferred_delete()
{
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

bool any_label_text(const QWidget* root, const QString& text)
{
    flush_deferred_delete();
    for (const auto* l : root->findChildren<QLabel*>()) {
        if (l->text() == text || l->accessibleName() == text) return true;
    }
    return false;
}

int device_row_count(const QWidget* root)
{
    flush_deferred_delete();
    return root->findChildren<QPushButton*>(QStringLiteral("deviceRow")).size();
}
}

TEST(PairedDeviceLedger, SetPairedDevicesDrivesAllFourPagesAndEmptyStates)
{
    falcon::desktop::PairedDevice a;
    a.id = QStringLiteral("stub-pd-a");
    a.name = QStringLiteral("StubLedgerAlpha");
    a.platform = QStringLiteral("linux");
    a.online = true;
    falcon::desktop::PairedDevice b = a;
    b.id = QStringLiteral("stub-pd-b");
    b.name = QStringLiteral("StubLedgerBeta");

    {
        falcon::desktop::proto::CrossDevicePage page;
        page.set_paired_devices({a, b});
        EXPECT_TRUE(any_label_text(&page, a.name));
        EXPECT_TRUE(any_label_text(&page, b.name));
        page.set_paired_devices({});
        EXPECT_FALSE(any_label_text(&page, a.name));
        EXPECT_FALSE(any_label_text(&page, b.name));
    }
    {
        falcon::desktop::proto::AirdropPage page;
        page.set_paired_devices({a, b});
        EXPECT_EQ(device_row_count(&page), 2);
        page.select_device(a.id);
        EXPECT_EQ(page.selected_device_id(), a.id);
        page.set_paired_devices({});
        EXPECT_EQ(device_row_count(&page), 0);
    }
    {
        falcon::desktop::NearbyPage page;
        page.set_paired_devices({a, b});
        EXPECT_TRUE(any_label_text(&page, a.name));
        EXPECT_TRUE(any_label_text(&page, b.name));
        page.set_paired_devices({});
        EXPECT_FALSE(any_label_text(&page, a.name));
        EXPECT_FALSE(any_label_text(&page, b.name));
    }
    {
        falcon::desktop::proto::NasWebPage page;
        page.set_paired_devices({a, b});
        EXPECT_TRUE(any_label_text(&page, QStringLiteral("2")));
        page.set_paired_devices({});
        EXPECT_TRUE(any_label_text(&page, QStringLiteral("0")));
    }
}

TEST(PairedDeviceLedger, MainWindowPushesSnapshotAndFallsBackToLocalStoreOffDaemon)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("local-fallback-pd"));
    falcon::desktop::PairedDevice loc;
    loc.id = QStringLiteral("local-fallback-pd");
    loc.name = QStringLiteral("LocalFallbackDevice");
    loc.platform = QStringLiteral("windows");
    falcon::desktop::LocalStore::instance().add_paired_device(loc);

    falcon::desktop::PairedDevice d1;
    d1.id = QStringLiteral("mw-stub-1");
    d1.name = QStringLiteral("MwStubDeviceOne");
    d1.platform = QStringLiteral("macOS");
    falcon::desktop::PairedDevice d2 = d1;
    d2.id = QStringLiteral("mw-stub-2");
    d2.name = QStringLiteral("MwStubDeviceTwo");

    QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* cross = window.findChild<falcon::desktop::proto::CrossDevicePage*>();
        auto* air = window.findChild<falcon::desktop::proto::AirdropPage*>();
        auto* near = window.findChild<falcon::desktop::NearbyPage*>();
        auto* nas = window.findChild<falcon::desktop::proto::NasWebPage*>();
        ASSERT_NE(cross, nullptr);
        ASSERT_NE(air, nullptr);
        ASSERT_NE(near, nullptr);
        ASSERT_NE(nas, nullptr);
        EXPECT_TRUE(any_label_text(cross, loc.name)) << "off daemon fallback reads LocalStore";

        window.apply_paired_devices_snapshot({d1, d2});
        EXPECT_TRUE(any_label_text(cross, d1.name));
        EXPECT_TRUE(any_label_text(cross, d2.name));
        EXPECT_EQ(device_row_count(air), 2);
        EXPECT_TRUE(any_label_text(near, d1.name));
        EXPECT_TRUE(any_label_text(nas, QStringLiteral("2")));

        window.apply_paired_devices_snapshot({});
        EXPECT_FALSE(any_label_text(cross, d1.name));
        EXPECT_EQ(device_row_count(air), 0);
        EXPECT_FALSE(any_label_text(near, d1.name));
        EXPECT_TRUE(any_label_text(nas, QStringLiteral("0")));

        ::MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("local-fallback-pd"));
}

namespace {
class PairRpcStub108c final : public QTcpServer {
public:
    QStringList removed_ids;
    int status_calls = 0;
    bool saw_connection_status_after_remove = false;

    bool start() {
        connect(this, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket* s = nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                connect(s, &QTcpSocket::readyRead, s, [this, s, buf]() {
                    if (s->property("handled").toBool()) return;
                    buf->append(s->readAll());
                    const int hdr = buf->indexOf("\r\n\r\n");
                    if (hdr < 0) return;
                    int clen = 0;
                    for (const QByteArray& line : buf->left(hdr).split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            clen = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (buf->size() < hdr + 4 + clen) return;
                    s->setProperty("handled", true);
                    const QByteArray body = buf->mid(hdr + 4, clen);
                    const auto req = nlohmann::json::parse(
                        body.constData(), body.constData() + body.size(), nullptr, false);
                    const std::string method = (req.is_object() && req.value("method", std::string()).size())
                        ? req.value("method", std::string()) : std::string();
                    const nlohmann::json id = req.is_object() && req.contains("id") ? req["id"] : nlohmann::json(1);
                    nlohmann::json result = nlohmann::json::object();
                    if (method == "falcon.pairRemoveDevice") {
                        if (req.contains("params") && req["params"].is_array() && !req["params"].empty()) {
                            removed_ids.append(QString::fromStdString(req["params"][0].get<std::string>()));
                        }
                        result = {{"removed", true}, {"devices", nlohmann::json::array()}};
                    } else if (method == "falcon.connectionStatus") {
                        ++status_calls;
                        if (!removed_ids.isEmpty()) saw_connection_status_after_remove = true;
                        result = {{"devices", nlohmann::json::array()}, {"summary", nlohmann::json::object()}};
                    }
                    const nlohmann::json resp = {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
                    const std::string out_body = resp.dump();
                    QByteArray http = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                        + QByteArray::number(static_cast<qulonglong>(out_body.size()))
                        + "\r\nConnection: close\r\n\r\n" + QByteArray(out_body.data(), static_cast<int>(out_body.size()));
                    s->write(http);
                    s->flush();
                    s->disconnectFromHost();
                });
            }
        });
        return listen(QHostAddress::LocalHost, 0);
    }
    int port() const { return serverPort(); }
};

QPushButton* find_remove_button(QWidget* root, const QString& id)
{
    flush_deferred_delete();
    for (auto* b : root->findChildren<QPushButton*>()) {
        if (b->property("falcon_item_id").toString() == id) return b;
    }
    return nullptr;
}
}

TEST(CrossDeviceRemoveLedger, SignalCarriesIdWithoutLocalDeleteWhenExternalHandlerEnabled)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-ext-1"));
    falcon::desktop::PairedDevice d;
    d.id = QStringLiteral("rem-ext-1");
    d.name = QStringLiteral("ExternalTarget");
    falcon::desktop::LocalStore::instance().add_paired_device(d);

    {
        falcon::desktop::proto::CrossDevicePage page;
        page.set_external_remove_handler(true);
        QString got_id;
        QObject::connect(&page, &falcon::desktop::proto::CrossDevicePage::remove_device_requested,
                         [&got_id](const QString& id) { got_id = id; });
        auto* btn = find_remove_button(&page, QStringLiteral("rem-ext-1"));
        ASSERT_NE(btn, nullptr);
        btn->click();
        EXPECT_EQ(got_id, QStringLiteral("rem-ext-1")) << "stub callback receives exact device id";
        bool still_local = false;
        for (const auto& pd : falcon::desktop::LocalStore::instance().paired_devices()) {
            if (pd.id == d.id) still_local = true;
        }
        EXPECT_TRUE(still_local) << "external handler active: page does not fake-delete LocalStore itself";
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-ext-1"));
}

TEST(CrossDeviceRemoveLedger, MainWindowNonDaemonDeletesLocalAndDaemonCallsPairRemoveThenRefetches)
{
    // Non-daemon path: MainWindow handles signal and removes from LocalStore.
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-local-1"));
    {
        falcon::desktop::PairedDevice d;
        d.id = QStringLiteral("rem-local-1");
        d.name = QStringLiteral("LocalOnlyDevice");
        falcon::desktop::LocalStore::instance().add_paired_device(d);
    }
    QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* settings = window.findChild<falcon::desktop::SettingsPage*>();
        ASSERT_NE(settings, nullptr);
        settings->set_daemon_mode_enabled(false);
        auto* cross = window.findChild<falcon::desktop::proto::CrossDevicePage*>();
        ASSERT_NE(cross, nullptr);
        cross->refresh();
        auto* btn = find_remove_button(cross, QStringLiteral("rem-local-1"));
        ASSERT_NE(btn, nullptr);
        btn->click();
        bool still_local = false;
        for (const auto& pd : falcon::desktop::LocalStore::instance().paired_devices()) {
            if (pd.id == QStringLiteral("rem-local-1")) still_local = true;
        }
        EXPECT_FALSE(still_local) << "non-daemon mode removes LocalStore record";
        ::MainWindowTestPeer::quit(window);
    }

    // Daemon path: stub JSON-RPC server records falcon.pairRemoveDevice id and serves empty ledger on refetch.
    PairRpcStub108c rpc;
    ASSERT_TRUE(rpc.start());
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-daemon-9"));
    {
        falcon::desktop::PairedDevice mirror;
        mirror.id = QStringLiteral("rem-daemon-9");
        mirror.name = QStringLiteral("DaemonTargetDevice");
        falcon::desktop::LocalStore::instance().add_paired_device(mirror);
    }
    QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), true);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* settings = window.findChild<falcon::desktop::SettingsPage*>();
        ASSERT_NE(settings, nullptr);
        settings->set_daemon_mode_enabled(true);
        settings->set_daemon_rpc_url(QStringLiteral("http://127.0.0.1:%1/jsonrpc").arg(rpc.port()));

        falcon::desktop::PairedDevice pd;
        pd.id = QStringLiteral("rem-daemon-9");
        pd.name = QStringLiteral("DaemonTargetDevice");
        window.apply_paired_devices_snapshot({pd});

        auto* cross = window.findChild<falcon::desktop::proto::CrossDevicePage*>();
        ASSERT_NE(cross, nullptr);
        auto* btn = find_remove_button(cross, QStringLiteral("rem-daemon-9"));
        ASSERT_NE(btn, nullptr);
        btn->click();

        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 8000 &&
               !(rpc.removed_ids.contains(QStringLiteral("rem-daemon-9"))
                 && rpc.saw_connection_status_after_remove
                 && find_remove_button(cross, QStringLiteral("rem-daemon-9")) == nullptr)) {
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        flush_deferred_delete();
        EXPECT_TRUE(rpc.removed_ids.contains(QStringLiteral("rem-daemon-9")))
            << "daemon mode called falcon.pairRemoveDevice with exact device id";
        EXPECT_TRUE(rpc.saw_connection_status_after_remove)
            << "after pairRemoveDevice, ledger is re-fetched via connectionStatus";
        bool still_mirror = false;
        for (const auto& p : falcon::desktop::LocalStore::instance().paired_devices()) {
            if (p.id == QStringLiteral("rem-daemon-9")) still_mirror = true;
        }
        EXPECT_FALSE(still_mirror) << "local mirror removed after daemon pairRemoveDevice success";
        EXPECT_EQ(find_remove_button(cross, QStringLiteral("rem-daemon-9")), nullptr)
            << "re-pulled empty daemon ledger updates page cards";

        settings->set_daemon_mode_enabled(false);
        QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);
        ::MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-daemon-9"));
}


namespace {
void send_enter(QWidget* w)
{
    QEnterEvent ev(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
    QApplication::sendEvent(w, &ev);
}
void send_leave(QWidget* w)
{
    QEvent ev(QEvent::Leave);
    QApplication::sendEvent(w, &ev);
}
}

TEST(ToastHostStack, MaxThreeFifoQueueAndBodyClickDoesNotCloseAndCloseButtonCloses)
{
    falcon::desktop::ToastHost host(nullptr);
    host.resize(600, 600);
    host.show();
    host.set_timeout_ms_for_test(60000);

    host.show_toast(QStringLiteral("t1"), QStringLiteral("m1"));
    host.show_toast(QStringLiteral("t2"), QStringLiteral("m2"));
    host.show_toast(QStringLiteral("t3"), QStringLiteral("m3"));
    host.show_toast(QStringLiteral("t4"), QStringLiteral("m4"));
    ASSERT_EQ(host.card_count(), 3) << "Queue is capped at 3 cards";
    // Oldest t1 evicted, newest t4 present
    QWidget* first = host.card_at(0);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->findChild<QLabel*>(QStringLiteral("toastTitleLabel"))->text(), QStringLiteral("t2"));
    EXPECT_EQ(host.card_at(2)->findChild<QLabel*>(QStringLiteral("toastTitleLabel"))->text(), QStringLiteral("t4"));

    // Clicking card body (label area) must NOT close the card
    QLabel* body_label = first->findChild<QLabel*>(QStringLiteral("toastMessageLabel"));
    ASSERT_NE(body_label, nullptr);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(2, 2), QPointF(2, 2), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(body_label, &press);
    EXPECT_EQ(host.card_count(), 3) << "Body click must not close toast card";

    // Clicking x button closes just that card
    auto* close_btn = first->findChild<QPushButton*>(QStringLiteral("toastCloseButton"));
    ASSERT_NE(close_btn, nullptr);
    close_btn->click();
    EXPECT_EQ(host.card_count(), 2);
}

TEST(ToastHostStack, HoverPausesAndLeaveResumesCountdown)
{
    falcon::desktop::ToastHost host(nullptr);
    host.resize(600, 600);
    host.show();
    host.set_timeout_ms_for_test(600);  // 600ms lifetime for fast deterministic test

    host.show_toast(QStringLiteral("hover-me"), QStringLiteral("body"));
    ASSERT_EQ(host.card_count(), 1);
    QWidget* card = host.card_at(0);
    ASSERT_NE(card, nullptr);

    // Enter hover before timeout, hold well past original timeout
    send_enter(card);
    QEventLoop loop;
    QTimer::singleShot(900, &loop, &QEventLoop::quit);
    loop.exec();
    EXPECT_EQ(host.card_count(), 1) << "Card must stay visible while hovered past timeout";

    // Leave resumes remaining time -> closes shortly afterwards
    send_leave(card);
    QEventLoop loop2;
    QTimer::singleShot(700, &loop2, &QEventLoop::quit);
    loop2.exec();
    EXPECT_EQ(host.card_count(), 0) << "After leave, remaining timer resumes and expires card";
}

TEST(ToastHostStack, UsesThemeCardTokensAndRepositionsBottomRight)
{
    falcon::desktop::ToastHost host(nullptr);
    host.resize(700, 500);
    falcon::desktop::ThemeTokens custom = falcon::desktop::tokens_for(falcon::desktop::ThemeFamily::Warm, falcon::desktop::ThemeType::Dark);
    custom.card = QColor(0x12, 0x34, 0x56);
    custom.card_border = QColor(0x65, 0x43, 0x21);
    host.set_theme_tokens(custom);
    host.show_toast(QStringLiteral("style"), QStringLiteral("body"));
    ASSERT_EQ(host.card_count(), 1);
    QWidget* card = host.card_at(0);
    EXPECT_TRUE(card->styleSheet().contains(QStringLiteral("#123456")) || card->styleSheet().contains(QStringLiteral("rgba(82, 52, 86")));
    ASSERT_NE(card->findChild<QLabel*>(QStringLiteral("toastIconPlate")), nullptr);
    EXPECT_EQ(card->findChild<QLabel*>(QStringLiteral("toastIconPlate"))->size(), QSize(22, 22));
    ASSERT_NE(card->findChild<QProgressBar*>(QStringLiteral("toastCountdownBar")), nullptr);
    EXPECT_EQ(card->findChild<QProgressBar*>(QStringLiteral("toastCountdownBar"))->height(), 2);
    // Positioned near parent bottom-right (host itself is parent-less window here; check reposition math with real parent)
    QWidget parent;
    parent.resize(900, 700);
    falcon::desktop::ToastHost child_host(&parent);
    child_host.show_toast(QStringLiteral("dock"), QStringLiteral("bottom-right"));
    child_host.reposition();
    EXPECT_EQ(child_host.x(), parent.width() - child_host.width() - 24);
    EXPECT_EQ(child_host.y(), parent.height() - child_host.height() - 24);
}

TEST(ToastHostActions, ActionButtonRunsCallbackAndClosesOnlyItsCard)
{
    falcon::desktop::ToastHost host(nullptr);
    host.resize(700, 600);
    host.show();
    host.set_timeout_ms_for_test(60000);

    int ran = 0;
    host.show_toast(QStringLiteral("keep"), QStringLiteral("body"));
    host.show_toast(QStringLiteral("act"), QStringLiteral("body2"), false,
                    {falcon::desktop::ToastAction{QStringLiteral("Run"), [&ran]() { ++ran; }}});
    ASSERT_EQ(host.card_count(), 2);
    auto* btn = host.card_at(1)->findChild<QPushButton*>(QStringLiteral("toastActionButton"));
    ASSERT_NE(btn, nullptr);
    EXPECT_EQ(btn->text(), QStringLiteral("Run"));
    btn->click();
    EXPECT_EQ(ran, 1);
    EXPECT_EQ(host.card_count(), 1);
    EXPECT_EQ(host.card_at(0)->findChild<QLabel*>(QStringLiteral("toastTitleLabel"))->text(), QStringLiteral("keep"));
}

TEST(ToastHostStack, StackedActionCardsReflowToContentHeight)
{
    QWidget parent;
    parent.resize(1120, 720);
    parent.show();
    falcon::desktop::ToastHost host(&parent);
    host.set_timeout_ms_for_test(60000);
    QApplication::processEvents();

    const auto make_actions = []() {
        return QVector<falcon::desktop::ToastAction>{
            falcon::desktop::ToastAction{QStringLiteral("打开文件"), []() {}},
            falcon::desktop::ToastAction{QStringLiteral("打开文件夹"), []() {}},
        };
    };
    const auto verify = [&](int expected_count, const char* stage) {
        QApplication::processEvents();
        ASSERT_EQ(host.card_count(), expected_count) << stage;
        int previous_bottom = -1;
        for (int i = 0; i < expected_count; ++i) {
            auto* card = host.card_at(i);
            ASSERT_NE(card, nullptr) << stage;
            EXPECT_GE(card->height(), card->sizeHint().height() - 2)
                << stage << " card " << i << " height " << card->height()
                << " hint " << card->sizeHint().height();
            const QRect card_abs(card->mapToGlobal(QPoint(0, 0)), card->size());
            const QRect host_abs(host.mapToGlobal(QPoint(0, 0)), host.size());
            EXPECT_TRUE(host_abs.contains(card_abs)) << stage << " card " << i
                << " host=" << host.width() << "x" << host.height()
                << " card_y=" << card_abs.top() << " card_h=" << card->height()
                << " card_hint=" << card->sizeHint().height();
            EXPECT_GE(card_abs.top(), previous_bottom) << stage << " card " << i
                << " host=" << host.width() << "x" << host.height()
                << " card_y=" << card_abs.top() << " card_h=" << card->height();
            previous_bottom = card_abs.bottom();
            auto* msg = card->findChild<QLabel*>(QStringLiteral("toastMessageLabel"));
            auto* bar = card->findChild<QProgressBar*>(QStringLiteral("toastCountdownBar"));
            ASSERT_NE(msg, nullptr);
            ASSERT_NE(bar, nullptr);
            EXPECT_TRUE(card->rect().contains(msg->geometry())) << stage << " message " << i;
            EXPECT_GE(bar->y(), msg->geometry().bottom()) << stage << " countdown " << i;
            for (auto* btn : card->findChildren<QPushButton*>(QStringLiteral("toastActionButton"))) {
                EXPECT_TRUE(card->rect().contains(btn->geometry()))
                    << stage << " action " << btn->text().toStdString();
                EXPECT_GE(bar->y(), btn->geometry().bottom())
                    << stage << " countdown over action " << btn->text().toStdString();
            }
        }
        EXPECT_EQ(host.x(), parent.width() - host.width() - 24);
        EXPECT_EQ(host.y(), parent.height() - host.height() - 24);
    };

    host.show_toast(QStringLiteral("下载完成"),
                    QStringLiteral("falcon-1.0.0-beta-windows-x86_64.zip 已保存至下载目录"),
                    false, make_actions());
    verify(1, "single");

    host.show_toast(QStringLiteral("下载失败"),
                    QStringLiteral("网络连接被重置，请检查代理设置后重试本次下载任务"),
                    true, make_actions());
    verify(2, "two stacked");

    QEventLoop interval;
    QTimer::singleShot(500, &interval, &QEventLoop::quit);
    interval.exec();
    host.show_toast(QStringLiteral("磁盘空间不足"),
                    QStringLiteral("剩余空间低于本次下载所需容量，建议清理后继续"),
                    true, make_actions());
    verify(3, "three stacked after interval");

    auto* middle_close = host.card_at(1)->findChild<QPushButton*>(QStringLiteral("toastCloseButton"));
    ASSERT_NE(middle_close, nullptr);
    middle_close->click();
    verify(2, "after closing middle card");
}

TEST(MainWindowToastActions, CompletionAggregatesBatchAndFailureHasViewAction)
{
    QSettings().setValue(QStringLiteral("desktop/notifications_enabled"), true);
    QSettings().setValue(QStringLiteral("desktop/notify_error_enabled"), true);
    QSettings().setValue(QStringLiteral("notify_foreground_inapp"), true);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        window.set_toast_batch_interval_for_test(150);
        for (auto* b : window.findChildren<QCheckBox*>()) {
            if (b->accessibleName() == QStringLiteral("前台时仅应用内提醒")) b->setChecked(true);
            if (b->accessibleName() == QStringLiteral("下载完成提醒")) b->setChecked(true);
            if (b->accessibleName() == QStringLiteral("错误提醒")) b->setChecked(true);
        }

        // Seed snapshots so bytes total can be summed
        auto mk_snap = [](falcon::TaskId id, const std::string& p, quint64 bytes) {
            falcon::daemon::rpc::TaskSnapshot s;
            s.id = id;
            s.output_path = p;
            s.total_bytes = bytes;
            s.status = falcon::TaskStatus::Completed;
            return s;
        };
        MainWindowTestPeer::seed_snapshots(window, {
            mk_snap(8801, "/tmp/one.iso", 2048),
            mk_snap(8802, "/tmp/two.iso", 2048),
            mk_snap(8803, "/tmp/three.iso", 2048),
            mk_snap(8804, "/tmp/fail.iso", 512)
        });

        // Single completion: not emitted immediately; after ~150ms window emits 1 card with 2 action buttons
        MainWindowTestPeer::complete_task(window, 8801, QStringLiteral("/tmp/one.iso"), 3);
        EXPECT_EQ(MainWindowTestPeer::toast_cards(window), 0) << "Completion must wait for batch window";
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 2000 && MainWindowTestPeer::toast_cards(window) == 0) {
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_EQ(MainWindowTestPeer::toast_cards(window), 1);
        QWidget* card = MainWindowTestPeer::toast_card_at(window, 0);
        QStringList labels;
        for (auto* b : card->findChildren<QPushButton*>(QStringLiteral("toastActionButton"))) labels << b->text();
        EXPECT_TRUE(labels.contains(QStringLiteral("打开文件"))) << labels.join(",").toStdString();
        EXPECT_TRUE(labels.contains(QStringLiteral("打开文件夹")));

        // Close single card via its x button
        card->findChild<QPushButton*>(QStringLiteral("toastCloseButton"))->click();
        QApplication::processEvents();
        EXPECT_EQ(MainWindowTestPeer::toast_cards(window), 0);

        // Batch completion of 3 tasks -> 1 aggregated card with total size and View Completed action.
        // Re-seed snapshots immediately before the synchronous completion burst: DownloadService polls
        // the daemon in the background and on_tasks_refreshed replaces latest_task_snapshots_.
        MainWindowTestPeer::seed_snapshots(window, {
            mk_snap(8801, "/tmp/one.iso", 2048),
            mk_snap(8802, "/tmp/two.iso", 2048),
            mk_snap(8803, "/tmp/three.iso", 2048),
            mk_snap(8804, "/tmp/fail.iso", 512)
        });
        window.set_toast_batch_interval_for_test(120);
        MainWindowTestPeer::complete_task(window, 8801, QStringLiteral("/tmp/one.iso"), 3);
        MainWindowTestPeer::complete_task(window, 8802, QStringLiteral("/tmp/two.iso"), 3);
        MainWindowTestPeer::complete_task(window, 8803, QStringLiteral("/tmp/three.iso"), 3);
        t.restart();
        while (t.elapsed() < 2000 && MainWindowTestPeer::toast_cards(window) == 0) {
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_EQ(MainWindowTestPeer::toast_cards(window), 1);
        card = MainWindowTestPeer::toast_card_at(window, 0);
        auto* title_label = card->findChild<QLabel*>(QStringLiteral("toastTitleLabel"));
        ASSERT_NE(title_label, nullptr);
        EXPECT_TRUE(title_label->text().contains(QStringLiteral("3 个任务已完成"))) << title_label->text().toStdString();
        EXPECT_TRUE(title_label->text().contains(falcon::desktop::fmt::bytes(6144)))
            << title_label->text().toStdString();
        QPushButton* view_done = nullptr;
        for (auto* b : card->findChildren<QPushButton*>(QStringLiteral("toastActionButton"))) {
            if (b->text() == QStringLiteral("查看已完成")) view_done = b;
        }
        ASSERT_NE(view_done, nullptr);
        view_done->click();
        QApplication::processEvents();
        EXPECT_EQ(MainWindowTestPeer::toast_cards(window), 0) << "Action closes its toast card";
        EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::download_page(window));
        EXPECT_EQ(window.findChild<falcon::desktop::DownloadPage*>()->view_mode(),
                  falcon::desktop::DownloadViewMode::Completed);

        // Failure toast has View action -> opens task detail for failed task and closes card
        MainWindowTestPeer::fail_task(window, 8804, QStringLiteral("disk full"));
        QApplication::processEvents();
        int fail_cards = MainWindowTestPeer::toast_cards(window);
        ASSERT_GE(fail_cards, 1);
        // Find the card with a View action button
        QPushButton* view_btn = nullptr;
        QWidget* fail_card = nullptr;
        for (int i = 0; i < MainWindowTestPeer::toast_cards(window); ++i) {
            QWidget* c = MainWindowTestPeer::toast_card_at(window, i);
            for (auto* b : c->findChildren<QPushButton*>(QStringLiteral("toastActionButton"))) {
                if (b->text() == QStringLiteral("查看")) { view_btn = b; fail_card = c; }
            }
        }
        ASSERT_NE(view_btn, nullptr);
        bool dialog_closed = false;
        QTimer closer;
        closer.setInterval(20);
        QObject::connect(&closer, &QTimer::timeout, &window, [&]() {
            if (auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                dialog_closed = true;
                dlg->reject();
            }
        });
        closer.start();
        view_btn->click();
        closer.stop();
        EXPECT_TRUE(dialog_closed) << "View action opens task detail dialog";
        EXPECT_EQ(window.property("lastDetailOpenedTaskId").toULongLong(), 8804ull);
        QApplication::processEvents();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        bool fail_card_gone = true;
        for (int i = 0; i < MainWindowTestPeer::toast_cards(window); ++i) {
            if (MainWindowTestPeer::toast_card_at(window, i) == fail_card) fail_card_gone = false;
        }
        EXPECT_TRUE(fail_card_gone) << "View action closes its failure toast card";

        ::MainWindowTestPeer::quit(window);
    }
}

TEST(MainWindowFeatureFlags, SidebarRateFooterRightClickLandsOnAppearanceWithFocus)
{
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    auto* footer = window.findChild<QWidget*>(QStringLiteral("sideBarFooter"));
    ASSERT_NE(footer, nullptr);
    QContextMenuEvent ev(QContextMenuEvent::Mouse, QPoint(4, 4));
    QApplication::sendEvent(footer, &ev);
    QApplication::processEvents();

    auto* settings = window.findChild<falcon::desktop::SettingsPage*>();
    ASSERT_NE(settings, nullptr);
    QPushButton* appearance = nullptr;
    for (auto* b : settings->findChildren<QPushButton*>("settingsCategory")) {
        if (b->text() == QStringLiteral("外观")) appearance = b;
    }
    ASSERT_NE(appearance, nullptr);
    EXPECT_TRUE(appearance->isChecked());

    // Currently checked segmented button inside the status-bar position row holds focus.
    bool focused_checked = false;
    for (auto* b : settings->findChildren<QPushButton*>()) {
        if (b->isChecked() && b->hasFocus()) focused_checked = true;
    }
    EXPECT_TRUE(focused_checked);
    ::MainWindowTestPeer::quit(window);
}

// UIP-036: when auto-discovery is off, hide filters, disable refresh, and show the enable-discovery empty card
TEST(NearbyPageState, DiscoveryOffHidesTabsDisablesRefreshAndShowsEnableCard)
{
    falcon::desktop::NearbyPage page;
    page.show();
    settle(page);
    auto* tabs = page.findChild<QWidget*>(QStringLiteral("nearbyTabsContainer"));
    ASSERT_NE(tabs, nullptr);
    auto* reload = page.findChild<QPushButton*>(QStringLiteral("nearbyReloadButton"));
    ASSERT_NE(reload, nullptr);
    auto* browse = page.findChild<QCheckBox*>(QStringLiteral("browseNearby"));
    ASSERT_NE(browse, nullptr);
    auto* status = page.findChild<QLabel*>(QStringLiteral("nearbyStatus"));
    ASSERT_NE(status, nullptr);

    // The page starts with discovery off (browse unchecked by default).
    EXPECT_FALSE(browse->isChecked());
    EXPECT_FALSE(tabs->isVisible()) << "关闭时应隐藏筛选 tabs";
    EXPECT_FALSE(reload->isEnabled()) << "关闭时刷新钮禁用";
    EXPECT_EQ(status->text(), QStringLiteral("自动发现已关闭"));
    auto* enable = page.findChild<QPushButton*>(QStringLiteral("enableDiscoveryButton"));
    ASSERT_NE(enable, nullptr) << "结果区应有「开启发现」空态卡按钮";
    EXPECT_TRUE(enable->isVisible());

    enable->click();
    QApplication::processEvents();
    EXPECT_TRUE(browse->isChecked()) << "「开启发现」应勾回自动发现";
    EXPECT_TRUE(tabs->isVisible()) << "开启时筛选还原";
    EXPECT_TRUE(reload->isEnabled()) << "开启时刷新钮还原";
}

// UIP-038: first three sync rows follow prototype order; the rest collapse under other sync options
TEST(CrossDeviceSyncLayout, FirstThreeLabelsOrderedAndOthersCollapsible)
{
    falcon::desktop::proto::CrossDevicePage page;
    page.show();
    settle(page);

    auto* toggle = page.findChild<QPushButton*>(QStringLiteral("syncOtherOptionsToggle"));
    ASSERT_NE(toggle, nullptr) << "应有「其他同步选项」折叠标题";
    auto* body = page.findChild<QWidget*>(QStringLiteral("syncOtherOptionsBody"));
    ASSERT_NE(body, nullptr);
    EXPECT_FALSE(body->isVisible()) << "默认折叠";
    toggle->click();
    QApplication::processEvents();
    EXPECT_TRUE(body->isVisible()) << "点击展开";
    EXPECT_EQ(toggle->text(), QStringLiteral("其他同步选项 ▾"));
    toggle->click();
    QApplication::processEvents();
    EXPECT_FALSE(body->isVisible()) << "再点收起";

    QStringList texts;
    for (auto* label : page.findChildren<QLabel*>()) {
        const QString text = label->text();
        if (text == QStringLiteral("好友消息") || text == QStringLiteral("下载记录")
            || text == QStringLiteral("跨设备剪贴板") || text == QStringLiteral("个人词库")
            || text == QStringLiteral("常用语") || text == QStringLiteral("隔空传送"))
            texts.append(text);
    }
    ASSERT_GE(texts.size(), 3) << texts.join(",").toStdString();
    EXPECT_EQ(texts.value(0), QStringLiteral("好友消息"));
    EXPECT_EQ(texts.value(1), QStringLiteral("下载记录"));
    EXPECT_EQ(texts.value(2), QStringLiteral("跨设备剪贴板"));
}

// UIP-039: friend message sync requires explicit authorization after login
TEST(CrossDeviceSyncLayout, FriendMessageSyncRequiresSignIn)
{
    falcon::desktop::proto::CrossDevicePage page;
    page.show();
    settle(page);
    falcon::desktop::LocalStore::instance().set_sync_enabled(
        QStringLiteral("friend_messages"), false);
    page.set_account_state(true, false);
    int login_emits = 0;
    QObject::connect(&page, &falcon::desktop::proto::CrossDevicePage::login_requested,
                     [&login_emits] { ++login_emits; });
    QCheckBox* toggle = nullptr;
    for (auto* box : page.findChildren<QCheckBox*>()) {
        if (box->property("falcon_sync_key").toString() == QStringLiteral("friend_messages")) {
            toggle = box;
            break;
        }
    }
    ASSERT_NE(toggle, nullptr) << "好友消息开关必须存在";
    toggle->setChecked(true);
    QApplication::processEvents();
    EXPECT_FALSE(toggle->isChecked()) << "未登录应回退勾选";
    EXPECT_EQ(login_emits, 1) << "应发一次 login_requested";

    page.set_account_state(true, true);
    toggle->setChecked(true);
    QApplication::processEvents();
    EXPECT_TRUE(toggle->isChecked()) << "登录后可开启";
    EXPECT_EQ(login_emits, 1);
    falcon::desktop::LocalStore::instance().set_sync_enabled(
        QStringLiteral("friend_messages"), false);
}

// UIP-042: nearby-device card header 'view all devices' navigates to the nearby page
// UIP-042: recipient radio row and send button are merged in one send-file card
TEST(AirdropSendArea, ReceiverRowsAndSendButtonShareOneCard)
{
    falcon::desktop::proto::AirdropPage page;
    falcon::desktop::PairedDevice pd;
    pd.id = QStringLiteral("p1");
    pd.name = QStringLiteral("主机A");
    pd.platform = QStringLiteral("windows");
    pd.online = true;
    page.set_paired_devices({pd});
    page.show();
    QApplication::processEvents();

    QWidget* send_card = nullptr;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("发送文件")) send_card = label->parentWidget();
    }
    ASSERT_NE(send_card, nullptr) << "应有「发送文件」卡";
    const auto rows = send_card->findChildren<QPushButton*>(QStringLiteral("deviceRow"));
    ASSERT_EQ(rows.size(), 1) << "接收方单选行应在发送文件卡内";
    QPushButton* send = nullptr;
    for (auto* button : send_card->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("选择文件和接收设备")) send = button;
    }
    ASSERT_NE(send, nullptr) << "发送钮应在同一张卡内";
}

// UIP-052: conversation send-file preselects the current friend's paired device
TEST(MainWindowFeatureFlags, MessagesSendFilePreselectsContactReceiver)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-msg-1"));
    falcon::desktop::PairedDevice d;
    d.id = QStringLiteral("dev-msg-1");
    d.name = QStringLiteral("会话桌面机");
    d.platform = QStringLiteral("windows");
    falcon::desktop::LocalStore::instance().add_paired_device(d);
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    auto* messages = window.findChild<falcon::desktop::MessagesPage*>();
    ASSERT_NE(messages, nullptr);
    messages->set_contacts({falcon::desktop::FriendUser{
        QStringLiteral("dev-msg-1"), QStringLiteral("会话桌面机"), true}});
    messages->select_contact(QStringLiteral("dev-msg-1"));
    QApplication::processEvents();
    QPushButton* send = nullptr;
    for (auto* button : messages->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("发送文件")) send = button;
    }
    ASSERT_NE(send, nullptr);
    send->click();
    QApplication::processEvents();
    auto* airdrop = window.findChild<falcon::desktop::proto::AirdropPage*>();
    ASSERT_NE(airdrop, nullptr);
    EXPECT_EQ(airdrop->selected_device_id(), QStringLiteral("dev-msg-1"))
        << "跳 Airdrop 应预选当前会话好友的配对设备";
    ::MainWindowTestPeer::quit(window);
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-msg-1"));
}

// UIP-053: another user's profile has a primary message button carrying the author id
// UIP-057: share management compact card carries scope/status subtitle and copy-link action
namespace {
QVariantMap make_library_item(const QString& id, const QString& title,
                              const QString& author, const QString& url = {})
{
    QVariantMap item;
    item.insert(QStringLiteral("id"), id);
    item.insert(QStringLiteral("title"), title);
    item.insert(QStringLiteral("category"), QStringLiteral("开发工具"));
    item.insert(QStringLiteral("date"), QStringLiteral("2026-12-25"));
    item.insert(QStringLiteral("state"), QStringLiteral("published"));
    item.insert(QStringLiteral("listed"), true);
    item.insert(QStringLiteral("author"), author);
    item.insert(QStringLiteral("description"), title + QStringLiteral(" 说明"));
    item.insert(QStringLiteral("tags"), QStringLiteral("zip,tool"));
    item.insert(QStringLiteral("url"), url);
    return item;
}

QPushButton* find_text_button(QWidget* root, const QString& text)
{
    for (auto* button : root->findChildren<QPushButton*>()) {
        if (button->text() == text) return button;
    }
    return nullptr;
}
} // namespace

// UIP-060: resource detail owner/visitor branches and information-architecture sections
// UIP-061: profile edit form saves and reads back; visitor subtitle shows the ID
// UIP-062: catalog includes own row (count / no follow button) and searchable filtering
// UIP-063: visitor-view toggle hides edit entry and lists only public items on own profile
// UIP-064: five categories in prototype order; legacy AV records keep their category in the edit form
// UIP-065: library tabs use .lib-tabs capsule host / button objectName
TEST(LibraryTabs, CapsuleTabBarObjectNames)
{
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("catalog"));
    QApplication::processEvents();
    auto* bar = page.findChild<QWidget*>(QStringLiteral("libraryTabBar"));
    ASSERT_NE(bar, nullptr) << "页签宿主应为 #libraryTabBar";
    const auto buttons = bar->findChildren<QPushButton*>(QStringLiteral("libraryTabButton"));
    EXPECT_EQ(buttons.size(), 3) << "公开目录三个页签都应是 #libraryTabButton";
}

TEST(LibraryCategories, PrototypeSetAndLegacyValuePreserved)
{
    QSettings settings;
    settings.setValue(QStringLiteral("library/guest/items"), QVariantList{});
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("profile"));
    QApplication::processEvents();
    auto* publish = find_text_button(&page, QStringLiteral("发布资源"));
    ASSERT_NE(publish, nullptr);
    QStringList seen;
    QTimer::singleShot(0, &page, [&seen] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        QComboBox* category = nullptr;
        for (auto* combo : dialog->findChildren<QComboBox*>()) {
            if (combo->findText(QStringLiteral("设计素材")) >= 0) category = combo;
        }
        ASSERT_NE(category, nullptr);
        for (int i = 0; i < category->count(); ++i) seen << category->itemText(i);
        dialog->reject();
    });
    publish->click();
    EXPECT_EQ(seen, QStringList({QStringLiteral("操作系统"), QStringLiteral("开发工具"),
                                 QStringLiteral("设计素材"), QStringLiteral("文档"),
                                 QStringLiteral("其他")}));

    // Legacy record with the old AV category keeps its category when reopened for editing.
    QVariantMap legacy = make_library_item(QStringLiteral("legacy-1"),
                                           QStringLiteral("old.zip"), {});
    legacy.insert(QStringLiteral("category"), QStringLiteral("影音"));
    settings.setValue(QStringLiteral("library/guest/items"), QVariantList{legacy});
    page.open(QStringLiteral("catalog"));
    QApplication::processEvents();
    auto* detail_button = find_text_button(&page, QStringLiteral("详情"));
    ASSERT_NE(detail_button, nullptr);
    detail_button->click();
    QApplication::processEvents();
    auto* edit_button = find_text_button(&page, QStringLiteral("编辑发布"));
    ASSERT_NE(edit_button, nullptr);
    QString legacy_seen;
    QTimer::singleShot(0, &page, [&legacy_seen] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        for (auto* combo : dialog->findChildren<QComboBox*>()) {
            if (combo->findText(QStringLiteral("影音")) >= 0) legacy_seen = combo->currentText();
        }
        dialog->reject();
    });
    edit_button->click();
    EXPECT_EQ(legacy_seen, QStringLiteral("影音")) << "旧分类应保留不被覆盖";
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryProfilePreview, VisitorModeHidesEditAndFiltersItems)
{
    QSettings settings;
    QVariantMap draft = make_library_item(QStringLiteral("own-draft"),
                                          QStringLiteral("draft.zip"), {});
    draft.insert(QStringLiteral("state"), QStringLiteral("draft"));
    QVariantMap hidden = make_library_item(QStringLiteral("own-hidden"),
                                           QStringLiteral("hidden.zip"), {});
    hidden.insert(QStringLiteral("listed"), false);
    settings.setValue(QStringLiteral("library/guest/items"),
                      QVariantList{draft, hidden,
                                   make_library_item(QStringLiteral("own-public"),
                                                     QStringLiteral("public.zip"), {})});
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("profile"));
    QApplication::processEvents();
    auto* preview = page.findChild<QComboBox*>(QStringLiteral("previewAs"));
    ASSERT_NE(preview, nullptr) << "本人主页应有访客视角下拉";
    EXPECT_NE(find_text_button(&page, QStringLiteral("编辑主页")), nullptr);
    EXPECT_NE(find_text_button(&page, QStringLiteral("发布资源")), nullptr);
    EXPECT_EQ(find_text_button(&page, QStringLiteral("退出预览")), nullptr);

    preview->setCurrentIndex(1);
    QApplication::processEvents();
    flush_deferred_delete();
    EXPECT_EQ(find_text_button(&page, QStringLiteral("编辑主页")), nullptr)
        << "预览态隐藏编辑主页";
    EXPECT_EQ(find_text_button(&page, QStringLiteral("发布资源")), nullptr)
        << "预览态隐藏发布资源";
    EXPECT_NE(find_text_button(&page, QStringLiteral("退出预览")), nullptr)
        << "预览态显示退出预览";
    bool saw_preview_title = false;
    bool saw_public = false;
    bool saw_draft = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("访客预览")) saw_preview_title = true;
        if (label->text() == QStringLiteral("public.zip")) saw_public = true;
        if (label->text() == QStringLiteral("draft.zip")) saw_draft = true;
    }
    EXPECT_TRUE(saw_preview_title) << "预览态标题应改为访客预览";
    EXPECT_TRUE(saw_public) << "公开项仍可见";
    EXPECT_FALSE(saw_draft) << "草稿不应出现在访客预览";

    auto* exit = find_text_button(&page, QStringLiteral("退出预览"));
    ASSERT_NE(exit, nullptr);
    exit->click();
    QApplication::processEvents();
    flush_deferred_delete();
    EXPECT_NE(find_text_button(&page, QStringLiteral("编辑主页")), nullptr)
        << "退出预览恢复本人视角";
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryPeopleDirectory, SelfRowWithCountAndSearchableFilter)
{
    QSettings settings;
    settings.setValue(QStringLiteral("library/guest/nickname"), QStringLiteral("新昵称"));
    settings.setValue(QStringLiteral("library/guest/searchable"), true);
    settings.setValue(QStringLiteral("library/guest/items"),
                      QVariantList{make_library_item(QStringLiteral("own-9"),
                                                     QStringLiteral("about-tool.zip"), {})});
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("catalog"), {}, 1);
    QApplication::processEvents();
    const auto edits = page.findChildren<QLineEdit*>();
    ASSERT_FALSE(edits.isEmpty());
    QLineEdit* query = edits.first();
    query->setText(QStringLiteral("新昵称"));
    QApplication::processEvents();
    EXPECT_NE(find_text_button(&page, QStringLiteral("查看主页")), nullptr);
    EXPECT_EQ(find_text_button(&page, QStringLiteral("关注")), nullptr)
        << "本人行不显示关注钮";
    flush_deferred_delete();
    bool saw_self = false;
    bool saw_count = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("新昵称")) saw_self = true;
        if (label->text() == QStringLiteral("1 个可见资源")) saw_count = true;
    }
    EXPECT_TRUE(saw_self) << "搜本人昵称应找到本人";
    EXPECT_TRUE(saw_count) << "人员卡应带可见资源计数";

    settings.setValue(QStringLiteral("library/guest/searchable"), false);
    settings.sync();
    query->setText(QString());
    QApplication::processEvents();
    query->setText(QStringLiteral("新昵称"));
    QApplication::processEvents();
    flush_deferred_delete();
    saw_self = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("新昵称")) saw_self = true;
    }
    EXPECT_FALSE(saw_self) << "searchable=false 应过滤自身于目录列表";
    settings.remove(QStringLiteral("library/guest/nickname"));
    settings.remove(QStringLiteral("library/guest/searchable"));
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryProfileEdit, FormPersistsAndOthersShowExplicitId)
{
    QSettings settings;
    settings.setValue(QStringLiteral("library/guest/items"),
                      QVariantList{make_library_item(QStringLiteral("own-9"),
                                                     QStringLiteral("about-tool.zip"), {})});
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("profile"));
    QApplication::processEvents();

    auto* edit_button = find_text_button(&page, QStringLiteral("编辑主页"));
    ASSERT_NE(edit_button, nullptr);
    QTimer::singleShot(0, &page, [] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        auto* nickname = dialog->findChild<QLineEdit*>(QStringLiteral("editProfileNickname"));
        auto* site = dialog->findChild<QLineEdit*>(QStringLiteral("editProfileSite"));
        auto* bio = dialog->findChild<QPlainTextEdit*>(QStringLiteral("editProfileBio"));
        auto* searchable = dialog->findChild<QCheckBox*>(QStringLiteral("editProfileSearchable"));
        ASSERT_NE(nickname, nullptr);
        ASSERT_NE(site, nullptr);
        ASSERT_NE(bio, nullptr);
        ASSERT_NE(searchable, nullptr);
        nickname->setText(QStringLiteral("新昵称"));
        site->setText(QStringLiteral("https://me.example"));
        bio->setPlainText(QStringLiteral("我的介绍"));
        searchable->setChecked(false);
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        ASSERT_NE(buttons, nullptr);
        buttons->button(QDialogButtonBox::Save)->click();
    });
    edit_button->click();
    EXPECT_EQ(settings.value(QStringLiteral("library/guest/site")).toString(),
              QStringLiteral("https://me.example"));
    EXPECT_EQ(settings.value(QStringLiteral("library/guest/bio")).toString(),
              QStringLiteral("我的介绍"));
    EXPECT_FALSE(settings.value(QStringLiteral("library/guest/searchable"), true).toBool());
    EXPECT_EQ(settings.value(QStringLiteral("library/guest/nickname")).toString(),
              QStringLiteral("新昵称"));

    // About tab: bio + site + counts line.
    page.open(QStringLiteral("profile"), {}, 2);
    QApplication::processEvents();
    EXPECT_NE(page.findChild<QLabel*>(QStringLiteral("profileAboutBio")), nullptr);
    EXPECT_NE(page.findChild<QLabel*>(QStringLiteral("profileAboutSite")), nullptr);
    auto* counts = page.findChild<QLabel*>(QStringLiteral("profileAboutCounts"));
    ASSERT_NE(counts, nullptr);
    EXPECT_TRUE(counts->text().contains(QStringLiteral("1 个可见资源"))) << counts->text().toStdString();
    EXPECT_TRUE(counts->text().contains(QStringLiteral("0 个合集"))) << counts->text().toStdString();

    // Others' sub-line is an explicit ID, not a fabricated bio.
    page.open(QStringLiteral("profile"), QStringLiteral("author-z"));
    QApplication::processEvents();
    bool saw_id = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("ID: author-z")) saw_id = true;
    }
    EXPECT_TRUE(saw_id) << "他人副行应显示 ID: author-z";
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryResourceDetail, OwnAndOtherBranchesAndSections)
{
    // Own entry: edit action, no star toggle.
    {
        QSettings settings;
        settings.setValue(QStringLiteral("library/guest/items"),
                          QVariantList{make_library_item(QStringLiteral("own-1"),
                                                         QStringLiteral("mine.zip"), {})});
        falcon::desktop::LibraryPage page;
        page.show();
        settle(page);
        page.open(QStringLiteral("catalog"));
        QApplication::processEvents();
        auto* detail_button = find_text_button(&page, QStringLiteral("详情"));
        ASSERT_NE(detail_button, nullptr);
        detail_button->click();
        QApplication::processEvents();
        EXPECT_NE(find_text_button(&page, QStringLiteral("编辑发布")), nullptr)
            << "本人条目应有「编辑发布」";
        EXPECT_EQ(find_text_button(&page, QStringLiteral("收藏")), nullptr)
            << "本人条目不出现收藏";
        bool saw_source = false;
        bool saw_others = false;
        bool saw_muted_chip = false;
        for (auto* label : page.findChildren<QLabel*>()) {
            if (label->text() == QStringLiteral("文件与来源")) saw_source = true;
            if (label->text() == QStringLiteral("发布者的其他资源")) saw_others = true;
            if (label->objectName() == QStringLiteral("nodeTag")
                && label->property("tagRole").toString() == QStringLiteral("cap-muted"))
                saw_muted_chip = true;
        }
        EXPECT_TRUE(saw_source) << "应有「文件与来源」卡";
        EXPECT_TRUE(saw_others) << "应有「发布者的其他资源」区";
        EXPECT_TRUE(saw_muted_chip) << "标签应为 muted chip";
    }
    // Other's entry: star toggle, no edit; URL offers a primary download.
    {
        QSettings settings;
        settings.setValue(QStringLiteral("library/guest/items"),
                          QVariantList{
                              make_library_item(QStringLiteral("other-1"),
                                                QStringLiteral("theirs.zip"),
                                                QStringLiteral("author-x"),
                                                QStringLiteral("https://example.com/theirs.zip")),
                              make_library_item(QStringLiteral("other-2"),
                                                QStringLiteral("extra.zip"),
                                                QStringLiteral("author-x"))});
        falcon::desktop::LibraryPage page;
        page.show();
        settle(page);
        page.open(QStringLiteral("catalog"));
        QApplication::processEvents();
        auto* detail_button = find_text_button(&page, QStringLiteral("详情"));
        ASSERT_NE(detail_button, nullptr);
        detail_button->click();
        QApplication::processEvents();
        EXPECT_NE(find_text_button(&page, QStringLiteral("收藏")), nullptr)
            << "他人条目应有收藏切换";
        EXPECT_EQ(find_text_button(&page, QStringLiteral("编辑发布")), nullptr)
            << "他人条目不出现编辑发布";
        EXPECT_NE(find_text_button(&page, QStringLiteral("新建下载")), nullptr)
            << "有 url 应给 primary「新建下载」";
        auto* other_row = page.findChild<QLabel*>(QStringLiteral("shareOtherResource"));
        ASSERT_NE(other_row, nullptr) << "应列出同作者其他资源";
        EXPECT_EQ(other_row->text(), QStringLiteral("extra.zip"));
    }
}

TEST(LibraryShareManagement, ScopeLineAndCopyLinkButton)
{
    QSettings settings;
    QVariantList items;
    QVariantMap link_item;
    link_item.insert(QStringLiteral("id"), QStringLiteral("share-link-1"));
    link_item.insert(QStringLiteral("title"), QStringLiteral("release.zip"));
    link_item.insert(QStringLiteral("category"), QStringLiteral("开发工具"));
    link_item.insert(QStringLiteral("date"), QStringLiteral("2026-12-25"));
    link_item.insert(QStringLiteral("state"), QStringLiteral("published"));
    link_item.insert(QStringLiteral("scope"), QStringLiteral("link"));
    link_item.insert(QStringLiteral("url"), QStringLiteral("https://example.com/share/release.zip"));
    link_item.insert(QStringLiteral("listed"), true);
    items.append(link_item);
    settings.setValue(QStringLiteral("library/guest/items"), items);

    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("share-management"), {}, 1);
    QApplication::processEvents();

    QPushButton* copy = page.findChild<QPushButton*>(QStringLiteral("copyShareLinkButton"));
    ASSERT_NE(copy, nullptr) << "有效链接分享应有「复制链接」";
    EXPECT_TRUE(copy->isEnabled());
    QGuiApplication::clipboard()->clear();
    copy->click();
    EXPECT_EQ(QGuiApplication::clipboard()->text(),
              QStringLiteral("https://example.com/share/release.zip"));

    auto* sub = page.findChild<QLabel*>(QStringLiteral("shareScopeLine"));
    ASSERT_NE(sub, nullptr) << "应有范围/状态副行";
    EXPECT_TRUE(sub->text().contains(QStringLiteral("链接"))) << sub->text().toStdString();
    EXPECT_TRUE(sub->text().contains(QStringLiteral("已发布"))) << sub->text().toStdString();
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryProfilePage, OtherProfileHasPrimaryMessageButtonEmittingAuthor)
{
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("profile"), QStringLiteral("author-1"));
    QApplication::processEvents();
    QPushButton* chat = nullptr;
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("发消息")) chat = button;
    }
    ASSERT_NE(chat, nullptr) << "他人主页应有「发消息」";
    EXPECT_EQ(chat->objectName(), QStringLiteral("primaryButton"));
    QString got;
    QObject::connect(&page, &falcon::desktop::LibraryPage::chat_requested,
                     [&got](const QString& id) { got = id; });
    chat->click();
    EXPECT_EQ(got, QStringLiteral("author-1"));
}

// UIP-054: friend nickname / group-member chip / conversation avatar are clickable profile entries carrying resolved ids
TEST(SocialPagesProfileEntry, FriendNameMemberChipAndAvatarCarryResolvedIds)
{
    falcon::desktop::LocalStore& store = falcon::desktop::LocalStore::instance();
    store.remove_friend(QStringLiteral("fr-profile-1"));
    store.remove_share_group(QStringLiteral("grp-profile-1"));
    falcon::desktop::Friend fr;
    fr.id = QStringLiteral("fr-profile-1");
    fr.name = QStringLiteral("好友甲");
    fr.device_count = 1;
    ASSERT_TRUE(store.add_friend(fr));
    falcon::desktop::ShareGroup group;
    group.id = QStringLiteral("grp-profile-1");
    group.name = QStringLiteral("测试组");
    group.members = {QStringLiteral("好友甲")};
    ASSERT_TRUE(store.add_share_group(group));

    {
        falcon::desktop::proto::FriendsPage page;
        page.show();
        settle(page);
        QString got;
        QObject::connect(&page, &falcon::desktop::proto::FriendsPage::profile_requested,
                         [&got](const QString& id) { got = id; });
        QPushButton* name_btn = nullptr;
        for (auto* button : page.findChildren<QPushButton*>(QStringLiteral("profileLinkButton")))
            name_btn = button;
        ASSERT_NE(name_btn, nullptr) << "好友昵称应为可点按钮";
        name_btn->click();
        EXPECT_EQ(got, QStringLiteral("fr-profile-1"));
    }
    {
        falcon::desktop::proto::ShareGroupsPage page;
        page.show();
        settle(page);
        QString got;
        QObject::connect(&page, &falcon::desktop::proto::ShareGroupsPage::profile_requested,
                         [&got](const QString& id) { got = id; });
        QPushButton* chip = nullptr;
        for (auto* button : page.findChildren<QPushButton*>(QStringLiteral("memberChip")))
            chip = button;
        ASSERT_NE(chip, nullptr) << "组成员 chip 应为可点按钮";
        chip->click();
        EXPECT_EQ(got, QStringLiteral("fr-profile-1")) << "chip 应按好友名解析 id";
    }
    {
        falcon::desktop::MessagesPage page;
        page.show();
        settle(page);
        page.set_contacts({falcon::desktop::FriendUser{
            QStringLiteral("fr-profile-1"), QStringLiteral("好友甲"), true}});
        page.select_contact(QStringLiteral("fr-profile-1"));
        QApplication::processEvents();
        QString got;
        QObject::connect(&page, &falcon::desktop::MessagesPage::profile_requested,
                         [&got](const QString& id) { got = id; });
        QPushButton* avatar = nullptr;
        for (auto* button : page.findChildren<QPushButton*>(QStringLiteral("avatarPlate")))
            avatar = button;
        ASSERT_NE(avatar, nullptr) << "会话头像应可点击";
        avatar->click();
        EXPECT_EQ(got, QStringLiteral("fr-profile-1"));
    }
    store.remove_friend(QStringLiteral("fr-profile-1"));
    store.remove_share_group(QStringLiteral("grp-profile-1"));
}

// UIP-055: conversation list row shows last message time (before unread dot, right-aligned secondary text)
TEST(MessagesThreadSide, ContactRowsShowLastMessageTime)
{
    falcon::desktop::MessagesPage page;
    page.show();
    settle(page);
    page.set_contacts({falcon::desktop::FriendUser{
        QStringLiteral("u1"), QStringLiteral("好友乙"), true}});
    page.receive(QStringLiteral("u1"), QStringLiteral("hello"));
    QApplication::processEvents();
    const QRegularExpression time_pattern(QStringLiteral("^\\d{2}:\\d{2}$"));
    bool saw_time = false;
    for (auto* label : page.findChildren<QLabel*>(QStringLiteral("workspaceMeta"))) {
        if (time_pattern.match(label->text()).hasMatch()) {
            saw_time = true;
        }
    }
    EXPECT_TRUE(saw_time) << "会话行应有 HH:mm 最后消息时间";
}

TEST(MainWindowFeatureFlags, AirdropViewAllDevicesNavigatesToNearby)
{
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    auto* airdrop = window.findChild<falcon::desktop::proto::AirdropPage*>();
    ASSERT_NE(airdrop, nullptr);
    auto* button = airdrop->findChild<QPushButton*>(QStringLiteral("viewAllDevicesButton"));
    ASSERT_NE(button, nullptr) << "附近候选卡头应有「查看全部设备 ›」入口";
    int emits = 0;
    QObject::connect(airdrop, &falcon::desktop::proto::AirdropPage::view_all_devices_requested,
                     [&emits] { ++emits; });
    button->click();
    QApplication::processEvents();
    EXPECT_EQ(emits, 1);
    bool nearby_visible = false;
    for (auto* widget : window.findChildren<QWidget*>()) {
        if (widget->property("route").toString() == QStringLiteral("nearby")
            && widget->isVisible())
            nearby_visible = true;
    }
    EXPECT_TRUE(nearby_visible) << "点击后应导航到 nearby 页";
    ::MainWindowTestPeer::quit(window);
}

TEST(MainWindowFeatureFlags, GlobalSearchFocusShowsEmptyHintAndLinkActionsAndBottomRow)
{
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    auto* edit = window.findChild<QLineEdit*>(QStringLiteral("searchEdit"));
    ASSERT_NE(edit, nullptr);
    auto* popup = window.findChild<QFrame*>(QStringLiteral("globalSearchPopup"));
    ASSERT_NE(popup, nullptr);
    auto* empty_label = window.findChild<QLabel*>(QStringLiteral("searchEmptyState"));
    ASSERT_NE(empty_label, nullptr);
    auto* web_row = window.findChild<QPushButton*>(QStringLiteral("webSearchAction"));
    ASSERT_NE(web_row, nullptr);
    EXPECT_EQ(web_row->text(), QStringLiteral("在资源站搜索…"));

    // Focusing an empty box already opens the panel with the paste hint.
    edit->setFocus(Qt::OtherFocusReason);
    QApplication::processEvents();
    EXPECT_TRUE(popup->isVisible());
    EXPECT_TRUE(empty_label->text().contains(QStringLiteral("粘贴链接按回车新建下载")))
        << empty_label->text().toStdString();

    edit->setText(QStringLiteral("https://example.com/asset.zip"));
    ASSERT_TRUE(QMetaObject::invokeMethod(edit, "textEdited",
        Qt::DirectConnection, Q_ARG(QString, QStringLiteral("https://example.com/asset.zip"))));
    QApplication::processEvents();
    auto* results = window.findChild<QListWidget*>(QStringLiteral("globalSearchResults"));
    ASSERT_NE(results, nullptr);
    EXPECT_FALSE(results->isHidden());
    QListWidgetItem* copy_item = nullptr;
    QListWidgetItem* link_item = nullptr;
    for (int i = 0; i < results->count(); ++i) {
        auto* item = results->item(i);
        if (item->text().contains(QStringLiteral("复制链接"))) copy_item = item;
        if (item->text().contains(QStringLiteral("添加下载链接"))) link_item = item;
    }
    ASSERT_NE(copy_item, nullptr);
    ASSERT_NE(link_item, nullptr);

    QString web_text;
    auto* top_bar = window.findChild<falcon::desktop::TopBar*>();
    ASSERT_NE(top_bar, nullptr);
    QObject::connect(top_bar, &falcon::desktop::TopBar::webSearchRequested,
                     [&web_text](const QString& text) { web_text = text; });
    web_row->click();
    EXPECT_EQ(web_text, QStringLiteral("https://example.com/asset.zip"));
    EXPECT_FALSE(popup->isVisible()) << "web search row closes popup";

    // The copy row must reach the clipboard without deadlocking against the
    // clipboard monitor's polled read.
    QGuiApplication::clipboard()->clear();
    results->setCurrentItem(copy_item);
    ASSERT_TRUE(QMetaObject::invokeMethod(results, "itemClicked",
        Qt::DirectConnection, Q_ARG(QListWidgetItem*, copy_item)));
    EXPECT_EQ(QGuiApplication::clipboard()->text(),
              QStringLiteral("https://example.com/asset.zip"));
    EXPECT_FALSE(popup->isVisible()) << "copy row closes the panel like the other rows";

    ::MainWindowTestPeer::quit(window);
}
