#pragma once
// Транспорт Telegram Bot API. 27.11.2026. Мизикин Владислав.
#include "json.hpp"
namespace jk
{
struct ApiError : std::runtime_error
{
    int http{}, api{}, transport{}, retry_after{};
    ApiError(std::string method, int http_code, int api_code, int curl_code, int retry = 0,
             std::string stage = {});
};
class Api
{
  public:
    virtual ~Api() = default;
    virtual J call(std::string_view method, O args = {}) = 0;
};
class Telegram final : public Api
{
    std::string base_;
    bool native_ca_{};

  public:
    // Системное хранилище Windows подключается только по явному запросу.
    explicit Telegram(std::string token, bool native_ca = false);
    ~Telegram() override;
    Telegram(const Telegram&) = delete;
    Telegram& operator=(const Telegram&) = delete;
    J call(std::string_view method, O args = {}) override;
    static std::string backend();
};
bool present(const J& member);
} // namespace jk
