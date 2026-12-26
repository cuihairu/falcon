// ============================================================
// UI-RD-002 好友屏对照：.avatar 首字母头像盘、.friend-row 行形态
// （.btn.sm 行内钮、行分隔线末行免除）、节头两行（h3 + tiny 副行）
// ============================================================

class FriendsPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        LocalStore& store = LocalStore::instance();
        FriendRequest request;
        request.id = QStringLiteral("req-lin");
        request.name = QStringLiteral("lin");
        request.message = QStringLiteral("通过匹配码请求添加");
        request.created_at = 1760000000;
        ASSERT_TRUE(store.add_friend_request(request));
        ASSERT_TRUE(store.add_friend(
            make_friend(QStringLiteral("fr-zhang"), QStringLiteral("zhang"), 2,
                        QStringLiteral("最近传送 3 天前"))));
        ASSERT_TRUE(store.add_friend(
            make_friend(QStringLiteral("fr-wang"), QStringLiteral("wang"), 1,
                        QStringLiteral("最近传送 昨天"))));
        ASSERT_TRUE(store.add_friend(
            make_friend(QStringLiteral("fr-chen"), QStringLiteral("chen"), 3,
                        QStringLiteral("在 1 个分享组中"))));
        page_ = std::make_unique<falcon::desktop::proto::FriendsPage>();
    }

    void TearDown() override
    {
        LocalStore& store = LocalStore::instance();
        for (const Friend& item : store.friends()) {
            store.remove_friend(item.id);
        }
        for (const FriendRequest& request : store.friend_requests()) {
            store.resolve_friend_request(request.id, false);
        }
    }

    static Friend make_friend(const QString& id, const QString& name,
                              int device_count, const QString& note)
    {
        Friend item;
        item.id = id;
        item.name = name;
        item.device_count = device_count;
        item.note = note;
        item.added_at = 1760000000;
        return item;
    }

    static QWidget* find_row_by_button(const QWidget& page, const QString& text)
    {
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button->parentWidget();
            }
        }
        return nullptr;
    }

    std::unique_ptr<falcon::desktop::proto::FriendsPage> page_;
};

TEST_F(FriendsPageTest, LocalTransferEmitsSignalWithoutFakeShareRecord)
{
    int transfer_sig = 0;
    QString got_id, got_name;
    QObject::connect(page_.get(), &proto::FriendsPage::transfer_to_friend_requested,
                     [&](const QString& id, const QString& name) {
                         ++transfer_sig; got_id = id; got_name = name;
                     });
    QPushButton* transfer = nullptr;
    for (auto* b : page_->findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("传送文件")
            && b->property("falcon_item_id").toString() == QStringLiteral("fr-zhang")) {
            transfer = b;
        }
    }
    ASSERT_NE(transfer, nullptr);
    EXPECT_TRUE(transfer->isEnabled()) << "本地好友 presence 未知不强制禁用";
    const int records_before = LocalStore::instance().share_records().size();

    // inline button order: Message then Send file
    QWidget* actions = transfer->parentWidget();
    ASSERT_NE(actions, nullptr);
    QStringList order;
    for (int i = 0; i < actions->layout()->count(); ++i) {
        if (auto* w = actions->layout()->itemAt(i)->widget()) {
            if (auto* b = qobject_cast<QPushButton*>(w)) order << b->text();
        }
    }
    ASSERT_GE(order.size(), 2);
    EXPECT_EQ(order.at(0), QStringLiteral("发消息"));
    EXPECT_EQ(order.at(1), QStringLiteral("传送文件"));

    transfer->click();
    EXPECT_EQ(transfer_sig, 1);
    EXPECT_EQ(got_id, QStringLiteral("fr-zhang"));
    EXPECT_EQ(got_name, QStringLiteral("zhang"));
    EXPECT_EQ(LocalStore::instance().share_records().size(), records_before)
        << "点传送文件不再写「本机演示」假分享记录";
}

TEST_F(FriendsPageTest, AvatarPlatesUseFirstLetterRoundForm)
{
    const auto plates = page_->findChildren<QLabel*>(QStringLiteral("avatarPlate"));
    ASSERT_EQ(plates.size(), 4); // 1 请求 + 3 好友
    QSet<QString> letters;
    for (const QLabel* plate : plates) {
        ASSERT_EQ(plate->size(), QSize(36, 36));
        letters.insert(plate->text());
    }
    // 原型 .avatar 首字母：lin/zhang/wang/chen → L/Z/W/C（此前 ◉/F 固定字符）
    EXPECT_TRUE(letters.contains(QStringLiteral("L")));
    EXPECT_TRUE(letters.contains(QStringLiteral("Z")));
    EXPECT_TRUE(letters.contains(QStringLiteral("W")));
    EXPECT_TRUE(letters.contains(QStringLiteral("C")));
}

TEST_F(FriendsPageTest, RequestRowButtonsUseSmallForms)
{
    QPushButton* reject = nullptr;
    QPushButton* accept = nullptr;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("忽略")) {
            reject = button;
        }
        if (button->text() == QStringLiteral("接受")) {
            accept = button;
        }
    }
    ASSERT_NE(reject, nullptr);
    ASSERT_NE(accept, nullptr);
    // 原型 .friend-row：忽略 = .btn.sm、接受 = .btn.sm.primary（小号主钮）
    EXPECT_EQ(reject->objectName(), QStringLiteral("smButton"));
    EXPECT_EQ(accept->objectName(), QStringLiteral("primaryButton"));
    EXPECT_TRUE(accept->property("btnSm").toBool());
}

TEST_F(FriendsPageTest, FriendRowsCarryInlineTransferAndDelete)
{
    int transfer = 0;
    int remove = 0;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("传送文件")) {
            EXPECT_EQ(button->objectName(), QStringLiteral("smButton"));
            ++transfer;
        }
        if (button->text() == QStringLiteral("删除")) {
            // 生产自有本地 CRUD（原型无此动作）：并入行内，ghost danger 形态
            EXPECT_EQ(button->objectName(), QStringLiteral("smButton"));
            EXPECT_TRUE(button->property("dangerRole").toBool());
            ++remove;
        }
    }
    EXPECT_EQ(transfer, 3);
    EXPECT_EQ(remove, 3);
    // 删除钮在行内（与传送文件同一父容器），不再独占一行
    QWidget* row = find_row_by_button(*page_, QStringLiteral("传送文件"));
    ASSERT_NE(row, nullptr);
    bool same_row = false;
    for (auto* button : row->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("删除")) {
            same_row = true;
        }
    }
    EXPECT_TRUE(same_row);
}

