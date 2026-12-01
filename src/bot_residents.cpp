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

/// @brief Экранировать названия корпусов из конфигурации перед включением в HTML.
std::string html_text(std::string_view value)
{
    std::string out;
    for (const char c : value)
    {
        switch (c)
        {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += c; break;
        }
    }
    return out;
}

/// @brief Представить отношение с точностью до 0,001 процентного пункта для CSS, без зависимости от локали.
std::string coverage_width(Id count, Id total)
{
    const auto thousandths = count * 100000 / total;
    const auto fraction = std::to_string(1000 + thousandths % 1000).substr(1);
    return std::to_string(thousandths / 1000) + "." + fraction + "%";
}

/// @brief Единый процент охвата для текста и виджета; пустая строка при неизвестном или противоречивом количестве.
std::string coverage_percent(Id count, Id total)
{
    if (total <= 0 || count < 0 || count > total) return {};
    const auto tenths = (count * 1000 + total / 2) / total;
    return std::to_string(tenths / 10) + "," + std::to_string(tenths % 10) + "%";
}

/// @brief Шкала охвата без округления до целых сегментов; неизвестное или противоречивое значение не рисуем.
std::string coverage_row(std::string_view title, Id count, Id total)
{
    const auto s = [](Id value) { return std::to_string(value); };
    const bool valid = total > 0 && count >= 0 && count <= total;
    std::string label = s(count) + " / " + (total > 0 ? s(total) : "?");
    if (valid) label += " · " + coverage_percent(count, total);
    std::string out = "<div class=\"coverage\"><div class=\"line\"><span class=\"name\">" + html_text(title) +
        "</span><span class=\"value\">" + label + "</span></div>";
    if (valid)
    {
        out += "<div class=\"track\"><div class=\"fill\" style=\"width:" + coverage_width(count, total) + "\"></div></div>";
    }
    else
    {
        out += "<div class=\"hint\">Требуется сверка</div>";
    }
    return out + "</div>";
}

