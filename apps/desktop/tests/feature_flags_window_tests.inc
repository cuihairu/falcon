// Test-only door into MainWindow's private quit/save (MainWindow names this
// class a friend). Quit runs the same code the tray 「退出 Falcon」 action is
// wired to, for platforms without a system tray (offscreen).
class MainWindowTestPeer
{
public:
    static void save(falcon::desktop::MainWindow& window) { window.save_settings(); }
    static void notify(falcon::desktop::MainWindow& window, const QString& title,
                       const QString& message, bool error)
    {
        window.notify_user(title, message, error);
    }
    static QPushButton* topbar_messages(falcon::desktop::MainWindow& window)
    {
        if (!window.top_bar_) return nullptr;
        for (auto* b : window.top_bar_->findChildren<QPushButton*>()) {
            if (b->toolTip() == QStringLiteral("消息中心")) return b;
        }
        return nullptr;
    }
    static void inject_account_store(falcon::desktop::MainWindow& window, const QString& path)
    {
        window.account_client_->set_store_path(path);
        window.account_client_->restore_local_session();
        window.sync_account_navigation();
    }
    static bool account_signed_in(falcon::desktop::MainWindow& window)
    {
        return window.account_client_ && window.account_client_->is_signed_in();
    }
    static void sign_out_account(falcon::desktop::MainWindow& window)
    {
        window.account_client_->sign_out_local();
        window.sync_account_navigation();
    }
    static QWidget* current_stack_widget(falcon::desktop::MainWindow& window)
    {
        return window.content_stack_->currentWidget();
    }
    static QWidget* messages_page(falcon::desktop::MainWindow& window)
    {
        return window.messages_;
    }
    static void open_ws(falcon::desktop::MainWindow& window, const QString& key,
                        const QString& author, int section)
    {
        window.open_workspace_page(key, author, section);
    }
    static QWidget* library_page(falcon::desktop::MainWindow& window) { return window.library_; }
    static QWidget* download_page(falcon::desktop::MainWindow& window) { return window.download_page_; }
    static void switch_stack_to(falcon::desktop::MainWindow& window, QWidget* w)
    {
        window.content_stack_->setCurrentWidget(w);
    }
    static void set_account_feature(falcon::desktop::MainWindow& window, bool enabled)
    {
        window.settings_page_->set_account_feature_enabled(enabled);
        window.sync_account_navigation();
    }
    static QString resolve_target(const QVector<falcon::desktop::DevicePickRow>& rows, const QString& pref)
    {
        return falcon::desktop::MainWindow::resolve_preferred_transfer_target(rows, pref);
    }
    static void open_pair_dialog(falcon::desktop::MainWindow& window, const QString& ep)
    {
        window.open_pair_code_dialog(ep);
    }
    static void flush_completions(falcon::desktop::MainWindow& window)
    {
        window.flush_completion_toasts();
    }
    static int toast_cards(falcon::desktop::MainWindow& window)
    {
        return window.toast_host_ ? window.toast_host_->card_count() : 0;
    }
    static QWidget* toast_card_at(falcon::desktop::MainWindow& window, int index)
    {
        return window.toast_host_ ? window.toast_host_->card_at(index) : nullptr;
    }
    static void seed_snapshots(falcon::desktop::MainWindow& window,
                               const std::vector<falcon::daemon::rpc::TaskSnapshot>& s)
    {
        window.latest_task_snapshots_ = s;
    }
    static void fail_task(falcon::desktop::MainWindow& window, falcon::TaskId id, const QString& err)
    {
        window.on_task_failed(id, err);
    }
    static void complete_task(falcon::desktop::MainWindow& window, falcon::TaskId id,
                              const QString& path, int action_code)
    {
        window.settings_page_->set_action_when_completed(action_code);
        window.on_task_completed(id, path);
    }
    static void set_sound_hook(std::function<void()> hook)
    {
        falcon::desktop::MainWindow::notification_sound_hook_ = std::move(hook);
    }
    static void set_exit_confirmation_hook(
        std::function<falcon::desktop::linux_tray_exit_policy::Choice(QWidget*)> hook)
    {
        falcon::desktop::MainWindow::exit_confirmation_hook_ = std::move(hook);
    }
    static QString current_toast_title(falcon::desktop::MainWindow& window)
    {
        if (!window.toast_host_ || !window.toast_host_->isVisible()) return QString();
        QString last;
        for (auto* l : window.toast_host_->findChildren<QLabel*>(QStringLiteral("toastTitleLabel"))) {
            if (!l->isHidden()) last = l->text();
        }
        return last;
    }
    static void quit(falcon::desktop::MainWindow& window) { window.on_tray_quit_clicked(); }
    static void dispatch_close_event(falcon::desktop::MainWindow& window, QCloseEvent& ev)
    {
        window.closeEvent(&ev);
    }
    static bool tray_is_visible(falcon::desktop::MainWindow& window)
    {
        return window.system_tray_ && window.system_tray_->isVisible();
    }
    static void set_tray_visible(falcon::desktop::MainWindow& window, bool on)
    {
        if (window.system_tray_) {
            window.system_tray_->setVisible(on);
        }
    }
};

// F-FLAG-001 cross-process acceptance ("relaunch keeps the group hidden"):
// the real MainWindow ctor runs setup_ui() -> load_settings(), so a persisted
// "off" flag must leave both groups hidden after construction. Quitting goes
// through the real tray-menu action (the same path a user takes); the quit
// path (save_settings) MUST keep them off — a full save that writes the form
// default back turns the group visible on the next launch.
//
// Key names follow the production QSettings identity set in main(): the test
// main uses the same org/app names over an isolated XDG_CONFIG_HOME.
namespace {
constexpr const char* kCrossKey = "desktop/cross_device_feature_enabled";
constexpr const char* kAccountKey = "desktop/account_feature_enabled";

bool persisted_flag(const char* key)
{
    return QSettings().value(QString::fromLatin1(key), true).toBool();
}

// Quit via the real tray-menu action when a tray exists (user path); without
// a system tray (offscreen platform) fall back to the slot the menu is wired
// to — the same save-then-quit body either way.
void quit_window(falcon::desktop::MainWindow& window)
{
    for (auto* action : window.findChildren<QAction*>()) {
        if (action->text() == QString::fromUtf8(falcon::desktop::kTrayQuitActionText)) {
            action->trigger();
            return;
        }
    }
    MainWindowTestPeer::quit(window);
}

// UI-RD-002 差异 50: the prototype marks 「新建任务」 with Ctrl N (toolbar and
// tray). The window action carries QKeySequence::New and opens the add-task
// dialog; the tray item shows the same combination as its hint text.
TEST(MainWindowFeatureFlags, NewTaskShortcutOpensAddDialogAndTrayShowsHint)
{
    falcon::desktop::MainWindow window;
    settle(window);

    QAction* new_task = nullptr;
    for (auto* action : window.findChildren<QAction*>()) {
        if (action->shortcut() == QKeySequence(QKeySequence::New)
            && action->text() == QStringLiteral("新建任务")) {
            new_task = action;
            break;
        }
    }
    ASSERT_NE(new_task, nullptr) << "主窗须挂「新建任务」Ctrl+N 动作";
    EXPECT_EQ(new_task->shortcut(), QKeySequence(QStringLiteral("Ctrl+N")));
    EXPECT_TRUE(new_task->isEnabled());

    // Trigger the shortcut key on the real window; the modal dialog opened by
    // on_new_task_requested is polled for and rejected (cancel).
    int opened = 0;
    bool done = false;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        if (done) {
            return;
        }
        QWidget* modal = QApplication::activeModalWidget();
        if (!modal) {
            return;
        }
        done = true;
        ++opened;
        if (auto* dialog = qobject_cast<QDialog*>(modal)) {
            dialog->reject();
        }
        poll.stop();
    });
    poll.start(5);
    // QTest lives in Qt6::Test; tests only need Qt6::Gui, so feed the key
    // events straight to the window (same path a real key press takes)
    const int key = Qt::Key_N;
    QKeyEvent press(QEvent::KeyPress, key, Qt::ControlModifier);
    QApplication::sendEvent(&window, &press);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::ControlModifier);
    QApplication::sendEvent(&window, &release);
    // local QTimer with context (no contextless singleShot capturing stack refs -
    // if test exits early, the 3s timeout timer fires inside a later test with dangling stack references)
    QTimer safety;
    QObject::connect(&safety, &QTimer::timeout, &safety, [&]() {
        done = true;
        poll.stop();
    });
    safety.start(3000);
    while (!done) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    EXPECT_EQ(opened, 1) << "Ctrl+N 触发须打开添加下载对话框";

    // Menu text is checked on a stand-alone build (no system tray under the
    // offscreen platform, so the window does not own one). The hint must stay
    // in sync with the shortcut above.
    bool hint = false;
    QScopedPointer<QMenu> tray_menu(
        falcon::desktop::build_tray_menu(nullptr, falcon::desktop::TrayMenuHooks{}));
    for (auto* action : tray_menu->actions()) {
        if (action->text().startsWith(QStringLiteral("新建任务"))
            && action->text().endsWith(QStringLiteral("Ctrl+N"))) {
            hint = true;
        }
    }
    EXPECT_TRUE(hint) << "托盘「新建任务」须展示 Ctrl+N 提示";

    quit_window(window);
}

} // namespace

