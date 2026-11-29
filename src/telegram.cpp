/**
 * @file telegram.cpp
 * @brief Синхронный HTTPS-клиент Telegram Bot API.
 *
 * Выполняет запросы JSON с проверкой TLS, ограничением времени и размера ответа.
 * Преобразует ошибки транспорта и Telegram в ApiError без вывода секретного URL
 * и содержимого ответов. Не принимает решений о допуске пользователей.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#include "telegram.hpp"
#include "config.hpp"
#include <boost/system/error_code.hpp>
#include <curl/curl.h>
#include <algorithm>
#include <memory>
#include <limits>
#include <regex>

namespace jk
{
/// @brief Собрать диагностику из кодов, не используя URL запроса и тело ответа.
static std::string error_text(std::string method, int http, int api, int curl_code, const std::string& stage)
{
    std::string s = "Telegram " + method + ": ";
    if (curl_code)
    {
        s += "libcurl=" + std::to_string(curl_code) + " (" +
            curl_easy_strerror(static_cast<CURLcode>(curl_code)) + "); ";
    }
    s += "HTTP=" + std::to_string(http) + ", API=" + std::to_string(api);
    if (!stage.empty())
    {
        s += "; " + stage;
    }
    return s;
}

ApiError::ApiError(std::string method, int h, int a, int c, int retry, std::string stage)
    : std::runtime_error(error_text(std::move(method), h, a, c, stage)), http(h), api(a), transport(c),
      retry_after(retry)
{
}

int api_retry_delay(const ApiError& error, int minimum)
{
    if (error.http == 429 || error.api == 429)
    {
        return std::max(minimum, error.retry_after);
    }
    return std::clamp(error.retry_after, minimum, 60);
}

/**
 * @brief Принять блок ответа libcurl; ограничение 8 МиБ защищает память устройства.
 * @return Число принятых байтов или 0 при превышении предела/ошибке. Исключения
 * не пересекают границу обратного вызова C.
 */
static size_t receive(char* p, size_t s, size_t n, void* dst)
{
    auto& body = *static_cast<std::string*>(dst);
    if (s && n > SIZE_MAX / s)
    {
        return 0;
    }
    auto len = s * n;
    if (len > 8 * 1024 * 1024 || body.size() > 8 * 1024 * 1024 - len)
    {
        return 0;
    }
    try
    {
        body.append(p, len);
        return len;
    }
    catch (...)
    {
        return 0;
    }
}

Telegram::Telegram(std::string token, bool native_ca, std::string socks5_proxy, Socks5Auth auth)
    : native_ca_(native_ca), socks5_proxy_(std::move(socks5_proxy)), socks5_auth_(std::move(auth))
{
    validate_socks5_proxy(socks5_proxy_);
    validate_socks5_auth(socks5_proxy_, socks5_auth_);
    if (socks5_proxy_.starts_with("socks5h://localhost/"))
    {
        // Прокси AF_UNIX поддерживается с libcurl 7.84.0; без этой возможности
        // не допускаем интерпретацию адреса как обычного TCP-прокси.
        const auto* version = curl_version_info(CURLVERSION_NOW);
        if (!version || version->version_num < 0x075400 || !(version->features & CURL_VERSION_UNIX_SOCKETS))
            throw RuleError("socks5_proxy: требуется libcurl 7.84.0+ с поддержкой Unix-сокетов.");
    }
#if !defined(_WIN32) || !defined(CURLSSLOPT_NATIVE_CA)
    if (native_ca_)
        throw RuleError("--ca-native доступен только в Windows с поддержкой CURLSSLOPT_NATIVE_CA.");
#endif
    if (!std::regex_match(token, std::regex("[0-9]+:[A-Za-z0-9_-]+")))
    {
        throw RuleError("Некорректный токен.");
    }
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
    {
        throw std::runtime_error("Не удалось инициализировать libcurl.");
    }
    base_ = "https://api.telegram.org/bot" + token + "/";
}

Telegram::~Telegram()
{
    curl_global_cleanup();
}

std::string Telegram::backend()
{
    auto* v = curl_version_info(CURLVERSION_NOW);
    return std::string(v->version) + "; TLS: " + (v->ssl_version ? v->ssl_version : "нет");
}

