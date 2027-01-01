namespace {

/// 添加存储节点弹层（原型 add-node 屏）：底部三钮形态——测试连接是
/// 原型 .btn.ghost（透明底无边框，QSS #toolButton）、保存配置 primary、
/// 取消默认描边中性钮；页脚三钮完整在弹层可见区内
class AddNodeDialogTest : public ::testing::Test {};

TEST_F(AddNodeDialogTest, FooterButtonFormsMatchPrototype)
{
    falcon::desktop::proto::AddNodeDialog dialog;
    dialog.show();

    auto* test = dialog.findChild<QPushButton*>();
    // 锚点：测试连接走 ghost（#toolButton），同 trash 页 ghost 钮先例
    QPushButton* test_button = nullptr;
    QPushButton* save_button = nullptr;
    QPushButton* cancel_button = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("测试连接")) {
            test_button = button;
        } else if (button->text() == QStringLiteral("保存配置")) {
            save_button = button;
        } else if (button->text() == QStringLiteral("取消")) {
            cancel_button = button;
        }
    }
    ASSERT_NE(test_button, nullptr);
    ASSERT_NE(save_button, nullptr);
    ASSERT_NE(cancel_button, nullptr);
    EXPECT_EQ(test_button->objectName(), QStringLiteral("toolButton"));
    EXPECT_EQ(save_button->objectName(), QStringLiteral("primaryButton"));

    // 页脚三钮可见且落在弹层可见区内（同 add 弹层判据）
    const QPoint test_bottom = test_button->mapTo(&dialog, QPoint(0, test_button->height()));
    EXPECT_LE(test_bottom.y(), dialog.height());
}

// LAN-004: a discovered storage candidate is only persisted after the real
// connection test succeeds. Clicking save before authentication emits nothing.
TEST_F(AddNodeDialogTest, CustomPresetClearsPreviousTemplateFields)
{
    falcon::desktop::proto::AddNodeDialog dialog;
    QPushButton* tpl_btn = nullptr;
    QPushButton* custom_btn = nullptr;
    QHash<QString, QLineEdit*> by_ph;
    for (auto* w : dialog.findChildren<QWidget*>()) {
        if (auto* b = qobject_cast<QPushButton*>(w)) {
            if (b->text() == QStringLiteral("飞牛 NAS")) tpl_btn = b;
            if (b->text() == QStringLiteral("自定义")) custom_btn = b;
        } else if (auto* e = qobject_cast<QLineEdit*>(w)) {
            by_ph.insert(e->placeholderText(), e);
        }
    }
    ASSERT_NE(tpl_btn, nullptr);
    ASSERT_NE(custom_btn, nullptr);
    tpl_btn->click();
    const QString name_ph = QStringLiteral("例：书房 NAS");
    const QString ep_ph = QStringLiteral("https://192.168.1.20:5006");
    const QString proto_ph = QStringLiteral("WebDAV / SMB / SFTP / S3 / FalconDaemon");
    ASSERT_TRUE(by_ph.contains(name_ph) && by_ph.contains(ep_ph) && by_ph.contains(proto_ph));
    EXPECT_FALSE(by_ph.value(name_ph)->text().isEmpty());
    custom_btn->click();
    EXPECT_TRUE(by_ph.value(name_ph)->text().isEmpty());
    EXPECT_TRUE(by_ph.value(ep_ph)->text().isEmpty());
    EXPECT_TRUE(by_ph.value(QStringLiteral("用户名 / AK"))->text().isEmpty());
    EXPECT_TRUE(by_ph.value(QStringLiteral("密码 / SK"))->text().isEmpty());
    EXPECT_TRUE(by_ph.value(QStringLiteral("区域（例如 us-east-1）"))->text().isEmpty());
    EXPECT_TRUE(by_ph.value(QStringLiteral("S3 存储桶名称"))->text().isEmpty());
    EXPECT_EQ(by_ph.value(proto_ph)->text(), QStringLiteral("WebDAV"));
}