TEST(MainWindowFeatureFlags, RelaunchKeepsGroupsHiddenAndQuitSaveIsStable)
{
    // Only items controlled by the two feature flags belong here; nearby
    // devices stay visible even when cross-device features are disabled.
    const QStringList flagged = {
        QStringLiteral("配对与同步"), QStringLiteral("存储节点"),
        QStringLiteral("我的账号"), QStringLiteral("我的好友"),
        QStringLiteral("隔空传送"), QStringLiteral("分享组"),
        QStringLiteral("分享记录")};
    QSettings().remove(QString::fromLatin1(kCrossKey));
    QSettings().remove(QString::fromLatin1(kAccountKey));

    // 首启：用户在设置页关掉两开关（与用户勾选同一条 toggled 路径），
    // 随即托盘退出。窗口析构后再看落盘——同一进程内第二个 MainWindow
    // 活着时 QSettings 后端重读的可见性不是用户场景（每次启动一个进程）。
    {
        falcon::desktop::MainWindow window;
        settle(window);
        falcon::desktop::SideBar* sidebar = find_sidebar_child(&window);
        ASSERT_NE(sidebar, nullptr);
        falcon::desktop::SettingsPage* page =
            window.findChild<falcon::desktop::SettingsPage*>();
        ASSERT_NE(page, nullptr);
        QCheckBox* cross_box = nullptr;
        QCheckBox* account_box = nullptr;
        for (auto* box : page->findChildren<QCheckBox*>()) {
            if (box->accessibleName() == QStringLiteral("跨设备与节点")) {
                cross_box = box;
            } else if (box->accessibleName() == QStringLiteral("账号与分享")) {
                account_box = box;
            }
        }
        ASSERT_NE(cross_box, nullptr);
        ASSERT_NE(account_box, nullptr);
        cross_box->setChecked(false);
        account_box->setChecked(false);
        EXPECT_EQ(visible_button_count(*sidebar, flagged), 0);
        MainWindowTestPeer::quit(window);
    }
    EXPECT_FALSE(persisted_flag(kCrossKey)) << "退出保存必须写下关闭态";
    EXPECT_FALSE(persisted_flag(kAccountKey)) << "退出保存必须写下关闭态";

    // 第二次启动（与用户跨进程重启同构）：持久化的关闭态整组隐藏
    {
        falcon::desktop::MainWindow window;
        settle(window);
        falcon::desktop::SideBar* sidebar = find_sidebar_child(&window);
        ASSERT_NE(sidebar, nullptr);
        EXPECT_EQ(visible_button_count(*sidebar, flagged), 0)
            << "重启后持久化的关闭态必须整组隐藏";
        EXPECT_NE(nav_button(*sidebar, QStringLiteral("设置")), nullptr);
        MainWindowTestPeer::quit(window);
    }
}

// Control row: off flags persisted before launch must hide both groups, so the
// relaunch assertion above is not vacuous for a window that hides anything.
TEST(MainWindowFeatureFlags, PersistedFlagsOffHideGroups)
{
    QSettings().setValue(QString::fromLatin1(kCrossKey), false);
    QSettings().setValue(QString::fromLatin1(kAccountKey), false);
    falcon::desktop::MainWindow window;
    settle(window);
    falcon::desktop::SideBar* sidebar = find_sidebar_child(&window);
    ASSERT_NE(sidebar, nullptr);
    EXPECT_EQ(nav_button(*sidebar, QStringLiteral("配对与同步")), nullptr);
    EXPECT_EQ(nav_button(*sidebar, QStringLiteral("我的账号")), nullptr);
    MainWindowTestPeer::quit(window);
}

TEST(NearbyTransfer, CandidateStaysUnpairedUntilExplicitPairing)
{
    falcon::desktop::proto::AirdropPage page;
    bool requested = false;
    QString endpoint;
    QObject::connect(&page, &falcon::desktop::proto::AirdropPage::pair_candidate_requested,
                     [&requested, &endpoint](const QString&, const QString& value) {
                         requested = true;
                         endpoint = value;
                     });
    page.set_nearby_candidates({falcon::desktop::NearbyDevice{
        QStringLiteral("desk-instance"), QStringLiteral("书房电脑"), QStringLiteral("windows"),
        {QStringLiteral("192.168.1.10:6800")}, true}});
    settle(page);
    QPushButton* pair = nullptr;
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("发起配对")) {
            pair = button;
            break;
        }
    }
    ASSERT_NE(pair, nullptr);
    pair->click();
    EXPECT_TRUE(requested);
    EXPECT_EQ(endpoint, QStringLiteral("192.168.1.10:6800"));
    const auto paired = falcon::desktop::LocalStore::instance().paired_devices();
    EXPECT_EQ(paired.size(), 0);
}

TEST(LocalSendTransfer, SupportsHttpAndHttpsAnnouncements) {
    falcon::desktop::NearbyDevice device;
    device.channel = QStringLiteral("LocalSend");
    device.compatible = true;
    device.addresses = {QStringLiteral("127.0.0.1:53317")};
    device.localsend_protocol = QStringLiteral("https");
    EXPECT_TRUE(falcon::desktop::LocalSendTransferService::supported(device));
    device.localsend_protocol = QStringLiteral("http");
    EXPECT_TRUE(falcon::desktop::LocalSendTransferService::supported(device));
}

