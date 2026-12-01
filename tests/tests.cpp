/**
 * @file tests.cpp
 * @brief Автономные испытания реестра и сценариев бота.
 *
 * Используются изолированные базы SQLite, управляемое время и имитация Api.
 * Реальные токены, сеть, документы и данные жителей не используются.
 * Проверки транспорта ограничены имитацией ошибок и формированием диагностики.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#include "bot.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <vector>

using namespace jk;

namespace
{
/// @brief Проверка условия, сохраняющая выражение в сообщении об отказе испытания.
void check(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

#define CHECK(x) check(bool(x), #x)

/// @brief Проверить именно прикладной отказ RuleError, не маскируя неожиданное исключение.
template <class F>
void rejected(F f)
{
    try
    {
        f();
    }
    catch (const RuleError&)
    {
        return;
    }
    throw std::runtime_error("Ожидался отказ по правилам.");
}

/// @brief Фиксированный момент для воспроизводимой проверки календарных границ.
Id test_time()
{
    using namespace std::chrono;
    return duration_cast<seconds>((sys_days{year{2026} / 11 / 27} + hours{12}).time_since_epoch()).count();
}

/// @brief Стенд правил реестра: независимая БД в памяти и управляемые часы.
struct Registry
{
    Id t = test_time();
    Store s{":memory:", [this]
    {
        return t;
    }};

    Registry()
    {
        s.bind(-100123, 99, 90);
        s.set("primary_end", t);
        reg(1);
        s.verify(99, 1, "1", "137", "personal");
    }

    void reg(Id id)
    {
        s.observe(O{{"id", id},
                    {"first_name", "Тест"}}, true);
        s.consent(id);
        s.membership(id, true, "member");
    }

    Id recommend(Id uid = 2, Id sponsor = 1, std::string category = "tenant")
    {
        reg(uid);
        auto [rid, token] = s.new_invite(sponsor, category);
        CHECK(s.claim(uid, token) == rid);
        s.accept(uid, rid);
        s.confirm(sponsor, rid);
        return rid;
    }
};

/**
 * @brief Имитация Telegram с изменяемыми членством, правами, очередью заявок и сообщениями.
 * Регистрирует вызовы для проверки отсутствия нежелательных сетевых действий.
 */
struct FakeApi : Api
{
    std::map<Id, std::string> members{
        {10, "creator"},
        {20, "administrator"},
        {30, "administrator"},
        {40, "member"},
        {50, "member"}};
    std::vector<std::pair<std::string, J>> calls;
    std::set<Id> pending;
    std::string fail, fail_once;
    std::map<Id, std::string> usernames{{10, "owner_test"}};
    std::map<Id, std::string> names;
    std::set<Id> restricted_members;
    // Telegram может вернуть ID при users_shared, но не разрешить getChatMember.
    std::set<Id> inaccessible_accounts;
    bool delete_denied = false;
    Id markup_rejections = 0;
    // Храним реальные для имитации идентификаторы и содержимое сообщений по чатам.
    Id next_message = 1;
    std::map<Id, std::map<Id, J>> messages;
    std::map<Id, Id> latest;
    bool edit_denied = false;
    int widget_error = 0; // Окончательный отказ или ограничение частоты вызова sendWidget.
    bool allow_invites = false;
    bool bot_rights = true;

    O account(Id id)
    {
        return O{{"id", id}, {"first_name", names.contains(id) ? names.at(id) : "Тест"},
                 {"username", usernames.contains(id) ? usernames.at(id) : ""}, {"is_bot", id == 30}};
    }

    J call(std::string_view m, O args = {}) override
    {
        calls.emplace_back(std::string(m), args);
        auto id = n(J(args), "user_id");
        if (m == fail || m == fail_once)
        {
            fail_once.clear();
            throw ApiError(std::string(m), 500, 500, 0);
        }
        if (m == "getChat")
        {
            if (n(args, "chat_id") > 0)
            {
                auto u = account(n(args, "chat_id"));
                u["type"] = "private";
                return u;
            }
            return O{{"id", -100123},
                     {"type", "supergroup"},
                     {"permissions", O{{"can_invite_users", allow_invites}}}};
        }
        if (m == "getChatMember")
        {
            if (inaccessible_accounts.contains(id)) throw ApiError(std::string(m), 400, 400, 0);
            auto it = members.find(id);
            return O{{"status", it == members.end() ? "left" : it->second},
                     {"user", account(id)},
                     {"is_member", restricted_members.contains(id)},
                     {"can_restrict_members", bot_rights},
                     {"can_invite_users", bot_rights}};
        }
        if (m == "getChatMemberCount")
        {
            Id count = 0;
            for (const auto& [_, status] : members)
            {
                count += status == "member" || status == "administrator" || status == "creator";
            }
            return count;
        }
        if (m == "banChatMember")
        {
            members[id] = "kicked";
            return true;
        }
        if (m == "unbanChatMember")
        {
            members[id] = "left";
            return true;
        }
        if (m == "approveChatJoinRequest")
        {
            if (!pending.erase(id))
            {
                throw ApiError(std::string(m), 400, 400, 0);
            }
            members[id] = "member";
            return true;
        }
        if (m == "declineChatJoinRequest")
        {
            pending.erase(id);
            return true;
        }
        if (m == "createChatInviteLink")
        {
            return O{{"invite_link", "https://t.me/+test"}};
        }
        if (m == "deleteMessage")
        {
            auto chat = n(args, "chat_id"), mid = n(args, "message_id");
            if (delete_denied)
            {
                throw ApiError(std::string(m), 400, 400, 0);
            }
            // Транспорт нормализует точный ответ "message to delete not found".
            messages[chat].erase(mid);
            if (latest[chat] == mid)
            {
                latest.erase(chat);
                for (auto it = messages[chat].rbegin(); it != messages[chat].rend(); ++it)
                {
                    if (n(get(it->second, "from"), "id") == 30)
                    {
                        latest[chat] = it->first;
                        break;
                    }
                }
            }
            return true;
        }
        if (m == "editMessageReplyMarkup")
        {
            auto chat = n(args, "chat_id"), mid = n(args, "message_id");
            if (!messages[chat].contains(mid) ||
                arr(get(get(messages[chat][mid], "reply_markup"), "inline_keyboard")).empty())
            {
                ++markup_rejections;
                throw ApiError(std::string(m), 400, 400, 0);
            }
            messages[chat][mid].as_object()["reply_markup"] = args.at("reply_markup");
            return messages[chat][mid];
        }
        if (m == "sendMessage" || m == "editMessageText" || m == "sendWidget")
        {
            auto chat = n(args, "chat_id");
            if (m == "sendWidget" && widget_error)
                throw ApiError(std::string(m), widget_error, widget_error, 0);
            auto mid = m == "editMessageText" ? n(args, "message_id") : next_message++;
            if (m == "editMessageText" && (edit_denied || !messages[chat].contains(mid) ||
                                           exists(get(messages[chat][mid], "widget"))))
            {
                throw ApiError(std::string(m), 400, 400, 0);
            }
            O msg{{"message_id", mid},
                  {"date", test_time()},
                  {"chat", O{{"id", chat},
                             {"type", chat > 0 ? "private" : "supergroup"}}},
                  {"from", O{{"id", 30},
                             {"is_bot", true}}}};
            // В ответе Telegram виджет — медиа с подписью, а не текстовое сообщение.
            if (m == "sendWidget")
            {
                CHECK(chat > 0 && !text(args, "html").empty());
                CHECK(!args.contains("text") && !args.contains("link_preview_options") && !args.contains("entities"));
                CHECK(!b(args, "allow_queries") && b(args, "protect_content"));
                msg["caption"] = args.at("caption");
                if (args.contains("caption_entities")) msg["caption_entities"] = args.at("caption_entities");
                msg["widget"] = O{};
            }
            else msg["text"] = text(args, "text");
            if (args.contains("reply_markup"))
            {
                msg["reply_markup"] = args.at("reply_markup");
            }
            if (args.contains("entities"))
            {
                msg["entities"] = args.at("entities");
            }
            messages[chat][mid] = msg;
            latest[chat] = mid;
            return msg;
        }
        if (m == "answerCallbackQuery" || m == "revokeChatInviteLink")
        {
            return true;
        }
        throw std::runtime_error("Неожиданный метод имитации: " + std::string(m));
    }

    bool called(std::string_view m, Id id = 0)
    {
        for (auto& [method, params] : calls)
        {
            if (method == m && (!id || n(params, "user_id") == id))
            {
                return true;
            }
        }
        return false;
    }

    J last_message(Id uid)
    {
        auto it = latest.find(uid);
        if (it == latest.end() || !messages[uid].contains(it->second))
        {
            return O{{"chat",
                      O{{"id", uid},
                        {"type", "private"}}}};
        }
        return messages[uid].at(it->second);
    }

    J find_button(Id uid, std::string_view title)
    {
        auto msg = last_message(uid);
        for (const auto& r : arr(get(get(msg, "reply_markup"), "inline_keyboard")))
        {
            for (const auto& btn : arr(r))
            {
                if (text(btn, "text") == title)
                {
                    return btn;
                }
            }
        }
        return {};
    }

    /// @brief Получить данные кнопки по видимому названию и проверить ограничение callback_data.
    std::string last_button(Id uid, std::string_view title)
    {
        auto data = text(find_button(uid, title), "callback_data");
        if (data.empty() || data.size() > 64)
        {
            throw std::runtime_error("Кнопка отсутствует в последнем сообщении либо некорректна.");
        }
        return data;
    }

    std::size_t count(std::string_view method, Id chat)
    {
        return std::count_if(calls.begin(), calls.end(), [&](const auto& entry)
        {
            return entry.first == method && n(entry.second, "chat_id") == chat;
        });
    }

    /// @brief Извлечь из отправленных сообщений тестовый секрет или код подтверждения.
    std::string extract(std::string_view prefix)
    {
        for (auto it = calls.rbegin(); it != calls.rend(); ++it)
        {
            if (it->first != "sendMessage" && it->first != "editMessageText")
            {
                continue;
            }
            auto msg = text(it->second, "text");
            auto at = msg.find(prefix);
            if (at != msg.npos)
            {
                auto start = at + prefix.size(), end = msg.find_first_of(" \r\n.", start);
                return msg.substr(start, end == msg.npos ? msg.npos : end - start);
            }
        }
        throw std::runtime_error("Не найдено значение в сообщении.");
    }
};

/// @brief Создать конфигурацию из вымышленных идентификаторов и одного дома.
Config test_config(bool profiles = false, bool catalog = false, bool widgets = false)
{
    Config c;
    c.group = -100123;
    c.owner = 10;
    c.houses = {{"1", "Дом 1"}};
    c.neighbor_features_test_only = profiles;
    c.widgets_enabled = widgets;
    if (catalog)
    {
        c.apartment_counts["1"] = 3;
        c.apartments["1"] = {{"2", 1}, {"10", 1}, {"137", 2}};
    }
    return c;
}

/**
 * @brief Прикладной стенд: Bot, реестр и FakeApi с проверенным начальным составом.
 * Кампания по умолчанию завершена по времени, но автоматическое исключение выключено.
 */
struct Scenario
{
    Id t = test_time();
    Store s{":memory:", [this]
    {
        return t;
    }};
    FakeApi api;
    Bot bot;

