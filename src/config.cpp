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

bool Config::has_apartments(std::string_view house) const
{
    const auto it = apartments.find(std::string(house));
    return it != apartments.end() && !it->second.empty();
}

std::optional<Id> Config::apartment_floor(std::string_view house, std::string_view apartment) const
{
    const auto it = apartments.find(std::string(house));
    if (it == apartments.end()) return std::nullopt;
    const auto floor = it->second.find(std::string(apartment));
    return floor == it->second.end() ? std::nullopt : std::optional<Id>(floor->second);
}

std::string Config::checked_apartment(std::string_view house, std::string a) const
{
    if (!houses.if_contains(house)) throw RuleError("Выберите дом из списка.");
    a = trim(a);
    // Разрешены только номер и буквенный индекс квартиры, не произвольные персональные данные.
    static const std::string letters =
        "(?:[A-Za-z]|А|Б|В|Г|Д|Е|Ё|Ж|З|И|Й|К|Л|М|Н|О|П|Р|С|Т|У|Ф|Х|Ц|Ч|Ш|Щ|Ъ|Ы|Ь|Э|Ю|Я|а|б|в|г|д|е|ё|ж|з|и|й|"
        "к|л|м|н|о|п|р|с|т|у|ф|х|ц|ч|ш|щ|ъ|ы|ь|э|ю|я)";
    static const std::regex pattern("[0-9]{1,5}" + letters + "?(?:[-/][0-9]{1,4}" + letters + "?)?");
    if (!std::regex_match(a, pattern))
    {
        throw RuleError("Введите номер квартиры, например 137 или 137А.");
    }
    // Начальные нули не создают отдельную квартиру и не обходят ограничение числа собственников.
    const auto digits = a.find_first_not_of("0123456789");
    const auto number = integer(a.substr(0, digits), 1, 99999);
    a = std::to_string(number) + (digits == a.npos ? "" : a.substr(digits));
    if (has_apartments(house) && !apartment_floor(house, a))
        throw RuleError("Такой квартиры нет в справочнике выбранного корпуса.");
    return a;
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
    // Справочные количества и адресный перечень задаются независимо: количество не порождает номера.
    if (const auto* counts = j.as_object().if_contains("apartment_counts"))
    {
        if (!counts->is_object()) throw RuleError("apartment_counts: ожидается объект корпус → количество.");
        for (const auto& kv : counts->as_object())
        {
            if (!c.houses.if_contains(kv.key()) || !kv.value().is_int64() || num(kv.value()) <= 0 || num(kv.value()) > 99999)
                throw RuleError("apartment_counts: неизвестный корпус или недопустимое количество.");
            c.apartment_counts.emplace(std::string(kv.key()), num(kv.value()));
        }
    }
    if (const auto* catalog = j.as_object().if_contains("apartments"))
    {
        if (!catalog->is_object()) throw RuleError("apartments: ожидается объект корпус → этаж → номера квартир.");
        for (const auto& h : catalog->as_object())
        {
            const auto key = std::string(h.key());
            if (!c.houses.if_contains(key) || !h.value().is_object())
                throw RuleError("apartments: неизвестный корпус или неверное описание этажей.");
            auto& numbers = c.apartments[key];
            for (const auto& level : h.value().as_object())
            {
                Id floor{};
                try { floor = integer(level.key(), -999, 999); }
                catch (const RuleError&) { throw RuleError("apartments: неверный номер этажа."); }
                if (std::to_string(floor) != level.key() || !level.value().is_array())
                    throw RuleError("apartments: этаж должен содержать массив номеров квартир.");
                for (const auto& number : level.value().as_array())
                {
                    if (!number.is_int64() || num(number) < 1 || num(number) > 99999)
                        throw RuleError("apartments: номер квартиры должен быть положительным целым числом до 99999.");
                    if (!numbers.emplace(std::to_string(num(number)), floor).second)
                        throw RuleError("apartments: повтор номера квартиры в одном корпусе.");
                }
            }
            const auto count = c.apartment_counts.find(key);
            // Все пустые этажи — заготовка. Частично заполненный корпус с известным количеством не принимаем.
            if (!numbers.empty() && count != c.apartment_counts.end() && Id(numbers.size()) != count->second)
                throw RuleError("apartments: число квартир корпуса не совпадает с apartment_counts.");
        }
    }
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
    if (const auto* value = j.as_object().if_contains("widgets_enabled"))
    {
        if (!value->is_bool())
            throw RuleError("widgets_enabled должен иметь логический тип true или false.");
        c.widgets_enabled = value->as_bool();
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