TEST(LocalSendTransfer, HttpPrepareAndUploadFlow) {
    QTcpServer server;
    ASSERT_TRUE(server.listen(QHostAddress::LocalHost, 0));
    QStringList paths;
    QList<QByteArray> bodies;

    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket* socket = server.nextPendingConnection();
            auto* buffer = new QByteArray();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket, buffer] {
                *buffer += socket->readAll();
                const int header_end = buffer->indexOf("\r\n\r\n");
                if (header_end < 0) return;
                const QList<QByteArray> lines = buffer->left(header_end).split('\n');
                int content_length = 0;
                for (const QByteArray& line : lines) {
                    if (line.startsWith("Content-Length:")) {
                        content_length = line.mid(15).trimmed().toInt();
                    }
                }
                const int body_start = header_end + 4;
                if (buffer->size() < body_start + content_length) return;

                const QByteArray request_line = lines.value(0).trimmed();
                const QByteArray path = request_line.split(' ').value(1);
                const QByteArray body = buffer->mid(body_start, content_length);
                paths.append(QString::fromLatin1(path));
                bodies.append(body);

                QByteArray response;
                if (path.startsWith("/api/localsend/v2/prepare-upload")) {
                    const auto prepare = QJsonDocument::fromJson(body).object();
                    const auto files = prepare.value(QStringLiteral("files")).toObject();
                    if (files.isEmpty()) {
                        response = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    } else {
                        const QString file_id = files.keys().first();
                        const QJsonObject prepared{
                            {QStringLiteral("sessionId"), QStringLiteral("session-1")},
                            {QStringLiteral("files"), QJsonObject{{file_id, QStringLiteral("token-1")}}},
                        };
                        const auto payload = QJsonDocument(prepared).toJson(QJsonDocument::Compact);
                        response = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                                   + QByteArray::number(payload.size())
                                   + "\r\nConnection: close\r\n\r\n" + payload;
                    }
                } else {
                    response = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                }
                socket->write(response);
                socket->flush();
                socket->disconnectFromHost();
                QTimer::singleShot(0, socket, &QObject::deleteLater);
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, [socket, buffer] {
                delete buffer;
                socket->deleteLater();
            });
        }
    });

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString file_path = dir.filePath(QStringLiteral("localsend.bin"));
    const QByteArray payload("falcon-localsend-payload");
    QFile file(file_path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(file.write(payload), payload.size());
    file.close();

    falcon::desktop::NearbyDevice device;
    device.channel = QStringLiteral("LocalSend");
    device.compatible = true;
    device.name = QStringLiteral("Phone");
    device.addresses = {QStringLiteral("127.0.0.1:%1").arg(server.serverPort())};
    device.localsend_protocol = QStringLiteral("http");

    falcon::desktop::LocalSendTransferService service;
    bool finished = false;
    falcon::desktop::LocalSendSendResult result;
    service.send_file(device, file_path,
                      [&](const falcon::desktop::LocalSendSendResult& value) {
                          result = value;
                          finished = true;
                      });

    QElapsedTimer timer;
    timer.start();
    while (!finished && timer.elapsed() < 5000) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    ASSERT_TRUE(finished);
    EXPECT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_EQ(result.session_id, QStringLiteral("session-1"));
    ASSERT_EQ(paths.size(), 2);
    EXPECT_TRUE(paths.value(0).startsWith("/api/localsend/v2/prepare-upload"));
    EXPECT_TRUE(paths.value(1).startsWith("/api/localsend/v2/upload"));

    const QUrlQuery query(QUrl(paths.value(1)).query());
    EXPECT_EQ(query.queryItemValue(QStringLiteral("sessionId")), QStringLiteral("session-1"));
    EXPECT_EQ(query.queryItemValue(QStringLiteral("token")), QStringLiteral("token-1"));
    const auto prepare = QJsonDocument::fromJson(bodies.value(0)).object();
    const auto info = prepare.value(QStringLiteral("info")).toObject();
    EXPECT_EQ(info.value(QStringLiteral("version")).toString(), QStringLiteral("2.0"));
    EXPECT_EQ(info.value(QStringLiteral("protocol")).toString(), QStringLiteral("http"));
    EXPECT_EQ(bodies.value(1), payload);
}

TEST(MainWindowFeatureFlags, CloseEventRespectsCloseToTrayAndSavesOnRealClose)
{
    QSettings().setValue(QStringLiteral("general/close_to_tray"), true);
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    MainWindowTestPeer::set_tray_visible(window, true);
    if (MainWindowTestPeer::tray_is_visible(window)) {
        QCloseEvent to_tray;
        MainWindowTestPeer::dispatch_close_event(window, to_tray);
        EXPECT_FALSE(to_tray.isAccepted()) << "close_to_tray=true 且托盘可见时关闭事件须 ignore";
        EXPECT_FALSE(window.isVisible()) << "应隐藏到托盘而非退出";

        window.show();
        QCloseEvent real_close;
        QSettings().setValue(QStringLiteral("general/close_to_tray"), false);
        MainWindowTestPeer::dispatch_close_event(window, real_close);
        EXPECT_TRUE(real_close.isAccepted()) << "close_to_tray=false 时关闭事件须 accept";
    }
    QSettings().setValue(QStringLiteral("general/close_to_tray"), true);
    MainWindowTestPeer::quit(window);
}

// UI-UX-009：配置「关闭到托盘」但桌面无可用托盘时，关闭事件必须走三选一确认
TEST(MainWindowNoTrayExitTest, ConfirmCancelMinimizeAndExit)
{
    using Choice = falcon::desktop::linux_tray_exit_policy::Choice;
    QSettings().setValue(QStringLiteral("general/close_to_tray"), true);
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    MainWindowTestPeer::set_tray_visible(window, false);

    Choice next = Choice::Cancel;
    int confirmations = 0;
    MainWindowTestPeer::set_exit_confirmation_hook([&](QWidget*) {
        ++confirmations;
        return next;
    });

    // 取消：不关闭主窗
    next = Choice::Cancel;
    QCloseEvent cancel_event;
    MainWindowTestPeer::dispatch_close_event(window, cancel_event);
    EXPECT_FALSE(cancel_event.isAccepted());
    EXPECT_TRUE(window.isVisible());

    // 最小化：隐藏主窗但保持任务运行（关闭事件 ignore，不 accept）
    next = Choice::Minimize;
    QCloseEvent minimize_event;
    MainWindowTestPeer::dispatch_close_event(window, minimize_event);
    EXPECT_FALSE(minimize_event.isAccepted());
    EXPECT_FALSE(window.isVisible());

    // 退出：明确确认后才真正 accept 并保存设置
    window.show();
    next = Choice::Exit;
    QCloseEvent exit_event;
    MainWindowTestPeer::dispatch_close_event(window, exit_event);
    EXPECT_TRUE(exit_event.isAccepted());
    EXPECT_EQ(confirmations, 3);

    MainWindowTestPeer::set_exit_confirmation_hook(nullptr);
    QSettings().setValue(QStringLiteral("general/close_to_tray"), true);
    MainWindowTestPeer::quit(window);
}

TEST(MainWindowFeatureFlags, CompletionAndErrorNotificationsAreIndependentAndPersisted)
{
    QSettings().setValue(QStringLiteral("desktop/notifications_enabled"), true);
    QSettings().setValue(QStringLiteral("desktop/sound_notifications_enabled"), false);
    QSettings().setValue(QStringLiteral("desktop/notify_error_enabled"), true);
    QSettings().setValue(QStringLiteral("notify_foreground_inapp"), true);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        QSettings().setValue(QStringLiteral("notify_foreground_inapp"), true);
        for (auto* box : window.findChildren<QCheckBox*>()) {
            if (box->accessibleName() == QStringLiteral("前台时仅应用内提醒")) {
                box->setChecked(true);
            }
        }

        QCheckBox* complete_box = nullptr;
        QCheckBox* error_box = nullptr;
        QCheckBox* sound_box = nullptr;
        for (auto* box : window.findChildren<QCheckBox*>()) {
            const QString name = box->accessibleName();
            if (name == QStringLiteral("下载完成提醒")) complete_box = box;
            else if (name == QStringLiteral("错误提醒")) error_box = box;
            else if (name == QStringLiteral("提示音")) sound_box = box;
        }
        ASSERT_NE(complete_box, nullptr);
        ASSERT_NE(error_box, nullptr);
        ASSERT_NE(sound_box, nullptr);
        EXPECT_EQ(complete_box->text(), QString());

        // turning off Download complete reminder writes desktop/notifications_enabled, completion notifications not sent
        complete_box->setChecked(false);
        EXPECT_FALSE(QSettings().value(QStringLiteral("desktop/notifications_enabled")).toBool());
        MainWindowTestPeer::notify(window, QStringLiteral("完成不应出现"), QStringLiteral("m"), false);
        EXPECT_TRUE(MainWindowTestPeer::current_toast_title(window).isEmpty());

        // error notifications are unaffected by Download complete reminder being off and still fire
        MainWindowTestPeer::notify(window, QStringLiteral("错误仍提醒"), QStringLiteral("e"), true);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("错误仍提醒"));

        // turning off Error reminder also writes desktop/notify_error_enabled immediately and suppresses error notifications
        error_box->setChecked(false);
        EXPECT_FALSE(QSettings().value(QStringLiteral("desktop/notify_error_enabled")).toBool());
        MainWindowTestPeer::notify(window, QStringLiteral("错误被关"), QStringLiteral("e"), true);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("错误仍提醒"));

        // sound switch writes desktop/sound_notifications_enabled immediately
        sound_box->setChecked(true);
        EXPECT_TRUE(QSettings().value(QStringLiteral("desktop/sound_notifications_enabled")).toBool());

        error_box->setChecked(true);
        complete_box->setChecked(true);
        sound_box->setChecked(false);
        MainWindowTestPeer::quit(window);
    }
}

