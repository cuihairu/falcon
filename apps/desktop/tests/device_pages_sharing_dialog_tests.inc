// ============================================================
// Share groups page: .group-card layout (icon plate + active badge + member chips)
// ============================================================

class ShareGroupsPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        profile.id = QStringLiteral("8f2c9a1d");
        profile.nickname = QStringLiteral("我");
        profile.phone = QStringLiteral("138****0000");
        profile.logged_in = false;
        profile.updated_at = 1760000000;
        store.save_profile(profile);
        ShareGroup home;
        home.id = QStringLiteral("sg-home");
        home.name = QStringLiteral("家庭共享");
        home.members = {QStringLiteral("我"), QStringLiteral("zhang"),
                        QStringLiteral("wang"), QStringLiteral("chen")};
        home.device_count = 6;
        home.active = true;
        home.created_at = 1760000000;
        ASSERT_TRUE(store.add_share_group(home));
        ShareGroup work;
        work.id = QStringLiteral("sg-work");
        work.name = QStringLiteral("项目组");
        work.members = {QStringLiteral("我"), QStringLiteral("chen")};
        work.device_count = 4;
        work.active = true;
        work.created_at = 1760000000;
        ASSERT_TRUE(store.add_share_group(work));
        page_ = std::make_unique<falcon::desktop::proto::ShareGroupsPage>();
    }

    void TearDown() override
    {
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        store.save_profile(profile);
        for (const ShareGroup& group : store.share_groups()) {
            store.remove_share_group(group.id);
        }
    }

    std::unique_ptr<falcon::desktop::proto::ShareGroupsPage> page_;
};

TEST_F(ShareGroupsPageTest, GroupCardsCarryIconPlateBadgeAndMemberChips)
{
    // Prototype .group-card: .g-ico icon plate (#nodeIconBox) + "active" tag.ok badge +
    // member chips (.chip -> #memberChip); 6 chips across the two cards
    const auto plates = page_->findChildren<QLabel*>(QStringLiteral("nodeIconBox"));
    ASSERT_EQ(plates.size(), 2);
    bool has_active_badge = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("活跃")
            && label->property("tagRole").toString() == QStringLiteral("ok")) {
            has_active_badge = true;
        }
    }
    EXPECT_TRUE(has_active_badge);
    // UIP-054 made member chips clickable profile entries (QPushButton), while
    // keeping the prototype's .chip / #memberChip styling.
    const auto chips = page_->findChildren<QPushButton*>(QStringLiteral("memberChip"));
    ASSERT_EQ(chips.size(), 6);
}

TEST_F(ShareGroupsPageTest, RemoveButtonIsSmallDangerFormPerCard)
{
    // Remove buttons use .btn.sm form (#smButton) with dangerRole (same as friends page),
    // one per card, each carrying the group id
    int found = 0;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("删除组")) {
            EXPECT_EQ(button->objectName(), QStringLiteral("smButton"));
            EXPECT_EQ(button->property("dangerRole").toBool(), true);
            EXPECT_FALSE(button->property("falcon_item_id").toString().isEmpty());
            ++found;
        }
    }
    EXPECT_EQ(found, 2);
}

TEST_F(ShareGroupsPageTest, SectionTitlePlainAndDeviceTitleCarriesGroupName)
{
    // Prototype group section h3 is plain "My Share Groups" (no count suffix);
    // the device section title includes the first group name
    bool has_plain_groups_title = false;
    bool has_device_title = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("我的分享组")) {
            has_plain_groups_title = true;
        }
        if (label->text() == QStringLiteral("组内设备（家庭共享）")) {
            has_device_title = true;
        }
    }
    EXPECT_TRUE(has_plain_groups_title);
    EXPECT_TRUE(has_device_title);
}

TEST_F(ShareGroupsPageTest, NoMergedStatCardRowsRemain)
{
    // The legacy merged stat_card row ("%1 · %2 members · %3 devices" + created ...)
    // must be gone: the group name no longer shares a string with the member count
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("家庭共享"))) {
            EXPECT_EQ(label->text().indexOf(QStringLiteral("名成员")), -1);
            EXPECT_EQ(label->text().indexOf(QStringLiteral("创建于")), -1);
        }
    }
}

// ============================================================
// Share records page: two-line section header + .segmented selector (side-by-side, not a dropdown)
// ============================================================

class ShareRecordsPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        LocalStore& store = LocalStore::instance();
        store.clear_share_records();
        const auto make_record = [](const char* id, const char* content,
                                    const char* target, const char* method,
                                    const char* status) {
            ShareRecord record;
            record.id = QString::fromUtf8(id);
            record.content = QString::fromUtf8(content);
            record.target = QString::fromUtf8(target);
            record.method = QString::fromUtf8(method);
            record.status = QString::fromUtf8(status);
            record.size = QStringLiteral("156 MB");
            record.created_at = 1760000000;
            return record;
        };
        // 2 one-shot records (direct friend / one-time code) + 1 grouped record
        // (group sync: matches the group-axis filter)
        store.add_share_record(make_record("sr-1", "安装包.zip", "zhang",
                                           "好友直传", "completed"));
        store.add_share_record(make_record("sr-2", "sample.bin", "一次性码",
                                           "一次性码", "canceled"));
        store.add_share_record(make_record("sr-3", "归档.zip", "项目组",
                                           "分组同步", "completed"));
        page_ = std::make_unique<falcon::desktop::proto::ShareRecordsPage>();
    }

    void TearDown() override
    {
        LocalStore::instance().clear_share_records();
    }

    std::unique_ptr<falcon::desktop::proto::ShareRecordsPage> page_;
};

TEST_F(ShareRecordsPageTest, SectionHeaderConstantTitleCountCaptionAndSegmented)
{
    // Prototype header: h3 stays "All Records" (does not change with filter) +
    // subtitle with the real row count + right-hand
    // .segmented control (#viewSegmented, 3 checkable #viewSegmentButton buttons)
    bool has_title = false;
    bool has_caption = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("全部记录")) {
            has_title = true;
        }
        if (label->text() == QStringLiteral("共 3 条")) {
            has_caption = true;
        }
    }
    EXPECT_TRUE(has_title);
    EXPECT_TRUE(has_caption);
    auto* segmented = page_->findChild<QWidget*>(QStringLiteral("viewSegmented"));
    ASSERT_NE(segmented, nullptr);
    const auto buttons = segmented->findChildren<QPushButton*>(
        QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 3);
    EXPECT_TRUE(buttons.at(0)->isCheckable());
    EXPECT_TRUE(buttons.at(0)->isChecked());
}

TEST_F(ShareRecordsPageTest, RecordTableShowsFileDetailsAndSemanticBadges)
{
    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 3);

    auto* content_cell = table->cellWidget(0, 0);
    ASSERT_NE(content_cell, nullptr);
    auto* title = content_cell->findChild<QLabel*>(QStringLiteral("rowLabel"));
    auto* size = content_cell->findChild<QLabel*>(QStringLiteral("summaryCaption"));
    ASSERT_NE(title, nullptr);
    ASSERT_NE(size, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("安装包.zip"));
    EXPECT_EQ(size->text(), QStringLiteral("156 MB"));

    const auto badge_in = [table](int row, int column) {
        auto* cell = table->cellWidget(row, column);
        return cell ? cell->findChild<QLabel*>(QStringLiteral("tableBadge")) : nullptr;
    };
    auto* method = badge_in(0, 2);
    auto* completed = badge_in(0, 4);
    auto* canceled = badge_in(1, 4);
    ASSERT_NE(method, nullptr);
    ASSERT_NE(completed, nullptr);
    ASSERT_NE(canceled, nullptr);
    EXPECT_EQ(method->property("badgeRole").toString(), QStringLiteral("accent"));
    EXPECT_EQ(completed->text(), QStringLiteral("已完成"));
    EXPECT_EQ(completed->property("badgeRole").toString(), QStringLiteral("success"));
    EXPECT_EQ(canceled->text(), QStringLiteral("已取消"));
    EXPECT_EQ(canceled->property("badgeRole").toString(), QStringLiteral("muted"));
}

TEST_F(ShareRecordsPageTest, SegmentedClickRefiltersTableRows)
{
    // Click segment 2 (one-shot) -> only 2 non-group rows; click segment 3 -> 1 group row.
    // clear_content uses deleteLater (proto_page.cpp): offscreen has no event loop,
    // so flush deferred deletes after refresh; findChildren then sees only live widgets
    auto* segmented = page_->findChild<QWidget*>(QStringLiteral("viewSegmented"));
    ASSERT_NE(segmented, nullptr);
    auto buttons = segmented->findChildren<QPushButton*>(
        QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 3);
    buttons.at(1)->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    auto table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 2);
    segmented = page_->findChild<QWidget*>(QStringLiteral("viewSegmented"));
    ASSERT_NE(segmented, nullptr);
    buttons = segmented->findChildren<QPushButton*>(
        QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 3);
    EXPECT_TRUE(buttons.at(1)->isChecked());
    EXPECT_FALSE(buttons.at(0)->isChecked());
    buttons.at(2)->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 1);
}

