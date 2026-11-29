/**
 * @file telegram.hpp
 * @brief Интерфейс транспорта Telegram Bot API.
 *
 * Api отделяет прикладные сценарии от HTTPS. Telegram реализует синхронный
 * обмен посредством libcurl. Ошибки разделены на транспортные, HTTP и API;
 * секретный URL в диагностических сообщениях не используется.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#pragma once

#include "config.hpp"
#include <chrono>

namespace jk
{
/// @brief Ошибка транспорта, HTTP или Telegram с диагностикой без секретного URL.
struct ApiError : std::runtime_error
{
    /// @brief Коды HTTP, Telegram, libcurl и рекомендованная задержка повтора в секундах; 0 — не задано.
    int http{}, api{}, transport{}, retry_after{};

    /// @brief Сформировать безопасную диагностику по кодам, имени метода и доверенному описанию этапа.
    ApiError(std::string method, int http_code, int api_code, int curl_code, int retry = 0,
             std::string stage = {});
};

/// @brief Задержка повтора: для 429 соблюдает retry_after без обрезки до 60 секунд.
int api_retry_delay(const ApiError& error, int minimum);

/// @brief Проверить JSON-ответ Telegram без сетевого обмена; возвращает result или безопасную ошибку.
J decode_telegram_response(std::string_view method, int http, std::string_view body);

/// @brief Абстракция синхронных вызовов Bot API для реального транспорта и имитации в испытаниях.
class Api
{
public:
    virtual ~Api() = default;

    /**
     * @brief Выполнить метод Telegram с аргументами JSON.
     * @param method Имя метода Bot API.
     * @param args Объект параметров.
     * @return Значение поля result успешного ответа.
     * @throws ApiError При отказе транспорта или API.
     */
    virtual J call(std::string_view method, O args = {}) = 0;
};

/// @brief Реальный клиент HTTPS с собственным временем жизни глобального состояния libcurl.
class Telegram final : public Api
{
    /// @brief Базовый секретный URL с токеном; не выводить в диагностику.
    std::string base_;
    /// @brief Признак дополнительного доверия системным сертификатам Windows.
    bool native_ca_{};
    /// @brief Явный адрес SOCKS5 с удалённым разрешением DNS; не допускает обхода прокси.
    std::string socks5_proxy_;
    /// @brief Секреты прокси; не включаются в URL и диагностику.
    Socks5Auth socks5_auth_;
    /// @brief Монотонная граница запрета новых запросов после ответа Telegram 429.
    std::chrono::steady_clock::time_point retry_not_before_{};

public:
    // Системное хранилище Windows подключается только по явному запросу.
    /**
     * @brief Инициализировать libcurl и проверить формат токена.
     * @param token Секрет BotFather.
     * @param native_ca Разрешить системное хранилище CA Windows; на неподдерживаемой платформе — отказ.
     * @param socks5_proxy Адрес SOCKS5 через TCP или файловый Unix-сокет без пароля; пустой сохраняет штатный выбор libcurl.
     * @param auth Необязательная пара учётных данных SOCKS5.
     */
    explicit Telegram(std::string token, bool native_ca = false, std::string socks5_proxy = {},
                      Socks5Auth auth = {});

    /// @brief Завершить глобальное обслуживание libcurl после окончания всех запросов.
    ~Telegram() override;

    Telegram(const Telegram&) = delete;

    Telegram& operator=(const Telegram&) = delete;

    /// @brief Выполнить запрос с проверкой TLS, без перехода по перенаправлению.
    J call(std::string_view method, O args = {}) override;

    /// @brief Получить версии libcurl и TLS-библиотеки для диагностики.
    static std::string backend();
};

/// @brief Определить фактическое членство по объекту ChatMember, включая ограниченного участника.
bool present(const J& member);
} // namespace jk
