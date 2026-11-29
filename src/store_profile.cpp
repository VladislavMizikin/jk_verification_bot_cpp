/**
 * @file store_profile.cpp
 * @brief Добровольные профили и раздельные разрешения на предоставление данных соседям.
 *
 * Реестр оснований допуска не изменяется при работе с дополнительными сведениями.
 * Версия согласия и срок относятся к тестовому режиму. Сетевых операций нет.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */
#include "store.hpp"
#include <chrono>

namespace jk
{
namespace
{
/// @brief Ограничить длину имени и исключить управляющие символы без ограничения письменности.
std::string checked_name(std::string value)
{
    value = trim(std::move(value));
    if (utf8_length(value) > 100)
        throw RuleError("Имя должно содержать не более 100 символов.");
    for (unsigned char c : value)
        if (c < 32 || c == 127) throw RuleError("Введите имя одной строкой.");
    return value;
}

/// @brief Нормализовать международный номер; проверка владения номером выполняется при получении Contact.
std::string checked_phone(std::string value)
{
    value = trim(std::move(value));
    if (value.empty()) return {};
    std::string digits;
    for (std::size_t i = 0; i < value.size(); ++i)
    {
        char c = value[i];
        if (c >= '0' && c <= '9') digits += c;
        else if (!(c == ' ' || c == '-' || c == '(' || c == ')' || (c == '+' && i == 0)))
            throw RuleError("Введите номер в международном формате, начиная с +.");
    }
    if (digits.size() < 7 || digits.size() > 15 || digits.front() == '0')
        throw RuleError("Введите номер в международном формате: 7–15 цифр.");
    return "+" + digits;
}

/// @brief Разобрать ДД.ММ без года, включая 29 февраля; хранить ММ-ДД.
std::string checked_birthday(std::string value)
{
    value = trim(std::move(value));
    if (value.empty()) return {};
    if (value.size() != 5 || value[2] != '.') throw RuleError("Введите день и месяц в формате ДД.ММ, без года.");
    using namespace std::chrono;
    auto d = day{unsigned(integer(std::string_view(value).substr(0, 2), 1, 31))};
    auto m = month{unsigned(integer(std::string_view(value).substr(3, 2), 1, 12))};
    if (!(year{2000}/m/d).ok()) throw RuleError("Некорректный день рождения.");
    return value.substr(3, 2) + "-" + value.substr(0, 2);
}

/// @brief Регистронезависимый поиск латиницы ASCII и русской кириллицы в UTF-8.
std::string fold(std::string value)
{
    for (std::size_t i = 0; i < value.size(); ++i)
    {
        auto c = static_cast<unsigned char>(value[i]);
        if (c >= 'A' && c <= 'Z') value[i] = char(c + 32);
        else if (c == 0xd0 && i + 1 < value.size())
        {
            auto d = static_cast<unsigned char>(value[i+1]);
            if (d == 0x81) { value[i] = char(0xd1); value[++i] = char(0x91); }
            else if (d >= 0x90 && d <= 0x9f) value[++i] = char(d + 32);
            else if (d >= 0xa0 && d <= 0xaf) { value[i] = char(0xd1); value[++i] = char(d - 32); }
        }
    }
    return value;
}
}

J Store::profile(Id uid)
{
    return one("SELECT * FROM neighbor_profiles WHERE user_id=? AND expires>? AND consent_version=?",
               {uid, time(), PROFILE_CONSENT_VERSION});
}

void Store::accept_profile(Id uid)
{
    Tx tx(*this);
    if (!eligible(uid)) throw RuleError("Создание или продление профиля доступно при действующей верификации.");
    execute("DELETE FROM neighbor_profiles WHERE user_id=? AND (expires<=? OR consent_version<>?)",
            {uid, time(), PROFILE_CONSENT_VERSION});
    // Новая редакция согласия не наследует разрешения на предоставление и поздравления.
    execute("INSERT INTO neighbor_profiles(user_id,consent_version,consent_at,expires) VALUES(?,?,?,?) "
            "ON CONFLICT(user_id) DO UPDATE SET consent_version=excluded.consent_version,"
            "consent_at=excluded.consent_at,expires=excluded.expires,share_name_at=NULL,share_phone_at=NULL,"
            "share_address_at=NULL,house='',apartment='',birthday_mode='off',birthday_consent_at=NULL",
            {uid, PROFILE_CONSENT_VERSION, time(), time()+PROFILE_TEST_DAYS*DAY});
    tx.commit();
}

void Store::set_profile_field(Id uid, std::string_view field, std::string value)
{
    Tx tx(*this);
    if (!exists(profile(uid))) throw RuleError("Сначала примите условия добровольного профиля.");
    // При изменении значения прежнее разрешение на его передачу не действует.
    if (field == "name")
        execute("UPDATE neighbor_profiles SET full_name=?,share_name_at=NULL WHERE user_id=?", {checked_name(value), uid});
    else if (field == "phone")
        execute("UPDATE neighbor_profiles SET phone=?,share_phone_at=NULL WHERE user_id=?", {checked_phone(value), uid});
    else if (field == "birthday")
        execute("UPDATE neighbor_profiles SET birthday=?,birthday_mode='off',birthday_consent_at=NULL,"
                "last_greeting_day=CASE WHEN ?='' THEN '' ELSE last_greeting_day END WHERE user_id=?",
                {checked_birthday(value), checked_birthday(value), uid});
    else throw RuleError("Неизвестное поле профиля.");
    tx.commit();
}

J Store::profile_address(Id uid)
{
    if (!eligible(uid)) return {};
    // Рекомендация не подтверждает проживание по адресу поручителя и не даёт права публиковать его адрес.
    return active_owner(uid);
}

void Store::share_profile_field(Id uid, std::string_view field, bool allow,
                                std::string_view house, std::string_view apartment)
{
    Tx tx(*this);
    auto p = profile(uid);
    if (!exists(p)) throw RuleError("Добровольный профиль отсутствует или его срок истёк.");
    J at = allow ? J(time()) : J{};
    if (field == "name")
    {
        if (allow && text(p, "full_name").empty()) throw RuleError("Сначала укажите имя.");
        execute("UPDATE neighbor_profiles SET share_name_at=? WHERE user_id=?", {at, uid});
    }
    else if (field == "phone")
    {
        if (allow && text(p, "phone").empty()) throw RuleError("Сначала укажите телефон.");
        execute("UPDATE neighbor_profiles SET share_phone_at=? WHERE user_id=?", {at, uid});
    }
    else if (field == "address")
    {
        auto current = allow ? profile_address(uid) : J{};
        if (allow && (!exists(current) || text(current, "house") != house || text(current, "apartment") != apartment))
            throw RuleError("Адрес изменился или недоступен. Повторите выбор.");
        execute("UPDATE neighbor_profiles SET share_address_at=?,house=?,apartment=? WHERE user_id=?",
                {at, allow ? house : std::string_view{}, allow ? apartment : std::string_view{}, uid});
    }
    else throw RuleError("Неизвестное разрешение.");
    tx.commit();
}

void Store::profile_greeting(Id uid, std::string_view mode)
{
    Tx tx(*this);
    auto p = profile(uid);
    if (!exists(p) || (mode != "off" && mode != "private" && mode != "group"))
        throw RuleError("Режим поздравлений недоступен.");
    if (mode != "off" && text(p, "birthday").empty()) throw RuleError("Сначала укажите день рождения.");
    execute("UPDATE neighbor_profiles SET birthday_mode=?,birthday_consent_at=? WHERE user_id=?",
            {mode, mode == "off" ? J{} : J(time()), uid});
    tx.commit();
}

void Store::delete_profile(Id uid)
{
    execute("DELETE FROM neighbor_profiles WHERE user_id=?", {uid});
}

A Store::expire_profiles()
{
    Tx tx(*this);
    auto expired = all("SELECT user_id FROM neighbor_profiles WHERE expires<=? OR consent_version<>?", {time(), PROFILE_CONSENT_VERSION});
    execute("DELETE FROM neighbor_profiles WHERE expires<=? OR consent_version<>?", {time(), PROFILE_CONSENT_VERSION});
    tx.commit();
    return expired;
}

namespace
{
// Выдача разрешённого адреса требует совпадения с собственной действующей верификацией
// даже до очередного обслуживания. Публикация имени и телефона не зависит от выхода из группы.
constexpr auto directory_cte = R"SQL(
WITH visible AS (
    SELECT d.user_id,d.name,d.phone,
        CASE WHEN o.user_id IS NOT NULL THEN d.house ELSE '' END AS house,
        CASE WHEN o.user_id IS NOT NULL THEN d.apartment ELSE '' END AS apartment
    FROM neighbor_directory d JOIN neighbor_profiles p ON p.user_id=d.user_id
    JOIN users u ON u.id=d.user_id
    LEFT JOIN owners o ON o.user_id=d.user_id AND o.house=d.house AND o.apartment=d.apartment
        AND o.revoked=0 AND o.expires>? AND u.blocked=0 AND u.is_bot=0 AND u.consent_at IS NOT NULL
    WHERE d.expires>? AND p.consent_version=?
)
)SQL";
}