TEST_F(FriendsPageTest, CardHeadersUseTwoLinePrototypeForm)
{
    const QStringList texts = {
        QStringLiteral("好友请求"),
        QStringLiteral("1 条待处理"),
        QStringLiteral("我的好友"),
        QStringLiteral("3 人 · 好友之间可直接隔空传送，无需每次输码"),
    };
    for (const QString& text : texts) {
        bool found = false;
        for (auto* label : page_->findChildren<QLabel*>()) {
            if (label->text() == text) {
                found = true;
            }
        }
        EXPECT_TRUE(found) << "missing label: " << qPrintable(text);
    }
}

// 原型好友页头「添加好友」是 .btn.sm（带 #i-plus 小号描边钮），不是主按钮。
TEST_F(FriendsPageTest, HeaderAddButtonUsesSmallForm)
{
    QPushButton* add = nullptr;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("添加好友")) {
            add = button;
        }
    }
    ASSERT_NE(add, nullptr);
    EXPECT_EQ(add->objectName(), QStringLiteral("smButton"));
    EXPECT_FALSE(add->icon().isNull()) << "原型主操作带 plus 图标";
}

TEST_F(FriendsPageTest, RowSeparatorsSkipLastRow)
{
    // 原型 .friend-row 行间分隔线：末行免除——3 好友行出 2 条；单请求行 0 条
    EXPECT_EQ(page_->findChildren<QWidget*>(QStringLiteral("friendRow")).size(), 2);
}

// ============================================================
// UI-RD-002 account 屏：资料行大头像、纯文本统计列、芯片步骤条、
// 节头两行化（原型 .avatar.lg / .profile-stats / .flow .step）
// ============================================================

class AccountPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        profile.id = QStringLiteral("8f2c9a1d");
        profile.nickname = QStringLiteral("Falcon 用户");
        profile.phone = QStringLiteral("138****0000");
        profile.logged_in = false;
        profile.updated_at = 1760000000;
        store.save_profile(profile);
        ASSERT_TRUE(store.add_friend(
            make_friend(QStringLiteral("fr-zhang"), QStringLiteral("zhang"))));
        page_ = std::make_unique<falcon::desktop::proto::AccountPage>();
    }

    void TearDown() override
    {
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        store.save_profile(profile);
        for (const Friend& item : store.friends()) {
            store.remove_friend(item.id);
        }
    }

    static Friend make_friend(const QString& id, const QString& name)
    {
        Friend item;
        item.id = id;
        item.name = name;
        item.device_count = 1;
        item.note = QStringLiteral("最近传送 昨天");
        item.added_at = 1760000000;
        return item;
    }

    std::unique_ptr<falcon::desktop::proto::AccountPage> page_;
};

TEST_F(AccountPageTest, ProfileAvatarUsesLargeRoundPlate)
{
    // 原型 .avatar.lg：60×60 圆盘（半径 30）+ avatarLg 属性挂 QSS 变体
    const auto plates = page_->findChildren<QLabel*>(QStringLiteral("avatarPlate"));
    ASSERT_EQ(plates.size(), 1);
    auto* avatar = plates.front();
    EXPECT_EQ(avatar->property("avatarLg").toBool(), true);
    EXPECT_EQ(avatar->width(), 60);
    EXPECT_EQ(avatar->height(), 60);
    EXPECT_EQ(avatar->text(), QStringLiteral("F"));
}

TEST_F(AccountPageTest, ProfileStatsUsePlainAccentColumns)
{
    // 原型 .profile-stats 是纯文本数字列（accent 18px），不是 stat_card 卡片：
    // 4 个 #profileStatValue，且统计条内不含嵌套 summaryCard 卡
    const auto values = page_->findChildren<QLabel*>(QStringLiteral("profileStatValue"));
    ASSERT_EQ(values.size(), 4);
    auto* stats = page_->findChild<QWidget*>(QStringLiteral("profileStats"));
    ASSERT_NE(stats, nullptr);
    EXPECT_EQ(stats->findChildren<QWidget*>(QStringLiteral("summaryCard")).size(), 0);
}

TEST_F(AccountPageTest, ProfileRowCarriesIdAndLoginMethod)
{
    // 原型资料行副行「ID: … · 登录方式」：本地模式落「本地模式」
    bool found = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("8f2c9a1d"))) {
            EXPECT_NE(label->text().indexOf(QStringLiteral("本地模式")), -1);
            found = true;
        }
    }
    EXPECT_TRUE(found);
}

TEST_F(AccountPageTest, DeviceManageViewScrollsOrSignalsInsteadOfFriends)
{
    int friends = 0, device_req = 0;
    QObject::connect(page_.get(), &proto::AccountPage::friends_requested, [&friends]() { ++friends; });
    QObject::connect(page_.get(), &proto::AccountPage::device_management_requested,
                     [&device_req]() { ++device_req; });
    bool title_found = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("登录设备管理")) title_found = true;
    }
    EXPECT_TRUE(title_found);
    QPushButton* view_btn = nullptr;
    for (auto* b : page_->findChildren<QPushButton*>()) {
        if (b->property("deviceManageView").toBool()) view_btn = b;
    }
    ASSERT_NE(view_btn, nullptr);
    // unsigned / no session card: emit device_management_requested, no longer emit friends_requested
    view_btn->click();
    EXPECT_EQ(friends, 0);
    EXPECT_EQ(device_req, 1);
}

TEST_F(AccountPageTest, SecurityHeaderTwoLineAndDeviceRowSuffix)
{
    // 节头两行化：「账号安全」标题 +「登录方式与可信设备管理」副行；
    // 设备管理副行带「移除后需重新配对」后缀（原型语义）
    bool has_title = false;
    bool has_caption = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("账号安全")) {
            has_title = true;
        }
        if (label->text() == QStringLiteral("登录方式与可信设备管理")) {
            has_caption = true;
        }
        if (label->text().contains(QStringLiteral("移除后需重新配对"))) {
            EXPECT_NE(label->text().indexOf(QStringLiteral("台设备已配对")), -1);
        }
    }
    EXPECT_TRUE(has_title);
    EXPECT_TRUE(has_caption);
}