TEST_F(ShareRecordsPageTest, SegmentedHelperAlignsToCurrentModelIndex)
{
    // The shared helper starts aligned with the current model segment (which may
    // already be non-zero, e.g. after refresh restores a filter): no stale
    // segment-0 highlight; clicking writes back to the model
    QComboBox model;
    model.addItem(QStringLiteral("a"));
    model.addItem(QStringLiteral("b"));
    model.addItem(QStringLiteral("c"));
    model.setCurrentIndex(2);
    QWidget owner;
    QWidget* segmented = falcon::desktop::proto::segmented_control(
        &model, {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")},
        &owner);
    ASSERT_NE(segmented, nullptr);
    const auto buttons = segmented->findChildren<QPushButton*>(
        QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 3);
    EXPECT_TRUE(buttons.at(2)->isChecked());
    EXPECT_FALSE(buttons.at(0)->isChecked());
    buttons.at(0)->click();
    EXPECT_EQ(model.currentIndex(), 0);
}

TEST_F(ShareRecordsPageTest, NoMergedCountTitleRemains)
{
    // The legacy "%1 · %2 items" section title must be gone: no combined count suffix
    for (auto* label : page_->findChildren<QLabel*>()) {
        const QString text = label->text();
        EXPECT_TRUE(text.indexOf(QStringLiteral("·")) == -1
                    || text.indexOf(QStringLiteral("条")) == -1)
            << qPrintable(text);
    }
}

// ============================================================
// UI-SEND-002: one-time session receiver - code connect, expiry, no friendship created
// ============================================================

class OneTimeSessionTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        page_ = std::make_unique<falcon::desktop::proto::AirdropPage>();
    }

    void TearDown() override
    {
        LocalStore& store = LocalStore::instance();
        for (const PairedDevice& device : store.paired_devices()) {
            store.remove_paired_device(device.id);
        }
        for (const Friend& item : store.friends()) {
            store.remove_friend(item.id);
        }
        for (const FriendRequest& request : store.friend_requests()) {
            store.resolve_friend_request(request.id, false);
        }
    }

    static QPushButton* find_button(const QWidget& page, const QString& text)
    {
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    static int session_count()
    {
        return LocalStore::instance().one_time_sessions().size();
    }

    /// Flush DeferredDelete after refresh (clear_content uses deleteLater; offscreen
    /// does not run the event loop automatically, so stale widgets pollute findChildren)
    static void flush_deferred_deletes()
    {
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    std::unique_ptr<falcon::desktop::proto::AirdropPage> page_;
};

TEST_F(OneTimeSessionTest, ReceiverConnectsWithoutLoginAndWithoutRelations)
{
    LocalStore& store = LocalStore::instance();
    ASSERT_TRUE(store.friends().isEmpty());
    ASSERT_TRUE(store.paired_devices().isEmpty());
    EXPECT_FALSE(store.profile().logged_in);  // Not logged in

    const QString code = page_->issue_session_code();
    ASSERT_EQ(code.size(), 7);  // xxx xxx
    ASSERT_TRUE(store.verify_code(code, QStringLiteral("session")));
    const int before = session_count();

    // Receiver connects via code: returns the peer id and records only a one-time session
    ASSERT_EQ(page_->connect_session_by_code(code),
              QStringLiteral("一次性会话对方"));
    ASSERT_EQ(session_count(), before + 1);

    // One code, one use: a second connect with the same code fails and adds no record
    EXPECT_TRUE(page_->connect_session_by_code(code).isEmpty());
    EXPECT_EQ(session_count(), before + 1);

    // No friendship or pairing relationship is created
    EXPECT_TRUE(store.friends().isEmpty());
    EXPECT_TRUE(store.paired_devices().isEmpty());
}

TEST_F(OneTimeSessionTest, ExpiredOrWrongPurposeCodeCannotConnect)
{
    LocalStore& store = LocalStore::instance();
    const int before = session_count();

    // Expiry: ttl=0 makes the code expire immediately
    const QString expired = store.issue_code(QStringLiteral("session"), 0);
    EXPECT_TRUE(page_->connect_session_by_code(expired).isEmpty());

    // Purpose isolation: pairing codes cannot join a session, and session codes cannot
    // enter the pairing flow (no relationship created)
    const QString pair_code = store.issue_code(QStringLiteral("airdrop"), 120);
    EXPECT_TRUE(page_->connect_session_by_code(pair_code).isEmpty());
    const QString session_code = page_->issue_session_code();
    EXPECT_FALSE(store.consume_code(session_code, QStringLiteral("airdrop")));

    EXPECT_EQ(session_count(), before);
    EXPECT_TRUE(store.friends().isEmpty());
    EXPECT_TRUE(store.paired_devices().isEmpty());
}

TEST_F(OneTimeSessionTest, SessionCardListsConnectedPeer)
{
    const QString code = page_->issue_session_code();
    ASSERT_EQ(page_->connect_session_by_code(code),
              QStringLiteral("一次性会话对方"));
    flush_deferred_deletes();

    bool peer_shown = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("一次性会话对方"))) {
            peer_shown = true;
        }
    }
    EXPECT_TRUE(peer_shown);
    EXPECT_NE(find_button(*page_, QStringLiteral("生成一次性码")), nullptr);
    EXPECT_NE(find_button(*page_, QStringLiteral("用码连接对方")), nullptr);
}

