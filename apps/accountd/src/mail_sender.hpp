/**
 * @file mail_sender.hpp
 * @brief 邮件通道接缝（A5）：生产 libcurl SMTP（smtps://），测试注入
 *        内存假件捕获验证码。接口只承诺「投出去或抛异常」——防枚举
 *        的响应形状与投递结果解耦
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <string>
#include <vector>

namespace falcon::accountd {

struct MailMessage
{
    std::string to;
    std::string subject;
    std::string body;
};

class MailSender
{
public:
    virtual ~MailSender() = default;

    /// 投递失败抛 std::runtime_error（调用方决定是否影响响应形状）
    virtual void send(const MailMessage& msg) = 0;
};

/// 生产实现：libcurl SMTP（smtps://URL + MAIL FROM；未配置 URL 时抛）
class CurlMailSender final : public MailSender
{
public:
    CurlMailSender(std::string smtp_url, std::string from)
        : smtp_url_(std::move(smtp_url)), from_(std::move(from))
    {
    }

    void send(const MailMessage& msg) override;

private:
    std::string smtp_url_;
    std::string from_;
};

} // namespace falcon::accountd
