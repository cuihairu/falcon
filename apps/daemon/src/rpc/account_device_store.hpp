/**
 * @file account_device_store.hpp
 * @brief 本机已绑定设备表（ACC-SRV-006）：强身份门验签后的 daemon id
 *        须在本表中才获准。持久化于配置目录 falcon-account-devices.json。
 *
 * 与 `falcon-pairing.json`（配对台账，按端点寻址）互补：配对台账记录
 * 「和谁配对过」，本表记录「谁的账号设备可以用本机任务面」。
 *
 * 线程安全：RPC 工作线程并发调用，全部入口一把互斥。
 *
 * @author Falcon Team
 * @date 2026-12-10
 */

#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

struct BoundAccountDevice {
    std::string daemon_id;      ///< 64 hex（验签指纹 32 hex + 32 个 0）
    std::string name;           ///< 显示名（绑定方自报，可为空）
    std::string user_falcon_id; ///< 账号用户 id（lookup 回告，可为空）
    std::int64_t bound_at = 0;  ///< 绑定时刻（epoch 秒）
};

class AccountDeviceStore {
public:
    /// @param store_path 设备表文件路径（父目录不存在则创建）
    /// @param now epoch 秒时钟源（测试注入驱动 bound_at）
    explicit AccountDeviceStore(std::string store_path,
                                std::function<std::int64_t()> now = {});
    ~AccountDeviceStore();

    /// 绑定（幂等：同 id 重绑仅刷新 name / user_falcon_id）
    BoundAccountDevice bind(const std::string& daemon_id,
                            const std::string& name,
                            const std::string& user_falcon_id);
    /// @return 是否确有一条被移除
    bool unbind(const std::string& daemon_id);
    /// 强身份门查询谓词（线程安全）
    bool contains(const std::string& daemon_id) const;
    std::vector<BoundAccountDevice> devices() const;

private:
    void load();
    void save_locked();
    /// daemon id 形状：64 位小写 hex
    static bool valid_id(const std::string& id);

    std::string store_path_;
    std::function<std::int64_t()> now_;
    mutable std::mutex mutex_;
    std::vector<BoundAccountDevice> devices_;
};

} // namespace falcon::daemon::rpc
