/**
 * @file config.cpp
 * @brief Чтение и проверка конфигурации и токена.
 *
 * Пути рабочих данных привязываются к расположению файла конфигурации,
 * а не к рабочему каталогу процесса. Для общего запуска используется каталог
 * текущего пользователя. Токен не включается в объект Config.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#include "config.hpp"
#include <algorithm>
#include <cstdlib>
#include <regex>
#include <sstream>

namespace jk
{
std::filesystem::path local_config_path()
{
    std::filesystem::path root;
#ifdef _WIN32
    // Широкий API окружения сохраняет путь профиля с не-ASCII символами.
    if (const auto* value = _wgetenv(L"LOCALAPPDATA"); value && *value)
        root = value;
#else
    // Относительный XDG_CONFIG_HOME недопустим согласно XDG Base Directory Specification.
    if (const auto* value = std::getenv("XDG_CONFIG_HOME"); value && *value)
        root = value;
    if (!root.is_absolute())
    {
        root.clear();
        if (const auto* value = std::getenv("HOME"); value && *value)
        {
            root = value;
            if (root.is_absolute())
                root /= ".config";
        }
    }
#endif
    // При некорректном окружении не используем текущий каталог: он может синхронизироваться с Git.
    if (!root.is_absolute())
        throw RuleError("Не определён абсолютный локальный каталог настроек. Укажите --config PATH.");
    return root / "JK_Assorty_Bot" / "TestCpp" / "config.json";
}

void validate_socks5_proxy(const std::string& proxy)
{
    if (proxy.empty())
        return;
    // Только SOCKS5 с удалённым DNS. Для AF_UNIX принимаем абсолютный
    // файловый путь без URL-кодирования, пустых и относительных компонентов.
    static const std::regex tcp(R"(socks5h://([A-Za-z0-9][A-Za-z0-9.-]{0,252}):([0-9]{1,5}))");
    std::smatch match;
    if (std::regex_match(proxy, match, tcp) && std::stoi(match[2].str()) >= 1 &&
        std::stoi(match[2].str()) <= 65535)
        return;
    constexpr std::string_view prefix = "socks5h://localhost";
    static const std::regex path_format(R"((/[A-Za-z0-9_.~-]+)+)");
    if (proxy.starts_with(prefix))
    {
        const auto path = proxy.substr(prefix.size());
        // Linux sockaddr_un.sun_path: 108 байт, включая завершающий ноль.
        if (path.size() <= 107 && std::regex_match(path, path_format))
        {
            const auto parts = split(path, '/');
            if (std::none_of(parts.begin(), parts.end(), [](const auto& part)
                { return part == "." || part == ".."; }))
                return;
        }
    }
    throw RuleError("socks5_proxy: требуется socks5h://HOST:PORT или socks5h://localhost/абсолютный-путь (без учётных данных).");
}

void validate_socks5_auth(const std::string& proxy, const Socks5Auth& auth)
{
    if (auth.username.empty() && auth.password.empty())
        return;
    // Ограничиваем переносимый алфавит, длину полей RFC 1929 и исключаем URL/управляющие символы.
    static const std::regex field("[A-Za-z0-9_.~-]{1,255}");
    if (proxy.empty() || !std::regex_match(auth.username, field) || !std::regex_match(auth.password, field))
        throw RuleError("socks5.auth: требуются адрес прокси, имя и пароль допустимого формата.");
}

Socks5Auth load_socks5_auth(const std::filesystem::path& file, const std::string& proxy)
{
    auto path = std::filesystem::absolute(file).parent_path() / "socks5.auth";
    // Не заменяем ошибочный существующий файл неаутентифицированным подключением.
    if (!std::filesystem::exists(path) && !std::filesystem::is_symlink(path))
        return {};
    if (std::filesystem::is_symlink(path) || !std::filesystem::is_regular_file(path) ||
        std::filesystem::file_size(path) > 514)
        throw RuleError("socks5.auth: ожидается обычный файл допустимого размера.");
    std::istringstream stream(read_text(path));
    Socks5Auth auth;
    std::string extra;
    if (!std::getline(stream, auth.username) || !std::getline(stream, auth.password) ||
        std::getline(stream, extra))
        throw RuleError("socks5.auth: ожидаются ровно две строки (имя и пароль).");
    // Поддерживаем LF и CRLF, не удаляя остальные символы секрета.
    for (auto* value : {&auth.username, &auth.password})
        if (!value->empty() && value->back() == '\r')
            value->pop_back();
    if (auth.username.empty() || auth.password.empty())
        throw RuleError("socks5.auth: имя и пароль не должны быть пустыми.");
    validate_socks5_auth(proxy, auth);
    return auth;
}

Config load_config(const std::filesystem::path& file)
{
    auto j = json::parse(read_text(file));
    Config c;
    if (!get(j, "group_id").is_int64() || !get(j, "owner_id").is_int64())
        throw RuleError("group_id и owner_id должны быть целыми числами.");
    c.group = n(j, "group_id");
    c.owner = n(j, "owner_id");
    // Режим настройки допускается только при отсутствии обоих ID; частичная привязка опасна.
    if (c.group > 0 || c.owner < 0 || ((c.group == 0) != (c.owner == 0)))
        throw RuleError("Задайте оба идентификатора либо оба равными 0 для режима настройки.");
    if (!get(j, "houses").is_object())
        throw RuleError("Задайте houses.");
    c.houses = get(j, "houses").as_object();
    if (c.houses.empty() || c.houses.size() > 30)
        throw RuleError("От 1 до 30 домов.");
    // Ключ используется в callback_data, поэтому ограничиваем его алфавит и длину.
    for (const auto& kv : c.houses)
        if (!std::regex_match(std::string(kv.key()), std::regex("[A-Za-z0-9_-]{1,16}")) ||
            !kv.value().is_string() || str(kv.value()).empty() || utf8_length(str(kv.value())) > 50)
            throw RuleError("Некорректное описание дома.");
    c.owner_username = text(j, "owner_username");
    if (c.owner_username.starts_with('@'))
        c.owner_username.erase(0, 1);
    if (!c.owner_username.empty() && !std::regex_match(c.owner_username, std::regex("[A-Za-z0-9_]{4,32}")))
        throw RuleError("Некорректное имя владельца.");
    c.policy_url = text(j, "policy_url");
    if (!c.policy_url.empty() && !c.policy_url.starts_with("https://"))
        throw RuleError("policy_url должен использовать HTTPS.");
    auto data = text(j, "data_dir");
    if (data.empty())
        data = "data_cpp";
    // Одинаковый путь данных при запуске из CLion, терминала и службы.
    c.data_dir = std::filesystem::absolute(file).parent_path() /
                 std::filesystem::path(std::u8string(data.begin(), data.end()));
    if (exists(get(j, "tick_seconds")))
        c.tick_seconds = int(std::clamp<Id>(n(j, "tick_seconds"), 10, 300));
    // Не принимаем строку или число за разрешение использовать дополнительное хранилище доверия.
    if (const auto* value = j.as_object().if_contains("native_ca"))
    {
        if (!value->is_bool())
            throw RuleError("native_ca должен иметь логический тип true или false.");
        c.native_ca = value->as_bool();
    }
    if (const auto* value = j.as_object().if_contains("neighbor_features_test_only"))
    {
        if (!value->is_bool())
            throw RuleError("neighbor_features_test_only должен иметь логический тип true или false.");
        c.neighbor_features_test_only = value->as_bool();
    }
    if (const auto* value = j.as_object().if_contains("socks5_proxy"))
    {
        if (!value->is_string())
            throw RuleError("socks5_proxy должен иметь строковый тип.");
        c.socks5_proxy = str(*value);
        validate_socks5_proxy(c.socks5_proxy);
    }
    return c;
}

std::string get_token(const std::filesystem::path& file)
{
    std::string token;
    // Переменная окружения имеет приоритет над локальным файлом секрета.
    if (auto s = std::getenv("TELEGRAM_BOT_TOKEN"))
        token = trim(s);
    if (token.empty())
    {
        auto p = std::filesystem::absolute(file).parent_path() / ".env";
        if (std::filesystem::exists(p))
            for (auto line : split(read_text(p), '\n'))
            {
                auto pos = line.find('=');
                if (pos != line.npos && trim(line.substr(0, pos)) == "TELEGRAM_BOT_TOKEN")
                {
                    token = trim(line.substr(pos + 1));
                    if (token.size() >= 2 && ((token.front() == '"' && token.back() == '"') ||
                                              (token.front() == '\'' && token.back() == '\'')))
                        token = token.substr(1, token.size() - 2);
                    break;
                }
            }
    }
    if (!std::regex_match(token, std::regex("[0-9]+:[A-Za-z0-9_-]+")))
        throw RuleError("Задайте корректный TELEGRAM_BOT_TOKEN в .env или переменной окружения.");
    return token;
}
} // namespace jk