TEST_F(OneTimeSessionTest, IssueButtonEmitsSessionCodeRequest)
{
    int emits = 0;
    QObject::connect(page_.get(),
                     &falcon::desktop::proto::AirdropPage::session_code_requested,
                     page_.get(), [&emits]() { ++emits; });
    auto* issue = find_button(*page_, QStringLiteral("生成一次性码"));
    ASSERT_NE(issue, nullptr);
    issue->click();
    EXPECT_EQ(emits, 1);
}

TEST(DispatchTaskDialogTest, DispatchEmitsUrlAndDirectory)
{
    proto::DispatchTaskDialog dialog(QStringLiteral("书房 NAS"));
    QString url;
    QString directory;
    int emits = 0;
    QObject::connect(&dialog, &proto::DispatchTaskDialog::dispatch_requested,
                     &dialog, [&](const QString& u, const QString& d) {
                         ++emits;
                         url = u;
                         directory = d;
                     });

    // Locate the URL field by placeholder text and the save-dir field by its default
    // value (NAS mirror download volume convention)
    QLineEdit* url_edit = nullptr;
    QLineEdit* dir_edit = nullptr;
    for (auto* edit : dialog.findChildren<QLineEdit*>()) {
        if (edit->placeholderText() == QStringLiteral("https://example.com/file.zip")) {
            url_edit = edit;
        } else if (edit->text() == QStringLiteral("/downloads")) {
            dir_edit = edit;
        }
    }
    ASSERT_NE(url_edit, nullptr);
    ASSERT_NE(dir_edit, nullptr);
    EXPECT_EQ(dir_edit->text(), QStringLiteral("/downloads"));

    QPushButton* dispatch = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("下发")) {
            dispatch = button;
        }
    }
    ASSERT_NE(dispatch, nullptr);

    url_edit->setText(QStringLiteral("https://example.com/a.zip"));
    dispatch->click();

    EXPECT_EQ(emits, 1);
    EXPECT_EQ(url, QStringLiteral("https://example.com/a.zip"));
    EXPECT_EQ(directory, QStringLiteral("/downloads"));
    // Dialog closes with accept after confirmation
    EXPECT_EQ(dialog.result(), static_cast<int>(QDialog::Accepted));
}

namespace {

// Details dialog fixture: downloading with real figures (speed/size/downloaded are
// whole MB so expected copy can be computed by hand); extraction is nullptr
// (non-archive paths build no extraction section, also covering null-service tolerance)
falcon::daemon::rpc::TaskSnapshot detail_snapshot()
{
    falcon::daemon::rpc::TaskSnapshot snapshot;
    snapshot.url = "https://example.com/UGitSetup.exe";
    snapshot.output_path = "/home/user/Downloads/UGitSetup(1).exe";
    snapshot.status = falcon::TaskStatus::Downloading;
    snapshot.total_bytes = 10ull * 1024 * 1024;
    snapshot.downloaded_bytes = 1024 * 1024;
    snapshot.speed = 1024 * 1024;
    return snapshot;
}

} // namespace