TEST_F(AccountPageTest, ProfileOpensFromAccountCard)
{
    int opened = 0;
    QObject::connect(page_.get(), &proto::AccountPage::home_requested, [&opened] { ++opened; });
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("我的主页")) button->click();
    }
    EXPECT_EQ(opened, 1);
}

TEST_F(AccountPageTest, RelationsHeaderTwoLineAndEditButtonSmallForm)
{
    // 关系能力节头两行化 + 编辑资料走 .btn.sm（#smButton）
    bool has_relations_caption = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("本机数据可用")) {
            has_relations_caption = true;
        }
    }
    EXPECT_TRUE(has_relations_caption);
    bool has_sm_edit = false;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("编辑资料")) {
            EXPECT_EQ(button->objectName(), QStringLiteral("smButton"));
            has_sm_edit = true;
        }
    }
    EXPECT_TRUE(has_sm_edit);
}

// ============================================================
// 账号页接账号服务端（ACC-SRV-004）：设备节渲染 / 确认 / 解绑
// 真 QTcpServer 假 accountd + 注入 NAM 的 AccountClient + 真页面。
// ============================================================

class AccountPageServerTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(server_.start());
        client_ = std::make_unique<AccountClient>(&nam_);
        client_->set_server_url(server_.url());
        client_->set_store_path(QDir(temp_dir_.path()).filePath("account_identity.json"));
        page_ = std::make_unique<proto::AccountPage>();
        page_->set_account_client(client_.get());
        // gtest fixture 非 QObject：上下文取 client_（QObject），lambda 设标志
        QObject::connect(client_.get(), &AccountClient::devices_loaded,
                         client_.get(),
                         [this](const QList<BoundDevice>&, const QList<PendingDevice>&) {
                             devices_arrived_ = true;
                         });
        QObject::connect(client_.get(), &AccountClient::sessions_loaded,
                         client_.get(),
                         [this](const QList<AccountSession>&) {
                             ++session_responses_;
                         });
        QObject::connect(client_.get(), &AccountClient::sessions_failed,
                         client_.get(),
                         [this](const QString&, const QString& message) {
                             ++session_failures_;
                             last_session_error_ = message;
                         });
    }

    void TearDown() override
    {
        client_.reset();
        server_.close();
    }

    /// 邮箱验证码登录换取令牌（signed_in 后页面设备节才有内容）
    void sign_in()
    {
        server_.set_next_result(verify_ok());
        client_->verify_code("a@b.com", "123456", "register");
        ASSERT_TRUE(falcon::desktop::test::spin_until(
            [this]() { return client_->is_signed_in(); }));
    }

    /// 装一台待确认 + 一台已绑定设备，触发页面设备节重渲染
    void seed_devices()
    {
        server_.set_handler([](const RecordedRequest& req) {
            if (req.method == "GET" && req.path == "/api/v1/devices") {
                QJsonObject pending;
                pending["id"] = "dev_pending";
                pending["display_code"] = "A7F3K2";
                pending["name"] = "书房 Mac";
                QJsonObject bound;
                bound["id"] = "dev_bound";
                bound["name"] = "客厅 Windows";
                bound["fingerprint"] = "fp-abc123";
                QJsonArray pending_arr;
                pending_arr.append(pending);
                QJsonArray bound_arr;
                bound_arr.append(bound);
                QJsonObject obj;
                obj["devices"] = bound_arr;
                obj["pending"] = pending_arr;
                return json_result(200, obj);
            }
            return json_result(204, QJsonObject());
        });
        devices_arrived_ = false;
        client_->fetch_devices();
        ASSERT_TRUE(falcon::desktop::test::spin_until(
            [this]() { return devices_arrived_; }));
    }

    /// 装当前会话与另一设备会话，并为远程注销提供可读回列表。
    void seed_sessions()
    {
        session_rows_ = QJsonArray();
        QJsonObject current_device;
        current_device["id"] = "dev_current";
        current_device["name"] = "本机 Windows";
        QJsonObject current;
        current["id"] = "ses_current";
        current["device"] = current_device;
        current["current"] = true;
        current["created_at"] = 1765700000000LL;
        current["last_seen_at"] = 1765700100000LL;
        session_rows_.append(current);

        QJsonObject remote_device;
        remote_device["id"] = "dev_remote";
        remote_device["name"] = "书房 Mac";
        QJsonObject remote;
        remote["id"] = "ses_remote";
        remote["device"] = remote_device;
        remote["current"] = false;
        remote["created_at"] = 1765600000000LL;
        remote["last_seen_at"] = 1765690000000LL;
        session_rows_.append(remote);

        server_.set_handler([this](const RecordedRequest& req) {
            if (req.method == "GET" && req.path == "/api/v1/sessions") {
                QJsonObject body;
                body["sessions"] = session_rows_;
                return json_result(200, body);
            }
            const QString prefix = QStringLiteral("/api/v1/sessions/");
            if (req.method == "DELETE" && req.path.startsWith(prefix)) {
                const QString id = req.path.mid(prefix.size());
                QJsonArray remaining;
                for (const auto& row : session_rows_) {
                    if (row.toObject().value(QStringLiteral("id")).toString() != id) {
                        remaining.append(row);
                    }
                }
                session_rows_ = remaining;
                return json_result(204, QJsonObject());
            }
            return json_result(204, QJsonObject());
        });

        const int responses_before = session_responses_;
        client_->fetch_sessions();
        ASSERT_TRUE(falcon::desktop::test::spin_until([this, responses_before]() {
            return session_responses_ > responses_before;
        }));
    }

    /// 按文本找按钮（页面内唯一）
    QPushButton* find_button(const QString& text)
    {
        for (auto* button : page_->findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    /// 假服务器是否收到某条请求
    bool server_saw(const QString& method, const QString& path)
    {
        for (const auto& r : server_.requests()) {
            if (r.method == method && r.path == path) {
                return true;
            }
        }
        return false;
    }

    falcon::desktop::test::FakeAccountd server_;
    QNetworkAccessManager nam_;
    std::unique_ptr<AccountClient> client_;
    std::unique_ptr<proto::AccountPage> page_;
    QTemporaryDir temp_dir_;
    bool devices_arrived_ = false;
    int session_responses_ = 0;
    int session_failures_ = 0;
    QString last_session_error_;
    QJsonArray session_rows_;
};

TEST_F(AccountPageServerTest, DeviceSectionHiddenBeforeLogin)
{
    // 未登录时账号页不渲染云端设备节（build_device_section 早返回）
    for (auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_NE(label->text(), QStringLiteral("云端可信设备"));
    }
}

TEST_F(AccountPageServerTest, CloudProfileIsLoadedAndRenderedOnTheAccountPage)
{
    server_.set_handler([](const RecordedRequest& req) {
        if (req.method == "POST" && req.path == "/api/v1/auth/verify-code") {
            return verify_ok();
        }
        if (req.method == "GET" && req.path == "/api/v1/profile") {
            QJsonObject profile;
            profile["falcon_id"] = "falcon_cloud_123";
            profile["email"] = "cloud@example.com";
            profile["nickname"] = "云端昵称";
            return json_result(200, profile);
        }
        return json_result(204, QJsonObject());
    });
    sign_in();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this]() {
        return client_->identity().nickname == QStringLiteral("云端昵称");
    }));

    bool rendered_cloud_name = false;
    bool rendered_cloud_id = false;
    for (const auto* label : page_->findChildren<QLabel*>()) {
        if (label->objectName() == QStringLiteral("rowLabel")
            && label->text() == QStringLiteral("云端昵称")) {
            rendered_cloud_name = true;
        }
        if (label->text().contains(QStringLiteral("falcon_cloud_123"))) {
            rendered_cloud_id = true;
        }
    }
    EXPECT_TRUE(rendered_cloud_name);
    EXPECT_TRUE(rendered_cloud_id);

}