TEST(MainWindowFeatureFlags, NotificationSoundToggleAndKindGating)
{
    QSettings().setValue(QStringLiteral("desktop/notifications_enabled"), true);
    QSettings().setValue(QStringLiteral("desktop/sound_notifications_enabled"), false);
    QSettings().setValue(QStringLiteral("desktop/notify_error_enabled"), true);
    int beeps = 0;
    MainWindowTestPeer::set_sound_hook([&]() { ++beeps; });
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        QCheckBox* complete_box = nullptr;
        QCheckBox* error_box = nullptr;
        QCheckBox* sound_box = nullptr;
        for (auto* box : window.findChildren<QCheckBox*>()) {
            const QString name = box->accessibleName();
            if (name == QStringLiteral("下载完成提醒")) complete_box = box;
            else if (name == QStringLiteral("错误提醒")) error_box = box;
            else if (name == QStringLiteral("提示音")) sound_box = box;
        }
        ASSERT_NE(complete_box, nullptr);
        ASSERT_NE(error_box, nullptr);
        ASSERT_NE(sound_box, nullptr);

        // sound off: completion/error notifications that pass gates emit no sound
        sound_box->setChecked(false);
        complete_box->setChecked(true);
        error_box->setChecked(true);
        MainWindowTestPeer::notify(window, QStringLiteral("c"), QStringLiteral("m"), false);
        MainWindowTestPeer::notify(window, QStringLiteral("e"), QStringLiteral("m"), true);
        EXPECT_EQ(beeps, 0);

        // sound on: completion and error sound independently per their own switches
        sound_box->setChecked(true);
        MainWindowTestPeer::notify(window, QStringLiteral("c"), QStringLiteral("m"), false);
        EXPECT_EQ(beeps, 1);
        error_box->setChecked(false);
        MainWindowTestPeer::notify(window, QStringLiteral("e"), QStringLiteral("m"), true);
        EXPECT_EQ(beeps, 1) << "错误提醒关闭时不应发声";
        complete_box->setChecked(false);
        MainWindowTestPeer::notify(window, QStringLiteral("c"), QStringLiteral("m"), false);
        EXPECT_EQ(beeps, 1) << "完成提醒关闭时不应发声";
        error_box->setChecked(true);
        MainWindowTestPeer::notify(window, QStringLiteral("e"), QStringLiteral("m"), true);
        EXPECT_EQ(beeps, 2);

        complete_box->setChecked(true);
        sound_box->setChecked(false);
        MainWindowTestPeer::quit(window);
    }
    MainWindowTestPeer::set_sound_hook(nullptr);
}

TEST(MainWindowFeatureFlags, CompletionActionLivesInNotificationAndNotifiesByDefault)
{
    {
        falcon::desktop::SettingsPage page;
        auto* combo = page.findChild<QComboBox*>(QStringLiteral("actionWhenCompletedCombo"));
        ASSERT_NE(combo, nullptr);
        QWidget* w = combo;
        QGroupBox* group = nullptr;
        while (w && !(group = qobject_cast<QGroupBox*>(w))) w = w->parentWidget();
        ASSERT_NE(group, nullptr);
        EXPECT_EQ(group->title(), QStringLiteral("通知")) << "完成后动作行须移入「通知」组";

        EXPECT_EQ(combo->itemText(0), QStringLiteral("仅显示通知"));
        EXPECT_EQ(combo->itemData(0).toInt(), 3);
        EXPECT_EQ(combo->itemText(combo->count() - 1), QStringLiteral("无操作"));
        EXPECT_EQ(combo->itemData(combo->count() - 1).toInt(), 0);
        EXPECT_NE(combo->findText(QStringLiteral("打开所在文件夹")), -1);
        EXPECT_EQ(page.get_action_when_completed(), 3) << "默认应为仅显示通知(3)";

        for (int code : {0, 1, 2, 3}) {
            page.set_action_when_completed(code);
            EXPECT_EQ(page.get_action_when_completed(), code);
        }
        // invalid value falls back to default 3
        page.set_action_when_completed(99);
        EXPECT_EQ(page.get_action_when_completed(), 3);
    }

    QSettings().setValue(QStringLiteral("desktop/notifications_enabled"), true);
    QSettings().setValue(QStringLiteral("notify_foreground_inapp"), true);
    QSettings().setValue(QStringLiteral("desktop/action_when_completed"), 3);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        for (auto* box : window.findChildren<QCheckBox*>()) {
            if (box->accessibleName() == QStringLiteral("前台时仅应用内提醒")) box->setChecked(true);
            if (box->accessibleName() == QStringLiteral("下载完成提醒")) box->setChecked(true);
        }
        // data=3 (new default) and legacy data=0 both emit completion notification after batch flush
        MainWindowTestPeer::complete_task(window, 777001, QStringLiteral("/tmp/a.bin"), 3);
        MainWindowTestPeer::flush_completions(window);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("下载完成"));
        MainWindowTestPeer::notify(window, QStringLiteral("其他标题"), QStringLiteral("x"), true);
        MainWindowTestPeer::complete_task(window, 777002, QStringLiteral("/tmp/b.bin"), 0);
        MainWindowTestPeer::flush_completions(window);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("下载完成"));

        // turning off Download complete reminder suppresses completion notifications
        MainWindowTestPeer::notify(window, QStringLiteral("哨兵"), QStringLiteral("x"), true);
        for (auto* box : window.findChildren<QCheckBox*>()) {
            if (box->accessibleName() == QStringLiteral("下载完成提醒")) box->setChecked(false);
        }
        MainWindowTestPeer::complete_task(window, 777003, QStringLiteral("/tmp/c.bin"), 3);
        MainWindowTestPeer::flush_completions(window);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("哨兵"));

        MainWindowTestPeer::quit(window);
    }
}

// UIP-077：磁力来源文案、单卡行与星标收藏态切换
TEST(MyLibraryPageHeader, MagnetSourceSharedCardAndStarToggle)
{
    QSettings().remove(QStringLiteral("favorites/paths"));
    falcon::desktop::proto::MyLibraryPage page;
    page.resize(960, 640);
    falcon::daemon::rpc::TaskSnapshot magnet;
    magnet.id = 3001;
    magnet.url = "magnet:?xt=urn:btih:abc";
    magnet.output_path = "/downloads/movie.mp4";
    magnet.status = falcon::TaskStatus::Completed;
    magnet.total_bytes = 4096;
    falcon::daemon::rpc::TaskSnapshot exe = magnet;
    exe.id = 3002;
    exe.url = "https://example.com/setup.exe";
    exe.output_path = "/downloads/setup.exe";
    page.update_tasks({magnet, exe});
    settle(page);

    bool saw_magnet = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("磁力链接"))) saw_magnet = true;
    }
    EXPECT_TRUE(saw_magnet) << "磁力来源应显示「磁力链接」";
    EXPECT_EQ(page.findChildren<QFrame*>(QStringLiteral("searchFilterCard")).size(), 1)
        << "所有行应同包一张卡";
    EXPECT_EQ(page.findChildren<QFrame*>(QStringLiteral("settingsRowSeparator")).size(), 1)
        << "两行之间一条分隔线，末行不加";

    auto* star = page.findChild<QPushButton*>(QStringLiteral("libraryStarButton"));
    ASSERT_NE(star, nullptr);
    EXPECT_FALSE(star->property("favorited").toBool());
    EXPECT_EQ(star->toolTip(), QStringLiteral("收藏"));
    star->click();
    QApplication::processEvents();
    EXPECT_TRUE(star->property("favorited").toBool());
    EXPECT_EQ(star->toolTip(), QStringLiteral("取消收藏"));
    QSettings().remove(QStringLiteral("favorites/paths"));
}