TEST_F(AddNodeDialogTest, SecretKeyEchoModeIsPassword)
{
    falcon::desktop::proto::AddNodeDialog dialog;
    QLineEdit* secret_edit = nullptr;
    for (auto* edit : dialog.findChildren<QLineEdit*>()) {
        if (edit->placeholderText() == QStringLiteral("密码 / SK")) {
            secret_edit = edit;
            break;
        }
    }
    ASSERT_NE(secret_edit, nullptr);
    EXPECT_EQ(secret_edit->echoMode(), QLineEdit::Password);
    secret_edit->setText(QStringLiteral("top-secret-token"));
    EXPECT_EQ(secret_edit->echoMode(), QLineEdit::Password);
}

TEST_F(AddNodeDialogTest, DiscoveredStorageRequiresAuthenticationBeforeSave)
{
    falcon::desktop::NearbyDevice candidate;
    candidate.name = QStringLiteral("书房 NAS");
    candidate.channel = QStringLiteral("网络存储");
    candidate.addresses = {QStringLiteral("192.168.1.20:445")};
    candidate.service_types.insert(QStringLiteral("_smb._tcp.local"));

    falcon::desktop::proto::AddNodeDialog dialog;
    dialog.apply_discovered_storage(candidate);

    bool saved = false;
    falcon::desktop::proto::NodeDraft saved_draft;
    QObject::connect(&dialog, &falcon::desktop::proto::AddNodeDialog::save_requested,
                     [&saved, &saved_draft](const falcon::desktop::proto::NodeDraft& draft) {
                         saved = true;
                         saved_draft = draft;
                     });

    QPushButton* save = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("保存配置")) save = button;
    }
    ASSERT_NE(save, nullptr);
    EXPECT_FALSE(save->isEnabled());
    save->click();
    EXPECT_FALSE(saved);

    dialog.set_connection_verified(true);
    EXPECT_TRUE(save->isEnabled());
    save->click();
    EXPECT_TRUE(saved);
    EXPECT_EQ(saved_draft.protocol, QStringLiteral("SMB"));
    EXPECT_EQ(saved_draft.endpoint, QStringLiteral("smb://192.168.1.20:445"));
}

// LAN-004: discovery cannot turn a NAS candidate into a task-capable
// FalconDaemon node, either through the protocol field or the preset buttons.
TEST_F(AddNodeDialogTest, DiscoveredStorageCannotSwitchToTaskNodePreset)
{
    falcon::desktop::NearbyDevice candidate;
    candidate.name = QStringLiteral("书房 NAS");
    candidate.channel = QStringLiteral("网络存储");
    candidate.addresses = {QStringLiteral("192.168.1.20:445")};
    candidate.service_types.insert(QStringLiteral("_smb._tcp.local"));

    falcon::desktop::proto::AddNodeDialog dialog;
    dialog.apply_discovered_storage(candidate);

    QLineEdit* protocol = nullptr;
    for (auto* edit : dialog.findChildren<QLineEdit*>()) {
        if (edit->text() == QStringLiteral("SMB")) protocol = edit;
    }
    ASSERT_NE(protocol, nullptr);
    EXPECT_TRUE(protocol->isReadOnly());
    EXPECT_FALSE(protocol->isEnabled());

    QPushButton* daemon_preset = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("Falcon Daemon")) daemon_preset = button;
    }
    ASSERT_NE(daemon_preset, nullptr);
    EXPECT_FALSE(daemon_preset->isEnabled());
    daemon_preset->click();
    EXPECT_EQ(protocol->text(), QStringLiteral("SMB"));
}