J Store::directory_card(Id uid)
{
    const std::string sql = std::string(directory_cte) +
        "SELECT user_id,name,phone,house,apartment FROM visible WHERE user_id=? AND (name<>'' OR house<>'')";
    return one(sql.c_str(), {time(), time(), PROFILE_CONSENT_VERSION, uid});
}

A Store::directory_search(std::string_view house, std::string_view apartment, std::string_view name)
{
    if (house.empty() && name.empty()) throw RuleError("Уточните дом или имя соседа.");
    return directory_page(house, apartment, name, 0);
}

A Store::directory_page(std::string_view house, std::string_view apartment, std::string_view name, Id page)
{
    if (page < 0 || page > 100000) throw RuleError("Недопустимая страница справочника.");
    const auto needle = fold(std::string(name));
    // Порядок вычисляется только из доступных для выдачи полей; скрытый адрес не влияет на сортировку.
    const std::string sql = std::string(directory_cte) +
        "SELECT user_id,name,house,apartment FROM visible WHERE (name<>'' OR house<>'') "
        "AND (?='' OR house=?) AND (?='' OR ltrim(apartment,'0')=?) "
        "ORDER BY house='',CAST(house AS INTEGER),house,CAST(apartment AS INTEGER),apartment,name,user_id";
    auto rows = all(sql.c_str(), {time(), time(), PROFILE_CONSENT_VERSION, house, house, apartment, apartment});
    A out;
    auto skip = page * 10;
    for (const auto& record : rows)
    {
        if (!needle.empty() && fold(text(record, "name")).find(needle) == std::string::npos) continue;
        if (skip > 0) { --skip; continue; }
        out.push_back(record);
        if (out.size() == 11) break;
    }
    return out;
}