// UIP-076：我的资源页头搜索 + 无刷新钮 + 带计数分类药丸
TEST(MyLibraryPageHeader, HeaderSearchAndCountedCategoryPills)
{
    falcon::desktop::proto::MyLibraryPage page;
    page.resize(960, 640);
    falcon::daemon::rpc::TaskSnapshot video;
    video.id = 2001;
    video.url = "https://example.com/movie.mp4";
    video.output_path = "/downloads/movie.mp4";
    video.status = falcon::TaskStatus::Completed;
    video.total_bytes = 4096;
    falcon::daemon::rpc::TaskSnapshot exe = video;
    exe.id = 2002;
    exe.url = "https://example.com/setup.exe";
    exe.output_path = "/downloads/setup.exe";
    page.update_tasks({video, exe});
    settle(page);

    auto* search = page.findChild<QLineEdit*>();
    ASSERT_NE(search, nullptr);
    EXPECT_EQ(search->placeholderText(), QStringLiteral("搜索资源"));
    EXPECT_EQ(search->width(), 240) << "搜索框宽约 240";
    EXPECT_EQ(page.findChildren<QPushButton*>().isEmpty(), false);
    for (auto* button : page.findChildren<QPushButton*>()) {
        EXPECT_NE(button->text(), QStringLiteral("刷新")) << "页头不再有刷新钮";
    }
    const auto pills =
        page.findChildren<QPushButton*>(QStringLiteral("libraryCategoryButton"));
    ASSERT_GE(pills.size(), 6);
    QStringList texts;
    for (auto* pill : pills) texts << pill->text();
    EXPECT_TRUE(texts.contains(QStringLiteral("全部 2"))) << texts.join(",").toStdString();
    EXPECT_TRUE(texts.contains(QStringLiteral("片库 1"))) << texts.join(",").toStdString();
    EXPECT_TRUE(texts.contains(QStringLiteral("软件库 1"))) << texts.join(",").toStdString();

    // Counts follow the unfiltered set: searching keeps 全部 2.
    search->setText(QStringLiteral("movie"));
    QApplication::processEvents();
    texts.clear();
    for (auto* pill : page.findChildren<QPushButton*>(QStringLiteral("libraryCategoryButton")))
        texts << pill->text();
    EXPECT_TRUE(texts.contains(QStringLiteral("全部 2"))) << texts.join(",").toStdString();
}

TEST(MyLibraryPageFingerprint, IdenticalSnapshotsDoNotRebuildRowWidgets)
{
    QSettings().remove(QStringLiteral("favorites/paths"));
    falcon::desktop::proto::MyLibraryPage page;
    page.resize(960, 640);

    falcon::daemon::rpc::TaskSnapshot t1;
    t1.id = 1001;
    t1.url = "https://example.com/movie.mp4";
    t1.output_path = "/downloads/movie.mp4";
    t1.status = falcon::TaskStatus::Completed;
    t1.total_bytes = 4096;
    t1.completed_at = 1766600000;

    auto t2 = t1;
    t2.id = 1002;
    t2.output_path = "/downloads/setup.exe";

    page.update_tasks({t1, t2});
    const auto rows_of = [&]() {
        QList<QWidget*> out;
        for (auto* row : page.findChildren<QWidget*>(QStringLiteral("libraryRow"))) {
            out.append(row);
        }
        return out;
    };
    const QList<QWidget*> before = rows_of();
    ASSERT_EQ(before.size(), 2);

    int destroyed_count = 0;
    for (auto* row : before) {
        QObject::connect(row, &QObject::destroyed, &page, [&destroyed_count]() { ++destroyed_count; });
    }

    // second snapshot only changes speed/downloaded progress (non-fingerprint fields) -> row widget pointers unchanged and not destroyed
    auto t1_poll = t1;
    t1_poll.speed = 999999;
    t1_poll.downloaded_bytes = 1024;
    t1_poll.progress = 0.25;
    page.update_tasks({t1_poll, t2});
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(destroyed_count, 0);
    EXPECT_EQ(rows_of(), before);

    // third snapshot changes visible item size -> triggers one rebuild
    auto t1_resized = t1;
    t1_resized.total_bytes = 8192;
    page.update_tasks({t1_resized, t2});
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_GT(destroyed_count, 0);
    EXPECT_NE(rows_of(), before);

    // clear rows and flush DeferredDelete so stack-ref lambda above is disconnected before stack var is destroyed
    page.update_tasks({});
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

TEST(MainWindowFeatureFlags, TopBarMessagesVisibilityAndGuardFollowSignIn)
{
    QSettings().setValue(QStringLiteral("desktop/account_feature_enabled"), true);
    QTemporaryDir store_dir;
    ASSERT_TRUE(store_dir.isValid());
    const QString store_path = store_dir.filePath(QStringLiteral("account.json"));

    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    MainWindowTestPeer::set_account_feature(window, true);
    MainWindowTestPeer::sign_out_account(window);

    auto* msg_btn = MainWindowTestPeer::topbar_messages(window);
    ASSERT_NE(msg_btn, nullptr);
    EXPECT_TRUE(msg_btn->isHidden()) << "未登录时顶栏消息钮须隐藏";
    EXPECT_NE(MainWindowTestPeer::current_stack_widget(window),
              MainWindowTestPeer::messages_page(window));

    // force button click when signed out (e.g. shortcut/programmatic): opens login dialog without entering messages page or fake login
    bool login_dialog_shown = false;
    QTimer closer;
    closer.setInterval(20);
    QObject::connect(&closer, &QTimer::timeout, &window, [&]() {
        if (auto* modal = QApplication::activeModalWidget()) {
            login_dialog_shown = true;
            if (auto* dlg = qobject_cast<QDialog*>(modal)) dlg->reject();
            else modal->close();
        }
    });
    closer.start();
    msg_btn->click();
    closer.stop();
    EXPECT_TRUE(login_dialog_shown) << "未登录触发消息入口须弹登录框";
    EXPECT_NE(MainWindowTestPeer::current_stack_widget(window),
              MainWindowTestPeer::messages_page(window));

    // write test login store and restore session: messages button visible when signed in
    QJsonObject obj;
    obj.insert(QStringLiteral("falcon_id"), QStringLiteral("fid-uip046"));
    obj.insert(QStringLiteral("refresh_token"), QStringLiteral("rt-uip046"));
    obj.insert(QStringLiteral("access_token"), QStringLiteral("at-uip046"));
    {
        QFile f(store_path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(obj).toJson());
    }
    MainWindowTestPeer::inject_account_store(window, store_path);
    ASSERT_TRUE(MainWindowTestPeer::account_signed_in(window));
    EXPECT_FALSE(msg_btn->isHidden()) << "已登录且账号开关开启时消息钮须可见";

    // even when signed in, account feature off hides button and click guard shows login dialog
    MainWindowTestPeer::set_account_feature(window, false);
    EXPECT_TRUE(msg_btn->isHidden());

    // re-enable account feature (signed in): clicking messages button goes straight to messages page without login dialog
    MainWindowTestPeer::set_account_feature(window, true);
    EXPECT_FALSE(msg_btn->isHidden());
    login_dialog_shown = false;
    closer.start();
    msg_btn->click();
    closer.stop();
    EXPECT_FALSE(login_dialog_shown);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window),
              MainWindowTestPeer::messages_page(window));

    MainWindowTestPeer::sign_out_account(window);
    EXPECT_TRUE(msg_btn->isHidden());
    MainWindowTestPeer::quit(window);
}