TEST_F(AccountPageServerTest, DeviceSectionRendersAfterLoginAndFetch)
{
    sign_in();
    seed_devices();

    bool has_title = false;
    bool has_caption = false;
    bool has_pending = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("云端可信设备")) {
            has_title = true;
        }
        if (label->text() == QStringLiteral("账号服务端记录的登录设备：可确认新设备、解绑旧设备")) {
            has_caption = true;
        }
        if (label->text().contains(QStringLiteral("A7F3K2"))) {
            has_pending = true;
        }
    }
    EXPECT_TRUE(has_title);
    EXPECT_TRUE(has_caption);
    EXPECT_TRUE(has_pending);
}

TEST_F(AccountPageServerTest, ConfirmButtonPostsDeviceConfirmWithBearer)
{
    sign_in();
    seed_devices();

    // 待确认行「确认」按钮：点击 → POST /devices/dev_pending/confirm，带 Bearer
    QPushButton* confirm_button = find_button(QStringLiteral("确认"));
    ASSERT_NE(confirm_button, nullptr);
    confirm_button->click();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this]() {
        return server_saw(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/devices/dev_pending/confirm"));
    }));

    EXPECT_TRUE(server_saw("POST", "/api/v1/devices/dev_pending/confirm"));
    bool bearer_ok = false;
    for (const auto& r : server_.requests()) {
        if (r.method == "POST" && r.path == "/api/v1/devices/dev_pending/confirm") {
            bearer_ok = r.authorization.startsWith("Bearer at_1");
        }
    }
    EXPECT_TRUE(bearer_ok);
}

TEST_F(AccountPageServerTest, RevokeButtonDeletesDeviceWithBearer)
{
    sign_in();
    seed_devices();

    // 已绑定行「解绑」按钮：点击 → DELETE /devices/dev_bound，带 Bearer
    QPushButton* revoke_button = find_button(QStringLiteral("解绑"));
    ASSERT_NE(revoke_button, nullptr);
    revoke_button->click();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this]() {
        return server_saw(QStringLiteral("DELETE"),
                          QStringLiteral("/api/v1/devices/dev_bound"));
    }));

    EXPECT_TRUE(server_saw("DELETE", "/api/v1/devices/dev_bound"));
    bool bearer_ok = false;
    for (const auto& r : server_.requests()) {
        if (r.method == "DELETE" && r.path == "/api/v1/devices/dev_bound") {
            bearer_ok = r.authorization.startsWith("Bearer at_1");
        }
    }
    EXPECT_TRUE(bearer_ok);
}

TEST_F(AccountPageServerTest, LoginSessionsShowCurrentAndRemoteDevices)
{
    sign_in();
    seed_sessions();

    bool current_visible = false;
    bool remote_visible = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        current_visible |= label->text() == QStringLiteral("本机 Windows");
        remote_visible |= label->text() == QStringLiteral("书房 Mac");
    }
    EXPECT_TRUE(current_visible);
    EXPECT_TRUE(remote_visible);
    auto* revoke = find_button(QStringLiteral("注销此会话"));
    ASSERT_NE(revoke, nullptr);
    EXPECT_EQ(revoke->property("falcon_item_id").toString(),
              QStringLiteral("ses_remote"));
    EXPECT_EQ(page_->findChildren<QPushButton*>(
                  QStringLiteral("revokeSessionButton")).size(),
              1);
    EXPECT_NE(find_button(QStringLiteral("退出")), nullptr);
}

TEST_F(AccountPageServerTest, SignedInDeviceManageViewScrollsToSessionsCard)
{
    sign_in();
    seed_sessions();
    int friends = 0, device_req = 0;
    QObject::connect(page_.get(), &proto::AccountPage::friends_requested, [&friends]() { ++friends; });
    QObject::connect(page_.get(), &proto::AccountPage::device_management_requested,
                     [&device_req]() { ++device_req; });
    auto* card = page_->findChild<QWidget*>(QStringLiteral("accountSessionsCard"));
    ASSERT_NE(card, nullptr);

    bool session_sub = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("个登录会话"))) session_sub = true;
    }
    EXPECT_TRUE(session_sub) << "已登录副行须用会话数";

    QPushButton* view_btn = nullptr;
    for (auto* b : page_->findChildren<QPushButton*>()) {
        if (b->property("deviceManageView").toBool()) view_btn = b;
    }
    ASSERT_NE(view_btn, nullptr);
    view_btn->click();
    EXPECT_EQ(friends, 0);
    EXPECT_EQ(device_req, 0) << "有本页会话卡时只滚动定位不跳页";
    EXPECT_TRUE(card->property("scrollTargetRequested").toBool());
}

