/**
 * @file plugin_lifecycle_guard_test.cpp
 * @brief PLUGCAT-005 plugin lifecycle protection tests
 */

#include <falcon/drives/plugin_lifecycle_guard.hpp>

#include <falcon/drives/market_manifest.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace falcon::drives {
namespace {

struct LifecycleFixture {
    std::filesystem::path root;
    std::filesystem::path state_dir;
    std::filesystem::path plugin_a_dir;
    std::filesystem::path plugin_b_dir;
    std::filesystem::path data_dir;
    std::filesystem::path downloads_dir;
    std::string sha_v1;
    std::string sha_v2;
    std::string sha_other;

    LifecycleFixture()
        : root(std::filesystem::temp_directory_path() /
               ("plugcat005-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id()))) {
        plugin_a_dir = root / "plugins" / "plugin-a";
        plugin_b_dir = root / "plugins" / "plugin-b";
        data_dir = root / "plugin-data" / "plugin-a";
        downloads_dir = root / "user-downloads";
        state_dir = root / "state";
        std::filesystem::create_directories(plugin_a_dir);
        std::filesystem::create_directories(plugin_b_dir);
        std::filesystem::create_directories(data_dir);
        std::filesystem::create_directories(downloads_dir);
        std::filesystem::create_directories(state_dir);
        write(plugin_a_dir / "plugin-a-v1.dll", "verified-version-one");
        write(plugin_a_dir / "plugin-a-v2.dll", "verified-version-two");
        write(plugin_b_dir / "plugin-b-v1.dll", "other-plugin-binary");
        write(data_dir / "settings.json", "user-plugin-config");
        write(downloads_dir / "movie.bin", "user-download-payload");
        sha_v1 = sha256_file((plugin_a_dir / "plugin-a-v1.dll").string());
        sha_v2 = sha256_file((plugin_a_dir / "plugin-a-v2.dll").string());
        sha_other = sha256_file((plugin_b_dir / "plugin-b-v1.dll").string());
    }

    ~LifecycleFixture() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    void write(const std::filesystem::path& path, const std::string& content) {
        std::ofstream out(path, std::ios::binary);
        out << content;
    }

    PluginVersion version_a1() const {
        return {"plugin-a", "1.0.0", sha_v1,
                (plugin_a_dir / "plugin-a-v1.dll").string(),
                data_dir.string()};
    }
    PluginVersion version_a2() const {
        return {"plugin-a", "2.0.0", sha_v2,
                (plugin_a_dir / "plugin-a-v2.dll").string(),
                data_dir.string()};
    }

private:
    static std::uint64_t next_id() {
        static std::atomic<std::uint64_t> counter{0};
        return ++counter;
    }
};

TEST(PluginLifecycleGuardTest, RegistrationRequiresRealSha256) {
    LifecycleFixture f;
    PluginLifecycleGuard guard(f.state_dir);
    std::string error;
    auto bad = f.version_a1();
    bad.sha256 = std::string(64, '0');
    EXPECT_FALSE(guard.register_plugin(bad, error));
    EXPECT_EQ(error, "digest_mismatch");
    EXPECT_FALSE(guard.register_plugin({}, error));
    EXPECT_EQ(error, "invalid_plugin_version");
    ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
    EXPECT_FALSE(guard.register_plugin(f.version_a1(), error));
    EXPECT_EQ(error, "duplicate_plugin_id");
    PluginSlot slot;
    ASSERT_TRUE(guard.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "1.0.0");
    EXPECT_STREQ(plugin_lifecycle_status_name(slot.status), "active");
}

TEST(PluginLifecycleGuardTest, UpdateRetainsPreviousVersionAndAllowsRollback) {
    LifecycleFixture f;
    PluginLifecycleGuard guard(f.state_dir);
    std::string error;
    ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
    const auto updated = guard.update(f.version_a2(), {},
                                      DependencyPolicy::Deny);
    ASSERT_TRUE(updated.allowed) << updated.reason_code;
    EXPECT_EQ(updated.active_version, "2.0.0");
    EXPECT_EQ(updated.previous_version, "1.0.0");
    PluginSlot slot;
    ASSERT_TRUE(guard.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "2.0.0");
    EXPECT_EQ(slot.previous.version, "1.0.0");

    const auto rolled = guard.rollback("plugin-a", {}, DependencyPolicy::Deny);
    ASSERT_TRUE(rolled.allowed) << rolled.reason_code;
    EXPECT_EQ(rolled.active_version, "1.0.0");
    ASSERT_TRUE(guard.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "1.0.0");
    EXPECT_EQ(slot.active.sha256, f.sha_v1);
}

TEST(PluginLifecycleGuardTest, ActiveDependenciesRespectDenyWaitAndCancel) {
    LifecycleFixture f;
    PluginLifecycleGuard guard(f.state_dir);
    std::string error;
    ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
    PluginDependencies busy;
    busy.active_instances = 1;
    busy.active_tasks = 2;

    EXPECT_EQ(guard.update(f.version_a2(), busy, DependencyPolicy::Deny)
                  .reason_code, "active_dependencies");
    EXPECT_EQ(guard.update(f.version_a2(), busy, DependencyPolicy::Wait)
                  .reason_code, "dependencies_pending");
    EXPECT_EQ(guard.update(f.version_a2(), busy, DependencyPolicy::Cancel,
                           [] { return false; }).reason_code, "cancel_failed");

    int cancellations = 0;
    const auto admitted = guard.update(f.version_a2(), busy,
                                       DependencyPolicy::Cancel,
                                       [&] { ++cancellations; return true; });
    ASSERT_TRUE(admitted.allowed) << admitted.reason_code;
    EXPECT_TRUE(admitted.dependencies_cancelled);
    EXPECT_EQ(cancellations, 1);
    PluginSlot slot;
    ASSERT_TRUE(guard.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "2.0.0");
}

TEST(PluginLifecycleGuardTest, RequireRestartStagesAndPromotesOrRollsBack) {
    LifecycleFixture f;
    PluginLifecycleGuard guard(f.state_dir);
    std::string error;
    ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
    PluginDependencies busy;
    busy.active_instances = 1;
    const auto staged = guard.update(f.version_a2(), busy,
                                     DependencyPolicy::RequireRestart);
    ASSERT_TRUE(staged.allowed) << staged.reason_code;
    EXPECT_TRUE(staged.requires_restart);
    EXPECT_EQ(staged.staged_version, "2.0.0");
    PluginSlot slot;
    ASSERT_TRUE(guard.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "1.0.0");
    EXPECT_EQ(slot.staged.version, "2.0.0");
    EXPECT_EQ(guard.staging_in_progress_count(), 1u);

    ASSERT_TRUE(guard.confirm_restart_load("plugin-a", true, error)) << error;
    ASSERT_TRUE(guard.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "2.0.0");
    EXPECT_EQ(slot.previous.version, "1.0.0");
    EXPECT_EQ(guard.staging_in_progress_count(), 0u);
}

TEST(PluginLifecycleGuardTest, RestartLoadFailureRestoresVerifiedVersion) {
    LifecycleFixture f;
    PluginLifecycleGuard guard(f.state_dir);
    std::string error;
    ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
    ASSERT_TRUE(guard.update(f.version_a2(), {},
                             DependencyPolicy::RequireRestart).allowed);
    ASSERT_TRUE(guard.confirm_restart_load("plugin-a", false, error)) << error;
    PluginSlot slot;
    ASSERT_TRUE(guard.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "1.0.0");
    EXPECT_EQ(slot.active.sha256, f.sha_v1);
    EXPECT_STREQ(plugin_lifecycle_status_name(slot.status), "active");
    const auto events = guard.events("plugin-a");
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().action, PluginLifecycleAction::Rollback);
    EXPECT_EQ(events.back().reason, "restart_load_failed");
}

TEST(PluginLifecycleGuardTest, StagedRestartFailureRollsBackAfterReopen) {
    LifecycleFixture f;
    {
        PluginLifecycleGuard guard(f.state_dir);
        std::string error;
        ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
        ASSERT_TRUE(guard.update(f.version_a2(), {},
                                 DependencyPolicy::RequireRestart).allowed);
    }
    PluginLifecycleGuard reopened(f.state_dir);
    std::string error;
    ASSERT_TRUE(reopened.confirm_restart_load("plugin-a", false, error)) << error;
    PluginSlot slot;
    ASSERT_TRUE(reopened.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "1.0.0");
    EXPECT_EQ(slot.active.sha256, f.sha_v1);
    EXPECT_STREQ(plugin_lifecycle_status_name(slot.status), "active");
    EXPECT_EQ(reopened.staging_in_progress_count(), 0u);
    const auto events = reopened.events("plugin-a");
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().action, PluginLifecycleAction::Rollback);
    EXPECT_EQ(events.back().reason, "restart_load_failed");