TEST(MainWindowFeatureFlags, PrivateLibraryRoutesGuardedAndLogoutReturnsToDownload)
{
    // standalone LibraryPage: header cross-route buttons emit navigate_requested instead of local page switch
    {
        falcon::desktop::LibraryPage lp;
        QString sig_route, sig_author;
        int sig_section = -1;
        QObject::connect(&lp, &falcon::desktop::LibraryPage::navigate_requested,
                         [&sig_route, &sig_author, &sig_section](const QString& r, const QString& a, int s) {
                             sig_route = r; sig_author = a; sig_section = s;
                         });
        lp.open(QStringLiteral("catalog"));
        settle(lp);
        auto* fav = nav_button(lp, QStringLiteral("我的收藏"));
        ASSERT_NE(fav, nullptr);
        fav->click();
        EXPECT_EQ(sig_route, QStringLiteral("favorites"));
        EXPECT_EQ(sig_section, 0);
        EXPECT_EQ(lp.property("route").toString(), QStringLiteral("catalog")) << "页头按钮不再本地绕守卫切页";
    }

    QSettings().setValue(QStringLiteral("desktop/account_feature_enabled"), true);
    QTemporaryDir store_dir;
    ASSERT_TRUE(store_dir.isValid());
    const QString store_path = store_dir.filePath(QStringLiteral("account.json"));
    {
        QJsonObject obj;
        obj.insert(QStringLiteral("falcon_id"), QStringLiteral("fid-uip047"));
        obj.insert(QStringLiteral("refresh_token"), QStringLiteral("rt-uip047"));
        QJsonObject pub = obj;
        QFile f(store_path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(pub).toJson());
    }

    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    MainWindowTestPeer::set_account_feature(window, true);
    MainWindowTestPeer::sign_out_account(window);

    auto run_with_login_watch = [&window](const std::function<void()>& fn, bool* login_shown) {
        *login_shown = false;
        QTimer timer;
        timer.setInterval(15);
        QObject::connect(&timer, &QTimer::timeout, &window, [&, login_shown]() {
            if (auto* modal = QApplication::activeModalWidget()) {
                *login_shown = true;
                if (auto* dlg = qobject_cast<QDialog*>(modal)) dlg->reject();
                else modal->close();
            }
        });
        timer.start();
        fn();
        timer.stop();
    };

    // signed out: all own private routes rejected with login dialog and stack page unchanged
    for (const auto& route : {QStringLiteral("favorites"), QStringLiteral("following"), QStringLiteral("profile")}) {
        QWidget* before = MainWindowTestPeer::current_stack_widget(window);
        bool login_shown = false;
        run_with_login_watch([&]() { MainWindowTestPeer::open_ws(window, route, QString(), 0); }, &login_shown);
        EXPECT_TRUE(login_shown) << route.toStdString() << " 未登录须弹登录框";
        EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), before);
    }

    // signed out: other-author public profile allowed
    bool login_shown = false;
    run_with_login_watch([&]() {
        MainWindowTestPeer::open_ws(window, QStringLiteral("profile"), QStringLiteral("other-id"), 0);
    }, &login_shown);
    EXPECT_FALSE(login_shown) << "他人公开主页不弹登录框";
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::library_page(window));

    // after login open private favorites page, then sign out -> automatically return to download page
    MainWindowTestPeer::inject_account_store(window, store_path);
    ASSERT_TRUE(MainWindowTestPeer::account_signed_in(window));
    run_with_login_watch([&]() {
        MainWindowTestPeer::open_ws(window, QStringLiteral("favorites"), QString(), 0);
    }, &login_shown);
    EXPECT_FALSE(login_shown);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::library_page(window));

    MainWindowTestPeer::sign_out_account(window);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::download_page(window));

    // after login enter messages page, turn off account feature -> return to download page
    MainWindowTestPeer::inject_account_store(window, store_path);
    MainWindowTestPeer::switch_stack_to(window, MainWindowTestPeer::messages_page(window));
    MainWindowTestPeer::set_account_feature(window, false);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::download_page(window));

    // public other-author profile not kicked back on sign-out
    MainWindowTestPeer::set_account_feature(window, true);
    MainWindowTestPeer::open_ws(window, QStringLiteral("profile"), QStringLiteral("other-id"), 0);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::library_page(window));
    MainWindowTestPeer::sign_out_account(window);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::library_page(window))
        << "他人公开主页在登出后保留";

    MainWindowTestPeer::quit(window);
}

// UIP-067：上传历史结束时间跨实例/重启保留
TEST(UploadHistoryStopTime, PersistsAcrossPageInstances)
{
    QSettings().remove(QStringLiteral("desktop/uploadStopTimes"));
    falcon::desktop::UploadPage::Snapshot active;
    active.id = 909077;
    active.url = "magnet:?xt=urn:btih:uip067";
    active.status = falcon::TaskStatus::Completed;
    active.seeding_active = true;
    active.upload_active = true;
    active.seed_uploaded_bytes = 500;
    active.seeded_seconds = 30.0;
    falcon::desktop::UploadPage::Snapshot stopped = active;
    stopped.seeding_active = false;
    stopped.upload_active = false;
    stopped.seed_stop_reason = "seed_done";

    {
        falcon::desktop::UploadPage page(true);
        page.resize(1000, 600);
        page.set_tasks({active});
        page.set_tasks({stopped});
        EXPECT_TRUE(QSettings().contains(QStringLiteral("desktop/uploadStopTimes")))
            << "停止时间应落盘";
    }
    // A fresh instance (simulating restart) shows the persisted end time.
    falcon::desktop::UploadPage page(true);
    page.resize(1000, 600);
    page.set_tasks({stopped});
    settle(page);
    auto* table = page.findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    int end_column = -1;
    for (int column = 0; column < table->columnCount(); ++column) {
        const auto* header = table->horizontalHeaderItem(column);
        if (header && header->text() == QStringLiteral("结束时间")) end_column = column;
    }
    ASSERT_GE(end_column, 0);
    ASSERT_GE(table->rowCount(), 1);
    const auto* cell = table->item(0, end_column);
    ASSERT_NE(cell, nullptr);
    EXPECT_TRUE(QRegularExpression(QStringLiteral("^\\d{2}-\\d{2} \\d{2}:\\d{2}$"))
                    .match(cell->text()).hasMatch())
        << cell->text().toStdString();
    QSettings().remove(QStringLiteral("desktop/uploadStopTimes"));
}

TEST(UploadPageSeedColumns, KindSwitchChangesHeadersVisibilityAndRatioProgress)
{
    falcon::desktop::UploadPage page(false);
    page.resize(1000, 600);

    falcon::desktop::UploadPage::Snapshot snap;
    snap.id = 909001;
    snap.url = "magnet:?xt=urn:btih:uip066";
    snap.output_path = "/downloads/seeding.iso";
    snap.status = falcon::TaskStatus::Completed;
    snap.seeding_active = true;
    snap.upload_active = true;
    snap.upload_speed = 4096;
    snap.seed_uploaded_bytes = 500;
    snap.seed_downloaded_bytes = 1000;
    snap.seeded_seconds = 125.0;

    page.set_tasks({snap});
    settle(page);

    auto* table = page.findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->columnCount(), 8);

    const auto visible_headers = [&]() {
        QList<QPair<int, QString>> entries;
        auto* header = table->horizontalHeader();
        for (int col = 0; col < table->columnCount(); ++col) {
            if (!table->isColumnHidden(col)) {
                entries.append(QPair<int, QString>(header->visualIndex(col), table->horizontalHeaderItem(col)->text()));
            }
        }
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        QStringList out;
        for (const auto& e : entries) out << e.second;
        return out;
    };

    const QStringList normal_headers{
        QStringLiteral("资源名称"), QStringLiteral("上传速度"), QStringLiteral("已上传"),
        QStringLiteral("连接数"), QStringLiteral("状态"), QStringLiteral("操作")};
    const QStringList seed_headers{
        QStringLiteral("资源名称"), QStringLiteral("分享率·目标"), QStringLiteral("做种时长"),
        QStringLiteral("上传速度"), QStringLiteral("连接数"), QStringLiteral("操作")};
    EXPECT_EQ(visible_headers(), normal_headers);

    QComboBox* kind = nullptr;
    for (auto* c : page.findChildren<QComboBox*>()) {
        if (c->count() == 3 && c->itemText(2) == QStringLiteral("完成后做种")) kind = c;
    }
    ASSERT_NE(kind, nullptr);
    kind->setCurrentIndex(2);  // switch to seed after completion

    EXPECT_EQ(visible_headers(), seed_headers);
    ASSERT_GE(table->rowCount(), 1);
    auto* ratio_host = table->cellWidget(0, 6);
    ASSERT_NE(ratio_host, nullptr);
    auto* bar = ratio_host->findChild<QProgressBar*>(QStringLiteral("seedRatioBar"));
    ASSERT_NE(bar, nullptr);
    EXPECT_EQ(bar->value(), 50);  // ratio 0.5 / target 1.0 = 50%
    auto* rl = ratio_host->findChild<QLabel*>(QStringLiteral("seedRatioLabel"));
    ASSERT_NE(rl, nullptr);
    EXPECT_EQ(rl->text(), QStringLiteral("0.50"));
    EXPECT_TRUE(ratio_host->findChild<QLabel*>(QStringLiteral("seedUploadedMeta"))->text()
                    .contains(falcon::desktop::fmt::bytes(500)));
    ASSERT_NE(table->item(0, 7), nullptr);
    EXPECT_EQ(table->item(0, 7)->text(), falcon::desktop::fmt::duration(125));

    // lower target to 0.25 -> ratio/target = 2.0 -> progress bar clamped to 100%
    page.set_seed_ratio_target(0.25);
    EXPECT_EQ(bar->value(), 100);
    EXPECT_NEAR(bar->property("ratio").toDouble(), 0.5, 1e-6);

    kind->setCurrentIndex(0);
    EXPECT_EQ(visible_headers(), normal_headers);
    EXPECT_TRUE(table->isColumnHidden(6));
    EXPECT_TRUE(table->isColumnHidden(7));
}