TEST_F(AccountPageServerTest, RevokingRemoteSessionDeletesItAndRefreshesTheList)
{
    sign_in();
    seed_sessions();

    QPushButton* revoke = find_button(QStringLiteral("注销此会话"));
    ASSERT_NE(revoke, nullptr);
    EXPECT_EQ(revoke->property("falcon_item_id").toString(),
              QStringLiteral("ses_remote"));
    const int responses_before_revoke = session_responses_;
    revoke->click();

    ASSERT_TRUE(falcon::desktop::test::spin_until([this, responses_before_revoke]() {
        return session_responses_ > responses_before_revoke
               && find_button(QStringLiteral("注销此会话")) == nullptr;
    }));
    EXPECT_TRUE(server_saw("DELETE", "/api/v1/sessions/ses_remote"));

    bool current_visible = false;
    bool remote_visible = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        current_visible |= label->text() == QStringLiteral("本机 Windows");
        remote_visible |= label->text() == QStringLiteral("书房 Mac");
    }
    EXPECT_TRUE(current_visible);
    EXPECT_FALSE(remote_visible);

    bool bearer_ok = false;
    for (const auto& req : server_.requests()) {
        if (req.method == "DELETE" && req.path == "/api/v1/sessions/ses_remote") {
            bearer_ok = req.authorization.startsWith("Bearer at_1");
        }
    }
    EXPECT_TRUE(bearer_ok);
}

TEST_F(AccountPageServerTest, FailedSessionFetchShowsAnErrorInsteadOfAnEmptyList)
{
    sign_in();
    server_.set_handler([](const RecordedRequest& req) {
        if (req.method == "GET" && req.path == "/api/v1/sessions") {
            return error_result(503, "temporarily_unavailable", "try again later");
        }
        return json_result(204, QJsonObject());
    });
    const int failures_before = session_failures_;
    client_->fetch_sessions();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this, failures_before]() {
        return session_failures_ > failures_before;
    }));

    bool shows_error = false;
    bool claims_empty = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        shows_error |= label->text().contains(last_session_error_);
        claims_empty |= label->text() == QStringLiteral("暂无其他登录会话");
    }
    EXPECT_TRUE(shows_error);
    EXPECT_FALSE(claims_empty);
}

TEST_F(AccountPageServerTest, LogoutButtonRevokesTheCurrentSession)
{
    sign_in();
    ASSERT_NE(find_button(QStringLiteral("退出")), nullptr);

    find_button(QStringLiteral("退出"))->click();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this]() {
        return !client_->is_signed_in()
               && find_button(QStringLiteral("登录")) != nullptr;
    }));

    EXPECT_TRUE(server_saw("POST", "/api/v1/auth/logout"));
    EXPECT_EQ(find_button(QStringLiteral("退出")), nullptr);
    EXPECT_EQ(find_button(QStringLiteral("注销此会话")), nullptr);
}

// ============================================================
// 好友/分享组页接账号服务端（ACC-SRV-005 / UI-SOC-001、003~006）
// 真 QTcpServer 假 accountd + 注入 NAM 的 AccountClient + 真页面；
// 动作路由（POST/DELETE 路径 + Bearer 头）与云端节渲染逐条钉住。
// ============================================================

namespace {

class SocialCloudPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(server_.start());
        client_ = std::make_unique<AccountClient>(&nam_);
        client_->set_server_url(server_.url());
        client_->set_store_path(QDir(temp_dir_.path()).filePath("account_identity.json"));
        // 登录一律走 verify_ok（客户端登录换取 at_1/rt_1）
        server_.set_next_result(verify_ok());
    }

    void TearDown() override
    {
        client_.reset();
        server_.close();
    }

    /// 装一套脚本化路由：登录 + 关系/组的读写面。动作后客户端会重拉
    /// 对应 GET，路由对 GET 恒回同一份快照。
    void route_relational(const QJsonObject& friends_requests_body,
                          const QJsonObject& friends_body,
                          const QJsonObject& groups_body)
    {
        // 按值捕获：入参绑定到 SetUp 局部量，SetUp 返回后即失效，
        // 引用捕获会让 lambda 在请求到达时读已销毁的栈。
        server_.set_handler([friends_requests_body, friends_body, groups_body](
            const RecordedRequest& req) -> ScriptResult {
            if (req.method == "POST" && req.path == "/api/v1/auth/verify-code") {
                return verify_ok();
            }
            if (req.method == "GET" && req.path == "/api/v1/friends/requests") {
                return json_result(200, friends_requests_body);
            }
            if (req.method == "GET" && req.path == "/api/v1/friends") {
                return json_result(200, friends_body);
            }
            if (req.method == "GET" && req.path == "/api/v1/groups") {
                return json_result(200, groups_body);
            }
            // 所有 POST/DELETE/PUT 动作：200（客户端据此重拉 GET）
            return json_result(200, QJsonObject());
        });
    }

    /// 邮箱验证码登录换取令牌（sign_in 后页面才有云端节）
    void sign_in()
    {
        client_->verify_code("a@b.com", "123456", "register");
        ASSERT_TRUE(spin_until([this]() { return client_->is_signed_in(); }));
    }

    /// 按文本找按钮
    QPushButton* find_button(const QString& text)
    {
        for (auto* button : page_view_->findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    /// 按文本 + 行标识 property 找按钮（好友/组行携带 falcon_id 或组 id）
    QPushButton* find_button_with_id(const QString& text, const QString& id)
    {
        for (auto* button : page_view_->findChildren<QPushButton*>()) {
            if (button->text() == text
                && button->property("falcon_item_id").toString() == id) {
                return button;
            }
        }
        return nullptr;
    }

    /// 等待云端节渲染出某段文本（异步拉取完成后页面才重渲染）
    bool wait_for_label(const QString& text)
    {
        return spin_until([this, text]() {
            for (auto* label : page_view_->findChildren<QLabel*>()) {
                if (label->text() == text) {
                    return true;
                }
            }
            return false;
        });
    }

    /// 等待带指定 id 的动作按钮出现
    bool wait_for_button_with_id(const QString& text, const QString& id)
    {
        return spin_until([this, text, id]() {
            return find_button_with_id(text, id) != nullptr;
        });
    }

    /// 等待出现包含指定子串的文案（例如轮换后的「待回填密文」提示）
    bool wait_for_text_containing(const QString& needle)
    {
        return spin_until([this, needle]() {
            for (auto* label : page_view_->findChildren<QLabel*>()) {
                if (label->text().contains(needle)) {
                    return true;
                }
            }
            return false;
        });
    }

    /// 假服务器是否收到某条请求
    bool server_saw(const QString& method, const QString& path)
    {
        for (const auto& r : server_.requests()) {
            if (r.method == method && r.path == path) {
                return true;
            }
        }
        return false;
    }

    /// 找带某 method/path 的请求上的 Bearer 头
    bool bearer_ok(const QString& method, const QString& path)
    {
        for (const auto& r : server_.requests()) {
            if (r.method == method && r.path == path) {
                return r.authorization.startsWith("Bearer at_1");
            }
        }
        return false;
    }

    FakeAccountd server_;
    QNetworkAccessManager nam_;
    std::unique_ptr<AccountClient> client_;
    QTemporaryDir temp_dir_;
    /// 派生 fixture 持有的页面（基类按钮查询以此为目标）
    QWidget* page_view_ = nullptr;
};

} // namespace