// 托盘右键菜单装配（原型 ui-next tray-windows 屏）：项集/顺序/文案逐项
// 钉住，两个勾选项（悬浮速度窗/开机自动启动）默认态与 checkable 语义在位
TEST(AirdropSelectDeviceTest, SelectDeviceChecksMatchingPairedRowOrClears)
{
    falcon::desktop::LocalStore& store = falcon::desktop::LocalStore::instance();
    for (const auto& d : store.paired_devices()) store.remove_paired_device(d.id);
    falcon::desktop::PairedDevice a; a.id = QStringLiteral("dev-sel-a"); a.name = QStringLiteral("甲电脑");
    falcon::desktop::PairedDevice b; b.id = QStringLiteral("dev-sel-b"); b.name = QStringLiteral("乙电脑");
    store.add_paired_device(a);
    store.add_paired_device(b);
    {
        falcon::desktop::proto::AirdropPage page;
        page.select_device(QStringLiteral("dev-sel-b"));
        EXPECT_EQ(page.selected_device_id(), QStringLiteral("dev-sel-b"));
        bool checked_b = false;
        for (auto* row : page.findChildren<QPushButton*>(QStringLiteral("deviceRow"))) {
            if (row->property("falcon_item_id").toString() == QStringLiteral("dev-sel-b")) {
                checked_b = row->isChecked();
            }
        }
        EXPECT_TRUE(checked_b);

        page.select_device(QStringLiteral("not-paired-id"));
        EXPECT_TRUE(page.selected_device_id().isEmpty()) << "不在已配对台账的 id 保持未选";
    }
    store.remove_paired_device(a.id);
    store.remove_paired_device(b.id);
}

TEST(SyncSettingsDefaultsTest, MatchesPrototypePrototypeTogglesDefaults)
{
    const falcon::desktop::SyncSettings d{};
    EXPECT_FALSE(d.friend_messages);
    EXPECT_TRUE(d.download_history);
    EXPECT_FALSE(d.clipboard);
    EXPECT_FALSE(d.dictionary);
    EXPECT_FALSE(d.phrases);
}

TEST(TrayMenuTest, FloatPolicyChecksSyncOnMenuAboutToShow)
{
    int current_policy = 1;
    falcon::desktop::TrayMenuHooks hooks;
    hooks.float_policy = [&]() { return current_policy; };
    hooks.set_float_policy = [](int) {};
    QMenu* menu = falcon::desktop::build_tray_menu(nullptr, hooks, true, true);
    ASSERT_NE(menu, nullptr);

    QMenu* float_menu = nullptr;
    for (QAction* a : menu->actions()) {
        if (a->menu() && a->text() == QStringLiteral("悬浮速度窗")) float_menu = a->menu();
    }
    ASSERT_NE(float_menu, nullptr);
    ASSERT_EQ(float_menu->actions().size(), 3);

    current_policy = 0;
    QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection);
    EXPECT_TRUE(float_menu->actions()[0]->isChecked());
    EXPECT_FALSE(float_menu->actions()[1]->isChecked());
    EXPECT_FALSE(float_menu->actions()[2]->isChecked());

    current_policy = 2;
    QMetaObject::invokeMethod(float_menu, "aboutToShow", Qt::DirectConnection);
    EXPECT_FALSE(float_menu->actions()[0]->isChecked());
    EXPECT_FALSE(float_menu->actions()[1]->isChecked());
    EXPECT_TRUE(float_menu->actions()[2]->isChecked());
    menu->deleteLater();
}