// The filename heads the dialog, followed by status, speed and ETA.
TEST(TaskDetailDialogTest, SubLineCarriesStatusSpeedAndEta)
{
    const falcon::daemon::rpc::TaskSnapshot snapshot = detail_snapshot();
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    auto* sub = dialog.findChild<QLabel*>(QStringLiteral("heroDescription"));
    ASSERT_NE(sub, nullptr);
    auto* title = dialog.findChild<QLabel*>(QStringLiteral("heroTitle"));
    ASSERT_NE(title, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("UGitSetup(1).exe"));
    EXPECT_FALSE(sub->text().contains(title->text()));
    auto* progress = dialog.findChild<QProgressBar*>("taskDetailProgress");
    ASSERT_NE(progress, nullptr);
    EXPECT_EQ(progress->value(), 10);
    EXPECT_TRUE(sub->text().contains(QStringLiteral("下载中")));
    EXPECT_TRUE(sub->text().contains(QStringLiteral("1.0 MB/s")));
    // 9 MB remaining @ 1 MB/s = 9 seconds (fmt:: compact format, matching the speed column)
    EXPECT_TRUE(sub->text().contains(QStringLiteral("剩余 9秒")));
}

// Completed/paused tasks have no instantaneous speed: omit the dynamic segment
// entirely, leaving only status
TEST(TaskDetailDialogTest, SubLineOmitsDynamicPartsWhenCompleted)
{
    falcon::daemon::rpc::TaskSnapshot snapshot = detail_snapshot();
    snapshot.status = falcon::TaskStatus::Completed;
    snapshot.speed = 0;
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    auto* sub = dialog.findChild<QLabel*>(QStringLiteral("heroDescription"));
    ASSERT_NE(sub, nullptr);
    EXPECT_TRUE(sub->text().contains(QStringLiteral("已完成")));
    EXPECT_FALSE(sub->text().contains(QStringLiteral("/s")));
    EXPECT_FALSE(sub->text().contains(QStringLiteral("剩余")));
}

// Count cells are human-readable (prototype "380.9 MB", "47.3 MB (12%)"), not raw bytes;
// unknown sizes show the "—" placeholder
TEST(TaskDetailDialogTest, DetailCellsUseHumanReadableSizes)
{
    const falcon::daemon::rpc::TaskSnapshot snapshot = detail_snapshot();
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    bool saw_total = false;
    bool saw_downloaded = false;
    for (const QLabel* label : dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("10.0 MB")) {
            saw_total = true;
        }
        if (label->text() == QStringLiteral("1.0 MB（10%）")) {
            saw_downloaded = true;
        }
    }
    EXPECT_TRUE(saw_total);
    EXPECT_TRUE(saw_downloaded);

    // Unknown size (total=0): both cells show "—" with no misleading 0%
    falcon::daemon::rpc::TaskSnapshot unknown = detail_snapshot();
    unknown.total_bytes = 0;
    unknown.downloaded_bytes = 0;
    proto::TaskDetailDialog unknown_dialog(unknown, nullptr);
    EXPECT_EQ(unknown_dialog.findChild<QProgressBar*>("taskDetailProgress"), nullptr);
    int dashes = 0;
    for (const QLabel* label : unknown_dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("—")) {
            ++dashes;
        }
    }
    EXPECT_GE(dashes, 2);
}

TEST(TaskDetailDialogTest, ZeroDownloadedWithKnownTotalShowsZeroBytesNotDash)
{
    auto snapshot = detail_snapshot();
    snapshot.total_bytes = 10 * 1024 * 1024;
    snapshot.downloaded_bytes = 0;
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    bool saw_zero = false, saw_bad = false;
    for (const QLabel* label : dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("0 B（0%）")) saw_zero = true;
        if (label->text().contains(QStringLiteral("—（"))) saw_bad = true;
    }
    EXPECT_TRUE(saw_zero);
    EXPECT_FALSE(saw_bad);
}