// ---- 好友页云端节 ----

class FriendsCloudPageTest : public SocialCloudPageTest {
protected:
    void SetUp() override
    {
        SocialCloudPageTest::SetUp();
        // 服务端事实源：1 条 incoming（id=42，来自 1234567/Alice）、1 条
        // outgoing（id=43，发给 7654321/Bob）、2 个云端好友（version=7）
        QJsonObject in_req;
        in_req["id"] = 42;
        QJsonObject from;
        from["falcon_id"] = "1234567";
        from["nickname"] = "Alice";
        in_req["from"] = from;
        QJsonObject out_req;
        out_req["id"] = 43;
        QJsonObject to;
        to["falcon_id"] = "7654321";
        to["nickname"] = "Bob";
        out_req["to"] = to;
        QJsonObject requests_body;
        requests_body["incoming"] = QJsonArray{in_req};
        requests_body["outgoing"] = QJsonArray{out_req};

        QJsonObject f1;
        f1["falcon_id"] = "7654321";
        f1["nickname"] = "Bob";
        f1["online"] = true;
        QJsonObject f2;
        f2["falcon_id"] = "1111222";
        f2["nickname"] = "Carol";
        f2["online"] = false;
        QJsonObject friends_body;
        friends_body["version"] = 7;
        friends_body["friends"] = QJsonArray{f1, f2};

        route_relational(requests_body, friends_body, QJsonObject());
        page_ = std::make_unique<proto::FriendsPage>();
        page_->set_account_client(client_.get());
        page_view_ = page_.get();
    }

    void TearDown() override
    {
        page_.reset();
        page_view_ = nullptr;
        SocialCloudPageTest::TearDown();
    }

    std::unique_ptr<proto::FriendsPage> page_;
};

TEST_F(FriendsCloudPageTest, OfflineCloudFriendTransferDisabledAndNoFakeRecord)
{
    sign_in();
    ASSERT_TRUE(wait_for_label(QStringLiteral("云端好友（账号服务端）")));

    int sig_count = 0;
    QString got_id, got_name;
    QObject::connect(page_.get(), &proto::FriendsPage::transfer_to_friend_requested,
                     [&](const QString& id, const QString& name) {
                         ++sig_count; got_id = id; got_name = name;
                     });
    QPushButton* bob = nullptr;
    QPushButton* carol = nullptr;
    for (auto* b : page_->findChildren<QPushButton*>()) {
        if (b->text() != QStringLiteral("传送文件")) continue;
        const QString fid = b->property("falcon_item_id").toString();
        if (fid == QStringLiteral("7654321")) bob = b;
        if (fid == QStringLiteral("1111222")) carol = b;
    }
    ASSERT_NE(bob, nullptr);
    ASSERT_NE(carol, nullptr);
    EXPECT_TRUE(bob->isEnabled());
    EXPECT_FALSE(carol->isEnabled()) << "云端离线好友「传送文件」必须禁用";

    const int before_records = LocalStore::instance().share_records().size();
    carol->click();
    EXPECT_EQ(sig_count, 0);
    bob->click();
    EXPECT_EQ(sig_count, 1);
    EXPECT_EQ(got_id, QStringLiteral("7654321"));
    EXPECT_EQ(got_name, QStringLiteral("Bob"));
    EXPECT_EQ(LocalStore::instance().share_records().size(), before_records);

    QWidget* actions = bob->parentWidget();
    QStringList order;
    for (int i = 0; i < actions->layout()->count(); ++i) {
        if (auto* w = actions->layout()->itemAt(i)->widget()) {
            if (auto* b = qobject_cast<QPushButton*>(w)) order << b->text();
        }
    }
    ASSERT_GE(order.size(), 2);
    EXPECT_EQ(order.at(0), QStringLiteral("发消息"));
    EXPECT_EQ(order.at(1), QStringLiteral("传送文件"));
}

TEST_F(FriendsCloudPageTest, CloudSectionHiddenBeforeLogin)
{
    // 未登录：不渲染云端好友节（set_account_client 未触发拉取）
    for (auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_NE(label->text(), QStringLiteral("云端好友（账号服务端）"));
    }
}

TEST_F(FriendsCloudPageTest, CloudSectionRendersAfterLoginAndFetch)
{
    sign_in();  // set_account_client 已在 SetUp 触发拉取
    ASSERT_TRUE(wait_for_label(QStringLiteral("云端好友（账号服务端）")));

    // 在线好友提供会话入口，云端来源由分区标题展示。
    bool has_chat = false;
    for (auto* button : page_->findChildren<QPushButton*>())
        has_chat |= button->text() == QStringLiteral("发消息");
    EXPECT_TRUE(has_chat);

    // incoming 来自 1234567 / Alice
    bool has_incoming = false;
    bool has_outgoing = false;
    bool has_cloud_friend = false;
    bool has_online_tag = false;
    bool has_offline_tag = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->objectName() == QStringLiteral("nodeTag")
            && label->text() == QStringLiteral("在线")) {
            has_online_tag = true;
        }
        if (label->objectName() == QStringLiteral("nodeTag")
            && label->text() == QStringLiteral("离线")) {
            has_offline_tag = true;
        }
        if (label->text().contains(QStringLiteral("1234567"))
            && label->text().contains(QStringLiteral("来自"))) {
            has_incoming = true;
        }
        if (label->text().contains(QStringLiteral("7654321"))
            && label->text().contains(QStringLiteral("发送给"))) {
            has_outgoing = true;
        }
        if (label->text().contains(QStringLiteral("Bob"))) {
            has_cloud_friend = true;
        }
    }
    EXPECT_TRUE(has_incoming);
    EXPECT_TRUE(has_outgoing);
    EXPECT_TRUE(has_cloud_friend);
    EXPECT_TRUE(has_online_tag);
    EXPECT_TRUE(has_offline_tag);
}