TEST(TrayMenuTest, ItemListMatchesPrototype)
{
    falcon::desktop::TrayMenuHooks hooks;
    hooks.summary = []() { return QStringLiteral("2 个任务 · 1.5 MB/s"); };
    hooks.task_action_counts = []() { return qMakePair(2, 1); };
    QMenu* menu = falcon::desktop::build_tray_menu(nullptr, hooks, true, true);
    ASSERT_NE(menu, nullptr);
    EXPECT_EQ(menu->objectName(), QStringLiteral("trayMenu"));
    EXPECT_GE(menu->minimumWidth(), 232);
    auto* brand_mark = menu->findChild<QLabel*>(QStringLiteral("trayMenuMark"));
    ASSERT_NE(brand_mark, nullptr);
    const QPixmap mark_pixmap = brand_mark->pixmap(Qt::ReturnByValue);
    EXPECT_EQ(mark_pixmap.size() / mark_pixmap.devicePixelRatioF(), QSize(16, 16));
    auto* header = menu->findChild<QLabel*>(QStringLiteral("trayMenuSummary"));
    ASSERT_NE(header, nullptr);
    EXPECT_TRUE(header->text().isEmpty());
    ASSERT_TRUE(QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection));
    EXPECT_EQ(header->text(), QStringLiteral("2 个任务 · 1.5 MB/s"));

    const QStringList expected = QStringList()
        << QStringLiteral("显示 / 隐藏主界面\t左键单击")
        << QStringLiteral("新建下载\tCtrl N")
        << QStringLiteral("全部暂停")
        << QStringLiteral("继续已暂停任务")
        << QStringLiteral("展示传送码")
        << QStringLiteral("悬浮速度窗")
        << QStringLiteral("开机自动启动")
        << QStringLiteral("设置")
        << QStringLiteral("退出 Falcon");
    QStringList actual;
    int separators = 0;
    const QList<QAction*> actions = menu->actions();
    ASSERT_EQ(actions.size(), 12);  // 头部 + 9 项 + 2 分隔线
    for (const QAction* action : actions) {
        if (qobject_cast<const QWidgetAction*>(action)) {
            continue;
        }
        if (action->isSeparator()) {
            ++separators;
            continue;
        }
        actual << action->text();
    }
    EXPECT_EQ(actual, expected);
    EXPECT_EQ(separators, 2);  // after Resume paused / before Settings

    // first item is QWidgetAction header; separators at indices 5/9 (pair code and autostart grouped, settings and quit grouped),
    // float widget (7) and autostart (8) checkable with initial checked value from args; other actions not checkable
    const QList<QAction*> items = menu->actions();
    EXPECT_NE(qobject_cast<QWidgetAction*>(items.at(0)), nullptr);
    EXPECT_TRUE(items.at(5)->isSeparator());
    EXPECT_TRUE(items.at(9)->isSeparator());
    EXPECT_TRUE(items.at(7)->isCheckable());
    EXPECT_TRUE(items.at(7)->isChecked());
    EXPECT_TRUE(items.at(8)->isCheckable());
    EXPECT_TRUE(items.at(8)->isChecked());
    for (int i : {1, 2, 3, 4, 6, 10, 11}) {
        EXPECT_FALSE(items.at(i)->isCheckable()) << i;
    }

    // Icons: the prototype leaves the show/hide row icon-free and renders
    // secondary-tone icons on the other actions (including the bolt submenu).
    EXPECT_TRUE(items.at(1)->icon().isNull());
    EXPECT_FALSE(items.at(2)->icon().isNull());
    EXPECT_FALSE(items.at(3)->icon().isNull());
    EXPECT_FALSE(items.at(4)->icon().isNull());
    EXPECT_FALSE(items.at(6)->icon().isNull());
    EXPECT_FALSE(items.at(10)->icon().isNull());
    EXPECT_FALSE(items.at(11)->icon().isNull());
    delete menu;
}

TEST(DesktopFontTest, BundledFamiliesAreRegistered)
{
    const int noto_id = QFontDatabase::addApplicationFont(
        QStringLiteral(":/fonts/NotoSansSC-VF.ttf"));
    ASSERT_GE(noto_id, 0);
    EXPECT_TRUE(QFontDatabase::applicationFontFamilies(noto_id)
                    .contains(QStringLiteral("Noto Sans SC")));

    const int mono_id = QFontDatabase::addApplicationFont(
        QStringLiteral(":/fonts/JetBrainsMono-VF.ttf"));
    ASSERT_GE(mono_id, 0);
    EXPECT_TRUE(QFontDatabase::applicationFontFamilies(mono_id)
                    .contains(QStringLiteral("JetBrains Mono")));
}

} // namespace