TEST(TaskDetailDialogTest, VerificationCellShowsInProgressProtocolState)
{
    auto snapshot = detail_snapshot();
    falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot verification;
    verification.algorithm = "sha-256";
    verification.expected = "aabbcc";
    verification.status =
        falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::InProgress;
    snapshot.verification = verification;

    proto::TaskDetailDialog dialog(snapshot, nullptr);
    bool saw_in_progress = false;
    for (const QLabel* label : dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("sha-256 · 校验中")) {
            saw_in_progress = true;
        }
        EXPECT_NE(label->text(), QStringLiteral("aabbcc"));
    }
    EXPECT_TRUE(saw_in_progress);
}

TEST(TaskDetailDialogTest, VerificationDistinguishesUnsetAwaitingMetadataAndFailure)
{
    auto snapshot = detail_snapshot();
    snapshot.verification.reset();
    proto::TaskDetailDialog unset_dialog(snapshot, nullptr);
    bool saw_unset = false;
    for (const QLabel* label : unset_dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("未设置校验")) saw_unset = true;
    }
    EXPECT_TRUE(saw_unset);

    auto waiting = snapshot;
    waiting.status = falcon::TaskStatus::Pending;
    waiting.total_bytes = 0;
    waiting.downloaded_bytes = 0;
    proto::TaskDetailDialog waiting_dialog(waiting, nullptr);
    bool saw_awaiting = false;
    for (const QLabel* label : waiting_dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("等待元数据")) saw_awaiting = true;
    }
    EXPECT_TRUE(saw_awaiting);

    falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot failed;
    failed.algorithm = "sha-256";
    failed.expected = "aabbcc";
    failed.calculated = "ddeeff";
    failed.status =
        falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::Failed;
    auto bad = snapshot;
    bad.verification = failed;
    proto::TaskDetailDialog failed_dialog(bad, nullptr);
    bool saw_failed = false;
    for (const QLabel* label : failed_dialog.findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("sha-256 · 失败")) &&
            label->text().contains(QStringLiteral("期望 aabbcc")) &&
            label->text().contains(QStringLiteral("实际 ddeeff"))) {
            saw_failed = true;
        }
    }
    EXPECT_TRUE(saw_failed);
}

// Footer hierarchy: "Close" uses the primary style,
// "Add to Cloud" falls back to a plain style
TEST(TaskDetailDialogTest, FooterPrimaryIsClose)
{
    const falcon::daemon::rpc::TaskSnapshot snapshot = detail_snapshot();
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    auto* done = dialog.findChild<QPushButton*>(QStringLiteral("primaryButton"));
    ASSERT_NE(done, nullptr);
    EXPECT_EQ(done->text(), QStringLiteral("关闭"));
    done->click();
    EXPECT_EQ(dialog.result(), QDialog::Accepted);

    bool cloud_is_plain = false;
    for (const QPushButton* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("添加到云盘")) {
            cloud_is_plain = button->objectName() != QStringLiteral("primaryButton");
        }
    }
    EXPECT_TRUE(cloud_is_plain);
}

TEST(TaskDetailDialogTest, CloudUploadButtonGatedByCompletionStatus)
{
    auto snapshot = detail_snapshot();
    snapshot.status = falcon::TaskStatus::Downloading;
    proto::TaskDetailDialog incomplete_dialog(snapshot, nullptr);
    auto* cloud = incomplete_dialog.findChild<QPushButton*>(QStringLiteral("taskDetailCloudButton"));
    ASSERT_NE(cloud, nullptr);
    EXPECT_FALSE(cloud->isEnabled());
    EXPECT_EQ(cloud->toolTip(), QStringLiteral("下载完成后可上传"));
    int emitted = 0;
    QObject::connect(&incomplete_dialog, &proto::TaskDetailDialog::add_to_cloud_requested,
                     [&emitted](const QString&) { ++emitted; });
    cloud->click();
    EXPECT_EQ(emitted, 0);

    snapshot.status = falcon::TaskStatus::Completed;
    proto::TaskDetailDialog complete_dialog(snapshot, nullptr);
    auto* ready_cloud = complete_dialog.findChild<QPushButton*>(QStringLiteral("taskDetailCloudButton"));
    ASSERT_NE(ready_cloud, nullptr);
    EXPECT_TRUE(ready_cloud->isEnabled());
    EXPECT_TRUE(ready_cloud->toolTip().isEmpty());
    QString requested_path;
    QObject::connect(&complete_dialog, &proto::TaskDetailDialog::add_to_cloud_requested,
                     [&requested_path](const QString& path) { requested_path = path; });
    ready_cloud->click();
    EXPECT_EQ(requested_path, QString::fromStdString(snapshot.output_path));
}