A Store::clear_stale_profile_addresses()
{
    Tx tx(*this);
    auto stale = all("SELECT p.user_id FROM neighbor_profiles p WHERE p.share_address_at IS NOT NULL AND NOT EXISTS ("
                     "SELECT 1 FROM owners o JOIN users u ON u.id=o.user_id WHERE o.user_id=p.user_id "
                     "AND o.house=p.house AND o.apartment=p.apartment AND o.revoked=0 AND o.expires>? "
                     "AND u.blocked=0 AND u.is_bot=0 AND u.consent_at IS NOT NULL)", {time()});
    for (const auto& record : stale)
        execute("UPDATE neighbor_profiles SET share_address_at=NULL,house='',apartment='' WHERE user_id=?",
                {n(record, "user_id")});
    tx.commit();
    return stale;
}

A Store::birthday_candidates(std::string_view month_day, std::string_view day)
{
    return all("SELECT user_id,birthday_mode FROM neighbor_profiles WHERE expires>? AND consent_version=? AND birthday=? "
               "AND birthday_consent_at IS NOT NULL AND birthday_mode<>'off' AND last_greeting_day<? ORDER BY user_id LIMIT 20",
               {time(), PROFILE_CONSENT_VERSION, month_day, day});
}

bool Store::claim_birthday(Id uid, std::string_view month_day, std::string_view day, std::string_view mode)
{
    return execute("UPDATE neighbor_profiles SET last_greeting_day=? WHERE user_id=? AND expires>? AND consent_version=? "
                   "AND birthday=? AND birthday_mode=? AND birthday_consent_at IS NOT NULL AND last_greeting_day<?",
                   {day, uid, time(), PROFILE_CONSENT_VERSION, month_day, mode, day}) == 1;
}
} // namespace jk