TEST(MessagesThreadHeader, ContactSelectedBeforeCloudFriendsHaveHeaderFallback)
{
    // unit level: empty users_ still renders current_ nickname fallback on direct select_contact
    {
        falcon::desktop::MessagesPage page;
        page.resize(960, 640);
        page.set_account_state(true, true);
        settle(page);
        page.select_contact(QStringLiteral("pending-fid-9"));
        bool fallback_found = false;
        for (const auto* w : page.findChildren<QWidget*>()) {
            if (w->objectName() == QStringLiteral("workspaceStrong")
                && (w->accessibleName() == QStringLiteral("pending-fid-9")
                    || w->property("text").toString() == QStringLiteral("pending-fid-9"))) {
                fallback_found = true;
            }
        }
        EXPECT_TRUE(fallback_found) << "users_ 未命中时应以 current_ 渲染昵称标签";
    }

    // page integration: local friend in LocalStore, cloud friends_loaded not yet returned -> clicking Message shows nickname immediately
    const QString fid = QStringLiteral("local-friend-uip050");
    falcon::desktop::LocalStore::instance().remove_friend(fid);
    falcon::desktop::Friend item;
    item.id = fid;
    item.name = QStringLiteral("本地好友小周");
    item.device_count = 1;
    ASSERT_TRUE(falcon::desktop::LocalStore::instance().add_friend(item));

    QTemporaryDir store_dir;
    const QString store_path = store_dir.filePath(QStringLiteral("account.json"));
    {
        QJsonObject obj;
        obj.insert(QStringLiteral("falcon_id"), QStringLiteral("self-fid"));
        obj.insert(QStringLiteral("refresh_token"), QStringLiteral("rt-self"));
        QFile f(store_path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(obj).toJson());
    }
    QSettings().setValue(QStringLiteral("desktop/account_feature_enabled"), true);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        MainWindowTestPeer::set_account_feature(window, true);
        MainWindowTestPeer::inject_account_store(window, store_path);
        ASSERT_TRUE(MainWindowTestPeer::account_signed_in(window));

        auto* friends_page = window.findChild<falcon::desktop::proto::FriendsPage*>();
        ASSERT_NE(friends_page, nullptr);
        bool ok = QMetaObject::invokeMethod(friends_page, "chat_requested",
                                            Qt::DirectConnection, Q_ARG(QString, fid));
        ASSERT_TRUE(ok);
        QApplication::processEvents();

        bool nick_found = false;
        for (const auto* w : window.findChildren<QWidget*>()) {
            if (!w->isVisibleTo(&window)) continue;
            if (w->objectName() == QStringLiteral("workspaceStrong")
                && w->accessibleName() == QStringLiteral("本地好友小周")) {
                nick_found = true;
            }
        }
        EXPECT_TRUE(nick_found) << "云端好友未返回前会话头必须已显示本地好友昵称";
        MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_friend(fid);
}

TEST(MessagesThreadHeader, OfflineKnownContactsLockComposerButLocalUnknownPresenceStaysEditable)
{
    falcon::desktop::MessagesPage page;
    page.resize(960, 640);
    page.set_account_state(true, true);
    page.show_friends();
    page.set_offline_known_ids({QStringLiteral("off-1")});
    page.set_contacts({{"on-1", "在线好友", true},
                       {"off-1", "离线好友", false},
                       {"local-1", "本地好友", false}});
    settle(page);

    auto* editor = page.findChild<QPlainTextEdit*>();
    auto* send = page.findChild<QPushButton*>(QStringLiteral("messageSendButton"));
    ASSERT_NE(editor, nullptr);
    ASSERT_NE(send, nullptr);
    const auto transfer_btn = [&]() -> QPushButton* {
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        for (auto* b : page.findChildren<QPushButton*>()) {
            if (b->text() == QStringLiteral("发送文件")) return b;
        }
        return nullptr;
    };
    const auto outgoing_bubbles = [&]() {
        int count = 0;
        for (const auto* l : page.findChildren<QLabel*>()) {
            if (l->objectName() == QStringLiteral("bubbleOutgoing")) ++count;
        }
        return count;
    };

    // online contact: input, send and send-file all enabled
    page.select_contact(QStringLiteral("on-1"));
    QApplication::processEvents();
    EXPECT_TRUE(editor->isEnabled());
    editor->setPlainText(QStringLiteral("hi online"));
    EXPECT_TRUE(send->isEnabled());
    ASSERT_NE(transfer_btn(), nullptr);
    EXPECT_TRUE(transfer_btn()->isEnabled());

    // known offline: input, send and send-file disabled, placeholder and subtitle hints, forced click emits no message
    page.select_contact(QStringLiteral("off-1"));
    QApplication::processEvents();
    EXPECT_FALSE(editor->isEnabled());
    EXPECT_EQ(editor->placeholderText(), QStringLiteral("好友离线，可查看历史消息"));
    EXPECT_FALSE(send->isEnabled());
    ASSERT_NE(transfer_btn(), nullptr);
    EXPECT_FALSE(transfer_btn()->isEnabled());
    bool offline_sub_visible = false;
    for (const auto* l : page.findChildren<QLabel*>()) {
        if (l->text() == QStringLiteral("好友离线，可查看历史消息") && l->isVisibleTo(&page)) {
            offline_sub_visible = true;
        }
    }
    EXPECT_TRUE(offline_sub_visible);

    const int before = outgoing_bubbles();
    editor->setPlainText(QStringLiteral("fake send attempt"));
    EXPECT_FALSE(send->isEnabled());
    send->click();
    EXPECT_EQ(outgoing_bubbles(), before) << "离线会话不得向 history 追加假已发消息";

    // local friend online=false is unknown presence: must not lock composer
    page.select_contact(QStringLiteral("local-1"));
    QApplication::processEvents();
    EXPECT_TRUE(editor->isEnabled());
    editor->setPlainText(QStringLiteral("hi local"));
    EXPECT_TRUE(send->isEnabled());
    ASSERT_NE(transfer_btn(), nullptr);
    EXPECT_TRUE(transfer_btn()->isEnabled());
}