// Connection source chips must reflect real snapshot rows and drive real detail tables.
TEST(TaskDetailDialogTest, ConnectionSourcesRenderRealChips)
{
    auto snapshot = detail_snapshot();
    snapshot.num_tracker = 1;
    snapshot.num_connections = 2;
    snapshot.num_dht = 1;
    snapshot.connection_rows = {
        {"https://mirror.example.com/UGitSetup.exe", "mirror", "mirror", "active", 0, 0, 0, 0, 0.0},
        {"203.0.113.1:6881", "qBittorrent/4.6", "pex", "downloading", 0, 0, 0, 0, 0.0},
        {"203.0.113.2:6881", "libtorrent/2.0", "dht", "downloading", 0, 0, 0, 0, 0.0},
    };
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    auto* chips = dialog.findChild<QWidget*>(QStringLiteral("connectionChips"));
    ASSERT_NE(chips, nullptr);
    auto* mirror = chips->findChild<QPushButton*>(QStringLiteral("connChipMirror"));
    auto* peer = chips->findChild<QPushButton*>(QStringLiteral("connChipPeer"));
    auto* dht = chips->findChild<QPushButton*>(QStringLiteral("connChipDht"));
    ASSERT_NE(mirror, nullptr);
    ASSERT_NE(peer, nullptr);
    ASSERT_NE(dht, nullptr);
    EXPECT_EQ(mirror->text(), QStringLiteral("镜像 1"));
    EXPECT_EQ(peer->text(), QStringLiteral("Peer 2"));
    EXPECT_EQ(dht->text(), QStringLiteral("DHT 1"));
    EXPECT_TRUE(mirror->isEnabled());
    EXPECT_TRUE(peer->isEnabled());
    EXPECT_TRUE(dht->isEnabled());

    const auto detail = falcon::desktop::connection_detail_from_snapshot(snapshot, true);
    using Kind = falcon::desktop::ConnectionDetailDialog::Kind;
    EXPECT_EQ(falcon::desktop::filter_connection_rows(detail.rows, Kind::Mirror).size(), 1u);
    EXPECT_EQ(falcon::desktop::filter_connection_rows(detail.rows, Kind::Peer).size(), 2u);
    EXPECT_EQ(falcon::desktop::filter_connection_rows(detail.rows, Kind::Dht).size(), 1u);
}

TEST_F(CrossDevicePageTest, SyncTogglesAreSwitchButtonsAndPersistChanges)
{
    const QList<QCheckBox*> all_boxes = page_->findChildren<QCheckBox*>();
    QList<QCheckBox*> sync_boxes;
    for (auto* box : all_boxes) {
        if (!box->property("falcon_sync_key").toString().isEmpty()) {
            sync_boxes << box;
        }
    }
    // UI-RD-002/CONN converged sync rows to the three download-scoped items.
    EXPECT_EQ(sync_boxes.size(), 3);
    for (auto* box : sync_boxes) {
        EXPECT_NE(dynamic_cast<ui::SwitchButton*>(box), nullptr) << box->property("falcon_sync_key").toString().toStdString();
    }

    // persistence check: toggling cross-device copy-paste switch syncs LocalStore persisted value and restores it
    QCheckBox* clipboard_box = nullptr;
    for (auto* box : sync_boxes) {
        if (box->property("falcon_sync_key").toString() == QStringLiteral("clipboard")) {
            clipboard_box = box;
        }
    }
    ASSERT_NE(clipboard_box, nullptr);
    const bool original = LocalStore::instance().sync_settings().clipboard;
    clipboard_box->setChecked(!original);
    EXPECT_EQ(LocalStore::instance().sync_settings().clipboard, !original);
    clipboard_box->setChecked(original);
    EXPECT_EQ(LocalStore::instance().sync_settings().clipboard, original);
}

TEST_F(AccountPageTest, TwoFactorToggleIsSwitchButton)
{
    bool found = false;
    for (auto* box : page_->findChildren<QCheckBox*>()) {
        if (!box->isEnabled()) {
            found = found || (dynamic_cast<ui::SwitchButton*>(box) != nullptr);
        }
    }
    EXPECT_TRUE(found) << "账号安全「两步验证」应为禁用的 SwitchButton 拨杆";
}