    PluginLifecycleGuard reopened2(f.state_dir);
    ASSERT_TRUE(reopened2.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "1.0.0");
    EXPECT_EQ(slot.active.sha256, f.sha_v1);
    EXPECT_STREQ(plugin_lifecycle_status_name(slot.status), "active");
}

TEST(PluginLifecycleGuardTest, InterruptedStagingRecoversAcrossReopen) {
    LifecycleFixture f;
    {
        PluginLifecycleGuard guard(f.state_dir);
        std::string error;
        ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
        ASSERT_TRUE(guard.update(f.version_a2(), {},
                                 DependencyPolicy::RequireRestart).allowed);
        ASSERT_EQ(guard.staging_in_progress_count(), 1u);
    }
    PluginLifecycleGuard reopened(f.state_dir);
    EXPECT_EQ(reopened.staging_in_progress_count(), 1u);
    std::string error;
    ASSERT_TRUE(reopened.recover_interrupted_staging(error)) << error;
    EXPECT_EQ(reopened.staging_in_progress_count(), 0u);
    PluginSlot slot;
    ASSERT_TRUE(reopened.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "1.0.0");
    EXPECT_EQ(slot.active.sha256, f.sha_v1);
    const auto updated = reopened.update(f.version_a2(), {},
                                         DependencyPolicy::Deny);
    ASSERT_TRUE(updated.allowed) << updated.reason_code;
    PluginLifecycleGuard reopened2(f.state_dir);
    ASSERT_TRUE(reopened2.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "2.0.0");
    EXPECT_EQ(slot.previous.version, "1.0.0");
}