/// @brief Статическое представление без JavaScript, внешних ресурсов, запросов и отдельных полномочий.
std::string status_widget(Id actual, Id local, Id confirmed, Id bots, Id covered, Id total,
                          bool complete, const std::string& detail, bool enforce, bool imported)
{
    std::string html = R"HTML(<style>
h3{margin:0 0 9px;font-size:17px}
.control{margin-top:12px;padding-top:8px;border-top:1px solid var(--tg-theme-section-separator-color)}
.metrics{display:flex;gap:6px;margin-bottom:12px}
.metric{flex:1;min-width:0;background:var(--tg-theme-secondary-bg-color);border-radius:7px;padding:7px 4px;text-align:center}
.number{font-size:22px;font-weight:bold;line-height:1.2}
.hint{font-size:12px;color:var(--tg-theme-hint-color)}
.coverage{margin:7px 0}
.line{display:flex;align-items:center;justify-content:space-between;gap:5px;font-size:13px;margin-bottom:3px}
.name{min-width:0;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.value{flex-shrink:0;font-weight:bold}
.track{height:7px;background:var(--tg-theme-section-separator-color);border-radius:4px;overflow:hidden}
.fill{height:7px;background:#2e9867;border-radius:4px}
</style><h3>Состояние группы</h3><div class="metrics">)HTML";
    const auto metric = [](Id value, std::string_view name)
    {
        return "<div class=\"metric\"><div class=\"number\">" + std::to_string(value) +
            "</div><div class=\"hint\">" + std::string(name) + "</div></div>";
    };
    html += metric(actual, "Участников") + metric(confirmed, "Допущены") + metric(bots, "Боты") + "</div>";
    html += "<h3>Охват квартир</h3>" + coverage_row("Всего", covered, total) + detail;
    if (!complete) html += "<div class=\"hint\">Предварительно: перечень квартир не заполнен.</div>";
    html += "<div class=\"control\"><h3>Контроль доступа</h3><div class=\"line\"><span>Автоисключение</span><b>" +
        std::string(enforce ? "Включено" : "Выключено") + "</b></div><div class=\"line\"><span>Учтено в реестре</span><b>" +
        std::to_string(local) + " / " + std::to_string(actual) + "</b></div><div class=\"line\"><span>Импорт состава</span><b>" +
        (imported ? "Выполнен" : "Не выполнен") + "</b></div></div>";
    return html;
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
    ScreenText display("");
    auto& msg = display.body;
    display.append_bold("Состояние группы");
    msg += "\n\n";
    display.append_bold("Участники группы (по реестру)");
    msg += "\nВсего участников Telegram: " + s(actual) +
        "\nУчтено в реестре: " + s(local) + "\nСобственники: " + s(owners) +
        "\nДопущены по рекомендации: " + s(recommended) + "\nНе верифицированы: " + s(unverified) +
        "\nБоты: " + s(bots) + "\nПодтверждены: " + s(owners + recommended) +
        "\nОжидающие проверки заявки (все): " + s(pending) +
        "\nСобственники вне группы: " + s(outside) + "\nЧленство собственников неизвестно: " + s(unknown) +
        "\nСрок собственников истекает в ближайшие 30 суток: " + s(expiring) +
        "\nЗаблокированы (весь реестр): " + s(blocked);
    msg += "\n\n";
    display.append_bold("Охват квартир (действующие собственники, включая вне группы)");
    const bool use_widget = cfg_.widgets_enabled && cfg_.houses.size() <= 6;
    struct HouseCoverage
    {
        std::string title;
        Id count, total;
        bool catalog;
    };
    std::vector<HouseCoverage> detail;
    std::string graph;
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
        detail.push_back({str(h.value()), count, total, catalog});
    }
    msg += "\n";
    auto total_label = s(covered_total) + " из " + (known_total ? s(apartment_total) : "неизвестно");
    if (known_total && !inconsistent)
        total_label += " (" + coverage_percent(covered_total, apartment_total) + ")";
    display.append_bold(total_label);
    if (!complete) msg += " — предварительно";
    if (known_total && !inconsistent) msg += "\nКвартир без подтверждённых собственников: " + s(apartment_total - covered_total);
    for (const auto& h : detail)
    {
        msg += "\n" + h.title + ": " + s(h.count) + " из " + (h.total ? s(h.total) : "неизвестно");
        const auto percent = coverage_percent(h.count, h.total);
        if (!percent.empty())
        {
            msg += " (";
            display.append_bold(percent);
            msg += ")";
        }
        if (!h.catalog) msg += " (перечень не заполнен)";
        if (use_widget) graph += coverage_row(h.title, h.count, h.total);
    }
    if (invalid) msg += "\nЗаписей с некорректным адресом: " + s(invalid) + ". Требуется сверка.";
    if (inconsistent) msg += "\nЧисло учтённых адресов превышает справочное количество. Требуется сверка.";
    msg += "\n\n";
    display.append_bold("Состояние контроля доступа");
    msg += "\nАвтоисключение: " +
        std::string(s_.number("enforce") ? "включено" : "выключено") +
        "\nСрок первичной проверки: " + date_text(s_.number("primary_end")) +
        "\nУчтено участников: " + s(local) + " из " + s(actual) +
        "\nИмпорт проверенного состава: " + date_text(s_.number("snapshot_at"));
    if (local != actual) msg += "\nКоличество не совпадает. Требуется сверка состава.";
    // Высота виджета Telegram ограничена 600 px, прокрутки внутри нет. Для большого ЖК
    // остаётся полный текстовый экран. В текущей конфигурации пять корпусов.
    if (use_widget)
        display.widget_html = status_widget(actual, local, owners + recommended, bots, covered_total,
                                            known_total && !inconsistent ? apartment_total : 0, complete, graph,
                                            s_.number("enforce") != 0, s_.number("snapshot_at") > 0);
    send(uid, std::move(display), {row(button("Все жители", "residents:0")), row(button("Управление верификацией", "admin")),
                                  row(button("Главное меню", "menu"))});
}
} // namespace jk
