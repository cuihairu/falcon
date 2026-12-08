/**
 * @file mail_sender.cpp
 * @brief libcurl SMTP 投递实现（A5：smtps:// + STARTTLS 证书校验默认开）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "mail_sender.hpp"

#include <curl/curl.h>

#include <cstring>
#include <stdexcept>
#include <string>

namespace falcon::accountd {

namespace {

size_t discard_body(char*, size_t size, size_t nmemb, void*)
{
    return size * nmemb;
}

} // namespace

void CurlMailSender::send(const MailMessage& msg)
{
    if (smtp_url_.empty() || from_.empty()) {
        throw std::runtime_error("smtp not configured");
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        throw std::runtime_error("curl init failed");
    }

    // SMTP 收件人列表（curl 的 reader 回调按行供单）
    curl_slist* rcpt = curl_slist_append(nullptr, msg.to.c_str());

    // MIME 面信体：Subject 头 + 空行 + 正文
    const std::string payload = "To: " + msg.to + "\r\n" +
                                "From: " + from_ + "\r\n" +
                                "Subject: " + msg.subject + "\r\n" +
                                "Content-Type: text/plain; charset=utf-8\r\n"
                                "\r\n" + msg.body + "\r\n";

    curl_easy_setopt(curl, CURLOPT_URL, smtp_url_.c_str());
    curl_easy_setopt(curl, CURLOPT_MAIL_FROM, from_.c_str());
    curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, rcpt);
    curl_easy_setopt(curl, CURLOPT_READFUNCTION,
                     +[](char* buf, size_t size, size_t nmemb, void* userdata) {
                         std::string* p = static_cast<std::string*>(userdata);
                         const size_t len = size * nmemb;
                         if (p->empty()) {
                             return static_cast<size_t>(0); // EOF：信体结束
                         }
                         const size_t n = (len < p->size()) ? len : p->size();
                         std::memcpy(buf, p->data(), n);
                         *p = p->substr(n);
                         return n;
                     });
    curl_easy_setopt(curl, CURLOPT_READDATA, &payload);
    curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_body);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

    const CURLcode rc = curl_easy_perform(curl);
    curl_slist_free_all(rcpt);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK) {
        throw std::runtime_error(std::string("smtp send failed: ") +
                                 curl_easy_strerror(rc));
    }
}

} // namespace falcon::accountd
