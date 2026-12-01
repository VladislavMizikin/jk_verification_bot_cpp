/**
 * @file config.hpp
 * @brief Параметры запуска и загрузка секрета.
 *
 * Конфигурация определяет группу, владельца, справочник домов и каталог данных.
 * Токен читается отдельно из окружения или локального файла .env.
 * Общие конфигурации запуска используют локальный каталог текущего пользователя.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#pragma once
#include "util.hpp"
#include <map>
#include <optional>

namespace jk
{
/// @brief Проверенные параметры экземпляра; нулевые group и owner означают режим настройки.
struct Config
{
    /// @brief Идентификаторы супергруппы и владельца Telegram (не статус собственника).
    Id group{}, owner{};
    /// @brief Ожидаемое публичное имя владельца и необязательная HTTPS-ссылка на правила.
    std::string owner_username, policy_url;
    /// @brief Справочник: стабильный ключ дома → отображаемое наименование.
    O houses;
    /// @brief Справочные количества квартир; сами по себе не доказывают диапазон номеров.
    std::map<std::string, Id> apartment_counts;
    /// @brief Проверенный каталог: дом → канонический номер квартиры → этаж.
    /// Пустой каталог дома означает, что фактический перечень ещё не задан.
    std::map<std::string, std::map<std::string, Id>> apartments;
    /// @brief Признак наличия полного перечня квартир указанного дома.
    bool has_apartments(std::string_view house) const;
    /// @brief Проверить и нормализовать номер; при полном каталоге проверить существование квартиры.
    std::string checked_apartment(std::string_view house, std::string value) const;
    /// @brief Этаж по каталогу; nullopt при неизвестном адресе.
    std::optional<Id> apartment_floor(std::string_view house, std::string_view apartment) const;
    /// @brief Абсолютный каталог реестра и блокировки экземпляра.
    std::filesystem::path data_dir;
    /// @brief Период обслуживания в секундах; при чтении ограничивается диапазоном 10–300.
    int tick_seconds = 30;
    /// @brief Явно разрешённое дополнение доверенных CA сертификатами Windows; по умолчанию выключено.
    bool native_ca = false;
    /// @brief Только испытания дополнительных профилей, справочника и поздравлений на условных данных.
    bool neighbor_features_test_only = false;
    /// @brief Разрешить экспериментальные HTML-виджеты Telegram; по умолчанию используется текст.
    bool widgets_enabled = false;
    /// @brief Явный SOCKS5 с разрешением DNS на прокси; пустая строка сохраняет прежний режим.
    std::string socks5_proxy;
};

/**
 * @brief Определить путь к локальному config.json вне каталога исходников.
 * @return Windows: LOCALAPPDATA/JK_Assorty_Bot/TestCpp/config.json;
 * Linux: XDG_CONFIG_HOME или HOME/.config с тем же относительным путём.
 * @throws RuleError Если отсутствует подходящий абсолютный системный каталог.
 * Файлы и каталоги не создаются; рабочий каталог процесса не используется.
 */
std::filesystem::path local_config_path();
/**
 * @brief Проверить адрес SOCKS5: HOST:PORT, localhost/абсолютный-путь AF_UNIX или пустую строку.
 * @throws RuleError При неверном формате, порте, пути или наличии учётных данных в адресе.
 */
void validate_socks5_proxy(const std::string& proxy);
/// @brief Учётные данные SOCKS5; пустая пара означает прокси без аутентификации.
struct Socks5Auth
{
    std::string username, password;
};
/**
 * @brief Проверить пару учётных данных отдельно от адреса прокси.
 * @throws RuleError Если задана неполная пара, недопустимые символы или нет адреса прокси.
 */
void validate_socks5_auth(const std::string& proxy, const Socks5Auth& auth);
/**
 * @brief Прочитать необязательный socks5.auth рядом с конфигурацией.
 * @return Имя пользователя и пароль (две отдельные строки); при отсутствии файла — пустая пара.
 * @throws RuleError Если существующий файл пуст или имеет неверный формат.
 * Секреты не входят в JSON, URL и сообщения диагностики.
 */
Socks5Auth load_socks5_auth(const std::filesystem::path& file, const std::string& proxy);
/**
 * @brief Прочитать JSON, проверить параметры и вычислить путь данных.
 * @param file Путь к конфигурации.
 * @return Проверенная конфигурация.
 * @throws RuleError При недопустимых параметрах; ошибки чтения и JSON передаются вызывающему коду.
 */
Config load_config(const std::filesystem::path& file);
/**
 * @brief Загрузить токен: сначала окружение, затем .env рядом с конфигурацией.
 * @param file Путь к конфигурации, а не к файлу секрета.
 * @return Токен Telegram без внешних кавычек.
 * @throws RuleError Если токен отсутствует или имеет недопустимый формат.
 */
std::string get_token(const std::filesystem::path& file);
} // namespace jk