    explicit Scenario(bool profiles = false, bool catalog = false, bool widgets = false)
        : bot(test_config(profiles, catalog, widgets), api, s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}})
    {
        bot.validate_group();
        bot.import_ids("10\n20\n30\n40\n50\n");
        s.set("primary_end", t - 1);
        s.set("join_link", "https://t.me/+test");
        for (Id id : {10, 20})
        {
            s.consent(id);
        }
    }

    void msg(Id id, std::string_view value, Id chat = 0)
    {
        const auto mid = api.next_message++;
        O message{{"message_id", mid},
                  {"chat", O{{"type", chat ? "supergroup" : "private"}, {"id", chat ? chat : id}}},
                  {"from", api.account(id)}, {"text", value}};
        api.messages[chat ? chat : id][mid] = message;
        bot.dispatch(O{{"message", message}});
    }

    /// @brief Имитировать нажатие кнопки её сообщения, а не более позднего фонового уведомления.
    void cb(Id id, std::string_view data, Id message_id = 0)
    {
        auto message = message_id ? api.messages.at(id).at(message_id) : api.last_message(id);
        if (!message_id)
        {
            auto contains = [&](const J& m)
            {
                for (const auto& row : arr(get(get(m, "reply_markup"), "inline_keyboard")))
                {
                    for (const auto& btn : arr(row))
                    {
                        if (text(btn, "callback_data") == data) return true;
                    }
                }
                return false;
            };
            const auto current = n(s.user(id), "screen_message");
            if (!contains(message) && current && api.messages[id].contains(current))
            {
                message = api.messages[id].at(current);
            }
        }
        bot.dispatch(O{{"callback_query", O{{"id", "q"}, {"from", api.account(id)},
                                            {"message", message}, {"data", data}}}});
    }

    /// @brief Выполнить действие по пользовательской подписи, не привязываясь к внутренней команде.
    void press(Id id, std::string_view title)
    {
        cb(id, api.last_button(id, title));
    }

    void join(Id id, Id chat = -100123)
    {
        api.pending.insert(id);
        bot.dispatch(O{
            {"chat_join_request",
             O{{"chat", O{{"id", chat}}},
               {"from", O{{"id", id},
                          {"is_bot", false}}}}}});
    }

    /// @brief Изменить состояние имитации и доставить соответствующее событие членства.
    void event(Id id, std::string_view status, Id actor = 10)
    {
        api.members[id] = std::string(status);
        bot.dispatch(O{
            {"chat_member",
             O{{"chat", O{{"id", -100123}}},
               {"date", t},
               {"from", O{{"id", actor}}},
               {"new_chat_member", O{{"status", status},
                                     {"user", O{{"id", id},
                                                {"is_bot", id == 30}}}}}}}});
    }

    void verify(Id id)
    {
        msg(10, "/verify " + std::to_string(id) + " 1 137 personal");
        cb(10, "verifyok:" + text(s.flow(10), "nonce"));
    }

    void open_profile(Id uid)
    {
        verify(uid);
        msg(uid, "/start");
        press(uid, "Мой профиль");
        press(uid, "Согласен на тестовый профиль");
    }

    void edit_profile(Id uid, std::string_view button, std::string_view value)
    {
        press(uid, button);
        msg(uid, value);
    }

    void publish_profile(Id uid, std::string_view button)
    {
        press(uid, button);
        press(uid, "Разрешаю показывать");
    }

    std::string preview()
    {
        msg(10, "/preview");
        return api.extract("/arm ");
    }
};
} // namespace
int main()
{
    int passed = 0, failed = 0;
    auto test = [&](std::string_view name, auto f)
    {
        try
        {
            f();
            ++passed;
            std::cout << "PASS " << name << '\n';
        }
        catch (const std::exception& e)
        {
            ++failed;
            std::cerr << "FAIL " << name << ": " << e.what() << '\n';
        }
    };
    // Четыре незавершённых приглашения уже занимают весь лимит; просрочка освобождает места.
    test("four_slots_including_open_invites",
         []
         {
             Registry r;
             for (int i = 0; i < 4; ++i)
             {
                 r.s.new_invite(1, "spouse");
             }
             rejected([&]
             {
                 r.s.new_invite(1, "tenant");
             });
             CHECK(r.s.occupied(1) == 4);
             r.t += 72 * 3600;
             r.s.expire();
             CHECK(r.s.occupied(1) == 0);
         });
    // Категория обязательна; для иного лица проверяется наличие и максимальная длина основания.
    test("mandatory_category_reason",
         []
         {
             Registry r;
             rejected([&]
             {
                 r.s.new_invite(1, "");
             });
             rejected([&]
             {
                 r.s.new_invite(1, "other", "");
             });
             rejected([&]
             {
                 r.s.new_invite(1, "other", std::string(161, 'a'));
             });
             auto [id, _] = r.s.new_invite(1, "other", "Проживает в квартире");
             CHECK(text(r.s.rec(id), "reason") == "Проживает в квартире");
         });
    // Одна ссылка закрепляется за одним кандидатом; допуск возникает только после двух решений.
    test("double_confirmation_single_use",
         []
         {
             Registry r;
             r.reg(2);
             r.reg(3);
             auto [id, token] = r.s.new_invite(1, "child");
             r.s.claim(2, token);
             rejected([&]
             {
                 r.s.claim(3, token);
             });
             rejected([&]
             {
                 r.s.confirm(1, id);
             });
             rejected([&]
             {
                 r.s.accept(3, id);
             });
             r.s.accept(2, id);
             CHECK(!r.s.eligible(2));
             rejected([&]
             {
                 r.s.confirm(3, id);
             });
             r.s.confirm(1, id);
             CHECK(r.s.eligible(2));
             CHECK(n(r.s.rec(id), "sponsor") == 1);
             rejected([&]
             {
                 r.s.claim(3, token);
             });
             rejected([&]
             {
                 r.s.new_invite(2, "relative");
             });
         });
    // Собственник не может использовать собственную ссылку для своего аккаунта.
    test("no_self_recommendation",
         []
         {
             Registry r;
             auto [id, token] = r.s.new_invite(1, "relative");
             rejected([&]
             {
                 r.s.claim(1, token);
             });
         });
    // Приглашение не закрепляется за пользователем до согласия на обработку данных.
    test("candidate_consent",
         []
         {
             Registry r;
             r.s.ensure(2);
             auto [id, token] = r.s.new_invite(1, "relative");
             rejected([&]
             {
                 r.s.claim(2, token);
             });
         });
    // Повторное приглашение одного кандидата тем же собственником не создаёт второе основание.
    test("duplicate_recommendation",
         []
         {
             Registry r;
             r.recommend();
             auto [id, token] = r.s.new_invite(1, "relative");
             rejected([&]
             {
                 r.s.claim(2, token);
             });
         });
    // Отзыв прекращает допуск по этой записи и возвращает место в лимит.
    test("revoke_releases_slot",
         []
         {
             Registry r;
             auto id = r.recommend();
             r.s.revoke_rec(1, id);
             CHECK(!r.s.eligible(2));
             CHECK(r.s.occupied(1) == 0);
         });
    // Просроченное основание недействительно даже до периодической фиксации статуса.
    test("expired_recommendation",
         []
         {
             Registry r;
             auto id = r.recommend();
             r.t += 180 * DAY;
             CHECK(!r.s.eligible(2));
             r.s.expire();
             CHECK(text(r.s.rec(id), "status") == "expired");
         });
    // При каскадном отзыве сохраняется независимое действующее основание другого собственника.
    test("owner_revocation_other_basis",
         []
         {
             Registry r;
             auto id = r.recommend();
             r.reg(3);
             r.s.verify(99, 3, "1", "12", "personal");
             r.recommend(2, 3, "relative");
             r.s.revoke_owner(99, 1);
             CHECK(!r.s.eligible(1));
             CHECK(r.s.eligible(2));
             CHECK(text(r.s.rec(id), "status") == "revoked");
             r.s.revoke_owner(99, 3);
             CHECK(!r.s.eligible(2));
         });
    // Повторная проверка собственника не оживляет рекомендации, утратившие основание.
    test("expired_sponsor_no_revival",
         []
         {
             Registry r;
             r.s.set("owner_days", 10);
             r.s.verify(99, 1, "1", "137", "personal");
             auto id = r.recommend(2, 1, "relative");
             r.t += 10 * DAY;
             CHECK(!r.s.eligible(2));
             r.s.verify(99, 1, "1", "137", "personal");
             CHECK(!r.s.eligible(2));
             CHECK(text(r.s.rec(id), "status") == "expired");
         });
    // Раннее продление отклоняется; в допустимом окне новый срок отсчитывается от текущего момента.
    test("renewal_window",
         []
         {
             Registry r;
             auto id = r.recommend();
             rejected([&]
             {
                 r.s.renew_rec(1, id);
             });
             rejected([&]
             {
                 r.s.renew_owner(1);
             });
             r.t += 151 * DAY;
             r.s.renew_rec(1, id);
             CHECK(n(r.s.rec(id), "expires") == r.t + 180 * DAY);
             r.t += 185 * DAY;
             r.s.renew_owner(1);
             CHECK(n(r.s.owner(1), "expires") == r.t + 365 * DAY);
         });
    // Устаревшая редакция и согласие не той стороны отклоняются; новый срок ограничен категорией.
    test("category_revision",
         []
         {
             Registry r;
             auto id = r.recommend(2, 1, "relative");
             r.s.change_rec(1, id, "tenant");
             auto rev = n(r.s.rec(id), "pending_revision");
             r.s.change_rec(1, id, "other", "Проживает временно");
             rejected([&]
             {
                 r.s.decide_change(2, id, rev, true);
             });
             rejected([&]
             {
                 r.s.decide_change(1, id, rev + 1, true);
             });
             r.s.decide_change(2, id, rev + 1, true);
             CHECK(text(r.s.rec(id), "category") == "other");
             CHECK(n(r.s.rec(id), "expires") == r.t + 90 * DAY);
             CHECK(r.s.eligible(2));
         });
    // Снятие блокировки не восстанавливает отозванные основания.
    test("unblock_does_not_restore",
         []
         {
             Registry r;
             r.recommend();
             r.s.block(99, 1, true);
             r.s.block(99, 1, false);
             CHECK(!r.s.eligible(1));
             CHECK(!r.s.eligible(2));
         });
    // Аккаунт с признаком бота не допускается к статусу собственника.
    test("bot_cannot_be_verified",
         []
         {
             Registry r;
             r.s.observe(O{{"id", 4},
                           {"is_bot", true}});
             rejected([&]
             {
                 r.s.verify(99, 4, "1", "1", "personal");
             });
         });
    // Три календарных месяца включают граничный день; будущие и несуществующие даты отклоняются.
    test("online_calendar_months",
         []
         {
             Registry r;
             CHECK(document_date("2026-08-27", r.t) == "2026-08-27");
             for (auto d : {"2026-08-26", "2026-11-28", "bad", "2026-11-31"})
             {
                 rejected([&]
                 {
                     r.s.verify(99, 2, "1", "137", "online", d);
                 });
             }
             r.s.verify(99, 2, "1", "137", "online", "2026-08-27");
             CHECK(text(r.s.owner(2), "doc_date") == "2026-08-27");
         });
    // Для месяца без соответствующего числа граница приходится на последний день месяца.
    test("calendar_month_end",
         []
         {
             using namespace std::chrono;
             auto t = duration_cast<seconds>((sys_days{year{2026} / 5 / 31} + hours{12}).time_since_epoch())
                 .count();
             CHECK(document_date("2026-02-28", t) == "2026-02-28");
             rejected([&]
             {
                 document_date("2026-02-27", t);
             });
         });
    // Ожидающая своевременная заявка прежнего участника защищает от исключения; поздняя — нет.
    test("pending_legacy_grace",
         []
         {
             Registry r;
             r.reg(2);
             r.s.membership(2, true, "member");
             r.s.execute("UPDATE users SET legacy=1 WHERE id=2");
             r.s.set("primary_end", r.t + DAY);
             r.s.apply(2, "1", "2", "online");
             r.t += 2 * DAY;
             CHECK(r.s.exclusion_reason(2).empty());
             r.s.reject(99, 2);
             CHECK(r.s.exclusion_reason(2) == "no_valid_access");
             r.s.apply(2, "1", "2", "online");
             CHECK(r.s.exclusion_reason(2) == "no_valid_access");
         });
    // Владелец и администратор защищены; блокировка обычного участника сильнее отсрочки.
    test("admin_owner_protected",
         []
         {
             Registry r;
             r.s.membership(99, true, "creator");
             r.s.membership(2, true, "administrator");
             r.s.membership(3, true, "member");
             CHECK(r.s.exclusion_reason(99).empty());
             CHECK(r.s.exclusion_reason(2).empty());
             CHECK(r.s.exclusion_reason(3) == "no_valid_access");
             r.s.execute("UPDATE users SET grace_until=? WHERE id=3", {r.t + DAY});
             CHECK(r.s.exclusion_reason(3).empty());
             r.s.block(99, 3, true);
             CHECK(r.s.exclusion_reason(3) == "blocked");
         });
    // Повторное открытие и резервная копия сохраняют допуск; чужие ID привязки отклоняются.
    test("persistence_backup_binding",
         []
         {
             auto dir = std::filesystem::temp_directory_path() / ("jk_tests_" + random_hex(6));
             std::filesystem::create_directories(dir);
             struct Clean
             {
                 std::filesystem::path p;

                 ~Clean()
                 {
                     std::error_code ec;
                     std::filesystem::remove_all(p, ec);
                 }
             } clean{dir};
             {
                 Store s(dir / "db.sqlite3");
                 s.bind(-100, 1, 2);
                 s.verify(1, 3, "1", "10", "personal");
                 s.backup(dir / "backup.sqlite3");
             }
             {
                 Store s(dir / "db.sqlite3");
                 CHECK(s.eligible(3));
                 rejected([&]
                 {
                     s.bind(-101, 1, 2);
                 });
                 rejected([&]
                 {
                     s.bind(-100, 1, 4);
                 });
             }
             {
                 Store s(dir / "backup.sqlite3");
                 CHECK(s.eligible(3));
             }
         });
    // Второй экземпляр не получает доступ к уже заблокированному каталогу.
    test("exclusive_instance_lock",
         []
         {
             auto dir = std::filesystem::temp_directory_path() / ("jk_lock_" + random_hex(6));
             std::filesystem::create_directories(dir);
             struct Clean
             {
                 std::filesystem::path p;

                 ~Clean()
                 {
                     std::error_code ec;
                     std::filesystem::remove_all(p, ec);
                 }
             } clean{dir};
             InstanceLock first(dir / "lock");
             bool refused = false;
             try
             {
                 InstanceLock second(dir / "lock");
             }
             catch (const std::runtime_error&)
             {
                 refused = true;
             }
             CHECK(refused);
         });
    // Полномочия выдаются владельцем и проверяются повторно после снятия роли Telegram.
    test("actual_roles_delegation",
         []
         {
             Scenario x;
             x.msg(20, "/verify 40 1 137 personal");
             CHECK(text(x.s.flow(20), "step").empty());
             x.msg(10, "/delegate 20");
             x.msg(20, "/verify 40 1 137 personal");
             CHECK(text(x.s.flow(20), "step") == "verify_confirm");
             x.s.set("enforce", 1);
             x.msg(20, "/pause");
             CHECK(x.s.number("enforce") == 1);
             x.api.members[20] = "member";
             x.cb(20, "verifyok:" + text(x.s.flow(20), "nonce"));
             CHECK(!x.s.eligible(40));
         });
    // Администратор может подтвердить известного участника до его первого личного обращения.
    test("manual_before_start",
         []
         {
             Scenario x;
             x.verify(40);
             CHECK(x.s.eligible(40));
             CHECK(n(x.s.owner(40), "verified_by") == 10);
             CHECK(!b(x.s.user(40), "started"));
         });
    // Самопроверка записывает статус только после явного подтверждения и сохраняет административное меню.
    test("manual_wizard_self_personal",
         []
         {
             Scenario x;
             x.cb(10, "admin");
             x.press(10, "Ручная верификация");
             x.press(10, "Подтвердить себя");
             CHECK(n(x.s.flow(10), "target") == 10);
             x.press(10, "Дом 1");
             x.msg(10, "101А");
             x.press(10, "ЕГРН предъявлена лично");
             CHECK(!exists(x.s.active_owner(10)));
             CHECK(text(x.s.flow(10), "step") == "verify_confirm");
             x.press(10, "Подтверждаю собственника");
             CHECK(text(x.s.owner(10), "apartment") == "101А");
             CHECK(text(x.s.owner(10), "method") == "personal");
             CHECK(n(x.s.owner(10), "verified_by") == 10);
             x.press(10, "Главное меню");
             CHECK(!x.api.last_button(10, "Рекомендовать человека").empty());
             CHECK(!x.api.last_button(10, "Администрирование").empty());
         });
    // Неверный ID, квартира и дата не продвигают диалог; допустимая дата нормализуется.
    test("manual_wizard_online_invalid_input",
         []
         {
             Scenario x;
             x.cb(10, "manual");
             x.msg(10, "не ID");
             CHECK(text(x.s.flow(10), "step") == "manual_target");
             x.msg(10, "40");
             x.press(10, "Дом 1");
             x.msg(10, "не квартира");
             CHECK(text(x.s.flow(10), "step") == "manual_apartment");
             x.msg(10, "137");
             x.press(10, "Получена копия ЕГРН онлайн");
             for (auto d : {"26.08.2026", "28.11.2026", "31.11.2026", "не дата"})
             {
                 x.msg(10, d);
                 CHECK(text(x.s.flow(10), "step") == "manual_date");
                 CHECK(!exists(x.s.owner(40)));
             }
             x.msg(10, "27.08.2026");
             CHECK(text(x.s.flow(10), "date") == "2026-08-27");
             x.press(10, "Подтверждаю собственника");
             CHECK(x.s.eligible(40));
             CHECK(text(x.s.owner(40), "doc_date") == "2026-08-27");
             CHECK(!b(x.s.user(40), "started"));
         });
    // Возврат и отмена меняют контекст; старые кнопки не могут подтвердить прежний черновик.
    test("manual_wizard_back_cancel_stale",
         []
         {
             Scenario x;
             x.cb(10, "manual");
             x.msg(10, "40");
             auto old_house = x.api.last_button(10, "Дом 1");
             x.press(10, "Назад");
             x.msg(10, "50");
             auto new_house = x.api.last_button(10, "Дом 1");
             x.cb(10, old_house);
             CHECK(text(x.s.flow(10), "step") == "manual_house");
             CHECK(n(x.s.flow(10), "target") == 50);
             x.cb(10, new_house);
             x.msg(10, "137");
             x.press(10, "ЕГРН предъявлена лично");
             auto old_confirm = x.api.last_button(10, "Подтверждаю собственника");
             x.press(10, "Назад");
             x.press(10, "Назад");
             x.msg(10, "138");
             x.press(10, "ЕГРН предъявлена лично");
             auto cancel = x.api.last_button(10, "Отмена");
             x.cb(10, old_confirm);
             CHECK(!exists(x.s.owner(50)));
             x.cb(10, cancel);
             CHECK(text(x.s.flow(10), "step").empty());
             x.cb(10, old_confirm);
             CHECK(!exists(x.s.owner(40)) && !exists(x.s.owner(50)));
         });
    // Проверка полномочий обязательна при начале и завершении ручной регистрации.
    test("manual_wizard_authorization",
         []
         {
             Scenario x;
             x.cb(40, "consent");
             x.cb(40, "manual");
             CHECK(text(x.s.flow(40), "step").empty());
             x.cb(20, "manual");
             CHECK(text(x.s.flow(20), "step").empty());
             x.msg(10, "/delegate 20");
             x.cb(20, "manual");
             x.msg(20, "40");
             x.press(20, "Дом 1");
             x.msg(20, "137");
             x.press(20, "ЕГРН предъявлена лично");
             auto confirm = x.api.last_button(20, "Подтверждаю собственника");
             x.api.members[20] = "member";
             x.cb(20, confirm);
             CHECK(!exists(x.s.owner(40)));
         });
    // Черновик старой версии переводится в новый диалог без регистрации собственника.
    test("manual_wizard_old_draft",
         []
         {
             Scenario x;
             x.s.flow(10, O{{"step", "manual"}});
             x.msg(10, "40 1 137 personal");
             CHECK(text(x.s.flow(10), "step") == "manual_target");
             CHECK(!exists(x.s.owner(40)));
             x.press(10, "Отмена");
             CHECK(text(x.s.flow(10), "step").empty());
         });
    // Документ может устареть между вводом даты и подтверждением; требуется повторная проверка.
    test("manual_wizard_date_rechecked_at_confirmation",
         []
         {
             Scenario x;
             x.cb(10, "manual");
             x.msg(10, "40");
             x.press(10, "Дом 1");
             x.msg(10, "137");
             x.press(10, "Получена копия ЕГРН онлайн");
             x.msg(10, "27.08.2026");
             auto confirm = x.api.last_button(10, "Подтверждаю собственника");
             auto back = x.api.last_button(10, "Назад");
             x.t += DAY;
             x.cb(10, confirm);
             CHECK(!exists(x.s.owner(40)));
             x.cb(10, back);
             CHECK(text(x.s.flow(10), "step") == "manual_date");
             x.msg(10, "2026-08-28");
             x.press(10, "Подтверждаю собственника");
             CHECK(x.s.eligible(40));
         });
    // Служебная команда не принимает онлайн-проверку без актуальной даты.
    test("online_approval_date_required",
         []
         {
             Scenario x;
             x.msg(10, "/verify 40 1 137 online");
             CHECK(text(x.s.flow(10), "step").empty());
             x.msg(10, "/verify 40 1 137 online 2026-08-26");
             CHECK(text(x.s.flow(10), "step").empty());
             CHECK(!x.s.eligible(40));
         });
    // Одобряется заявка с основанием доступа; остальные отклоняются.
    test("join_requests",
         []
         {
             Scenario x;
             x.s.verify(10, 60, "1", "15", "personal");
             x.join(60);
             x.join(70);
             CHECK(x.api.called("approveChatJoinRequest", 60));
             CHECK(x.api.called("declineChatJoinRequest", 70));
             CHECK(x.api.members[60] == "member");
         });
    // Бот не управляет заявками чужой группы.
    test("wrong_group_ignored",
         []
         {
             Scenario x;
             x.join(70, -100999);
             CHECK(!x.api.called("declineChatJoinRequest"));
         });
    // Изменение состава кандидатов аннулирует код включения; новый просмотр разрешает исключение.
    test("preview_change_arm",
         []
         {
             Scenario x;
             x.bot.tick();
             CHECK(!x.api.called("banChatMember"));
             auto code = x.preview();
             x.verify(40);
             x.msg(10, "/arm " + code);
             CHECK(!x.s.number("enforce"));
             code = x.preview();
             x.msg(10, "/arm " + code);
             CHECK(x.s.number("enforce"));
             x.bot.tick();
             CHECK(!x.api.called("banChatMember", 40));
             CHECK(x.api.called("banChatMember", 50));
             CHECK(b(x.s.user(50), "managed_ban"));
         });
    // Повышение роли в Telegram защищает пользователя даже при устаревшей локальной записи.
    test("live_admin_protected",
         []
         {
             Scenario x;
             x.s.set("enforce", 1);
             x.api.members[40] = "administrator";
             x.bot.tick();
             CHECK(!x.api.called("banChatMember", 40));
             CHECK(text(x.s.user(40), "status") == "administrator");
         });
    // После проверки снимается только блокировка, наложенная ботом.
    test("managed_ban_only",
         []
         {
             Scenario x;
             x.verify(50);
             x.msg(40, "/start"); // Личный диалог сохраняется после исключения из группы.
             x.s.set("enforce", 1);
             x.bot.tick();
             CHECK(x.api.called("banChatMember", 40));
             x.verify(40);
             CHECK(x.s.eligible(40));
             x.msg(40, "/start");
             x.cb(40, "join");
             CHECK(x.api.called("unbanChatMember", 40));
             x.api.members[50] = "kicked";
             x.cb(50, "join");
             CHECK(!x.api.called("unbanChatMember", 50));
         });
    // Внешнее решение администратора отменяет право бота на автоматическое снятие блокировки.
    test("external_ban_overrides_managed",
         []
         {
             Scenario x;
             x.verify(50);
             x.msg(40, "/start"); // Личный диалог сохраняется после исключения из группы.
             x.s.set("enforce", 1);
             x.bot.tick();
             CHECK(b(x.s.user(40), "managed_ban"));
             x.event(40, "kicked", 10);
             CHECK(!b(x.s.user(40), "managed_ban"));
             x.verify(40);
             CHECK(x.s.eligible(40));
             x.msg(40, "/start");
             x.cb(40, "join");
             CHECK(!x.api.called("unbanChatMember", 40));
         });
    // Расхождение количества участников прекращает автоматическое исключение.
    test("count_mismatch_pauses",
         []
         {
             Scenario x;
             x.api.members[60] = "member";
             x.s.set("enforce", 1);
             x.bot.tick();
             CHECK(!x.s.number("enforce"));
             CHECK(!x.api.called("banChatMember"));
         });
    // Временный отказ отклонения заявки сохраняет её для повторной обработки.
    test("decline_retried_after_error",
         []
         {
             Scenario x;
             x.api.fail = "declineChatJoinRequest";
             x.join(70);
             CHECK(b(x.s.user(70), "join_pending"));
             x.api.fail = "";
             x.t += 60;
             x.bot.tick();
             CHECK(!b(x.s.user(70), "join_pending"));
             CHECK(!x.api.pending.contains(70));
         });
    // Неполный импорт аннулирует снимок, а успешный импорт не включает исключение.
    test("snapshot_validated",
         []
         {
             Scenario x;
             x.s.set("enforce", 1);
             rejected([&]
             {
                 x.bot.import_ids("10\n20\n30\n40\n");
             });
             CHECK(!x.s.number("snapshot_at"));
             CHECK(!x.s.number("enforce"));
             x.bot.import_ids("10\n20\n30\n40\n50\n");
             CHECK(x.s.number("snapshot_at") == x.t);
             CHECK(!x.s.number("enforce"));
         });
    // Заявка из личного чата не предоставляет доступ до решения проверяющего.
    test("private_application_flow",
         []
         {
             Scenario x;
             x.msg(40, "/start");
             CHECK(!exists(get(x.s.user(40), "consent_at")));
             x.cb(40, "consent");
             x.cb(40, "apply");
             x.cb(40, "house:1");
             x.msg(40, "137А");
             x.cb(40, "method:personal");
             CHECK(text(x.s.application(40), "apartment") == "137А");
             CHECK(text(x.s.application(40), "status") == "pending");
             CHECK(!x.s.eligible(40));
             x.cb(10, "review:40");
             x.cb(10, "verifyok:" + text(x.s.flow(10), "nonce"));
             CHECK(x.s.eligible(40));
         });
    // Дата выписки фиксируется при рассмотрении онлайн-заявки.
    test("online_application_flow",
         []
         {
             Scenario x;
             x.msg(40, "/start");
             x.cb(40, "consent");
             x.cb(40, "apply");
             x.cb(40, "house:1");
             x.msg(40, "137");
             x.cb(40, "method:online");
             x.cb(10, "review:40");
             x.msg(10, "2026-10-10");
             x.cb(10, "verifyok:" + text(x.s.flow(10), "nonce"));
             CHECK(x.s.eligible(40));
             CHECK(text(x.s.owner(40), "doc_date") == "2026-10-10");
         });
    // Полный цикл рекомендации проверяется через сообщения и кнопки двух аккаунтов.
    test("recommendation_ui",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.cb(40, "newrec");
             x.press(40, "Иное лицо");
             x.msg(40, "Проживает в квартире");
             x.cb(40, "pledge:" + text(x.s.flow(40), "nonce"));
             auto token = x.api.extract("?start=");
             x.msg(50, "/start " + token);
             x.cb(50, "consent");
             auto rid = n(x.s.one("SELECT id FROM recommendations"), "id");
             x.cb(50, "accept:" + std::to_string(rid));
             CHECK(!x.s.eligible(50));
             x.cb(40, "rec:" + std::to_string(rid));
             x.press(40, "Подтвердить кандидата");
             CHECK(x.s.eligible(50));
             // Кандидат уже состоит в группе: ссылку на повторное вступление не предлагаем.
             CHECK(!exists(x.api.find_button(50, "Войти в группу")));
             CHECK(text(x.s.rec(rid), "category") == "other");
         });
    // Владелец не видит ссылку на себя; другим она доступна. Имя до согласия не сохраняется.
    test("owner_menu_hides_self_contact_before_and_after_verification",
         []
         {
             Scenario x;
             x.s.execute("UPDATE users SET consent_at=NULL WHERE id=10");
             x.msg(10, "/start");
             CHECK(text(x.api.last_message(10), "text").find("Здравствуйте, Тест!") != std::string::npos);
             CHECK(!exists(x.api.find_button(10, "Владелец группы")));
             x.press(10, "Согласен, продолжить");
             CHECK(!exists(x.api.find_button(10, "Связаться с владельцем")));
             x.verify(10);
             x.cb(10, "menu");
             CHECK(!exists(x.api.find_button(10, "Связаться с владельцем")));
             CHECK(!exists(x.api.find_button(10, "Войти в группу / проверить доступ")));
             x.msg(20, "/start");
             CHECK(text(x.api.find_button(20, "Связаться с владельцем"), "url") == "https://t.me/owner_test");
             x.msg(60, "/start");
             CHECK(exists(x.api.find_button(60, "Владелец группы")));
             CHECK(text(x.s.user(60), "name").empty());
             CHECK(!exists(get(x.s.user(60), "consent_at")));
         });
    // Кнопка входа зависит от фактического членства; при отказе API остаётся доступной.
    test("join_button_uses_live_membership_and_is_available_after_leaving",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             CHECK(!exists(x.api.find_button(40, "Войти в группу / проверить доступ")));
             CHECK(exists(x.api.find_button(40, "Связаться с владельцем")));
             x.api.members[40] = "left"; // Локальное состояние намеренно устарело.
             x.cb(40, "menu");
             CHECK(x.api.last_button(40, "Войти в группу / проверить доступ") == "join");
             x.api.members[40] = "member";
             x.cb(40, "menu");
             CHECK(!exists(x.api.find_button(40, "Войти в группу / проверить доступ")));
             x.api.fail = "getChatMember";
             x.cb(40, "menu");
             CHECK(x.api.last_button(40, "Войти в группу / проверить доступ") == "join");
             CHECK(x.s.eligible(40));
         });
    // Самопроверка обновляет один экран; при проверке другого человека уведомление отправляется отдельно.
    test("single_self_verification_result_and_separate_target_notification",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             x.cb(10, "manual");
             x.press(10, "Подтвердить себя");
             x.press(10, "Дом 1");
             x.msg(10, "101");
             x.press(10, "ЕГРН предъявлена лично");
             auto sent = x.api.count("sendMessage", 10);
             auto edited = x.api.count("editMessageText", 10);
             x.press(10, "Подтверждаю собственника");
             CHECK(x.api.count("sendMessage", 10) == sent);
             CHECK(x.api.count("editMessageText", 10) == edited + 1);
             CHECK(text(x.api.last_message(10), "text").starts_with("Собственник подтверждён:"));
             x.msg(40, "/start");
             x.press(40, "Согласен, продолжить");
             x.verify(40);
             CHECK(text(x.api.last_message(40), "text") == "Вы подтверждены как собственник.");
             CHECK(!exists(x.api.find_button(40, "Войти в группу")));
             CHECK(x.api.last_button(40, "Главное меню") == "menu");
         });
    // Кнопки и текстовый ввод используют один экран; ошибка не прерывает его редактирование.
    test("edit_callback_and_text_steps_on_same_screen",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             auto mid = n(x.api.last_message(10), "message_id");
             x.press(10, "Администрирование");
             x.press(10, "Ручная верификация");
             x.msg(10, "40");
             auto after_target = n(x.api.last_message(10), "message_id");
             CHECK(after_target != mid);
             CHECK(!x.api.messages[10].contains(mid));
             x.press(10, "Дом 1");
             CHECK(n(x.api.last_message(10), "message_id") == after_target);
             x.msg(10, "не квартира");
             CHECK(n(x.api.last_message(10), "message_id") != mid);
             CHECK(text(x.s.flow(10), "step") == "manual_apartment");
             x.msg(10, "137");
             auto after_apartment = n(x.api.last_message(10), "message_id");
             CHECK(after_apartment != after_target);
             CHECK(!x.api.messages[10].contains(after_target));
             x.press(10, "ЕГРН предъявлена лично");
             x.press(10, "Подтверждаю собственника");
             CHECK(n(x.api.last_message(10), "message_id") == after_apartment);
             CHECK(x.api.count("sendMessage", 10) == 3);
             CHECK(x.s.eligible(40));
         });
    // При переходах между разделами редактируется один экран, а «Назад» восстанавливает иерархию.
    test("navigation_one_active_message_and_back_stack",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             auto mid = n(x.api.last_message(10), "message_id");
             auto initial_sends = x.api.count("sendMessage", 10);
             x.press(10, "Администрирование");
             CHECK(n(x.api.last_message(10), "message_id") == mid);
             x.press(10, "Заявки");
             CHECK(n(x.api.last_message(10), "message_id") == mid);
             CHECK(text(x.api.last_message(10), "text").find("Ожидающие заявки") != std::string::npos);
             x.press(10, "Назад");
             CHECK(text(x.api.last_message(10), "text").starts_with("Администрирование"));
             x.press(10, "Назад");
             CHECK(text(x.api.last_message(10), "text").find("Ваш Telegram ID") == std::string::npos);
             CHECK(!exists(x.api.find_button(10, "Назад")));
             CHECK(x.api.count("sendMessage", 10) == initial_sends);
             CHECK(n(x.api.last_message(10), "message_id") == mid);
         });
    // После изменения Store возврат отображает актуальные данные, а не прежнюю карточку.
    test("navigation_back_reads_current_store_state",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.press(40, "Мои рекомендации");
             auto [rid, token] = x.s.new_invite(40, "tenant");
             x.cb(40, "myrecs");
             x.press(40, "№" + std::to_string(rid) + " — Арендатор — ожидает перехода");
             x.s.revoke_rec(40, rid);
             x.press(40, "Назад");
             CHECK(text(x.api.last_message(40), "text") == "Занято 0 из 4.");
             CHECK(!exists(x.api.find_button(40, "№" + std::to_string(rid) + " — Арендатор — ожидает перехода"
             )));
         });
    // Старая кнопка возврата не может изменить новый маршрут.
    test("navigation_stale_back_rejected",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             x.press(10, "Администрирование");
             auto mid = n(x.api.last_message(10), "message_id");
             auto old = x.api.last_button(10, "Назад");
             x.press(10, "Заявки");
             auto current = x.api.last_button(10, "Назад");
             CHECK(old != current);
             x.cb(10, old, mid);
             CHECK(text(x.api.last_message(10), "text").find("устарела") != std::string::npos);
             x.cb(10, current, mid);
             CHECK(text(x.api.messages[10].at(mid), "text").starts_with("Администрирование"));
         });
    // Если право администрирования отозвано, «Назад» не открывает закрытый раздел.
    test("navigation_back_rechecks_admin_permission",
         []
         {
             Scenario x;
             x.msg(10, "/delegate 20");
             x.msg(20, "/start");
             x.press(20, "Администрирование");
             x.press(20, "Заявки");
             x.msg(10, "/undelegate 20");
             x.press(20, "Назад");
             CHECK(text(x.api.last_message(20), "text").find("Подтвердите") != std::string::npos);
             CHECK(!exists(x.api.find_button(20, "Администрирование")));
         });
    // Нажатие уведомления не редактирует его и снимает кнопки прежнего навигационного экрана.
    test("navigation_notification_is_separate",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             auto old = n(x.api.last_message(10), "message_id");
             x.msg(40, "/start");
             x.press(40, "Согласен, продолжить");
             x.press(40, "Я собственник, пройти проверку");
             x.press(40, "Дом 1");
             x.msg(40, "137");
             x.press(40, "Лично владельцу");
             auto notice = x.api.last_message(10);
             auto mid = n(notice, "message_id");
             CHECK(mid != old);
             x.cb(10, "app:40", mid);
             CHECK(n(x.api.last_message(10), "message_id") != mid);
             CHECK(!x.api.messages[10].contains(mid));
             CHECK(!x.api.messages[10].contains(old));
         });
    // Повторный вход в тот же раздел не создаёт дубликат даже при неизменном тексте.
    test("navigation_same_view_does_not_duplicate",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             x.press(10, "Администрирование");
             auto before = x.api.count("sendMessage", 10);
             auto edited = x.api.count("editMessageText", 10);
             x.cb(10, "admin");
             CHECK(x.api.count("sendMessage", 10) == before);
             CHECK(x.api.count("editMessageText", 10) == edited);
         });
    // Удалённый экран, отказ редактирования и перезапуск не уничтожают сохранённый черновик.
    test("edit_fallback_and_restart_resume",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             auto mid = n(x.api.last_message(10), "message_id");
             x.api.edit_denied = true;
             x.press(10, "Администрирование");
             CHECK(n(x.api.last_message(10), "message_id") != mid);
             x.api.edit_denied = false;
             x.press(10, "Ручная верификация");
             auto current = n(x.api.last_message(10), "message_id");
             x.api.messages[10].erase(current); // Экран был удалён между этапами.
             x.msg(10, "40");
             CHECK(n(x.api.last_message(10), "message_id") != current);
             CHECK(text(x.s.flow(10), "step") == "manual_house");
             x.press(10, "Дом 1");
             auto old = n(x.api.last_message(10), "message_id");
             Bot restarted(test_config(),
                           x.api,
                           x.s,
                           O{{"id", 30},
                             {"username", "test_bot"},
                             {"is_bot", true}});
             restarted.validate_group();
             restarted.dispatch(O{{"message",
                                   O{{"chat", O{{"type", "private"},
                                                {"id", 10}}},
                                     {"from", O{{"id", 10},
                                                {"first_name", "Тест"}}},
                                     {"text", "123"}}}});
             CHECK(n(x.api.last_message(10), "message_id") != old);
             CHECK(text(x.s.flow(10), "step") == "manual_method");
         });
    // Уведомление о чужой заявке не подменяет экран текущей ручной проверки.
    test("background_notification_does_not_replace_active_prompt",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             x.cb(10, "manual");
             x.press(10, "Подтвердить себя");
             x.press(10, "Дом 1");
             auto mid = n(x.api.last_message(10), "message_id");
             x.msg(40, "/start");
             x.press(40, "Согласен, продолжить");
             x.cb(40, "apply");
             x.cb(40, "house:1");
             x.msg(40, "137");
             x.cb(40, "method:personal");
             auto notice_id = n(x.api.last_message(10), "message_id");
             auto notice = x.api.last_message(10);
             CHECK(notice_id != mid);
             CHECK(text(notice, "text").starts_with("Новая заявка:"));
             x.msg(10, "101");
             CHECK(n(x.api.last_message(10), "message_id") != mid);
             CHECK(x.api.messages[10].at(notice_id) == notice);
         });
    // Ссылка остаётся в исходном сообщении; отзыв блокирует её использование и освобождает место.
    test("invite_share_navigation_revocation_and_reuse_of_slot",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.press(40, "Рекомендовать человека");
             x.press(40, "Арендатор");
             x.press(40, "Подтверждаю");
             auto invite = x.api.last_message(40);
             auto mid = n(invite, "message_id");
             auto token = x.api.extract("?start=");
             auto rid = n(x.s.one("SELECT id FROM recommendations"), "id");
             CHECK(x.s.occupied(40) == 1);
             auto share = text(x.api.find_button(40, "Поделиться приглашением"), "url");
             CHECK(share.starts_with("https://t.me/share/url?url=https%3A%2F%2Ft.me%2Ftest_bot%3Fstart%3D" +
                 token));
             CHECK(share.find("&text=") != std::string::npos);
             CHECK(x.api.last_button(40, "Отозвать приглашение") == "revokeask:" + std::to_string(rid));
             x.press(40, "Мои рекомендации");
             CHECK(n(x.api.last_message(40), "message_id") != mid);
             CHECK(x.api.messages[40].at(mid) == invite);
             CHECK(text(x.api.last_message(40), "text") == "Занято 1 из 4.");
             CHECK(x.api.last_button(40, "№" + std::to_string(rid) + " — Арендатор — ожидает перехода") ==
                 "rec:" + std::to_string(rid));
             x.cb(40, "revokeask:" + std::to_string(rid), mid);
             CHECK(x.api.messages[40].at(mid) == invite);
             x.press(40, "Отозвать");
             CHECK(x.s.occupied(40) == 0);
             CHECK(text(x.s.rec(rid), "status") == "revoked");
             x.msg(50, "/start " + token);
             x.press(50, "Согласен, продолжить");
             CHECK(!x.s.eligible(50));
             CHECK(n(x.s.rec(rid), "candidate") == 0);
         });
    // Устаревшие кнопки, слишком длинное основание и отмена не создают рекомендацию.
    test("recommendation_back_cancel_and_stale_buttons",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.press(40, "Рекомендовать человека");
             auto old_cat = x.api.last_button(40, "Иное лицо");
             x.press(40, "Иное лицо");
             auto old_cancel = x.api.last_button(40, "Отмена");
             x.press(40, "Назад");
             auto new_cat = x.api.last_button(40, "Иное лицо");
             CHECK(old_cat != new_cat);
             x.cb(40, old_cat);
             CHECK(text(x.s.flow(40), "step") == "category");
             x.cb(40, new_cat);
             CHECK(text(x.s.flow(40), "step") == "reason");
             x.cb(40, old_cancel);
             CHECK(text(x.s.flow(40), "step") == "reason");
             x.msg(40, std::string(161, 'x'));
             CHECK(text(x.s.flow(40), "step") == "reason");
             x.msg(40, "Доверенное лицо");
             auto confirm = x.api.last_button(40, "Подтверждаю");
             x.press(40, "Назад");
             x.press(40, "Отмена");
             x.cb(40, confirm);
             CHECK(x.s.occupied(40) == 0);
             CHECK(text(x.s.flow(40), "step").empty());
         });
    // Приветствие по приглашению сохраняет контекст до согласия; требуется подтверждение обеих сторон.
    test("referral_welcome_and_consent_keep_invitation_context",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             auto [rid, token] = x.s.new_invite(40, "tenant");
             x.msg(60, "/start r_" + token);
             auto msg = text(x.api.last_message(60), "text");
             CHECK(msg.find("индивидуальному приглашению") != msg.npos);
             CHECK(msg.find("после согласия") != msg.npos || msg.find("После согласия") != msg.npos);
             CHECK(text(x.s.user(60), "name").empty());
             CHECK(!exists(get(x.s.user(60), "consent_at")));
             CHECK(n(x.s.rec(rid), "candidate") == 0);
             x.press(60, "Согласен, продолжить");
             CHECK(n(x.s.rec(rid), "candidate") == 60);
             CHECK(text(x.api.last_message(60), "text").find("Вы получили индивидуальную рекомендацию") != std
                 ::string::npos);
             CHECK(!x.s.eligible(60));
             x.press(60, "Подтверждаю категорию");
             CHECK(!x.s.eligible(60));
             x.press(40, "Просмотреть кандидата");
             x.press(40, "Подтвердить кандидата");
             CHECK(x.s.eligible(60));
             CHECK(text(x.api.find_button(60, "Войти в группу"), "url") == "https://t.me/+test");
         });
    // Ошибочный параметр /start не маскируется под обычное меню или отказ в правах.
    test("invalid_start_parameter_is_explained",
         []
         {
             Scenario x;
             x.msg(60, "/start r_123");
             CHECK(text(x.api.last_message(60), "text").find("Неверный формат") != std::string::npos);
             x.msg(60, "/start=r_123");
             CHECK(text(x.api.last_message(60), "text").find("Неверный формат") != std::string::npos);
             x.msg(60, "/start");
             CHECK(!exists(get(x.s.user(60), "consent_at")));
         });
    // После согласия кандидата собственник отклоняет личность, а не анонимную ссылку.
    test("candidate_rejection_has_accurate_label_and_frees_slot",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(50, "/start");
             x.press(50, "Согласен, продолжить");
             auto [rid, token] = x.s.new_invite(40, "relative");
             x.msg(50, "/start r_" + token);
             x.press(50, "Подтверждаю категорию");
             x.cb(40, "rec:" + std::to_string(rid));
             CHECK(x.api.last_button(40, "Отклонить кандидата") == "revokeask:" + std::to_string(rid));
             x.press(40, "Отклонить кандидата");
             x.press(40, "Отклонить");
             CHECK(text(x.s.rec(rid), "status") == "revoked");
             CHECK(x.s.occupied(40) == 0);
             CHECK(!x.s.eligible(50));
         });
    // Отсутствие ссылки не обрывает сценарий: повторное нажатие читает актуальное значение.
    test("join_retry_after_link_creation_without_restart",
         []
         {
             Scenario x;
             x.msg(60, "/start");
             x.verify(60);
             x.msg(60, "/start");
             x.s.set("join_link", "");
             x.cb(60, "join");
             CHECK(x.api.last_button(60, "Попробовать снова") == "join");
             x.press(60, "Попробовать снова");
             CHECK(x.api.last_button(60, "Попробовать снова") == "join");
             x.msg(10, "/link");
             x.press(60, "Попробовать снова");
             CHECK(text(x.api.find_button(60, "Войти в группу"), "url") == "https://t.me/+test");
             x.s.revoke_owner(10, 60);
             x.cb(60, "join");
             CHECK(!exists(x.api.find_button(60, "Войти в группу")));
         });
    // Ссылка не обходит снятие управляемой блокировки: для такого участника оставляем проверку доступа.
    test("managed_ban_keeps_join_access_callback",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(50, "/start");
             x.press(50, "Согласен, продолжить");
             auto [rid, token] = x.s.new_invite(40, "tenant");
             x.msg(50, "/start r_" + token);
             x.press(50, "Подтверждаю категорию");
             x.api.members[50] = "kicked";
             x.s.execute("UPDATE users SET managed_ban=1,present=0,status='kicked' WHERE id=50");
             x.cb(40, "rec:" + std::to_string(rid));
             x.press(40, "Подтвердить кандидата");
             CHECK(x.api.last_button(50, "Войти в группу") == "join");
             x.press(50, "Войти в группу");
             CHECK(x.api.called("unbanChatMember", 50));
             CHECK(text(x.api.find_button(50, "Войти в группу"), "url") == "https://t.me/+test");
         });
    // При сетевом отказе проверки повторного события заявка остаётся в очереди на повторную обработку.
    test("uncertain_duplicate_join_keeps_pending_for_retry",
         []
         {
             Scenario x;
             x.s.verify(10, 60, "1", "15", "personal");
             x.s.membership(60, true, "member");
             x.api.members[60] = "left";
             x.api.fail = "getChatMember";
             x.join(60);
             CHECK(b(x.s.user(60), "join_pending"));
             x.api.fail.clear();
             x.t += 60;
             x.bot.tick();
             CHECK(x.api.called("approveChatJoinRequest", 60));
             CHECK(!b(x.s.user(60), "join_pending"));
         });
    // Повторное событие не приводит к повторному одобрению, если членство подтверждено в Telegram.
    test("duplicate_join_update_does_not_reapprove_member",
         []
         {
             Scenario x;
             x.s.verify(10, 60, "1", "15", "personal");
             x.join(60);
             auto count = x.api.count("approveChatJoinRequest", -100123);
             x.join(60);
             CHECK(x.api.count("approveChatJoinRequest", -100123) == count);
             CHECK(x.api.count("sendMessage", -100123) == 0);
             x.event(60, "left");
             x.join(60);
             CHECK(x.api.count("approveChatJoinRequest", -100123) == count + 1);
         });

    // Сбой отображения уже выполненного действия не должен повторно занять место рекомендации.
    test("edit_transport_failure_does_not_repeat_action",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.press(40, "Рекомендовать человека");
             x.press(40, "Арендатор");
             auto old = x.api.last_button(40, "Подтверждаю");
             x.api.fail_once = "sendMessage";
             auto sent = x.api.count("sendMessage", 40);
             x.cb(40, old);
             CHECK(x.s.occupied(40) == 1);
             CHECK(x.api.count("sendMessage", 40) == sent + 1); // Неудачная доставка ссылки; диагностика редактирует экран.
             CHECK(text(x.api.last_message(40), "text").find("Ошибка связи") != std::string::npos);
             x.api.fail.clear();
             x.cb(40, old);
             CHECK(x.s.occupied(40) == 1);
         });
    // Поддерживаются старый черновик категории и сохранённая ссылка при переходе между версиями.
    test("legacy_category_draft_and_old_invitation_message",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.s.flow(40,
                      O{{"step", "category"},
                        {"rid", 0}});
             x.cb(40, "category:0:other");
             CHECK(text(x.s.flow(40), "step") == "reason");
             x.msg(40, "Доверенное лицо");
             x.press(40, "Подтверждаю");
             auto invite = x.api.last_message(40);
             auto mid = n(invite, "message_id");
             // Имитируем приглашение патча № 3 с одной кнопкой.
             invite.as_object()["reply_markup"] = O{
                 {"inline_keyboard", A{row(button("Мои рекомендации", "myrecs"))}}};
             x.api.messages[40][mid] = invite;
             Bot restarted(test_config(),
                           x.api,
                           x.s,
                           O{{"id", 30},
                             {"username", "test_bot"},
                             {"is_bot", true}});
             restarted.validate_group();
             restarted.dispatch(O{{"callback_query",
                                   O{{"id", "q"},
                                     {"from", O{{"id", 40}}},
                                     {"message", invite},
                                     {"data", "myrecs"}}}});
             CHECK(n(x.api.last_message(40), "message_id") != mid);
             CHECK(x.api.messages[40].at(mid) == invite);
             CHECK(x.s.occupied(40) == 1);
         });
    // Нельзя отозвать действующую рекомендацию старой кнопкой отзыва незавершённого приглашения.
    test("stale_invitation_revocation_requires_new_confirmation",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.press(40, "Рекомендовать человека");
             x.press(40, "Арендатор");
             x.press(40, "Подтверждаю");
             auto token = x.api.extract("?start=");
             auto rid = n(x.s.one("SELECT id FROM recommendations"), "id");
             x.press(40, "Отозвать приглашение");
             auto old_revoke = x.api.last_button(40, "Отозвать");
             x.msg(50, "/start " + token);
             x.press(50, "Согласен, продолжить");
             x.press(50, "Подтверждаю категорию");
             x.press(40, "Просмотреть кандидата");
             x.press(40, "Подтвердить кандидата");
             x.cb(40, old_revoke);
             CHECK(x.s.eligible(50));
             x.cb(40, "rec:" + std::to_string(rid));
             x.press(40, "Отозвать рекомендацию");
             x.press(40, "Отозвать");
             CHECK(!x.s.eligible(50));
             CHECK(x.s.occupied(40) == 0);
         });
    // Длительный перерыв в событиях делает снимок недействительным и выключает исключение.
    test("poll_gap_invalidates_snapshot",
         []
         {
             Scenario x;
             x.s.set("enforce", 1);
             x.s.set("last_poll_at", x.t);
             x.t += 23 * 3600;
             x.bot.check_poll_gap();
             CHECK(!x.s.number("snapshot_at"));
             CHECK(!x.s.number("enforce"));
         });
    // Начало кампании фиксирует прежних участников; остановка оставляет исключение выключенным.
    test("begin_pause",
         []
         {
             Scenario x;
             x.s.set("primary_end", 0);
             x.msg(10, "/begin 30");
             CHECK(x.s.number("primary_end") == x.t + 30 * DAY);
             CHECK(b(x.s.user(40), "legacy"));
             x.msg(10, "/pause");
             CHECK(!x.s.number("enforce"));
         });
    // Сообщение группы не создаёт запись пользователя.
    test("group_messages_not_saved",
         []
         {
             Scenario x;
             x.msg(777, "sensitive", -100123);
             CHECK(!exists(x.s.user(777)));
         });
    // Утрата необходимых прав бота прекращает исключение.
    test("permission_loss_pauses",
         []
         {
             Scenario x;
             x.s.set("enforce", 1);
             x.api.bot_rights = false;
             x.bot.tick();
             CHECK(!x.s.number("enforce"));
             CHECK(!x.api.called("banChatMember"));
         });
    // Отказ исключения выключает контроль; блокировка не отмечается как успешно наложенная.
    test("ban_error_pauses",
         []
         {
             Scenario x;
             x.s.set("enforce", 1);
             x.api.fail = "banChatMember";
             x.bot.tick();
             CHECK(!x.s.number("enforce"));
             CHECK(!b(x.s.user(40), "managed_ban"));
         });
    // Событие до отметки проверенного снимка не перезаписывает состояние членства.
    test("old_membership_event_ignored",
         []
         {
             Scenario x;
             x.bot.dispatch(
                 O{{"chat_member", O{{"chat", O{{"id", -100123}}},
                                     {"date", x.t - 1},
                                     {"new_chat_member", O{{"status", "left"},
                                                           {"user", O{{"id", 40}}}}}}}});
             CHECK(b(x.s.user(40), "present"));
         });
    // Диагностика сохраняет код libcurl и не содержит URL запроса.
    test("diagnostic_no_url",
         []
         {
             ApiError e("getMe", 0, 0, 60, 0, "проверка TLS");
             auto msg = std::string(e.what());
             CHECK(msg.find("libcurl=60") != msg.npos);
             CHECK(msg.find("https://") == msg.npos);
         });
    // Повторный запрос статуса не оставляет историю команд и ответов, а навигация не теряется.
    test("status_navigation_and_private_history_cleanup",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             for (int i = 0; i < 5; ++i)
             {
                 x.msg(10, "/status");
                 CHECK(x.api.last_button(10, "Главное меню") == "menu");
                 CHECK(x.api.messages[10].size() == 1);
                 CHECK(x.api.count("editMessageReplyMarkup", 10) == 0);
             }
             x.press(10, "Главное меню");
             x.press(10, "Администрирование");
             x.press(10, "Состояние");
             CHECK(exists(x.api.find_button(10, "Назад")));
             x.press(10, "Назад");
             CHECK(text(x.api.last_message(10), "text").starts_with("Администрирование"));
             CHECK(x.api.messages[10].size() == 1);
             CHECK(x.api.markup_rejections == 0);
             x.msg(40, "Текст группы", -100123);
             CHECK(x.api.messages[-100123].size() == 1);
         });
    // После перезапуска контроллер знает ID предыдущего экрана и удаляет его при новом вводе.
    test("screen_cleanup_survives_bot_restart",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             const auto previous = n(x.s.user(10), "screen_message");
             Bot restarted(test_config(), x.api, x.s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}});
             restarted.validate_group();
             const auto input = x.api.next_message++;
             O message{{"message_id", input}, {"chat", O{{"id", 10}, {"type", "private"}}},
                       {"from", x.api.account(10)}, {"text", "/status"}};
             x.api.messages[10][input] = message;
             restarted.dispatch(O{{"message", message}});
             CHECK(!x.api.messages[10].contains(previous));
             CHECK(!x.api.messages[10].contains(input));
             CHECK(x.api.messages[10].size() == 1);
         });
    // Ограничение Telegram на удаление старых сообщений не оставляет рабочие кнопки прежнего экрана.
    test("screen_delete_denied_disables_old_keyboard",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             const auto previous = n(x.s.user(10), "screen_message");
             x.api.delete_denied = true;
             x.msg(10, "/status");
             CHECK(x.api.messages[10].contains(previous));
             CHECK(arr(get(get(x.api.messages[10].at(previous), "reply_markup"), "inline_keyboard")).empty());
             CHECK(x.api.last_button(10, "Главное меню") == "menu");
             CHECK(x.api.markup_rejections == 0);
         });
    // Сетевой отказ удаления не отменяет доставленный экран; очередь повторяет удаление после паузы.
    test("screen_cleanup_retries_after_transport_failure",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             const auto previous = n(x.s.user(10), "screen_message");
             x.api.fail = "deleteMessage";
             const auto input = x.api.next_message;
             x.msg(10, "/status");
             CHECK(x.api.messages[10].contains(previous));
             CHECK(n(x.s.one("SELECT COUNT(*) AS cnt FROM message_cleanup"), "cnt") == 2);
             CHECK(x.api.last_button(10, "Главное меню") == "menu");
             x.api.fail.clear();
             x.t += 31;
             x.bot.tick();
             CHECK(!x.api.messages[10].contains(previous));
             CHECK(!x.api.messages[10].contains(input));
             CHECK(n(x.s.one("SELECT COUNT(*) AS cnt FROM message_cleanup"), "cnt") == 0);
             CHECK(x.api.messages[10].contains(n(x.s.user(10), "screen_message")));
         });
    // Вариант А: выход прекращает только незавершённые приглашения и предложения смены категории.
    test("sponsor_departure_preserves_active_recommendations",
         []
         {
             Registry r;
             const auto active = r.recommend(2);
             r.s.change_rec(1, active, "child");
             const auto [open, token] = r.s.new_invite(1, "relative");
             r.reg(3);
             const auto [claimed, token2] = r.s.new_invite(1, "tenant");
             r.s.claim(3, token2);
             r.s.accept(3, claimed);
             r.s.membership(1, false, "left");
             CHECK(r.s.eligible(1));
             CHECK(r.s.eligible(2));
             CHECK(!r.s.can_recommend(1));
             CHECK(text(r.s.rec(active), "status") == "active");
             CHECK(text(r.s.rec(active), "pending_category").empty());
             CHECK(text(r.s.rec(open), "status") == "revoked");
             CHECK(text(r.s.rec(claimed), "status") == "revoked");
             CHECK(r.s.occupied(1) == 1);
             rejected([&] { r.s.new_invite(1, "tenant"); });
             rejected([&] { r.s.confirm(1, claimed); });
             rejected([&] { r.s.change_rec(1, active, "child"); });
             r.s.membership(1, true, "member");
             CHECK(r.s.can_recommend(1));
             CHECK(text(r.s.rec(claimed), "status") == "revoked");
             rejected([&] { r.s.claim(3, token); });
         });
    // Событие выхода может задержаться: проверка перед окончательным нажатием обязательна.
    test("sponsor_membership_rechecked_before_invitation",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.press(40, "Рекомендовать человека");
             x.press(40, "Арендатор");
             auto old = x.api.last_button(40, "Подтверждаю");
             x.api.members[40] = "left";
             x.cb(40, old);
             CHECK(x.s.occupied(40) == 0);
             CHECK(n(x.s.user(40), "present") == 0);
             CHECK(text(x.s.flow(40), "step").empty());
             CHECK(x.s.eligible(40));
             x.msg(40, "/start");
             CHECK(!exists(x.api.find_button(40, "Рекомендовать человека")));
             x.api.members[40] = "member";
             x.msg(40, "/start");
             CHECK(exists(x.api.find_button(40, "Рекомендовать человека")));
             x.press(40, "Рекомендовать человека");
             x.press(40, "Арендатор");
             x.api.fail = "getChatMember";
             x.press(40, "Подтверждаю");
             CHECK(x.s.occupied(40) == 0);
             CHECK(text(x.s.flow(40), "step") == "pledge");
         });
    // Приглашение не принимается, если поручитель покинул группу, а событие ещё не обработано.
    test("claim_checks_live_sponsor_membership",
         []
         {
             Scenario x;
             x.verify(40);
             const auto [rid, token] = x.s.new_invite(40, "tenant");
             x.api.members[40] = "left";
             x.msg(50, "/start r_" + token);
             x.press(50, "Согласен, продолжить");
             CHECK(text(x.s.rec(rid), "status") == "revoked");
             CHECK(!n(x.s.rec(rid), "candidate"));
             CHECK(!x.s.eligible(50));
         });
    // Ограниченный пользователь считается участником только по флагу is_member Telegram.
    test("restricted_sponsor_membership",
         []
         {
             Scenario x;
             x.verify(40);
             x.api.members[40] = "restricted";
             x.api.restricted_members.insert(40);
             x.msg(40, "/start");
             CHECK(exists(x.api.find_button(40, "Рекомендовать человека")));
             x.press(40, "Рекомендовать человека");
             x.press(40, "Арендатор");
             x.api.restricted_members.clear();
             x.press(40, "Подтверждаю");
             CHECK(!x.s.occupied(40));
             CHECK(!x.s.can_recommend(40));
         });
    // Поиск в реестре не подменяет глобальное разрешение имени для ручной проверки.
    test("registry_username_resolution_and_reassignment",
         []
         {
             Scenario x;
             x.api.usernames[40] = "neighbor_test";
             x.msg(40, "/start");
             CHECK(text(x.s.user(40), "username").empty());
             x.press(40, "Согласен, продолжить");
             CHECK(text(x.s.user(40), "username") == "neighbor_test");
             x.msg(10, "/find @NEIGHBOR_TEST");
             CHECK(text(x.api.last_message(10), "text").find("ID 40") != std::string::npos);
             x.api.usernames[40] = "changed_test";
             x.msg(10, "/find @neighbor_test");
             CHECK(text(x.api.last_message(10), "text").find("Имя не подтверждено в реестре") != std::string::npos);
             CHECK(text(x.s.user(40), "username") == "changed_test");
             x.msg(10, "/find @changed_test");
             CHECK(text(x.api.last_message(10), "text").find("ID 40") != std::string::npos);
             x.cb(10, "manual");
             const auto calls = x.api.calls.size();
             x.msg(10, "@changed_test");
             CHECK(text(x.s.flow(10), "step") == "manual_target");
             CHECK(n(x.s.flow(10), "target") == 0);
             CHECK(text(x.api.last_message(10), "text").find("Глобальный поиск") != std::string::npos);
             CHECK(std::none_of(x.api.calls.begin() + calls, x.api.calls.end(), [](const auto& call)
             {
                 return call.first == "getChatMember" && n(call.second, "user_id") == 40;
             }));
         });
    // Штатный выбор Telegram привязан к редакции диалога и не подменяет подтверждение документов.
    test("manual_native_user_picker",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             x.cb(10, "manual");
             x.press(10, "Выбрать пользователя");
             const auto request = n(x.s.flow(10), "request_id");
             CHECK(text(x.s.flow(10), "step") == "manual_pick");
             const auto picker = x.api.last_message(10);
             const auto& kb = arr(get(get(picker, "reply_markup"), "keyboard"));
             CHECK(!kb.empty());
             CHECK(n(get(arr(kb.front()).front(), "request_users"), "request_id") == request);
             auto share = [&](Id req, Id target)
             {
                 const auto mid = x.api.next_message++;
                 O msg{{"message_id", mid}, {"chat", O{{"id", 10}, {"type", "private"}}},
                       {"from", x.api.account(10)},
                       {"users_shared", O{{"request_id", req}, {"users", A{O{{"user_id", target}}}}}}};
                 x.api.messages[10][mid] = msg;
                 x.bot.dispatch(O{{"message", msg}});
             };
             share(request + 1, 40);
             CHECK(text(x.s.flow(10), "step") == "manual_pick");
             share(request, 40);
             CHECK(text(x.s.flow(10), "step") == "manual_house");
             CHECK(n(x.s.flow(10), "target") == 40);
             CHECK(!exists(x.s.owner(40)));
             CHECK(x.api.messages[10].size() == 1);
             CHECK(std::any_of(x.api.calls.begin(), x.api.calls.end(), [](const auto& call)
             {
                 return call.first == "sendMessage" && b(get(call.second, "reply_markup"), "remove_keyboard");
             }));
             x.press(10, "Дом 1");
             x.msg(10, "137");
             x.press(10, "ЕГРН предъявлена лично");
             x.press(10, "Подтверждаю собственника");
             CHECK(x.s.eligible(40));
         });
    // Незнакомого боту человека можно подтвердить по штатному выбору, но не по произвольному ID.
    test("manual_picker_unknown_account",
         []
         {
             Scenario x;
             x.api.inaccessible_accounts.insert(71);
             x.msg(10, "/start");
             x.cb(10, "manual");
             x.msg(10, "71");
             CHECK(text(x.s.flow(10), "step") == "manual_target");
             CHECK(!exists(x.s.owner(71)));
             x.press(10, "Выбрать пользователя");
             const auto request = n(x.s.flow(10), "request_id");
             const auto mid = x.api.next_message++;
             O msg{{"message_id", mid}, {"chat", O{{"id", 10}, {"type", "private"}}},
                   {"from", x.api.account(10)},
                   {"users_shared", O{{"request_id", request}, {"users", A{O{{"user_id", 71},
                       {"first_name", "Сосед"}, {"username", "neighbor_71"}}}}}}};
             x.api.messages[10][mid] = msg;
             x.bot.dispatch(O{{"message", msg}});
             CHECK(text(x.s.flow(10), "step") == "manual_house");
             CHECK(b(x.s.flow(10), "picked"));
             CHECK(text(x.s.user(71), "name").empty());
             CHECK(!exists(get(x.s.user(71), "consent_at")));
             CHECK(text(x.api.last_message(10), "text").find("Сосед") != std::string::npos);
             x.press(10, "Дом 1");
             x.msg(10, "137");
             x.press(10, "ЕГРН предъявлена лично");
             CHECK(text(x.api.last_message(10), "text").find("Сосед") != std::string::npos);
             CHECK(!exists(x.s.owner(71)));
             x.press(10, "Подтверждаю собственника");
             CHECK(x.s.eligible(71));
             CHECK(!b(x.s.user(71), "started"));
             CHECK(n(x.s.user(71), "present") == -1);
             CHECK(text(x.s.user(71), "name") == "Сосед");
             CHECK(x.api.count("sendMessage", 71) == 0);
             x.api.inaccessible_accounts.erase(71);
             x.join(71);
             CHECK(x.api.called("approveChatJoinRequest", 71));
         });
    // Диагностика остаётся частью текущего шага, не создаёт отдельной истории и не меняет кнопки.
    test("manual_inline_feedback",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             x.cb(10, "manual");
             const auto mid = n(x.api.last_message(10), "message_id");
             const auto picker = x.api.last_button(10, "Выбрать пользователя");
             x.msg(10, "@unknown_test");
             CHECK(x.api.messages[10].size() == 1);
             CHECK(n(x.api.last_message(10), "message_id") == mid);
             CHECK(x.api.last_button(10, "Выбрать пользователя") == picker);
             CHECK(text(x.api.last_message(10), "text").find("Глобальный поиск") != std::string::npos);
             x.msg(10, "не ID");
             auto body = text(x.api.last_message(10), "text");
             CHECK(body.find("Глобальный поиск") == std::string::npos);
             CHECK(body.find("Ошибка:") != std::string::npos);
             CHECK(x.api.messages[10].size() == 1);
             x.press(10, "Выбрать пользователя");
             CHECK(text(x.s.flow(10), "step") == "manual_pick");
             CHECK(x.api.messages[10].size() == 1);
         });
    // Пользовательские имена не интерпретируются как разметка; ссылки привязаны к ID, а не к псевдониму.
    test("profile_links_in_owner_registry",
         []
         {
             Scenario x;
             x.api.names[40] = "Имя <тест> 😀";
             x.api.usernames[40] = "neighbor_test";
             x.verify(40);
             x.msg(10, "/owners");
             const auto msg = x.api.last_message(10);
             CHECK(text(msg, "text").find("Имя <тест> 😀 (@neighbor_test)") != std::string::npos);
             const auto& entities = arr(get(msg, "entities"));
             CHECK(entities.size() == 1);
             CHECK(text(entities.front(), "url") == "tg://user?id=40");
             CHECK(n(entities.front(), "offset") == 14);
             CHECK(n(entities.front(), "length") == 30);
             CHECK(x.api.last_button(10, "Главное меню") == "menu");
         });
    // По умолчанию добровольные данные не собираются и контактная книга недоступна.
    test("neighbor_features_disabled_by_default",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             CHECK(!exists(x.api.find_button(40, "Мой профиль")));
             CHECK(!exists(x.api.find_button(40, "Контактная книга соседей")));
             x.msg(40, "/profile");
             CHECK(!exists(x.s.profile(40)));
             x.msg(40, "/directory");
             CHECK(text(x.api.last_message(40), "text").find("доступна только") != std::string::npos);
         });
    // Профиль не влияет на верификацию; отдельное согласие обязательно, публикация выключена.
    test("profile_consent_and_private_fields",
         []
         {
             Scenario x(true);
             x.verify(40);
             x.msg(40, "/start");
             x.press(40, "Мой профиль");
             CHECK(!exists(x.s.profile(40)));
             CHECK(x.s.eligible(40));
             x.press(40, "Согласен на тестовый профиль");
             CHECK(n(x.s.profile(40), "consent_version") == Store::PROFILE_CONSENT_VERSION);
             CHECK(n(x.s.profile(40), "expires") == x.t + Store::PROFILE_TEST_DAYS*DAY);
             x.edit_profile(40, "Указать ФИО", "Тестов Иван");
             x.edit_profile(40, "Указать телефон", "+1 (202) 555-0100");
             x.edit_profile(40, "Указать день рождения", "27.11");
             CHECK(text(x.s.profile(40), "phone") == "+12025550100");
             CHECK(text(x.s.profile(40), "birthday") == "11-27");
             CHECK(text(x.s.profile(40), "birthday_mode") == "off");
             CHECK(!exists(x.s.directory_card(40)));
             CHECK(x.s.eligible(40));
         });
    // Изменение телефона требует нового разрешения; скрытые поля не попадают даже в результаты поиска.
    test("directory_field_permissions_and_search",
         []
         {
             Scenario x(true);
             x.open_profile(40);
             x.edit_profile(40, "Указать ФИО", "Тестов Ёж");
             x.edit_profile(40, "Указать телефон", "+12025550100");
             x.publish_profile(40, "Разрешить показывать: ФИО");
             CHECK(text(x.s.directory_card(40), "name") == "Тестов Ёж");
             CHECK(text(x.s.directory_card(40), "phone").empty());
             CHECK(x.s.directory_search("", "", "ТЕСТОВ ёж").size() == 1);
             CHECK(x.s.directory_search("1", "137", "").empty());
             x.publish_profile(40, "Разрешить показывать: адрес");
             CHECK(x.s.directory_search("1", "137", "").size() == 1);
             x.publish_profile(40, "Разрешить показывать: телефон");
             CHECK(text(x.s.directory_card(40), "phone") == "+12025550100");
             CHECK(!exists(get(x.s.directory_search("1", "137", "").front(), "phone")));
             x.edit_profile(40, "Указать телефон", "+12025550101");
             CHECK(text(x.s.directory_card(40), "phone").empty());
             x.press(40, "Запретить показывать: ФИО");
             CHECK(x.s.directory_search("", "", "тестов").empty());
             CHECK(text(x.s.directory_card(40), "name").empty());
             x.press(40, "Запретить показывать: адрес");
             CHECK(!exists(x.s.directory_card(40)));
         });
    // Приём Contact не принимает чужой номер; ошибочный ввод не создаёт второе сообщение.
    test("profile_contact_and_invalid_birthday",
         []
         {
             Scenario x(true);
             x.open_profile(40);
             x.press(40, "Указать телефон");
             auto contact = [&](Id target)
             {
                 auto mid = x.api.next_message++;
                 O msg{{"message_id", mid}, {"chat", O{{"id", 40}, {"type", "private"}}},
                       {"from", x.api.account(40)}, {"contact", O{{"user_id", target}, {"phone_number", "12025550100"}}}};
                 x.api.messages[40][mid] = msg;
                 x.bot.dispatch(O{{"message", msg}});
             };
             contact(50);
             CHECK(text(x.s.profile(40), "phone").empty());
             CHECK(text(x.s.flow(40), "step") == "profile_input");
             CHECK(x.api.messages[40].size() == 1);
             contact(40);
             CHECK(text(x.s.profile(40), "phone") == "+12025550100");
             x.press(40, "Указать день рождения");
             x.msg(40, "31.02");
             CHECK(text(x.s.profile(40), "birthday").empty());
             x.msg(40, "27.11.1985");
             CHECK(text(x.s.profile(40), "birthday").empty());
             x.msg(40, "29.02");
             CHECK(text(x.s.profile(40), "birthday") == "02-29");
         });
    // Выход владельца карточки не удаляет публикацию; получатель проверяется перед каждым открытием.
    test("directory_membership_and_departed_publisher",
         []
         {
             Scenario x(true);
             x.open_profile(40);
             x.edit_profile(40, "Указать ФИО", "Тестов Иван");
             x.edit_profile(40, "Указать телефон", "+12025550100");
             x.publish_profile(40, "Разрешить показывать: ФИО");
             x.publish_profile(40, "Разрешить показывать: телефон");
             x.event(40, "left");
             CHECK(exists(x.s.directory_card(40)));
             x.verify(50);
             x.msg(50, "/directory");
             x.press(50, "Поиск по имени");
             x.msg(50, "тестов");
             CHECK(text(x.api.last_message(50), "text").find("+12025550100") == std::string::npos);
             auto card = x.api.last_button(50, "Тестов Иван");
             x.api.members[50] = "left"; // Пропущенное событие не даёт право получить телефон.
             x.cb(50, card);
             CHECK(text(x.api.last_message(50), "text").find("+12025550100") == std::string::npos);
             CHECK(text(x.api.last_message(50), "text").find("доступна только") != std::string::npos);
             x.event(50, "member");
             x.msg(50, "/directory");
             x.press(50, "Поиск по имени");
             x.msg(50, "тестов");
             x.press(50, "Тестов Иван");
             CHECK(text(x.api.last_message(50), "text").find("+12025550100") != std::string::npos);
             const auto mid = n(x.api.last_message(50), "message_id");
             x.event(50, "left");
             CHECK(n(x.s.user(50), "screen_message") == 0);
             x.bot.tick();
             CHECK(!x.api.messages[50].contains(mid));
             CHECK(exists(x.s.directory_card(40)));
         });
    // При ошибке сети или отзыве допуска не воспроизводится кеш ранее показанного телефона.
    test("directory_error_does_not_redisclose_private_data",
         []
         {
             Scenario x(true);
             x.open_profile(40);
             x.edit_profile(40, "Указать ФИО", "Тестов Иван");
             x.edit_profile(40, "Указать телефон", "+12025550100");
             x.publish_profile(40, "Разрешить показывать: ФИО");
             x.publish_profile(40, "Разрешить показывать: телефон");
             x.verify(50);
             x.msg(50, "/directory");
             x.press(50, "Поиск по имени");
             x.msg(50, "Тестов");
             x.press(50, "Тестов Иван");
             CHECK(text(x.api.last_message(50), "text").find("+12025550100") != std::string::npos);
             x.api.fail_once = "getChatMember";
             x.press(50, "Назад");
             CHECK(text(x.api.last_message(50), "text").find("+12025550100") == std::string::npos);
             CHECK(text(x.api.last_message(50), "text").find("Ошибка связи") != std::string::npos);
         });
    // Удаление по требованию доступно вне группы и при блокировке; чужие активные карточки ставятся на очистку.
    test("profile_deletion_outside_group_and_blocked",
         []
         {
             Scenario x(true);
             x.open_profile(40);
             x.edit_profile(40, "Указать ФИО", "Тестов Иван");
             x.publish_profile(40, "Разрешить показывать: ФИО");
             x.verify(50);
             x.msg(50, "/directory");
             x.press(50, "Поиск по имени");
             x.msg(50, "Тестов");
             x.press(50, "Тестов Иван");
             const auto mid = n(x.api.last_message(50), "message_id");
             x.event(40, "left");
             x.s.block(10, 40, true);
             x.msg(40, "/profile");
             x.press(40, "Удалить дополнительные данные");
             CHECK(exists(x.s.profile(40)));
             x.press(40, "Удалить профиль");
             CHECK(!exists(x.s.profile(40)));
             CHECK(!exists(x.s.directory_card(40)));
             CHECK(exists(x.s.owner(40)));
             CHECK(b(x.s.user(40), "blocked"));
             CHECK(n(x.s.user(50), "screen_message") == 0);
             x.bot.tick();
             CHECK(!x.api.messages[50].contains(mid));
         });
    // Срок тестового согласия не зависит от членства и ограничивает выдачу/хранение.
    test("profile_expiration_and_independent_access",
         []
         {
             Scenario x(true);
             x.open_profile(40);
             x.edit_profile(40, "Указать ФИО", "Тестов Иван");
             x.publish_profile(40, "Разрешить показывать: ФИО");
             const auto expires = n(x.s.profile(40), "expires");
             x.event(40, "left");
             CHECK(exists(x.s.profile(40)));
             x.t = expires;
             CHECK(!exists(x.s.directory_card(40)));
             x.api.fail = "getChat";
             x.bot.tick(); // Удаление по сроку не зависит от сети.
             CHECK(n(x.s.one("SELECT COUNT(*) AS cnt FROM neighbor_profiles"), "cnt") == 0);
             CHECK(exists(x.s.owner(40)));
         });
    // Поздравление в группе только с явным разрешением, без возраста, телефона или ФИО; не дублируется после запуска.
    test("birthday_opt_in_and_restart",
         []
         {
             Scenario x(true);
             x.open_profile(40);
             x.edit_profile(40, "Указать ФИО", "Скрытое ФИО");
             x.edit_profile(40, "Указать телефон", "+12025550100");
             x.edit_profile(40, "Указать день рождения", "27.11");
             const auto greetings = [&]
             {
                 return std::count_if(x.api.calls.begin(), x.api.calls.end(), [](const auto& call)
                 {
                     return call.first == "sendMessage" && n(call.second, "chat_id") == -100123 &&
                            text(call.second, "text").find("Поздравляем с днём рождения") != std::string::npos;
                 });
             };
             auto before = greetings();
             x.bot.tick();
             CHECK(greetings() == before);
             x.press(40, "Настроить поздравления");
             x.press(40, "Разрешаю поздравление в группе");
             x.bot.tick();
             CHECK(greetings() == before + 1);
             auto body = text(x.api.last_message(-100123), "text");
             CHECK(body.find("Поздравляем с днём рождения") != std::string::npos);
             CHECK(body.find("Скрытое ФИО") == std::string::npos);
             CHECK(body.find("+12025550100") == std::string::npos);
             CHECK(body.find("137") == std::string::npos);
             Bot restarted(test_config(true), x.api, x.s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}});
             restarted.tick();
             CHECK(greetings() == before + 1);
             x.t -= 3600;
             restarted.tick();
             CHECK(greetings() == before + 1);
         });
    // Личное поздравление не зависит от членства; публичное исключённому не отправляется.
    test("birthday_departure_and_private_mode",
         []
         {
             Scenario x(true);
             x.open_profile(40);
             x.edit_profile(40, "Указать день рождения", "27.11");
             x.press(40, "Настроить поздравления");
             x.press(40, "Разрешаю поздравление в группе");
             x.event(40, "left");
             auto group = x.api.count("sendMessage", -100123);
             x.bot.tick();
             CHECK(x.api.count("sendMessage", -100123) == group);
             x.open_profile(50);
             x.edit_profile(50, "Указать день рождения", "27.11");
             x.press(50, "Настроить поздравления");
             x.press(50, "Разрешаю личное поздравление");
             x.event(50, "left");
             auto personal = x.api.count("sendMessage", 50);
             x.bot.tick();
             CHECK(x.api.count("sendMessage", 50) == personal + 1);
             x.bot.tick();
             CHECK(x.api.count("sendMessage", 50) == personal + 1);
             CHECK(x.api.count("sendMessage", -100123) == group);
         });
    // Только известные идемпотентные отказы трактуются как успех, а retry_after не теряется.
    test("telegram_idempotent_cleanup_and_retry_after",
         []
         {
             CHECK(decode_telegram_response("editMessageReplyMarkup", 400,
                 R"({"ok":false,"error_code":400,"description":"Bad Request: message is not modified"})").as_bool());
             CHECK(decode_telegram_response("deleteMessage", 400,
                 R"({"ok":false,"error_code":400,"description":"Bad Request: message to delete not found"})").as_bool());
             try
             {
                 decode_telegram_response("editMessageReplyMarkup", 400,
                     R"({"ok":false,"error_code":400,"description":"secret test"})");
                 CHECK(false);
             }
             catch (const ApiError& e)
             {
                 CHECK(e.api == 400);
                 CHECK(std::string(e.what()).find("secret test") == std::string::npos);
             }
             try
             {
                 decode_telegram_response("getUpdates", 429,
                     R"({"ok":false,"error_code":429,"parameters":{"retry_after":123}})");
                 CHECK(false);
             }
             catch (const ApiError& e)
             {
                 CHECK(e.retry_after == 123);
                 CHECK(api_retry_delay(e, 3) == 123);
             }
         });
    // Миграция реального формата схемы 1 не лишает доступа действующих участников.
    test("migration_v1_preserves_access_and_cancels_unfinished_invites",
         []
         {
             auto dir = std::filesystem::temp_directory_path() / ("jk_migrate_" + random_hex(6));
             std::filesystem::create_directories(dir);
             struct Clean
             {
                 std::filesystem::path p;
                 ~Clean()
                 {
                     std::error_code ec;
                     std::filesystem::remove_all(p, ec);
                 }
             } clean{dir};
             const auto file = dir / "registry.sqlite3";
             {
                 sqlite3* raw = nullptr;
                 const auto path = file.u8string();
                 const auto rc = sqlite3_open(std::string(path.begin(), path.end()).c_str(), &raw);
                 std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
                 CHECK(rc == SQLITE_OK);
                 // Исходная схема до патча №14, без новых полей и очереди очистки.
                 CHECK(sqlite3_exec(db.get(), R"SQL(
CREATE TABLE IF NOT EXISTS settings(key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS users(
    id INTEGER PRIMARY KEY, name TEXT NOT NULL DEFAULT '', started INTEGER NOT NULL DEFAULT 0,
    consent_at INTEGER, is_bot INTEGER NOT NULL DEFAULT 0,
    present INTEGER NOT NULL DEFAULT -1, status TEXT NOT NULL DEFAULT '',
    blocked INTEGER NOT NULL DEFAULT 0, managed_ban INTEGER NOT NULL DEFAULT 0,
    legacy INTEGER NOT NULL DEFAULT 0, grace_until INTEGER NOT NULL DEFAULT 0, join_pending INTEGER NOT NULL DEFAULT 0,
    retry_at INTEGER NOT NULL DEFAULT 0, flow TEXT NOT NULL DEFAULT '{}');
CREATE TABLE IF NOT EXISTS applications(
    user_id INTEGER PRIMARY KEY REFERENCES users(id), house TEXT NOT NULL, apartment TEXT NOT NULL,
    method TEXT NOT NULL, submitted INTEGER NOT NULL, status TEXT NOT NULL, reviewed_by INTEGER, revision INTEGER NOT NULL DEFAULT 1);
CREATE TABLE IF NOT EXISTS owners(
    user_id INTEGER PRIMARY KEY REFERENCES users(id), house TEXT NOT NULL, apartment TEXT NOT NULL,
    method TEXT NOT NULL, doc_date TEXT, verified_by INTEGER NOT NULL, verified_at INTEGER NOT NULL,
    expires INTEGER NOT NULL, revoked INTEGER NOT NULL DEFAULT 0);
CREATE TABLE IF NOT EXISTS recommendations(
    id INTEGER PRIMARY KEY AUTOINCREMENT, sponsor INTEGER NOT NULL REFERENCES users(id),
    candidate INTEGER REFERENCES users(id), category TEXT NOT NULL, reason TEXT NOT NULL DEFAULT '',
    token_hash TEXT UNIQUE, invite_expires INTEGER NOT NULL, status TEXT NOT NULL,
    accepted INTEGER NOT NULL DEFAULT 0, expires INTEGER NOT NULL DEFAULT 0,
    pending_category TEXT, pending_reason TEXT, pending_revision INTEGER NOT NULL DEFAULT 0, created INTEGER NOT NULL);
CREATE INDEX IF NOT EXISTS rec_sponsor ON recommendations(sponsor, status);
CREATE INDEX IF NOT EXISTS rec_candidate ON recommendations(candidate, status);
CREATE TABLE IF NOT EXISTS admins(user_id INTEGER PRIMARY KEY REFERENCES users(id));
CREATE TABLE IF NOT EXISTS audit(id INTEGER PRIMARY KEY AUTOINCREMENT, at INTEGER NOT NULL,
    actor INTEGER NOT NULL, action TEXT NOT NULL, subject INTEGER, details TEXT NOT NULL DEFAULT '');
CREATE TABLE IF NOT EXISTS notices(key TEXT NOT NULL, user_id INTEGER NOT NULL,
    PRIMARY KEY(key,user_id));
PRAGMA user_version=1;

INSERT INTO settings VALUES ('owner_days','300');
INSERT INTO users(id,name,started,consent_at,present,status) VALUES
 (1,'Собственник',1,1,0,'left'),(2,'Сосед',1,1,1,'member'),(3,'Кандидат',1,1,0,'left');
INSERT INTO owners(user_id,house,apartment,method,verified_by,verified_at,expires)
 VALUES(1,'1','137','personal',99,1,2000000000);
INSERT INTO recommendations(id,sponsor,candidate,category,token_hash,invite_expires,status,accepted,expires,pending_category,created)
 VALUES(1,1,2,'tenant',NULL,2000000000,'active',1,2000000000,'child',1),
 (2,1,NULL,'relative','open_hash',2000000000,'open',0,0,NULL,1),
 (3,1,3,'relative','claimed_hash',2000000000,'claimed',1,0,NULL,1);
INSERT INTO audit(at,actor,action,subject,details) VALUES(1,99,'test',1,'');
)SQL", nullptr, nullptr, nullptr) == SQLITE_OK);
             }
             for (int i = 0; i < 2; ++i)
             {
                 Store s(file, test_time);
                 CHECK(n(s.one("PRAGMA user_version"), "user_version") == 4);
                 CHECK(n(s.one("SELECT COUNT(*) AS cnt FROM neighbor_profiles"), "cnt") == 0);
                 CHECK(s.eligible(1));
                 CHECK(s.eligible(2));
                 CHECK(!s.can_recommend(1));
                 CHECK(text(s.user(1), "name") == "Собственник");
                 CHECK(text(s.user(1), "username").empty());
                 CHECK(text(s.rec(1), "status") == "active");
                 CHECK(text(s.rec(1), "pending_category").empty());
                 CHECK(text(s.rec(2), "status") == "revoked");
                 CHECK(text(s.rec(3), "status") == "revoked");
                 CHECK(text(s.rec(2), "token_hash").empty());
                 CHECK(text(s.rec(3), "token_hash").empty());
                 CHECK(s.setting("owner_days") == "300");
                 CHECK(n(s.one("SELECT COUNT(*) AS cnt FROM audit WHERE action='test'"), "cnt") == 1);
                 CHECK(n(s.one("SELECT COUNT(*) AS cnt FROM message_cleanup"), "cnt") == 0);
                 CHECK(text(s.one("PRAGMA integrity_check"), "integrity_check") == "ok");
             }
         });
    // Рекомендованный пользователь не может опубликовать адрес поручителя от своего имени.
    test("directory_address_does_not_disclose_sponsor",
         []
         {
             Registry x;
             x.recommend(2);
             x.s.accept_profile(2);
             CHECK(!exists(x.s.profile_address(2)));
             rejected([&] { x.s.share_profile_field(2, "address", true, "1", "137"); });
             CHECK(!exists(x.s.directory_card(2)));
             x.s.set_profile_field(2, "name", "Тестовый сосед");
             x.s.share_profile_field(2, "name", true);
             CHECK(text(x.s.directory_card(2), "house").empty());
         });
    // Воспроизводим схему 2 удалением только объектов схемы 3; сохраняем реальные записи прежнего реестра.
    test("migration_v2_preserves_existing_registry",
         []
         {
             auto dir = std::filesystem::temp_directory_path() / ("jk_migrate2_" + random_hex(6));
             std::filesystem::create_directories(dir);
             struct Clean
             {
                 std::filesystem::path p;
                 ~Clean() { std::error_code ec; std::filesystem::remove_all(p, ec); }
             } clean{dir};
             const auto file = dir / "registry.sqlite3";
             const auto t = test_time();
             Id rid = 0;
             {
                 Store s(file, [=] { return t; });
                 s.bind(-100123, 99, 90);
                 for (Id id : {1, 2})
                 {
                     s.observe(O{{"id", id}, {"first_name", "Тест"}}, true);
                     s.consent(id);
                     s.membership(id, true, "member");
                 }
                 s.verify(99, 1, "1", "137", "personal");
                 auto invite = s.new_invite(1, "tenant");
                 rid = invite.first;
                 CHECK(s.claim(2, invite.second) == rid);
                 s.accept(2, rid);
                 s.confirm(1, rid);
                 s.execute("DROP TABLE apartment_owner_limits");
                 s.execute("DROP VIEW neighbor_directory");
                 s.execute("DROP TABLE neighbor_profiles");
                 s.execute("PRAGMA user_version=2");
             }
             {
                 Store s(file, [=] { return t; });
                 CHECK(n(s.one("PRAGMA user_version"), "user_version") == 4);
                 CHECK(s.eligible(1) && s.eligible(2));
                 CHECK(text(s.rec(rid), "status") == "active");
                 CHECK(n(s.one("SELECT COUNT(*) AS cnt FROM neighbor_profiles"), "cnt") == 0);
                 CHECK(text(s.one("PRAGMA integrity_check"), "integrity_check") == "ok");
                 CHECK(s.all("PRAGMA foreign_key_check").empty());
             }
         });
    // Справочник не выводит номера из количества и запрещает частично заполненный корпус.
    test("apartment_catalog_config", []
    {
        const auto dir = std::filesystem::temp_directory_path() / ("jk_catalog_" + random_hex(6));
        std::filesystem::create_directories(dir);
        struct Clean { std::filesystem::path p; ~Clean() { std::error_code ec; std::filesystem::remove_all(p, ec); } } clean{dir};
        const auto path = dir / "config.json";
        auto load = [&](J catalog, J count)
        {
            std::ofstream file(path, std::ios::binary);
            file << json::serialize(O{{"group_id", 0}, {"owner_id", 0}, {"houses", O{{"1", "Корпус 1"}}},
                                      {"apartments", catalog}, {"apartment_counts", count}});
            file.close();
            return load_config(path);
        };
        const O counts{{"1", 3}};
        auto draft = load(O{{"1", O{{"1", A{}}, {"2", A{}}}}}, counts);
        CHECK(!draft.has_apartments("1"));
        CHECK(draft.checked_apartment("1", "123") == "123");
        rejected([&] { draft.checked_apartment("1", "0"); });
        auto cfg = load(O{{"1", O{{"1", A{2, 10}}, {"2", A{137}}}}}, counts);
        CHECK(cfg.has_apartments("1"));
        CHECK(cfg.apartment_floor("1", "137") == 2);
        CHECK(cfg.checked_apartment("1", "002") == "2");
        rejected([&] { cfg.checked_apartment("1", "3"); });
        rejected([&] { cfg.checked_apartment("2", "2"); });
        rejected([&] { load(O{{"1", O{{"1", A{2, 10}}}}}, counts); });
        rejected([&] { load(O{{"1", O{{"1", A{2, 10}}, {"2", A{2}}}}}, counts); });
        rejected([&] { load(O{{"1", O{{"1", A{0, 2, 10}}}}}, counts); });
        rejected([&] { load(O{{"2", O{{"1", A{2, 10, 137}}}}}, counts); });
    });
    // Лимит относится к собственникам квартиры, а не к аккаунтам в группе или рекомендациям.
    test("apartment_owner_limit_transaction", []
    {
        Registry x;
        x.s.set_apartment_owner_limit(99, "1", "137", 2);
        x.reg(2);
        x.s.verify(99, 2, "1", "137", "personal", "", true);
        CHECK(x.s.apartment_owner_count("1", "137") == 2);
        x.s.verify(99, 2, "1", "137", "personal", "", true); // Повторная проверка того же человека.
        x.s.membership(2, false, "left");
        x.s.execute("UPDATE owners SET expires=? WHERE user_id=2", {x.t-1});
        rejected([&] { x.s.verify(99, 3, "1", "137", "personal", "", true); });
        CHECK(!exists(x.s.owner(3)));
        rejected([&] { x.s.set_apartment_owner_limit(99, "1", "137", 1); });
        CHECK(x.s.apartment_owner_limit("1", "137") == 2);
        x.s.revoke_owner(99, 2);
        x.s.verify(99, 3, "1", "137", "personal", "", true);
        CHECK(x.s.eligible(3));
        rejected([&] { x.s.verify(99, 4, "1", "2", "personal", "", true); });
        CHECK(!exists(x.s.owner(4)));
        x.s.verify(99, 4, "1", "2", "personal"); // Прежний режим без каталога.
        CHECK(x.s.eligible(4));
        x.s.execute("UPDATE owners SET apartment='00137' WHERE user_id=1");
        CHECK(x.s.apartment_owner_count("1", "137") == 2);
    });
    test("owner_limit_in_verification_and_catalog", []
    {
        Scenario x(false, true);
        x.msg(10, "/verify 40 1 3 personal");
        CHECK(!exists(x.s.owner(40)));
        x.msg(10, "/verify 40 1 2 personal");
        CHECK(!exists(x.api.find_button(10, "Подтверждаю собственника")));
        x.cb(10, "verifyok:" + text(x.s.flow(10), "nonce"));
        CHECK(!exists(x.s.owner(40)));
        x.press(10, "Указать число собственников");
        x.msg(10, "0");
        CHECK(x.s.apartment_owner_limit("1", "2") == 0);
        x.msg(10, "1");
        CHECK(x.s.apartment_owner_limit("1", "2") == 1);
        CHECK(!exists(x.s.owner(40)));
        x.press(10, "Подтверждаю собственника");
        CHECK(x.s.eligible(40));
        x.msg(10, "/verify 50 1 2 personal");
        CHECK(!exists(x.api.find_button(10, "Подтверждаю собственника")));
        x.press(10, "Изменить число собственников");
        x.msg(10, "2");
        x.press(10, "Подтверждаю собственника");
        CHECK(x.s.eligible(50));
        x.msg(40, "/ownerlimit 1 2 3");
        CHECK(x.s.apartment_owner_limit("1", "2") == 2);
        x.msg(20, "/start");
        x.press(20, "Я собственник, пройти проверку");
        x.press(20, "Дом 1");
        x.msg(20, "0");
        CHECK(text(x.s.flow(20), "step") == "apartment");
        x.msg(20, "999");
        CHECK(text(x.s.flow(20), "step") == "apartment");
        x.msg(20, "010");
        CHECK(text(x.s.flow(20), "apartment") == "10");
    });
    // Адрес в списке только собственный; неоткрытый адрес не участвует даже в сортировке.
    test("directory_all_pages_and_self_card", []
    {
        Scenario x(true);
        x.s.verify(10, 40, "1", "2", "personal");
        x.s.accept_profile(40);
        x.s.set_profile_field(40, "name", "Моя карточка");
        x.s.share_profile_field(40, "name", true);
        x.s.share_profile_field(40, "address", true, "1", "2");
        for (Id id=60; id<72; ++id)
        {
            const auto a = std::to_string(id-50);
            x.s.verify(10, id, "1", a, "personal");
            x.s.accept_profile(id);
            x.s.set_profile_field(id, "name", "Сосед " + std::to_string(id));
            x.s.share_profile_field(id, "name", true);
            if (id != 60) x.s.share_profile_field(id, "address", true, "1", a);
        }
        const auto first = x.s.directory_page("", "", "", 0);
        CHECK(n(first.front(), "user_id") == 40);
        CHECK(n(first[1], "user_id") == 61);
        CHECK(first.size() == 11);
        const auto second = x.s.directory_page("", "", "", 1);
        CHECK(n(second.back(), "user_id") == 60);
        CHECK(text(second.back(), "house").empty());
        CHECK(!exists(get(second.back(), "phone")));
        x.msg(40, "/directory");
        x.press(40, "Все жители");
        x.press(40, "Моя карточка — Дом 1, кв. 2 (Вы)");
        CHECK(text(x.api.last_message(40), "text").starts_with("Ваша контактная карточка"));
        CHECK(!exists(x.api.find_button(40, "Открыть профиль Telegram")));
        x.press(40, "Назад");
        x.press(40, "Следующая страница");
        CHECK(n(x.s.flow(40), "page") == 1);
        x.press(40, "Сосед 60");
        CHECK(exists(x.api.find_button(40, "Открыть профиль Telegram")));
        x.press(40, "Назад");
        CHECK(n(x.s.flow(40), "page") == 1);
        // Потеря собственности исключает адрес немедленно, даже до очередного обслуживания.
        x.s.revoke_owner(10, 61);
        CHECK(text(x.s.directory_card(61), "house").empty());
        CHECK(!x.s.clear_stale_profile_addresses().empty());
        CHECK(!exists(get(x.s.profile(61), "share_address_at")));
        x.event(40, "left");
        CHECK(!n(x.s.user(40), "screen_message"));
    });
    test("admin_all_residents_and_coverage", []
    {
        Scenario x(false, true);
        x.s.verify(10, 40, "1", "2", "personal");
        x.s.verify(10, 50, "1", "10", "personal");
        x.s.verify(10, 60, "1", "2", "personal");
        x.s.membership(60, false, "left");
        auto [rid, token] = x.s.new_invite(40, "relative");
        x.s.claim(20, token);
        x.s.accept(20, rid);
        x.s.confirm(40, rid);
        x.msg(10, "/status");
        const auto status = text(x.api.last_message(10), "text");
        CHECK(status.find("Собственники: 2") != status.npos);
        CHECK(status.find("Допущены по рекомендации: 1") != status.npos);
        CHECK(status.find("Не верифицированы: 1") != status.npos);
        CHECK(status.find("Боты: 1") != status.npos);
        CHECK(status.find("Собственники вне группы: 1") != status.npos);
        CHECK(status.find("2 из 3 (66,7%)") != status.npos);
        x.press(10, "Все жители");
        auto rows = arr(get(get(x.api.last_message(10), "reply_markup"), "inline_keyboard"));
        CHECK(text(arr(rows[0])[0], "callback_data") == "resident:40");
        CHECK(text(arr(rows[1])[0], "callback_data") == "resident:60");
        CHECK(text(arr(rows[2])[0], "callback_data") == "resident:50");
        x.cb(10, "resident:40");
        CHECK(text(x.api.last_message(10), "text").find("Этаж: 1") != std::string::npos);
        x.press(10, "Назад");
        CHECK(text(x.api.last_message(10), "text").starts_with("Все жители"));
        x.msg(40, "/start");
        x.cb(40, "residents:0");
        CHECK(text(x.api.last_message(40), "text").find("Недостаточно полномочий") != std::string::npos);
    });
    // Возврат из административной карточки восстанавливает страницу; листание не засоряет стек навигации.
    test("admin_residents_pagination", []
    {
        Scenario x;
        for (Id id = 60; id < 73; ++id)
            x.s.verify(10, id, "1", std::to_string(id - 59), "personal");
        x.msg(10, "/status");
        x.press(10, "Все жители");
        x.press(10, "Следующая страница");
        CHECK(text(x.api.last_message(10), "text").find("Страница 2 из 2") != std::string::npos);
        x.cb(10, "resident:70");
        x.press(10, "Назад");
        CHECK(text(x.api.last_message(10), "text").find("Страница 2 из 2") != std::string::npos);
        x.press(10, "Назад");
        CHECK(text(x.api.last_message(10), "text").starts_with("Состояние группы"));
    });
    // Отсутствие поля и явное false не разрешают экспериментальный метод; тип проверяется строго.
    test("widgets_config_opt_in", []
    {
        const auto dir = std::filesystem::temp_directory_path() / ("jk_widgets_" + random_hex(6));
        std::filesystem::create_directories(dir);
        struct Clean { std::filesystem::path p; ~Clean() { std::error_code ec; std::filesystem::remove_all(p, ec); } } clean{dir};
        const auto path = dir / "config.json";
        O cfg{{"group_id", 0}, {"owner_id", 0}, {"houses", O{{"1", "Корпус 1"}}}};
        const auto load = [&]
        {
            std::ofstream file(path, std::ios::binary);
            file << json::serialize(cfg);
            file.close();
            return load_config(path);
        };
        CHECK(!Config{}.widgets_enabled);
        CHECK(!load().widgets_enabled);
        cfg["widgets_enabled"] = false;
        CHECK(!load().widgets_enabled);
        cfg["widgets_enabled"] = true;
        CHECK(load().widgets_enabled);
        for (const J& value : {J("true"), J(1), J(nullptr), J(O{}), J(A{})})
        {
            cfg["widgets_enabled"] = value;
            rejected([&] { load(); });
        }
    });
    // Текст по умолчанию: реальный отказ метода не может повлиять на доставку статистики.
    test("status_text_default_and_entities", []
    {
        Scenario x;
        Config cfg = test_config();
        cfg.houses = {{"1", "Корпус 1"}, {"2", "Корпус 2 🏠"}};
        cfg.apartment_counts = {{"1", 55}, {"2", 50}};
        x.s.verify(10, 40, "1", "1", "personal");
        x.s.verify(10, 60, "2", "1", "personal");
        x.api.widget_error = 400;
        Bot bot(cfg, x.api, x.s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}});
        bot.dispatch(O{{"message", O{{"message_id", x.api.next_message++},
            {"chat", O{{"id", 10}, {"type", "private"}}}, {"from", x.api.account(10)}, {"text", "/status"}}}});
        const auto message = x.api.last_message(10);
        const auto body = text(message, "text");
        CHECK(x.api.count("sendWidget", 10) == 0);
        CHECK(!exists(get(message, "widget")));
        CHECK(body.find("2 из 105 (1,9%) — предварительно") != body.npos);
        CHECK(body.find("Корпус 1: 1 из 55 (1,8%)") != body.npos);
        CHECK(body.find("Корпус 2 🏠: 1 из 50 (2,0%)") != body.npos);
        const auto entities = arr(get(message, "entities"));
        const std::vector<std::string> expected{"Состояние группы", "Участники группы (по реестру)",
            "Охват квартир (действующие собственники, включая вне группы)", "2 из 105 (1,9%)",
            "1,8%", "2,0%", "Состояние контроля доступа"};
        CHECK(entities.size() == expected.size());
        std::size_t cursor = 0;
        for (std::size_t i = 0; i < expected.size(); ++i)
        {
            const auto at = body.find(expected[i], cursor);
            CHECK(at != body.npos);
            const auto prefix = body.substr(0, at);
            // Кириллица занимает одну кодовую единицу UTF-16, тестовый эмодзи — две.
            const auto offset = utf8_length(prefix) + (prefix.find("🏠") != prefix.npos ? 1 : 0);
            CHECK(text(entities[i], "type") == "bold");
            CHECK(n(entities[i], "offset") == Id(offset));
            CHECK(n(entities[i], "length") == Id(utf8_length(expected[i])));
            cursor = at + expected[i].size();
        }
        CHECK(exists(x.api.find_button(10, "Все жители")));
    });
    // Не выводим проценты для неизвестного количества и при превышении справочного числа.
    test("status_text_unknown_and_inconsistent_coverage", []
    {
        Scenario x;
        Config cfg = test_config();
        cfg.houses = {{"1", "Корпус 1"}, {"2", "Корпус 2"}, {"3", "Корпус 3"}};
        cfg.apartment_counts = {{"1", 1}, {"2", 50}};
        x.s.verify(10, 40, "1", "1", "personal");
        x.s.verify(10, 50, "1", "2", "personal");
        x.s.verify(10, 60, "2", "1", "personal");
        const auto status = [&]
        {
            Bot bot(cfg, x.api, x.s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}});
            bot.dispatch(O{{"message", O{{"message_id", x.api.next_message++},
                {"chat", O{{"id", 10}, {"type", "private"}}}, {"from", x.api.account(10)}, {"text", "/status"}}}});
            return text(x.api.last_message(10), "text");
        };
        auto body = status();
        CHECK(body.find("3 из неизвестно — предварительно") != body.npos);
        CHECK(body.find("Корпус 1: 2 из 1 (перечень не заполнен)") != body.npos);
        CHECK(body.find("Корпус 2: 1 из 50 (2,0%)") != body.npos);
        CHECK(body.find("Корпус 3: 0 из неизвестно (перечень не заполнен)") != body.npos);
        CHECK(body.find("Число учтённых адресов превышает справочное количество. Требуется сверка.") != body.npos);
        CHECK(body.find("Квартир без подтверждённых собственников") == body.npos);
        cfg.apartment_counts["3"] = 55;
        body = status();
        CHECK(body.find("3 из 106 — предварительно") != body.npos);
        CHECK(body.find("Корпус 3: 0 из 55 (0,0%)") != body.npos);
        CHECK(body.find("Квартир без подтверждённых собственников") == body.npos);
        CHECK(x.api.count("sendWidget", 10) == 0);
    });
    // График и резервная подпись вычисляются из одного снимка. Переходы из медиа
    // используют обычные кнопки и не пытаются редактировать виджет как текст.
    test("status_widget_navigation_and_caption", []
    {
        Scenario x(false, true, true);
        x.s.verify(10, 40, "1", "2", "personal");
        x.msg(10, "/start");
        x.press(10, "Администрирование");
        x.press(10, "Состояние");
        auto message = x.api.last_message(10);
        CHECK(exists(get(message, "widget")));
        CHECK(text(message, "text").empty());
        CHECK(text(message, "caption").find("1 из 3 (33,3%)") != std::string::npos);
        CHECK(text(message, "caption").find("□") == std::string::npos);
        CHECK(!arr(get(message, "caption_entities")).empty());
        auto call = std::find_if(x.api.calls.rbegin(), x.api.calls.rend(), [](const auto& c) { return c.first == "sendWidget"; });
        CHECK(call != x.api.calls.rend());
        const auto html = text(call->second, "html");
        CHECK(html.find("width:33.333%") != std::string::npos);
        CHECK(html.find("<script") == std::string::npos);
        CHECK(x.api.messages[10].size() == 1);
        auto old = n(message, "message_id");
        auto edited = x.api.count("editMessageText", 10);
        x.press(10, "Назад");
        CHECK(text(x.api.last_message(10), "text").starts_with("Администрирование"));
        CHECK(x.api.count("editMessageText", 10) == edited);
        CHECK(!x.api.messages[10].contains(old));
        x.press(10, "Состояние");
        x.press(10, "Все жители");
        CHECK(text(x.api.last_message(10), "text").starts_with("Все жители"));
        x.press(10, "Назад");
        CHECK(exists(get(x.api.last_message(10), "widget")));
        x.press(10, "Главное меню");
        CHECK(x.api.messages[10].size() == 1);
        CHECK(!exists(get(x.api.last_message(10), "widget")));
    });
    // Пять корпусов текущего ЖК: неполный адресный перечень не мешает графику.
    // В имени корпуса проверяем экранирование HTML; при слишком длинной подписи — полный текст.
    test("status_widget_five_houses_and_caption_limit", []
    {
        Config cfg = test_config(false, false, true);
        cfg.houses = {{"1", "Корпус 1"}, {"2", "Корпус 2"}, {"3", "Корпус 3"},
                      {"4", "Корпус 4"}, {"5", "Корпус 5"}};
        cfg.apartment_counts = {{"1", 55}, {"2", 50}, {"3", 55}, {"4", 51}, {"5", 51}};
        Scenario x;
        x.s.verify(10, 10, "5", "1", "personal");
        x.s.verify(10, 60, "3", "123", "personal");
        const auto status = [&](const Config& config)
        {
            Bot bot(config, x.api, x.s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}});
            bot.dispatch(O{{"message", O{{"message_id", x.api.next_message++},
                {"chat", O{{"id", 10}, {"type", "private"}}}, {"from", x.api.account(10)}, {"text", "/status"}}}});
        };
        status(cfg);
        auto message = x.api.last_message(10);
        CHECK(exists(get(message, "widget")));
        const auto caption = text(message, "caption");
        CHECK(caption.find("2 из 262 (0,8%) — предварительно") != std::string::npos);
        CHECK(caption.find("Корпус 5: 1 из 51") != std::string::npos);
        auto last_html = [&]
        {
            auto it = std::find_if(x.api.calls.rbegin(), x.api.calls.rend(), [](const auto& c) { return c.first == "sendWidget"; });
            CHECK(it != x.api.calls.rend());
            return text(it->second, "html");
        };
        auto html = last_html();
        CHECK(html.size() <= 32768);
        CHECK(html.find("width:0.763%") != std::string::npos);
        CHECK(html.find("width:1.818%") != std::string::npos);
        CHECK(html.find("width:1.960%") != std::string::npos);
        cfg.houses["1"] = "Корпус <1> & другие";
        status(cfg);
        CHECK(last_html().find("Корпус &lt;1&gt; &amp; другие") != std::string::npos);
        const auto sent = x.api.count("sendWidget", 10);
        for (auto& h : cfg.houses) h.value() = std::string(50, 'X');
        cfg.houses["6"] = std::string(50, 'X');
        cfg.apartment_counts["6"] = 50;
        status(cfg);
        message = x.api.last_message(10);
        CHECK(!exists(get(message, "widget")));
        CHECK(text(message, "text").find("Состояние контроля доступа") != std::string::npos);
        CHECK(x.api.count("sendWidget", 10) == sent);
    });
    // При окончательном отказе метода остаётся полный текст и рабочая навигация.
    test("status_widget_definitive_fallback", []
    {
        Scenario x(false, true, true);
        for (int code : {400, 404})
        {
            x.api.widget_error = code;
            x.msg(10, "/status");
            const auto message = x.api.last_message(10);
            CHECK(!exists(get(message, "widget")));
            CHECK(text(message, "text").find("0 из 3 (0,0%)") != std::string::npos);
            CHECK(!arr(get(message, "entities")).empty());
            CHECK(text(message, "text").find("□") == std::string::npos);
            CHECK(x.api.messages[10].size() == 1);
            x.press(10, "Главное меню");
        }
        CHECK(x.api.count("sendWidget", 10) == 2);
    });
    // Ограничение частоты и неопределённый сетевой отказ не приводят к повторной доставке статистики.
    test("status_widget_no_fallback_after_uncertain_error", []
    {
        Scenario x(false, true, true);
        x.msg(10, "/start");
        const auto previous = n(x.s.user(10), "screen_message");
        const auto sent = x.api.count("sendMessage", 10);
        x.api.widget_error = 429;
        x.msg(10, "/status");
        CHECK(x.api.count("sendMessage", 10) == sent);
        CHECK(n(x.s.user(10), "screen_message") == previous);
        x.api.widget_error = 500;
        x.msg(10, "/status");
        CHECK(!exists(get(x.api.last_message(10), "widget")));
        CHECK(text(x.api.last_message(10), "text").find("Ошибка связи") != std::string::npos);
        CHECK(std::none_of(x.api.calls.begin(), x.api.calls.end(), [](const auto& c)
        {
            return c.first == "sendMessage" && text(c.second, "text").starts_with("Состояние группы");
        }));
    });
    // После перезапуска виджет по-прежнему принадлежит существующей очереди очистки.
    test("status_widget_restart_cleanup", []
    {
        Scenario x(false, true, true);
        x.msg(10, "/status");
        const auto message = x.api.last_message(10);
        const auto previous = n(message, "message_id");
        const auto edited = x.api.count("editMessageText", 10);
        // После выключения виджетов ранее доставленный виджет также должен удаляться.
        Bot restarted(test_config(false, true), x.api, x.s,
                      O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}});
        restarted.dispatch(O{{"callback_query", O{{"id", "q"}, {"from", x.api.account(10)},
                            {"message", message}, {"data", "menu"}}}});
        CHECK(!x.api.messages[10].contains(previous));
        CHECK(x.api.messages[10].size() == 1);
        CHECK(x.api.count("editMessageText", 10) == edited);
    });
    test("migration_v3_preserves_profile_and_owner", []
    {
        const auto dir = std::filesystem::temp_directory_path() / ("jk_migrate3_" + random_hex(6));
        std::filesystem::create_directories(dir);
        struct Clean { std::filesystem::path p; ~Clean() { std::error_code ec; std::filesystem::remove_all(p, ec); } } clean{dir};
        const auto path = dir / "registry.sqlite3";
        const auto t = test_time();
        {
            Store s(path, [=] { return t; });
            s.verify(99, 1, "1", "137", "personal");
            s.accept_profile(1);
            s.set_profile_field(1, "name", "Тестов Иван");
            s.share_profile_field(1, "name", true);
            s.execute("DROP TABLE apartment_owner_limits");
            s.execute("PRAGMA user_version=3");
        }
        {
            Store s(path, [=] { return t; });
            CHECK(n(s.one("PRAGMA user_version"), "user_version") == 4);
            CHECK(s.eligible(1));
            CHECK(text(s.directory_card(1), "name") == "Тестов Иван");
            CHECK(s.apartment_owner_limit("1", "137") == 0);
            CHECK(s.all("PRAGMA foreign_key_check").empty());
            CHECK(text(s.one("PRAGMA integrity_check"), "integrity_check") == "ok");
        }
    });
    std::cout << "Passed: " << passed << ", failed: " << failed << '\n';
    return failed ? 1 : 0;
}