TEST_F(FriendsCloudPageTest, AcceptRequestPostsAcceptWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("接受"), QStringLiteral("42")));
    auto* accept = find_button_with_id(QStringLiteral("接受"), QStringLiteral("42"));
    ASSERT_NE(accept, nullptr);
    accept->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("POST"),
                           QStringLiteral("/api/v1/friends/requests/42/accept"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/friends/requests/42/accept")));
}

TEST_F(FriendsCloudPageTest, IgnoreRequestPostsIgnoreWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("忽略"), QStringLiteral("42")));
    auto* ignore = find_button_with_id(QStringLiteral("忽略"), QStringLiteral("42"));
    ASSERT_NE(ignore, nullptr);
    ignore->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("POST"),
                           QStringLiteral("/api/v1/friends/requests/42/ignore"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/friends/requests/42/ignore")));
}

TEST_F(FriendsCloudPageTest, WithdrawRequestDeletesRequestWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("撤回"), QStringLiteral("43")));
    auto* withdraw = find_button_with_id(QStringLiteral("撤回"), QStringLiteral("43"));
    ASSERT_NE(withdraw, nullptr);
    withdraw->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("DELETE"),
                           QStringLiteral("/api/v1/friends/requests/43"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("DELETE"),
                          QStringLiteral("/api/v1/friends/requests/43")));
}

TEST_F(FriendsCloudPageTest, RemoveFriendDeletesByFalconIdWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("删除"), QStringLiteral("7654321")));
    auto* remove = find_button_with_id(QStringLiteral("删除"), QStringLiteral("7654321"));
    ASSERT_NE(remove, nullptr);
    remove->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("DELETE"),
                           QStringLiteral("/api/v1/friends/7654321"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("DELETE"),
                          QStringLiteral("/api/v1/friends/7654321")));
}

// ---- 分享组页云端节 ----

class ShareGroupsCloudPageTest : public SocialCloudPageTest {
protected:
    void SetUp() override
    {
        SocialCloudPageTest::SetUp();
        // 服务端事实源：1 个 owned 组（id=10、Team、owner、
        // permission_version=5、key_version=3、key_version_seen=2——
        // 后者落后 → 客户端判「权限正在更新」）
        QJsonObject g;
        g["id"] = 10;
        g["name"] = "Team";
        g["role"] = "owner";
        g["state"] = "active";
        g["permission_version"] = 5;
        g["key_version"] = 3;
        g["key_version_seen"] = 2;
        g["permissions"] = QJsonObject{{"files", true}, {"downloads", false},
                                       {"dictionary", true}};
        QJsonObject device;
        device["id"] = 77;
        device["name"] = "Office PC";
        device["fingerprint"] = "fp-member";
        QJsonObject member;
        member["falcon_id"] = "FLCN_MEMBER";
        member["nickname"] = "Alice";
        member["role"] = "member";
        member["state"] = "active";
        member["devices"] = QJsonArray{device};
        g["members"] = QJsonArray{member};

        QJsonObject waiting_group = g;
        waiting_group["id"] = 11;
        waiting_group["name"] = "Waiting";
        QJsonObject invited_member = member;
        invited_member["state"] = "invited";
        waiting_group["members"] = QJsonArray{invited_member};
        QJsonObject groups_body;
        groups_body["groups"] = QJsonArray{g, waiting_group};

        // 路由：登录 + GET /friends + GET /groups + 各动作 200；
        // 轮换密钥回 key_version=4 + 1 个 recipient
        QJsonObject rot;
        rot["key_version"] = 4;
        QJsonObject rec;
        rec["device_id"] = 77;
        rec["x25519_pub"] = "aa";
        rot["recipients"] = QJsonArray{rec};
        server_.set_handler([groups_body, rot](const RecordedRequest& req) -> ScriptResult {
            if (req.method == "POST" && req.path == "/api/v1/auth/verify-code") {
                return verify_ok();
            }
            if (req.method == "GET" && req.path == "/api/v1/friends") {
                return json_result(200, QJsonObject{{"version", 7}});
            }
            if (req.method == "GET" && req.path == "/api/v1/groups") {
                return json_result(200, groups_body);
            }
            if (req.method == "POST" && req.path == "/api/v1/groups/10/keys") {
                return json_result(201, rot);
            }
            return json_result(200, QJsonObject());
        });
        page_ = std::make_unique<proto::ShareGroupsPage>();
        page_->set_account_client(client_.get());
        page_view_ = page_.get();
    }

    void TearDown() override
    {
        page_.reset();
        page_view_ = nullptr;
        SocialCloudPageTest::TearDown();
    }

    std::unique_ptr<proto::ShareGroupsPage> page_;
};

TEST_F(ShareGroupsCloudPageTest, CloudSectionHiddenBeforeLogin)
{
    for (auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_NE(label->text(), QStringLiteral("云端分享组（账号服务端）"));
    }
}