TEST(PluginLifecycleGuardTest, DisableEnableAndUninstallPreserveUserData) {
    LifecycleFixture f;
    PluginLifecycleGuard guard(f.state_dir);
    std::string error;
    ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
    PluginVersion other{"plugin-b", "1.0.0", f.sha_other,
                        (f.plugin_b_dir / "plugin-b-v1.dll").string(),
                        (f.root / "plugin-data" / "plugin-b").string()};
    ASSERT_TRUE(guard.register_plugin(other, error)) << error;

    PluginDependencies busy;
    busy.active_tasks = 1;
    EXPECT_EQ(guard.disable("plugin-a", busy, DependencyPolicy::Deny).reason_code,
              "active_dependencies");
    EXPECT_EQ(guard.disable("plugin-a", busy,
                            DependencyPolicy::RequireRestart).reason_code,
              "requires_restart_not_supported");
    EXPECT_TRUE(guard.disable("plugin-a", {}, DependencyPolicy::Deny).allowed);
    EXPECT_EQ(guard.enable("plugin-a").active_version, "1.0.0");

    EXPECT_EQ(guard.uninstall("plugin-a", busy, DependencyPolicy::Wait)
                  .reason_code, "dependencies_pending");
    EXPECT_TRUE(guard.uninstall("plugin-a", {}, DependencyPolicy::Deny).allowed);
    EXPECT_FALSE(std::filesystem::exists(f.plugin_a_dir / "plugin-a-v1.dll"));
    EXPECT_TRUE(std::filesystem::exists(f.plugin_b_dir / "plugin-b-v1.dll"));
    EXPECT_TRUE(std::filesystem::exists(f.data_dir / "settings.json"));
    EXPECT_TRUE(std::filesystem::exists(f.downloads_dir / "movie.bin"));
}

TEST(PluginLifecycleGuardTest, MigrationFailureBlocksUpdateAndRollback) {
    LifecycleFixture f;
    PluginLifecycleGuard guard(f.state_dir);
    std::string error;
    ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
    ASSERT_TRUE(guard.update(f.version_a2(), {}, DependencyPolicy::Deny).allowed);
    PluginDependencies migration;
    migration.migration_failed = true;
    EXPECT_EQ(guard.rollback("plugin-a", migration, DependencyPolicy::Deny)
                  .reason_code, "migration_failed_unsafe_rollback");
    auto newer = f.version_a2();
    newer.version = "3.0.0";
    EXPECT_EQ(guard.update(newer, migration, DependencyPolicy::Deny).reason_code,
              "migration_failed_unsafe_rollback");
    PluginSlot slot;
    ASSERT_TRUE(guard.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "2.0.0");
}

TEST(PluginLifecycleGuardTest, TornJournalTailIsTruncatedAndVersionPreserved) {
    LifecycleFixture f;
    {
        PluginLifecycleGuard guard(f.state_dir);
        std::string error;
        ASSERT_TRUE(guard.register_plugin(f.version_a1(), error)) << error;
        ASSERT_TRUE(guard.update(f.version_a2(), {}, DependencyPolicy::Deny).allowed);
    }
    {
        std::ofstream out(f.state_dir / "plugin-lifecycle.journal",
                          std::ios::binary | std::ios::app);
        out << "V1|garbage|tail\n";
    }
    PluginLifecycleGuard reopened(f.state_dir);
    PluginSlot slot;
    ASSERT_TRUE(reopened.get_slot("plugin-a", slot));
    EXPECT_EQ(slot.active.version, "2.0.0");
    EXPECT_EQ(slot.previous.version, "1.0.0");
    const auto rolled = reopened.rollback("plugin-a", {},
                                          DependencyPolicy::Deny);
    ASSERT_TRUE(rolled.allowed) << rolled.reason_code;
    EXPECT_EQ(rolled.active_version, "1.0.0");
}

} // namespace
} // namespace falcon::drives
