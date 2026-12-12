/**
 * @file host_api.hpp
 * @brief 协议层提供的宿主服务表（给第三方网盘插件使用）
 *
 * falcon_protocols 已经 PUBLIC 链接 curl；这里把同步 HTTP 能力封装成
 * 稳定的 falcon_host_api，供 PluginLoader 在加载插件前注入。
 *
 * 生命周期：返回的指针指向函数内 static 对象，进程级有效。
 */
#pragma once

#include <falcon/abi/drive_api.h>

#include <string>

namespace falcon {
namespace protocols {

/// 返回协议层宿主服务表的只读指针（进程级静态，永不为空）。
const falcon_host_api* host_api();

/**
 * @brief 设置宿主 HTTP 请求的出站代理（进程级，空串 = 直连）
 *
 * 形如 `http://127.0.0.1:7890`；宿主没有独立的代理参数槽位，资源搜索
 * 一类「出站可选代理」的配置经此生效（curl CURLOPT_PROXY）。传入空串
 * 恢复直连（仍受 curl 自身的 *_proxy 环境变量影响）。
 */
void set_host_http_proxy(const std::string& proxy_url);

/// 当前出站代理（未设置/已清除时为空串）。
std::string host_http_proxy();

} // namespace protocols
} // namespace falcon