TEST_F(ShareGroupsCloudPageTest, CloudSectionRendersOwnerGroupAndPendingKey)
{
    sign_in();
    ASSERT_TRUE(wait_for_label(QStringLiteral("云端分享组（账号服务端）")));

    // 页头「云端」+ 组名 Team + 角色「所有者」+ 权限 v5 / 密钥 v3
    // +「权限正在更新（密钥版本落后）」判据（key_version_seen < key_version）
    bool has_group = false;
    bool has_owner = false;
    bool has_perm = false;
    bool has_key = false;
    bool has_pending = false;
    bool has_member_device = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("Team")) has_group = true;
        if (label->text().contains(QStringLiteral("所有者"))) has_owner = true;
        if (label->text().contains(QStringLiteral("权限 v5"))) has_perm = true;
        if (label->text().contains(QStringLiteral("密钥 v3"))) has_key = true;
        if (label->text().contains(QStringLiteral("权限正在更新"))) has_pending = true;
        if (label->text().contains(QStringLiteral("FLCN_MEMBER"))
            && label->text().contains(QStringLiteral("Office PC"))) {
            has_member_device = true;
        }
    }
    EXPECT_TRUE(has_group);
    EXPECT_TRUE(has_owner);
    EXPECT_TRUE(has_perm);
    EXPECT_TRUE(has_key);
    EXPECT_TRUE(has_pending);
    EXPECT_TRUE(has_member_device);
    auto* files = page_->findChild<QCheckBox*>(QStringLiteral("permFiles"));
    auto* downloads = page_->findChild<QCheckBox*>(QStringLiteral("permDownloads"));
    auto* dictionary = page_->findChild<QCheckBox*>(QStringLiteral("permDictionary"));
    ASSERT_NE(files, nullptr);
    ASSERT_NE(downloads, nullptr);
    ASSERT_NE(dictionary, nullptr);
    EXPECT_TRUE(files->isChecked());
    EXPECT_FALSE(downloads->isChecked());
    EXPECT_TRUE(dictionary->isChecked());
}

TEST_F(ShareGroupsCloudPageTest, RemoveMemberUsesFalconIdWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("移除成员"), QStringLiteral("10")));
    auto* remove = find_button_with_id(QStringLiteral("移除成员"), QStringLiteral("10"));
    ASSERT_NE(remove, nullptr);
    remove->click();
    const QString path = QStringLiteral("/api/v1/groups/10/members/FLCN_MEMBER");
    ASSERT_TRUE(spin_until([this, path]() {
        return server_saw(QStringLiteral("DELETE"), path);
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("DELETE"), path));
}

TEST_F(ShareGroupsCloudPageTest, InvitePostsMemberWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("邀请成员"), QStringLiteral("10")));
    // 内联 #inviteEdit 填入 Falcon ID 后点邀请（非模态）
    QLineEdit* edit = page_->findChild<QLineEdit*>(QStringLiteral("inviteEdit"));
    ASSERT_NE(edit, nullptr);
    edit->setText(QStringLiteral("1234567"));
    auto* invite = find_button_with_id(QStringLiteral("邀请成员"), QStringLiteral("10"));
    ASSERT_NE(invite, nullptr);
    invite->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("POST"),
                           QStringLiteral("/api/v1/groups/10/members"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/groups/10/members")));
}

TEST_F(ShareGroupsCloudPageTest, SavePermissionsPutsThreeFlagsWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("保存权限"), QStringLiteral("10")));
    // 勾选「文件」后点保存（owner 权限行）
    QCheckBox* files = page_->findChild<QCheckBox*>(QStringLiteral("permFiles"));
    ASSERT_NE(files, nullptr);
    files->setChecked(true);
    auto* save = find_button_with_id(QStringLiteral("保存权限"), QStringLiteral("10"));
    ASSERT_NE(save, nullptr);
    save->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("PUT"),
                           QStringLiteral("/api/v1/groups/10/permissions"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("PUT"),
                          QStringLiteral("/api/v1/groups/10/permissions")));
}

TEST_F(ShareGroupsCloudPageTest, RotationDisabledWithoutActiveBoundRecipient)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("轮换密钥"),
                                        QStringLiteral("11")));
    const auto* rotate = find_button_with_id(QStringLiteral("轮换密钥"),
                                             QStringLiteral("11"));
    ASSERT_NE(rotate, nullptr);
    EXPECT_FALSE(rotate->isEnabled());
    EXPECT_FALSE(rotate->toolTip().isEmpty());
}

TEST_F(ShareGroupsCloudPageTest, RotationRequestDoesNotClaimSuccessForInvalidRecipientKey)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("轮换密钥"), QStringLiteral("10")));
    auto* rotate = find_button_with_id(QStringLiteral("轮换密钥"), QStringLiteral("10"));
    ASSERT_NE(rotate, nullptr);

    // Supply a bound local sender via the same signals as the secret store and
    // account client. No OS credential storage is read or written by this fixture.
    auto* secrets = page_->findChild<SecureSecretStore*>();
    auto* service = page_->findChild<GroupKeyService*>();
    ASSERT_NE(secrets, nullptr);
    ASSERT_NE(service, nullptr);
    emit secrets->secret_read("device/identity-v1", QByteArray("FDI1") + QByteArray(64, 'T'));
    ASSERT_FALSE(service->x25519_public_key().isEmpty());
    BoundDevice sender;
    sender.id = "42";
    sender.state = "bound";
    sender.x25519_pub = service->x25519_public_key();
    emit client_->devices_loaded({sender}, {});
    ASSERT_EQ(service->device_id(), sender.id);
    rotate = find_button_with_id(QStringLiteral("轮换密钥"), QStringLiteral("10"));
    ASSERT_NE(rotate, nullptr);

    // The fake recipient key is deliberately malformed. Dismiss the resulting
    // warning so the test verifies that the UI never reports an active epoch.
    QTimer dismiss_warning;
    QObject::connect(&dismiss_warning, &QTimer::timeout, &dismiss_warning, [&]() {
        if (auto* warning = qobject_cast<QMessageBox*>(
                QApplication::activeModalWidget())) {
            warning->accept();
            dismiss_warning.stop();
        }
    });
    dismiss_warning.start(10);
    rotate->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("POST"), QStringLiteral("/api/v1/groups/10/keys"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/groups/10/keys")));
    ASSERT_TRUE(spin_until([&]() { return !dismiss_warning.isActive(); }));
    for (const auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_FALSE(label->text().contains(QStringLiteral("已分发给")));
    }
}

TEST_F(ShareGroupsCloudPageTest, DeleteGroupRemovesWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("删除组"), QStringLiteral("10")));
    auto* remove = find_button_with_id(QStringLiteral("删除组"), QStringLiteral("10"));
    ASSERT_NE(remove, nullptr);
    remove->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("DELETE"), QStringLiteral("/api/v1/groups/10"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("DELETE"), QStringLiteral("/api/v1/groups/10")));
}
