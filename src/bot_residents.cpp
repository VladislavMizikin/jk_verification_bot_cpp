/**
 * @file bot_residents.cpp
 * @brief Административные списки жителей и статистика охвата ЖК.
 *
 * Представления формируются из действующих оснований и учтённого членства.
 * Адрес поручителя не приписывается рекомендованному человеку. Охват квартир
 * считается независимо от количества аккаунтов и рекомендаций.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */
#include "bot.hpp"
#include <algorithm>
#include <set>
#include <tuple>

namespace jk
{
namespace
{
/// @brief Числовая часть ключа для сортировки: 2 предшествует 10; строка разрешает равенство.
Id numeric_prefix(std::string_view value)
{
    Id result = 0;
    for (const auto c : value)
    {
        if (c < '0' || c > '9' || result > 100000000) break;
        result = result * 10 + c - '0';
    }
    return result;
}

/// @brief Текстовая шкала для интерфейса Telegram; не используется при неизвестном или противоречивом количестве.
std::string coverage_bar(Id count, Id total)
{
    if (total <= 0 || count < 0 || count > total) return {};
    const auto filled = count * 10 / total;
    std::string out;
    for (Id i = 0; i < 10; ++i) out += i < filled ? "■" : "□";
    return out;
}
}

void Bot::admin_residents(Id uid, Id page)
{
    screen_.private_data = true;
    require(uid);
    s_.flow(uid, O{});
    // Одна строка на аккаунт. Включаем известных людей в группе и обладателей действующего
    // допуска вне неё; не превращаем историю отозванных оснований в список жителей.
    struct Resident
    {
        Id id;
        std::string house, apartment, title, basis;
    };
    std::vector<Resident> residents;
    for (const auto& u : s_.all("SELECT id,present,blocked FROM users WHERE is_bot=0 ORDER BY id"))
    {
        const auto id = n(u, "id");
        const bool allowed = s_.eligible(id);
        if (!allowed && n(u, "present") != 1) continue;
        const auto owner = allowed ? s_.active_owner(id) : J{};
        residents.push_back({id, text(owner, "house"), text(owner, "apartment"), label(id),
                             exists(owner) ? "собственник" : allowed ? "по рекомендации" :
                             b(u, "blocked") ? "заблокирован" : "не верифицирован"});
    }
    std::sort(residents.begin(), residents.end(), [](const auto& a, const auto& b)
    {
        const auto key = [](const auto& r)
        {
            return std::tuple(r.house.empty(), numeric_prefix(r.house), r.house,
                              numeric_prefix(r.apartment), r.apartment, r.title, r.id);
        };
        return key(a) < key(b);
    });
    constexpr Id page_size = 10;
    const Id pages = std::max<Id>(1, (Id(residents.size()) + page_size - 1) / page_size);
    page = std::clamp<Id>(page, 0, pages - 1);
    std::string msg = "Все жители (администрирование)\nУчтено людей: " + std::to_string(residents.size()) +
        "\nСтраница " + std::to_string(page + 1) + " из " + std::to_string(pages) +
        "\nАдрес указан только для собственной действующей верификации.\nВыберите пользователя:";
    A rows;
    for (Id i = page * page_size; i < Id(residents.size()) && i < (page + 1) * page_size; ++i)
    {
        const auto& r = residents[std::size_t(i)];
        std::string prefix = "Без подтверждённого адреса";
        if (!r.house.empty())
        {
            const auto* title = cfg_.houses.if_contains(r.house);
            prefix = (title ? str(*title) : r.house) + ", кв. " + r.apartment;
        }
        rows.push_back(row(button(prefix + " — " + r.title + " (" + r.basis + ")", "resident:" + std::to_string(r.id))));
    }
    if (page > 0) rows.push_back(row(button("Предыдущая страница", "residents:" + std::to_string(page - 1))));
    if (page + 1 < pages) rows.push_back(row(button("Следующая страница", "residents:" + std::to_string(page + 1))));
    rows.push_back(row(button("Главное меню", "menu")));
    send(uid, msg, rows);
}

void Bot::admin_status(Id uid)
{
    screen_.private_data = true;
    require(uid);
    const auto actual = num(api_.call("getChatMemberCount", {{"chat_id", cfg_.group}}));
    if (actual <= 0) throw RuleError("Не удалось получить число участников Telegram.");
    Id local = 0, owners = 0, recommended = 0, unverified = 0, bots = 0;
    Id outside = 0, unknown = 0, expiring = 0, blocked = 0;
    std::map<std::string, std::set<std::string>> covered;
    Id invalid = 0;
    for (const auto& u : s_.all("SELECT id,present,is_bot,blocked FROM users ORDER BY id"))
    {
        const auto id = n(u, "id");
        const auto owner = s_.active_owner(id);
        const bool in_group = n(u, "present") == 1;
        blocked += b(u, "blocked");
        if (in_group)
        {
            ++local;
            if (b(u, "is_bot")) ++bots;
            else if (s_.eligible(id))
            {
                if (exists(owner)) ++owners;
                else ++recommended;
            }
            else ++unverified;
        }
        if (!exists(owner)) continue;
        outside += n(u, "present") == 0;
        unknown += n(u, "present") == -1;
        expiring += n(owner, "expires") <= s_.time() + 30 * DAY;
        const auto h = text(owner, "house");
        try
        {
            covered[h].insert(cfg_.checked_apartment(h, text(owner, "apartment")));
        }
        catch (const RuleError&)
        {
            // Историческую запись не исправляем автоматически: она требует сверки администратором.
            ++invalid;
        }
    }
    const auto pending = n(s_.one("SELECT COUNT(*) AS cnt FROM applications WHERE status='pending'"), "cnt");
    const auto s = [](Id value) { return std::to_string(value); };
    std::string msg = "Состояние группы\n\nУчастники группы (по реестру)\nВсего участников Telegram: " + s(actual) +
        "\nУчтено в реестре: " + s(local) + "\nСобственники: " + s(owners) +
        "\nДопущены по рекомендации: " + s(recommended) + "\nНе верифицированы: " + s(unverified) +
        "\nБоты: " + s(bots) + "\nПодтверждены: " + s(owners + recommended) +
        "\nОжидающие проверки заявки (все): " + s(pending) +
        "\nСобственники вне группы: " + s(outside) + "\nЧленство собственников неизвестно: " + s(unknown) +
        "\nСрок собственников истекает в ближайшие 30 суток: " + s(expiring) +
        "\nЗаблокированы (весь реестр): " + s(blocked);
    msg += "\n\nОхват квартир (действующие собственники, включая вне группы)";
    std::string detail;
    Id covered_total = 0, apartment_total = 0;
    bool known_total = true, complete = true, inconsistent = false;
    for (const auto& h : cfg_.houses)
    {
        const std::string key(h.key());
        const auto count = Id(covered[key].size());
        const auto known = cfg_.apartment_counts.find(key);
        const bool catalog = cfg_.has_apartments(key);
        const Id total = catalog ? Id(cfg_.apartments.at(key).size()) :
            known != cfg_.apartment_counts.end() ? known->second : 0;
        complete &= catalog;
        known_total &= total > 0;
        inconsistent |= total > 0 && count > total;
        covered_total += count;
        apartment_total += total;
        detail += "\n" + str(h.value()) + ": " + s(count) + " из " + (total ? s(total) : "неизвестно");
        if (!catalog) detail += " (перечень не заполнен)";
        const auto bar = coverage_bar(count, total);
        if (!bar.empty()) detail += "\n" + bar;
    }
    msg += "\n" + s(covered_total) + " из " + (known_total ? s(apartment_total) : "неизвестно");
    if (known_total && !inconsistent)
    {
        const auto tenths = (covered_total * 1000 + apartment_total / 2) / apartment_total;
        msg += " (" + s(tenths / 10) + "," + s(tenths % 10) + "%)";
    }
    if (!complete) msg += " — предварительно";
    if (known_total && !inconsistent) msg += "\n" + coverage_bar(covered_total, apartment_total);
    if (known_total && !inconsistent) msg += "\nКвартир без подтверждённых собственников: " + s(apartment_total - covered_total);
    msg += detail;
    if (invalid) msg += "\nЗаписей с некорректным адресом: " + s(invalid) + ". Требуется сверка.";
    if (inconsistent) msg += "\nЧисло учтённых адресов превышает справочное количество. Требуется сверка.";
    msg += "\n\nСостояние контроля доступа\nАвтоисключение: " +
        std::string(s_.number("enforce") ? "включено" : "выключено") +
        "\nСрок первичной проверки: " + date_text(s_.number("primary_end")) +
        "\nУчтено участников: " + s(local) + " из " + s(actual) +
        "\nИмпорт проверенного состава: " + date_text(s_.number("snapshot_at"));
    if (local != actual) msg += "\nКоличество не совпадает. Требуется сверка состава.";
    send(uid, msg, {row(button("Все жители", "residents:0")), row(button("Управление верификацией", "admin")),
                    row(button("Главное меню", "menu"))});
}
} // namespace jk