J Telegram::call(std::string_view method, O args)
{
    std::string m(method);
    if (!std::regex_match(m, std::regex("[A-Za-z]+")))
    {
        throw std::runtime_error("Некорректное имя метода API.");
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < retry_not_before_)
    {
        const auto delay = std::chrono::ceil<std::chrono::seconds>(retry_not_before_ - now).count();
        throw ApiError(m, 429, 429, 0, static_cast<int>(delay), "ожидание retry_after");
    }
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl)
    {
        throw std::runtime_error("Не удалось создать запрос libcurl.");
    }
    std::string url = base_ + m, body, request = json::serialize(args);
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        curl_slist_append(nullptr, "Content-Type: application/json"), curl_slist_free_all);
    if (!headers)
    {
        throw std::runtime_error("Не удалось создать заголовок HTTP.");
    }
    auto* c = curl.get();
    const auto option = [&](CURLoption key, auto v)
    {
        auto r = curl_easy_setopt(c, key, v);
        if (r != CURLE_OK)
        {
            throw ApiError(m, 0, 0, r, 0, "настройка запроса");
        }
    };
    option(CURLOPT_URL, url.c_str());
    if (!socks5_proxy_.empty())
    {
        // Явный прокси имеет приоритет над окружением; NO_PROXY не может обойти его.
        // При отказе SOCKS5 нет повторного запроса без прокси. TLS по-прежнему сквозной.
        option(CURLOPT_PROXY, socks5_proxy_.c_str());
        option(CURLOPT_PROXYTYPE, static_cast<long>(CURLPROXY_SOCKS5_HOSTNAME));
        option(CURLOPT_NOPROXY, "");
        if (!socks5_auth_.username.empty())
        {
            // RFC 1929: передаём поля отдельно, не формируя URL с паролем.
            option(CURLOPT_SOCKS5_AUTH, static_cast<long>(CURLAUTH_BASIC));
            option(CURLOPT_PROXYUSERNAME, socks5_auth_.username.c_str());
            option(CURLOPT_PROXYPASSWORD, socks5_auth_.password.c_str());
        }
    }
    option(CURLOPT_HTTPHEADER, headers.get());
    option(CURLOPT_POST, 1L);
    option(CURLOPT_POSTFIELDS, request.c_str());
    option(CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(request.size()));
    option(CURLOPT_CONNECTTIMEOUT, 10L);
    // Долгий опрос должен успеть завершиться раньше транспортного тайм-аута.
    option(CURLOPT_TIMEOUT, long(std::max<Id>(20, n(J(args), "timeout") + 15)));
    option(CURLOPT_WRITEFUNCTION, receive);
    option(CURLOPT_WRITEDATA, &body);
    option(CURLOPT_SSL_VERIFYPEER, 1L);
    option(CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef CURLSSLOPT_NATIVE_CA
    // Дополняем штатное хранилище libcurl сертификатами Windows.
    // Проверки цепочки и имени сервера остаются обязательными.
    if (native_ca_)
    {
        option(CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_NATIVE_CA));
    }
#endif
    // Не передаём содержащий токен адрес по перенаправлению на другой узел.
    option(CURLOPT_FOLLOWLOCATION, 0L);
    option(CURLOPT_NOSIGNAL, 1L);
    const auto r = curl_easy_perform(c);
    long http = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http);
    // Не используем URL, тело ответа, ERRORBUFFER или verbose: они могут содержать токен и личные данные.
    if (r != CURLE_OK)
    {
        std::string stage;
        switch (r)
        {
        case CURLE_COULDNT_RESOLVE_HOST:
            stage = "DNS сервера";
            break;
        case CURLE_COULDNT_RESOLVE_PROXY:
            stage = "DNS прокси";
            break;
        case CURLE_COULDNT_CONNECT:
            stage = socks5_proxy_.empty() ? "TCP-соединение" :
                    (socks5_proxy_.starts_with("socks5h://localhost/") ?
                        "соединение с Unix-сокетом прокси" : "TCP-соединение с прокси");
            break;
#if LIBCURL_VERSION_NUM >= 0x074900
        case CURLE_PROXY:
            stage = "обмен с прокси";
            break;
#endif
        case CURLE_OPERATION_TIMEDOUT:
            stage = "тайм-аут соединения или ответа";
            break;
        case CURLE_PEER_FAILED_VERIFICATION:
            stage = "проверка сертификата TLS";
            break;
        case CURLE_SSL_CONNECT_ERROR:
            stage = "рукопожатие TLS";
            break;
        case CURLE_SSL_CACERT_BADFILE:
            stage = "хранилище доверенных сертификатов";
            break;
        default:
            stage = "сетевой обмен";
            break;
        }
        throw ApiError(m, int(http), 0, r, 0, stage);
    }
    try
    {
        return decode_telegram_response(method, int(http), body);
    }
    catch (const ApiError& e)
    {
        if (e.http == 429 || e.api == 429)
        {
            retry_not_before_ = std::chrono::steady_clock::now() +
                std::chrono::seconds(api_retry_delay(e, 3));
        }
        throw;
    }
}

J decode_telegram_response(std::string_view method, int http, std::string_view body)
{
    const std::string m(method);
    boost::system::error_code ec;
    auto obj = json::parse(body, ec);
    if (ec || !obj.is_object())
    {
        throw ApiError(m, int(http), 0, 0, 0, "ответ не является объектом JSON Telegram");
    }
    // Telegram отклоняет редактирование, если текст и кнопки уже совпадают. Это успешное
    // отображение нужного экрана, а не повод отправлять его ещё раз. Описание в журнал не выводим.
    if ((method == "editMessageText" || method == "editMessageReplyMarkup") && http == 400 && n(obj, "error_code") == 400 &&
        text(obj, "description").starts_with("Bad Request: message is not modified"))
    {
        return true;
    }
    // Уже удалённое сообщение удовлетворяет операции очистки, в том числе после повторной доставки.
    if (method == "deleteMessage" && http == 400 && n(obj, "error_code") == 400 &&
        text(obj, "description") == "Bad Request: message to delete not found")
    {
        return true;
    }
    // Успех HTTP сам по себе не означает успех метода Telegram: проверяем структуру ответа.
    if (http < 200 || http >= 300 || !b(obj, "ok") || !obj.as_object().contains("result"))
    {
        const auto api_code = int(n(obj, "error_code"));
        const auto delay = int(std::clamp<Id>(n(get(obj, "parameters"), "retry_after"), 0,
                                             std::numeric_limits<int>::max()));
        throw ApiError(m, int(http), api_code, 0, delay, "запрос отклонён");
    }
    return get(obj, "result");
}

bool present(const J& m)
{
    auto s = text(m, "status");
    return s == "creator" || s == "administrator" || s == "member" ||
           (s == "restricted" && b(m, "is_member"));
}
} // namespace jk
