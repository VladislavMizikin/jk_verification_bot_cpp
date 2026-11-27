// Автономные испытания. Реальная сеть и документы пользователей не используются.
#include "bot.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <vector>
using namespace jk;
namespace
{
void check(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}
#define CHECK(x) check(bool(x), #x)
template <class F> void rejected(F f)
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
Id test_time()
{
    using namespace std::chrono;
    return duration_cast<seconds>((sys_days{year{2026} / 11 / 27} + hours{12}).time_since_epoch()).count();
}
struct Registry
{
    Id t = test_time();
    Store s{":memory:", [this] { return t; }};
    Registry()
    {
        s.bind(-100123, 99, 90);
        s.set("primary_end", t);
        reg(1);
        s.verify(99, 1, "1", "137", "personal");
    }
    void reg(Id id)
    {
        s.observe(O{{"id", id}, {"first_name", "Тест"}}, true);
        s.consent(id);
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
struct FakeApi : Api
{
    std::map<Id, std::string> members{
        {10, "creator"}, {20, "administrator"}, {30, "administrator"}, {40, "member"}, {50, "member"}};
    std::vector<std::pair<std::string, J>> calls;
    std::set<Id> pending;
    std::string fail;
    // Храним реальные для имитации идентификаторы и содержимое сообщений по чатам.
    Id next_message = 1;
    std::map<Id, std::map<Id, J>> messages;
    std::map<Id, Id> latest;
    bool edit_denied = false;
    bool allow_invites = false;
    bool bot_rights = true;
    J call(std::string_view m, O args = {}) override
    {
        calls.emplace_back(std::string(m), args);
        auto id = n(J(args), "user_id");
        if (m == fail)
            throw ApiError(std::string(m), 500, 500, 0);
        if (m == "getChat")
            return O{{"id", -100123},
                     {"type", "supergroup"},
                     {"permissions", O{{"can_invite_users", allow_invites}}}};
        if (m == "getChatMember")
        {
            auto it = members.find(id);
            return O{{"status", it == members.end() ? "left" : it->second},
                     {"user", O{{"id", id},
                                {"first_name", "Тест"},
                                {"username", id == 10 ? "owner_test" : ""},
                                {"is_bot", id == 30}}},
                     {"can_restrict_members", bot_rights},
                     {"can_invite_users", bot_rights}};
        }
        if (m == "getChatMemberCount")
        {
            Id count = 0;
            for (const auto& [_, status] : members)
                count += status == "member" || status == "administrator" || status == "creator";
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
                throw ApiError(std::string(m), 400, 400, 0);
            members[id] = "member";
            return true;
        }
        if (m == "declineChatJoinRequest")
        {
            pending.erase(id);
            return true;
        }
        if (m == "createChatInviteLink")
            return O{{"invite_link", "https://t.me/+test"}};
        if (m == "sendMessage" || m == "editMessageText")
        {
            auto chat = n(args, "chat_id");
            auto mid = m == "sendMessage" ? next_message++ : n(args, "message_id");
            if (m == "editMessageText" && (edit_denied || !messages[chat].contains(mid)))
                throw ApiError(std::string(m), 400, 400, 0);
            O msg{{"message_id", mid}, {"date", test_time()},
                  {"chat", O{{"id", chat}, {"type", chat > 0 ? "private" : "supergroup"}}},
                  {"from", O{{"id", 30}, {"is_bot", true}}}, {"text", text(args, "text")}};
            if (args.contains("reply_markup"))
                msg["reply_markup"] = args.at("reply_markup");
            messages[chat][mid] = msg;
            latest[chat] = mid;
            return msg;
        }
        if (m == "answerCallbackQuery" || m == "revokeChatInviteLink")
            return true;
        throw std::runtime_error("Неожиданный метод имитации: " + std::string(m));
    }
    bool called(std::string_view m, Id id = 0)
    {
        for (auto& [method, params] : calls)
            if (method == m && (!id || n(params, "user_id") == id))
                return true;
        return false;
    }
    J last_message(Id uid)
    {
        auto it = latest.find(uid);
        if (it == latest.end() || !messages[uid].contains(it->second))
            return O{{"chat", O{{"id", uid}, {"type", "private"}}}};
        return messages[uid].at(it->second);
    }
    J find_button(Id uid, std::string_view title)
    {
        auto msg = last_message(uid);
        for (const auto& r : arr(get(get(msg, "reply_markup"), "inline_keyboard")))
            for (const auto& btn : arr(r))
                if (text(btn, "text") == title)
                    return btn;
        return {};
    }
    std::string last_button(Id uid, std::string_view title)
    {
        auto data = text(find_button(uid, title), "callback_data");
        if (data.empty() || data.size() > 64)
            throw std::runtime_error("Кнопка отсутствует в последнем сообщении либо некорректна.");
        return data;
    }
    std::size_t count(std::string_view method, Id chat)
    {
        return std::count_if(calls.begin(), calls.end(), [&](const auto& entry)
        {
            return entry.first == method && n(entry.second, "chat_id") == chat;
        });
    }
    std::string extract(std::string_view prefix)
    {
        for (auto it = calls.rbegin(); it != calls.rend(); ++it)
        {
            if (it->first != "sendMessage" && it->first != "editMessageText")
                continue;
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
Config test_config()
{
    Config c;
    c.group = -100123;
    c.owner = 10;
    c.houses = {{"1", "Дом 1"}};
    return c;
}
struct Scenario
{
    Id t = test_time();
    Store s{":memory:", [this] { return t; }};
    FakeApi api;
    Bot bot{test_config(), api, s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}}};
    Scenario()
    {
        bot.validate_group();
        bot.import_ids("10\n20\n30\n40\n50\n");
        s.set("primary_end", t - 1);
        s.set("join_link", "https://t.me/+test");
        for (Id id : {10, 20})
            s.consent(id);
    }
    void msg(Id id, std::string_view value, Id chat = 0)
    {
        bot.dispatch(
            O{{"message", O{{"chat", O{{"type", chat ? "supergroup" : "private"}, {"id", chat ? chat : id}}},
                            {"from", O{{"id", id}, {"first_name", "Тест"}}},
                            {"text", value}}}});
    }
    void cb(Id id, std::string_view data, Id message_id = 0)
    {
        auto msg = message_id ? api.messages.at(id).at(message_id) : api.last_message(id);
        bot.dispatch(O{{"callback_query", O{{"id", "q"},
                                            {"from", O{{"id", id}, {"first_name", "Тест"}}},
                                            {"message", msg}, {"data", data}}}});
    }
    void press(Id id, std::string_view title)
    {
        cb(id, api.last_button(id, title));
    }
    void join(Id id, Id chat = -100123)
    {
        api.pending.insert(id);
        bot.dispatch(O{
            {"chat_join_request", O{{"chat", O{{"id", chat}}}, {"from", O{{"id", id}, {"is_bot", false}}}}}});
    }
    void event(Id id, std::string_view status, Id actor = 10)
    {
        api.members[id] = std::string(status);
        bot.dispatch(O{
            {"chat_member",
             O{{"chat", O{{"id", -100123}}},
               {"date", t},
               {"from", O{{"id", actor}}},
               {"new_chat_member", O{{"status", status}, {"user", O{{"id", id}, {"is_bot", id == 30}}}}}}}});
    }
    void verify(Id id)
    {
        msg(10, "/verify " + std::to_string(id) + " 1 137 personal");
        cb(10, "verifyok:" + text(s.flow(10), "nonce"));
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
    test("four_slots_including_open_invites",
         []
         {
             Registry r;
             for (int i = 0; i < 4; ++i)
                 r.s.new_invite(1, "spouse");
             rejected([&] { r.s.new_invite(1, "tenant"); });
             CHECK(r.s.occupied(1) == 4);
             r.t += 72 * 3600;
             r.s.expire();
             CHECK(r.s.occupied(1) == 0);
         });
    test("mandatory_category_reason",
         []
         {
             Registry r;
             rejected([&] { r.s.new_invite(1, ""); });
             rejected([&] { r.s.new_invite(1, "other", ""); });
             rejected([&] { r.s.new_invite(1, "other", std::string(161, 'a')); });
             auto [id, _] = r.s.new_invite(1, "other", "Проживает в квартире");
             CHECK(text(r.s.rec(id), "reason") == "Проживает в квартире");
         });
    test("double_confirmation_single_use",
         []
         {
             Registry r;
             r.reg(2);
             r.reg(3);
             auto [id, token] = r.s.new_invite(1, "child");
             r.s.claim(2, token);
             rejected([&] { r.s.claim(3, token); });
             rejected([&] { r.s.confirm(1, id); });
             rejected([&] { r.s.accept(3, id); });
             r.s.accept(2, id);
             CHECK(!r.s.eligible(2));
             rejected([&] { r.s.confirm(3, id); });
             r.s.confirm(1, id);
             CHECK(r.s.eligible(2));
             CHECK(n(r.s.rec(id), "sponsor") == 1);
             rejected([&] { r.s.claim(3, token); });
             rejected([&] { r.s.new_invite(2, "relative"); });
         });
    test("no_self_recommendation",
         []
         {
             Registry r;
             auto [id, token] = r.s.new_invite(1, "relative");
             rejected([&] { r.s.claim(1, token); });
         });
    test("candidate_consent",
         []
         {
             Registry r;
             r.s.ensure(2);
             auto [id, token] = r.s.new_invite(1, "relative");
             rejected([&] { r.s.claim(2, token); });
         });
    test("duplicate_recommendation",
         []
         {
             Registry r;
             r.recommend();
             auto [id, token] = r.s.new_invite(1, "relative");
             rejected([&] { r.s.claim(2, token); });
         });
    test("revoke_releases_slot",
         []
         {
             Registry r;
             auto id = r.recommend();
             r.s.revoke_rec(1, id);
             CHECK(!r.s.eligible(2));
             CHECK(r.s.occupied(1) == 0);
         });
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
    test("renewal_window",
         []
         {
             Registry r;
             auto id = r.recommend();
             rejected([&] { r.s.renew_rec(1, id); });
             rejected([&] { r.s.renew_owner(1); });
             r.t += 151 * DAY;
             r.s.renew_rec(1, id);
             CHECK(n(r.s.rec(id), "expires") == r.t + 180 * DAY);
             r.t += 185 * DAY;
             r.s.renew_owner(1);
             CHECK(n(r.s.owner(1), "expires") == r.t + 365 * DAY);
         });
    test("category_revision",
         []
         {
             Registry r;
             auto id = r.recommend(2, 1, "relative");
             r.s.change_rec(1, id, "tenant");
             auto rev = n(r.s.rec(id), "pending_revision");
             r.s.change_rec(1, id, "other", "Проживает временно");
             rejected([&] { r.s.decide_change(2, id, rev, true); });
             rejected([&] { r.s.decide_change(1, id, rev + 1, true); });
             r.s.decide_change(2, id, rev + 1, true);
             CHECK(text(r.s.rec(id), "category") == "other");
             CHECK(n(r.s.rec(id), "expires") == r.t + 90 * DAY);
             CHECK(r.s.eligible(2));
         });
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
    test("bot_cannot_be_verified",
         []
         {
             Registry r;
             r.s.observe(O{{"id", 4}, {"is_bot", true}});
             rejected([&] { r.s.verify(99, 4, "1", "1", "personal"); });
         });
    test("online_calendar_months",
         []
         {
             Registry r;
             CHECK(document_date("2026-08-27", r.t) == "2026-08-27");
             for (auto d : {"2026-08-26", "2026-11-28", "bad", "2026-11-31"})
                 rejected([&] { r.s.verify(99, 2, "1", "137", "online", d); });
             r.s.verify(99, 2, "1", "137", "online", "2026-08-27");
             CHECK(text(r.s.owner(2), "doc_date") == "2026-08-27");
         });
    test("calendar_month_end",
         []
         {
             using namespace std::chrono;
             auto t = duration_cast<seconds>((sys_days{year{2026} / 5 / 31} + hours{12}).time_since_epoch())
                          .count();
             CHECK(document_date("2026-02-28", t) == "2026-02-28");
             rejected([&] { document_date("2026-02-27", t); });
         });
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
                 rejected([&] { s.bind(-101, 1, 2); });
                 rejected([&] { s.bind(-100, 1, 4); });
             }
             {
                 Store s(dir / "backup.sqlite3");
                 CHECK(s.eligible(3));
             }
         });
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
    test("manual_before_start",
         []
         {
             Scenario x;
             x.verify(40);
             CHECK(x.s.eligible(40));
             CHECK(n(x.s.owner(40), "verified_by") == 10);
             CHECK(!b(x.s.user(40), "started"));
         });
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
    test("wrong_group_ignored",
         []
         {
             Scenario x;
             x.join(70, -100999);
             CHECK(!x.api.called("declineChatJoinRequest"));
         });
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
    test("managed_ban_only",
         []
         {
             Scenario x;
             x.verify(50);
             x.s.set("enforce", 1);
             x.bot.tick();
             CHECK(x.api.called("banChatMember", 40));
             x.verify(40);
             x.cb(40, "join");
             CHECK(x.api.called("unbanChatMember", 40));
             x.api.members[50] = "kicked";
             x.cb(50, "join");
             CHECK(!x.api.called("unbanChatMember", 50));
         });
    test("external_ban_overrides_managed",
         []
         {
             Scenario x;
             x.verify(50);
             x.s.set("enforce", 1);
             x.bot.tick();
             CHECK(b(x.s.user(40), "managed_ban"));
             x.event(40, "kicked", 10);
             CHECK(!b(x.s.user(40), "managed_ban"));
             x.verify(40);
             x.cb(40, "join");
             CHECK(!x.api.called("unbanChatMember", 40));
         });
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
    test("snapshot_validated",
         []
         {
             Scenario x;
             x.s.set("enforce", 1);
             rejected([&] { x.bot.import_ids("10\n20\n30\n40\n"); });
             CHECK(!x.s.number("snapshot_at"));
             CHECK(!x.s.number("enforce"));
             x.bot.import_ids("10\n20\n30\n40\n50\n");
             CHECK(x.s.number("snapshot_at") == x.t);
             CHECK(!x.s.number("enforce"));
         });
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
    test("recommendation_ui",
         []
         {
             Scenario x;
             x.verify(40);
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
             x.cb(40, "confirm:" + std::to_string(rid));
             CHECK(x.s.eligible(50));
             CHECK(text(x.s.rec(rid), "category") == "other");
         });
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
    test("edit_callback_and_text_steps_on_same_screen",
         []
         {
             Scenario x;
             x.msg(10, "/start");
             auto mid = n(x.api.last_message(10), "message_id");
             x.press(10, "Администрирование");
             x.press(10, "Ручная верификация");
             x.msg(10, "40");
             x.press(10, "Дом 1");
             CHECK(n(x.api.last_message(10), "message_id") == mid);
             x.msg(10, "не квартира");
             CHECK(n(x.api.last_message(10), "message_id") != mid);
             CHECK(text(x.s.flow(10), "step") == "manual_apartment");
             x.msg(10, "137");
             CHECK(n(x.api.last_message(10), "message_id") == mid);
             x.press(10, "ЕГРН предъявлена лично");
             x.press(10, "Подтверждаю собственника");
             CHECK(n(x.api.last_message(10), "message_id") == mid);
             CHECK(x.api.count("sendMessage", 10) == 2); // Экран и отдельная ошибка ввода.
             CHECK(x.s.eligible(40));
         });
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
             Bot restarted(test_config(), x.api, x.s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}});
             restarted.validate_group();
             restarted.dispatch(O{{"message", O{{"chat", O{{"type", "private"}, {"id", 10}}},
                                                  {"from", O{{"id", 10}, {"first_name", "Тест"}}},
                                                  {"text", "123"}}}});
             CHECK(n(x.api.last_message(10), "message_id") != old);
             CHECK(text(x.s.flow(10), "step") == "manual_method");
         });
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
             CHECK(n(x.api.last_message(10), "message_id") == mid);
             CHECK(x.api.messages[10].at(notice_id) == notice);
         });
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
             CHECK(share.starts_with("https://t.me/share/url?url=https%3A%2F%2Ft.me%2Ftest_bot%3Fstart%3D" + token));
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
             CHECK(text(x.api.last_message(60), "text").find("Вы получили индивидуальную рекомендацию") != std::string::npos);
             CHECK(!x.s.eligible(60));
             x.press(60, "Подтверждаю категорию");
             CHECK(!x.s.eligible(60));
             x.press(40, "Просмотреть кандидата");
             x.press(40, "Подтвердить кандидата");
             CHECK(x.s.eligible(60));
             CHECK(x.api.last_button(60, "Войти в группу") == "join");
         });
    test("edit_transport_failure_does_not_repeat_action",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.press(40, "Рекомендовать человека");
             x.press(40, "Арендатор");
             auto old = x.api.last_button(40, "Подтверждаю");
             x.api.fail = "editMessageText";
             auto sent = x.api.count("sendMessage", 40);
             x.cb(40, old);
             CHECK(x.s.occupied(40) == 1);
             CHECK(x.api.count("sendMessage", 40) == sent + 1); // Только уведомление об ошибке.
             CHECK(text(x.api.last_message(40), "text").find("Ошибка связи") != std::string::npos);
             x.api.fail.clear();
             x.cb(40, old);
             CHECK(x.s.occupied(40) == 1);
         });
    test("legacy_category_draft_and_old_invitation_message",
         []
         {
             Scenario x;
             x.verify(40);
             x.msg(40, "/start");
             x.s.flow(40, O{{"step", "category"}, {"rid", 0}});
             x.cb(40, "category:0:other");
             CHECK(text(x.s.flow(40), "step") == "reason");
             x.msg(40, "Доверенное лицо");
             x.press(40, "Подтверждаю");
             auto invite = x.api.last_message(40);
             auto mid = n(invite, "message_id");
             // Имитируем приглашение патча № 3 с одной кнопкой.
             invite.as_object()["reply_markup"] = O{{"inline_keyboard", A{row(button("Мои рекомендации", "myrecs"))}}};
             x.api.messages[40][mid] = invite;
             Bot restarted(test_config(), x.api, x.s, O{{"id", 30}, {"username", "test_bot"}, {"is_bot", true}});
             restarted.validate_group();
             restarted.dispatch(O{{"callback_query", O{{"id", "q"}, {"from", O{{"id", 40}}},
                                                        {"message", invite}, {"data", "myrecs"}}}});
             CHECK(n(x.api.last_message(40), "message_id") != mid);
             CHECK(x.api.messages[40].at(mid) == invite);
             CHECK(x.s.occupied(40) == 1);
         });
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
    test("group_messages_not_saved",
         []
         {
             Scenario x;
             x.msg(777, "sensitive", -100123);
             CHECK(!exists(x.s.user(777)));
         });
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
    test("old_membership_event_ignored",
         []
         {
             Scenario x;
             x.bot.dispatch(
                 O{{"chat_member", O{{"chat", O{{"id", -100123}}},
                                     {"date", x.t - 1},
                                     {"new_chat_member", O{{"status", "left"}, {"user", O{{"id", 40}}}}}}}});
             CHECK(b(x.s.user(40), "present"));
         });
    test("diagnostic_no_url",
         []
         {
             ApiError e("getMe", 0, 0, 60, 0, "проверка TLS");
             auto msg = std::string(e.what());
             CHECK(msg.find("libcurl=60") != msg.npos);
             CHECK(msg.find("https://") == msg.npos);
         });
    std::cout << "Passed: " << passed << ", failed: " << failed << '\n';
    return failed ? 1 : 0;
}