TEST(MainWindowFeatureFlags, PairDialogKeepsOpenOnDaemonOffErrorUntilCancel)
{
    QSettings().setValue(QStringLiteral("desktop/account_feature_enabled"), true);
    QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);

        int stage = 0;
        bool still_open_after_error = false;
        QString error_text;
        QTimer timer;
        timer.setInterval(20);
        QObject::connect(&timer, &QTimer::timeout, &window, [&]() {
            auto* dlg = qobject_cast<falcon::desktop::proto::PairCodeDialog*>(
                QApplication::activeModalWidget());
            if (!dlg) return;
            if (stage == 0) {
                stage = 1;
                dlg->apply_scanned_code(QStringLiteral("135790"));
                for (auto* b : dlg->findChildren<QPushButton*>()) {
                    if (b->text() == QStringLiteral("连接")) { b->click(); break; }
                }
            } else if (stage == 1) {
                // if MainWindow error still used a separate QMessageBox or closed early, we would not get original PairCodeDialog here
                stage = 2;
                auto* status = dlg->findChild<QLabel*>(QStringLiteral("pairStatusLabel"));
                error_text = status ? status->text() : QString();
                still_open_after_error = dlg->isVisible() && dlg->result() != QDialog::Accepted;
                for (auto* b : dlg->findChildren<QPushButton*>()) {
                    if (b->text() == QStringLiteral("取消")) { b->click(); break; }
                }
            }
        });
        timer.start();
        MainWindowTestPeer::open_pair_dialog(window, QStringLiteral("127.0.0.1:6800"));
        timer.stop();

        EXPECT_EQ(stage, 2);
        EXPECT_TRUE(still_open_after_error) << "未开 daemon 失败原因应留在原弹窗内，弹窗不自动关";
        EXPECT_TRUE(error_text.contains(QStringLiteral("daemon 模式"))) << error_text.toStdString();
        MainWindowTestPeer::quit(window);
    }
}

TEST(NearbyRowActions, PairAndTransferSignalsCarryEndpointAndDeviceIdAndWireToMainWindow)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-near-p1"));
    falcon::desktop::PairedDevice pd;
    pd.id = QStringLiteral("dev-near-p1");
    pd.name = QStringLiteral("已配对主机");
    pd.platform = QStringLiteral("windows");
    falcon::desktop::LocalStore::instance().add_paired_device(pd);

    falcon::desktop::NearbyDevice discovered;
    discovered.instance = QStringLiteral("inst-near-1");
    discovered.name = QStringLiteral("书房新电脑");
    discovered.platform = QStringLiteral("windows");
    discovered.addresses = {QStringLiteral("192.168.50.20:6800")};
    discovered.compatible = true;
    discovered.channel = QStringLiteral("Falcon");

    // unit: button payload signals of NearbyPage
    {
        falcon::desktop::NearbyPage page;
        page.findChild<falcon::desktop::NearbyBrowser*>()->set_devices_for_test({discovered});
        settle(page);
        QString got_endpoint, got_dev_id;
        QObject::connect(&page, &falcon::desktop::NearbyPage::pair_endpoint_requested,
                         [&got_endpoint](const QString& a) { got_endpoint = a; });
        QObject::connect(&page, &falcon::desktop::NearbyPage::transfer_to_requested,
                         [&got_dev_id](const QString& id) { got_dev_id = id; });
        QPushButton* pair_btn = nullptr;
        QPushButton* send_btn = nullptr;
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        for (auto* b : page.findChildren<QPushButton*>()) {
            if (b->property("pairEndpoint").isValid()) pair_btn = b;
            if (b->property("peerDeviceId").isValid()) send_btn = b;
        }
        ASSERT_NE(pair_btn, nullptr) << "未配对 compatible 行须出「配对」按钮";
        ASSERT_NE(send_btn, nullptr) << "已配对行须出携带 device_id 的发送按钮";
        pair_btn->click();
        send_btn->click();
        EXPECT_EQ(got_endpoint, QStringLiteral("192.168.50.20:6800"));
        EXPECT_EQ(got_dev_id, QStringLiteral("dev-near-p1"));
    }

    // integration: MainWindow handles transfer_to_requested by switching to Airdrop and select_device; pair_endpoint opens dialog with endpoint
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* nearby = window.findChild<falcon::desktop::NearbyPage*>();
        ASSERT_NE(nearby, nullptr);
        ASSERT_TRUE(QMetaObject::invokeMethod(nearby, "transfer_to_requested",
                                              Qt::DirectConnection, Q_ARG(QString, QStringLiteral("dev-near-p1"))));
        QApplication::processEvents();
        auto* airdrop = window.findChild<falcon::desktop::proto::AirdropPage*>();
        ASSERT_NE(airdrop, nullptr);
        EXPECT_EQ(airdrop->selected_device_id(), QStringLiteral("dev-near-p1"));
        EXPECT_EQ(airdrop, MainWindowTestPeer::current_stack_widget(window));

        // pair_endpoint_requested -> open_pair_code_dialog(address) (dialog endpoint prefilled and auto-cancelled)
        bool endpoint_filled = false;
        QTimer timer;
        timer.setInterval(20);
        QObject::connect(&timer, &QTimer::timeout, &window, [&]() {
            auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dlg) return;
            for (auto* edit : dlg->findChildren<QLineEdit*>()) {
                if (edit->objectName() == QStringLiteral("peerEndpointEdit")
                    && edit->text() == QStringLiteral("192.168.50.20:6800")) {
                    endpoint_filled = true;
                }
            }
            dlg->reject();
        });
        timer.start();
        ASSERT_TRUE(QMetaObject::invokeMethod(nearby, "pair_endpoint_requested",
                                              Qt::DirectConnection,
                                              Q_ARG(QString, QStringLiteral("192.168.50.20:6800"))));
        timer.stop();
        EXPECT_TRUE(endpoint_filled);
        MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-near-p1"));
}

TEST(DeviceTransferPreferredTarget, OnlineMatchSkipsPickerOfflineOrMissingFallsBack)
{
    const QVector<falcon::desktop::DevicePickRow> rows = {
        {QStringLiteral("dev-online"), QStringLiteral("在线电脑"), true, {}},
        {QStringLiteral("dev-offline"), QStringLiteral("离线电脑"), false, QStringLiteral("timeout")},
    };
    EXPECT_EQ(MainWindowTestPeer::resolve_target(
                  rows, QStringLiteral("dev-online")), QStringLiteral("dev-online"));
    EXPECT_TRUE(MainWindowTestPeer::resolve_target(
                    rows, QStringLiteral("dev-offline")).isEmpty()) << "离线设备必须回落 picker";
    EXPECT_TRUE(MainWindowTestPeer::resolve_target(
                    rows, QStringLiteral("dev-missing")).isEmpty());
    EXPECT_TRUE(MainWindowTestPeer::resolve_target(
                    rows, QString()).isEmpty());
}

TEST(MainWindowFeatureFlags, FriendTransferSignalSelectsPairedReceiverByIdOrName)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-friend-mw-1"));
    falcon::desktop::PairedDevice d;
    d.id = QStringLiteral("dev-friend-mw-1");
    d.name = QStringLiteral("好友桌面机");
    d.platform = QStringLiteral("windows");
    falcon::desktop::LocalStore::instance().add_paired_device(d);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* friends_page = window.findChild<falcon::desktop::proto::FriendsPage*>();
        ASSERT_NE(friends_page, nullptr);

        // cloud friend id differs from local ledger id, but nickname matches ledger name -> match by name and preselect
        ASSERT_TRUE(QMetaObject::invokeMethod(
            friends_page, "transfer_to_friend_requested", Qt::DirectConnection,
            Q_ARG(QString, QStringLiteral("cloud-fid-xyz")),
            Q_ARG(QString, QStringLiteral("好友桌面机"))));
        QApplication::processEvents();
        auto* airdrop = window.findChild<falcon::desktop::proto::AirdropPage*>();
        ASSERT_NE(airdrop, nullptr);
        EXPECT_EQ(airdrop->selected_device_id(), QStringLiteral("dev-friend-mw-1"));
        EXPECT_EQ(airdrop, MainWindowTestPeer::current_stack_widget(window));

        // completely unmatched: keep unselected and show hint in status bar
        ASSERT_TRUE(QMetaObject::invokeMethod(
            friends_page, "transfer_to_friend_requested", Qt::DirectConnection,
            Q_ARG(QString, QStringLiteral("no-such-id")),
            Q_ARG(QString, QStringLiteral("不存在的好友"))));
        QApplication::processEvents();
        EXPECT_TRUE(airdrop->selected_device_id().isEmpty());
        EXPECT_TRUE(window.statusBar()->currentMessage().contains(QStringLiteral("请先完成配对")))
            << window.statusBar()->currentMessage().toStdString();

        MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-friend-mw-1"));
}
