/**
 * @file bot.cpp
 * @brief Обработка событий, диалогов и управление доступом в группу.
 *
 * Модуль реализует пользовательские и административные сценарии,
 * проверку полномочий, уведомления и безопасное исключение участников.
 * Состояние верификации и рекомендаций принадлежит Store; сетевые операции
 * выполняются через Api. Документы ЕГРН через бота не принимаются.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#include "bot.hpp"
#include <algorithm>
#include <iostream>
#include <regex>
#include <set>
#include <thread>
#include <utility>

namespace jk
{
namespace
{
/// @brief Проверить положительный ID пользователя в пределах поддерживаемого диапазона Telegram.
Id uid_value(std::string_view v)
{
    return integer(v, 1, (Id(1) << 52) - 1);
}

std::string cat_name(std::string_view c)
{
    auto p = categories.if_contains(c);
    return p ? str(*p) : "Не указана";
}

std::string method_name(std::string_view c)
{
    return c == "personal" ? "Личное предъявление ЕГРН" : "Копия ЕГРН владельцу в личные сообщения";
}

std::string idstr(Id i)
{
    return std::to_string(i);
}

A back()
{
    return A{row(button("Главное меню", "menu"))};
}

void require_size(const std::vector<std::string>& a, std::size_t n)
{
    if (a.size() != n)
    {
        throw RuleError("Неверное число аргументов. /help — список команд.");
    }
}

bool privileged(const J& m)
{
    auto s = text(m, "status");
    return s == "creator" || s == "administrator";
}

std::string lower(std::string s)
{
    for (char& c : s)
    {
        if (c >= 'A' && c <= 'Z')
        {
            c = char(c - 'A' + 'a');
        }
    }
    return s;
}

// Кодируем значения параметров ссылки, а не саму ссылку для приглашённого.
std::string url_encode(std::string_view value)
{
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : value)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~')
        {
            out += char(c);
        }
        else
        {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

/// @brief Отобразить состояние приглашения с учётом отдельного согласия кандидата.
std::string rec_status(std::string_view status, bool accepted)
{
    if (status == "open")
    {
        return "ожидает перехода";
    }
    if (status == "claimed")
    {
        return accepted ? "ожидает решения собственника" : "ожидает согласия";
    }
    if (status == "active")
    {
        return "действует";
    }
    return "не действует";
}

/// @brief Ограничить длину сообщения с запасом до лимита Telegram, не разрезая UTF-8 символ.
std::string safe_text(std::string s)
{
    if (utf8_length(s) <= 3900)
    {
        return s;
    }
    std::size_t count = 0, idx = 0;
    for (; idx < s.size(); ++idx)
    {
        if ((static_cast<unsigned char>(s[idx]) & 0xc0) != 0x80 && ++count > 3900)
        {
            break;
        }
    }
    return s.substr(0, idx) + "…";
}
/// @brief Длина строки в кодовых единицах UTF-16 для смещений MessageEntity Telegram.
Id utf16_size(std::string_view value)
{
    Id size = 0;
    for (unsigned char c : value)
    {
        if ((c & 0xc0) != 0x80)
        {
            size += c >= 0xf0 ? 2 : 1;
        }
    }
    return size;
}
} // namespace
Bot::Bot(Config cfg, Api& api, Store& store, J me)
    : cfg_(std::move(cfg)), api_(api), s_(store), me_(std::move(me))
{
    if (cfg_.group >= 0 || cfg_.owner <= 0 || n(me_, "id") <= 0 || !b(me_, "is_bot") ||
        text(me_, "username").empty())
    {
        throw RuleError("Неверные идентификаторы группы, владельца или бота.");
    }
    // Даже корректная конфигурация не должна открыть БД, привязанную к другой группе.
    s_.bind(cfg_.group, cfg_.owner, n(me_, "id"));
    start_url_ = "https://t.me/" + text(me_, "username");
}

void Bot::ScreenText::append_bold(std::string_view value)
{
    if (value.empty()) return;
    entities.push_back(O{{"type", "bold"}, {"offset", utf16_size(body)},
                         {"length", utf16_size(value)}});
    body += value;
}

O Bot::message_args(Id uid, ScreenText msg, A rows)
{
    // Одинаковая фильтрация в меню, подтверждениях и фоновых уведомлениях.
    // Членство проверяем только при наличии кнопки входа; при сбое оставляем проверку доступа.
    A keyboard;
    bool membership_checked = false, in_group = false;
    auto join_url = s_.setting("join_link");
    for (const auto& r : rows)
    {
        A buttons;
        for (const auto& btn : arr(r))
        {
            if (uid == cfg_.owner && !contact_url_.empty() && text(btn, "url") == contact_url_)
            {
                continue;
            }
            if (uid > 0 && (text(btn, "callback_data") == "join" ||
                            (!join_url.empty() && text(btn, "url") == join_url)))
            {
                if (!s_.eligible(uid))
                {
                    continue;
                }
                if (!membership_checked)
                {
                    membership_checked = true;
                    try
                    {
                        in_group = present(live(uid));
                    }
                    catch (const ApiError& e)
                    {
                        std::cerr << "Проверка членства для меню: " << e.what() << '\n';
                    }
                }
                if (in_group)
                {
                    continue;
                }
            }
            buttons.push_back(btn);
        }
        if (!buttons.empty())
        {
            keyboard.push_back(std::move(buttons));
        }
    }
    O args{{"chat_id", uid},
           {"text", safe_text(std::move(msg.body))},
           {"link_preview_options", O{{"is_disabled", true}}}};
    if (!keyboard.empty())
    {
        args["reply_markup"] = O{{"inline_keyboard", std::move(keyboard)}};
    }
    const auto length = utf16_size(text(args, "text"));
    A entities;
    for (const auto& entity : msg.entities)
    {
        if (n(entity, "offset") + n(entity, "length") <= length)
        {
            entities.push_back(entity);
        }
    }
    if (!entities.empty())
    {
        args["entities"] = std::move(entities);
    }
    return args;
}

bool Bot::erase_message(Id uid, Id mid, bool keyboard)
{
    if (uid <= 0 || mid <= 0)
    {
        return true;
    }
    // Храним только идентификаторы. Сетевой отказ не должен превращать устаревший
    // экран в вечное сообщение; очередь переживает перезапуск приложения.
    s_.execute("INSERT INTO message_cleanup(user_id,message_id,inline_keyboard) VALUES(?,?,?) "
               "ON CONFLICT(user_id,message_id) DO UPDATE SET "
               "inline_keyboard=MAX(inline_keyboard,excluded.inline_keyboard)", {uid, mid, keyboard});
    const auto finish = [&]
    {
        s_.execute("DELETE FROM message_cleanup WHERE user_id=? AND message_id=?", {uid, mid});
        return true;
    };
    const auto defer = [&](const ApiError& error)
    {
        s_.execute("UPDATE message_cleanup SET retry_at=? WHERE user_id=? AND message_id=?",
                   {s_.time() + std::max(30, error.retry_after), uid, mid});
        return false;
    };
    try
    {
        api_.call("deleteMessage", {{"chat_id", uid}, {"message_id", mid}});
        return finish();
    }
    catch (const ApiError& e)
    {
        // Telegram не удаляет некоторые сообщения, в частности старше 48 часов.
        // Ошибка очистки не отменяет уже совершённое прикладное действие.
        if (e.api == 400 && !e.transport)
        {
            if (keyboard)
            {
                try
                {
                    api_.call("editMessageReplyMarkup", {{"chat_id", uid}, {"message_id", mid},
                              {"reply_markup", O{{"inline_keyboard", A{}}}}});
                }
                catch (const ApiError& edit)
                {
                    std::cerr << "Не удалось отключить старый экран: " << edit.what() << '\n';
                    if (edit.transport || (edit.api != 400 && edit.api != 403))
                    {
                        return defer(edit);
                    }
                }
            }
            // Окончательный отказ удаления не повторяем бесконечно.
            std::cerr << "Telegram не разрешил удалить сообщение: " << e.what() << '\n';
            return finish();
        }
        std::cerr << "Не удалось удалить сообщение: " << e.what() << '\n';
        return e.api == 403 && !e.transport ? finish() : defer(e);
    }
}

void Bot::cleanup_messages()
{
    for (const auto& message : s_.all("SELECT * FROM message_cleanup WHERE retry_at<=? "
                                      "ORDER BY retry_at,user_id,message_id LIMIT 5", {s_.time()}))
    {
        erase_message(n(message, "user_id"), n(message, "message_id"), b(message, "inline_keyboard"));
    }
}

void Bot::feedback(Id uid, std::string msg)
{
    const auto user = s_.user(uid);
    if (!b(user, "started"))
    {
        return;
    }
    const auto old = n(user, "screen_message");
    auto& nav = navigation_[uid];
    O base;
    const auto step = text(s_.flow(uid), "step");
    const bool private_data = screen_.private_data || nav.private_data || step.starts_with("profile_") ||
                              step.starts_with("directory_") || step == "privacy";
    if (private_data)
    {
        // Не воспроизводим сохранённое имя, телефон или адрес после ошибки доступа.
        screen_.private_data = true;
        screen_.message = old;
        screen_.callback_message = 0;
        try
        {
            A rows{row(button("Мой профиль", "profile_open")), row(button("Персональные данные", "privacy_open"))};
            rows.push_back(row(button("Главное меню", "menu")));
            send(uid, "Ошибка: " + msg + "\nПовторите ввод или откройте нужный раздел.", rows);
        }
        catch (const ApiError& e)
        {
            std::cerr << "Диагностика не доставлена: " << e.what() << '\n';
        }
        return;
    }
    if (old > 0 && nav.message == old && !nav.content.empty())
    {
        base = nav.content;
    }
    else if (old > 0 && n(screen_.active_message, "message_id") == old)
    {
        // После перезапуска содержимое действующей кнопочной карточки приходит в callback_query.
        base["text"] = text(screen_.active_message, "text");
        for (const auto key : {"entities", "reply_markup"})
        {
            if (exists(get(screen_.active_message, key)))
            {
                base[key] = get(screen_.active_message, key);
            }
        }
    }
    // Диагностика не должна удалять отдельное уведомление или приглашение,
    // с которого поступило устаревшее действие.
    screen_.callback_message = 0;
    screen_.message = old;
    try
    {
        if (base.empty())
        {
            const auto f = s_.flow(uid);
            const auto step = text(f, "step");
            if (step == "manual_target" || step == "manual_pick" || step == "manual_house" ||
                step == "manual_apartment" || step == "manual_method" || step == "manual_date")
            {
                // Текст предыдущего экрана не хранится в БД. Восстанавливаем мастер по черновику.
                manual_prompt(uid, f.as_object(), step, msg);
                return;
            }
            base["text"] = "Повторите ввод или откройте главное меню.";
        }
        ScreenText display(text(base, "text"));
        display.entities = arr(get(base, "entities"));
        // Сущности остаются на прежних смещениях; при длинном экране сохраняем саму диагностику.
        if (utf16_size(display.body) + utf16_size(msg) > 3800)
        {
            display = ScreenText("Повторите действие или откройте главное меню.");
        }
        display.body += "\n\nОшибка: " + msg;
        O markup;
        A rows;
        if (get(base, "reply_markup").is_object())
        {
            markup = get(base, "reply_markup").as_object();
            if (markup.contains("inline_keyboard"))
            {
                rows = arr(get(markup, "inline_keyboard"));
                markup.clear();
            }
        }
        // Кнопки повторно фильтруются по текущему допуску и членству.
        send(uid, std::move(display), std::move(rows), 0, std::move(markup));
        // Следующая ошибка заменит эту диагностику, а не допишется к ней.
        nav.content["text"] = text(base, "text");
        if (exists(get(base, "entities"))) nav.content["entities"] = get(base, "entities");
    }
    catch (const ApiError& e)
    {
        std::cerr << "Диагностика не доставлена: " << e.what() << '\n';
    }
    catch (const RuleError&)
    {
        // При утрате полномочий не восстанавливаем административный мастер.
        try
        {
            send(uid, std::move(msg), back());
        }
        catch (const ApiError& e)
        {
            std::cerr << "Диагностика не доставлена: " << e.what() << '\n';
        }
    }
}

void Bot::cleanup_invites()
{
    // Пока ссылка действительна, её оригинал остаётся доступен в отдельном сообщении.
    // После согласия кандидата секрет уже уничтожен; после отзыва/истечения он недействителен.
    for (const auto& rec : s_.all("SELECT id,sponsor,invite_message FROM recommendations WHERE "
                                 "invite_message>0 AND token_hash IS NULL ORDER BY id LIMIT 5"))
    {
        erase_message(n(rec, "sponsor"), n(rec, "invite_message"), true);
        // При сетевом отказе дальнейшей очисткой владеет очередь, а не запись рекомендации.
        s_.execute("UPDATE recommendations SET invite_message=0 WHERE id=?", {n(rec, "id")});
    }
}

void Bot::send(Id uid, ScreenText msg, A rows, Id invite, O reply)
{
    const bool personal = uid > 0 && uid == screen_.user;
    auto& nav = navigation_[uid];
    if (personal && rows.empty() && reply.empty())
    {
        rows = back();
    }
    if (screen_.navigation_view && !nav.history.empty())
    {
        // Сохраняем собственную кнопку шагового мастера, если она уже предусмотрена.
        bool has_back = false;
        for (const auto& r : rows)
        {
            for (const auto& btn : arr(r))
            {
                has_back |= text(btn, "text") == "Назад";
            }
        }
        if (!has_back)
        {
            auto back_row = row(button("Назад", "navback:" + nav.revision));
            if (!rows.empty() && arr(rows.back()).size() == 1 &&
                text(arr(rows.back()).front(), "callback_data") == "menu")
            {
                rows.insert(rows.end() - 1, std::move(back_row));
            }
            else
            {
                rows.push_back(std::move(back_row));
            }
        }
    }
    auto widget_html = std::move(msg.widget_html);
    auto args = message_args(uid, std::move(msg), std::move(rows));
    if (personal && !args.contains("reply_markup") && reply.empty())
    {
        args["reply_markup"] = O{{"inline_keyboard", back()}};
    }
    if (!reply.empty())
    {
        args["reply_markup"] = std::move(reply);
    }
    auto user = personal ? s_.user(uid) : J{};
    const Id old = n(user, "screen_message"), kind = n(user, "screen_kind");
    const bool reply_keyboard = exists(get(get(args, "reply_markup"), "keyboard"));
    // Виджет имеет отдельный контракт Bot API. Полная текстовая подпись обязательна:
    // старый клиент Telegram может показать только её. Не обрезаем статистику ради виджета.
    const bool widget = cfg_.widgets_enabled && personal && !reply_keyboard && !invite && !widget_html.empty() &&
        widget_html.size() <= 32768 && utf16_size(text(args, "text")) <= 1024;
    O widget_args;
    if (widget)
    {
        widget_args = {{"chat_id", uid}, {"html", std::move(widget_html)}, {"caption", args.at("text")},
                       {"allow_queries", false}, {"protect_content", true}};
        if (args.contains("reply_markup")) widget_args["reply_markup"] = args.at("reply_markup");
        if (args.contains("entities")) widget_args["caption_entities"] = args.at("entities");
    }
    auto fingerprint = digest(json::serialize(widget ? widget_args : args));
    Id delivered = 0, removal = 0;
    if (personal && kind == 2 && !reply_keyboard)
    {
        // ReplyKeyboardMarkup и inline_keyboard несовместимы. Сначала штатно скрываем
        // клавиатуру выбора, затем удаляем служебное сообщение после доставки экрана.
        removal = n(api_.call("sendMessage", {{"chat_id", uid}, {"text", "Выбор завершён."},
                        {"reply_markup", O{{"remove_keyboard", true}}}}), "message_id");
    }
    if (personal && screen_.message > 0 && kind == 1 && !reply_keyboard && !invite)
    {
        auto message_id = std::exchange(screen_.message, 0);
        if (nav.message == message_id && nav.fingerprint == fingerprint)
        {
            delivered = message_id;
        }
        else if (!widget && !exists(get(screen_.active_message, "widget")))
        {
            // Telegram не превращает виджет в текст и не заменяет HTML через editMessageText.
            auto edit = args;
            edit["message_id"] = message_id;
            if (!edit.contains("reply_markup"))
            {
                edit["reply_markup"] = O{{"inline_keyboard", A{}}};
            }
            try
            {
                api_.call("editMessageText", std::move(edit));
                delivered = message_id;
            }
            catch (const ApiError& e)
            {
                if (e.api != 400 || e.transport)
                {
                    throw;
                }
            }
        }
    }
    if (!delivered && widget)
    {
        try
        {
            delivered = n(api_.call("sendWidget", widget_args), "message_id");
            if (delivered <= 0) throw std::runtime_error("Некорректный результат sendWidget.");
        }
        catch (const ApiError& e)
        {
            // Только однозначный отказ метода: при тайм-ауте/429/5xx доставка неизвестна
            // или ограничена сервером, поэтому не отправляем второй вариант статистики.
            if (e.transport || !((e.http == 400 && e.api == 400) ||
                                  (e.http == 404 && (e.api == 404 || e.api == 0)))) throw;
            std::cerr << "Виджет недоступен, используется текст: " << e.what() << '\n';
            fingerprint = digest(json::serialize(args));
        }
    }
    if (!delivered)
    {
        delivered = n(api_.call("sendMessage", args), "message_id");
    }
    if (!personal || delivered <= 0)
    {
        return;
    }
    if (invite)
    {
        // ID сообщения, а не секрет ссылки. Сообщение не становится редактируемым экраном.
        s_.execute("UPDATE recommendations SET invite_message=? WHERE id=? AND sponsor=?",
                   {delivered, invite, uid});
        s_.execute("UPDATE users SET screen_message=0,screen_kind=0 WHERE id=?", {uid});
        nav = {};
    }
    else
    {
        s_.execute("UPDATE users SET screen_message=?,screen_kind=? WHERE id=?",
                   {delivered, reply_keyboard ? 2 : 1, uid});
        nav.message = delivered;
        nav.fingerprint = fingerprint;
        nav.private_data = screen_.private_data;
        if (screen_.private_data) nav.content.clear();
        else nav.content = args;
    }
    if (old != delivered)
    {
        erase_message(uid, old, kind == 1);
    }
    const auto old_feedback = n(user, "feedback_message");
    if (old_feedback && old_feedback != delivered)
    {
        erase_message(uid, old_feedback, true);
        s_.execute("UPDATE users SET feedback_message=0 WHERE id=?", {uid});
    }
    if (removal)
    {
        erase_message(uid, removal);
    }
    // Уведомление с открывающей раздел кнопкой больше не требуется после доставки карточки.
    const auto source = screen_.callback_message;
    if (source > 0 && source != delivered && source != old && source != old_feedback &&
        !exists(s_.one("SELECT 1 FROM recommendations WHERE sponsor=? AND invite_message=?", {uid, source})))
    {
        erase_message(uid, source, true);
    }
}

bool Bot::notify(Id uid, ScreenText msg, A rows)
{
    if (uid != cfg_.group && !b(s_.user(uid), "started"))
    {
        return false;
    }
    try
    {
        // Фоновое уведомление не должно заменять экран текущего диалога, даже у того же участника.
        api_.call("sendMessage", message_args(uid, std::move(msg), std::move(rows)));
        return true;
    }
    catch (const ApiError& e)
    {
        std::cerr << "Уведомление не доставлено: " << e.what() << '\n';
        return false;
    }
}

J Bot::live(Id uid)
{
    auto m = api_.call("getChatMember",
                       {{"chat_id", cfg_.group},
                        {"user_id", uid}});
    if (n(get(m, "user"), "id") != uid || text(m, "status").empty())
    {
        throw std::runtime_error("Некорректный результат getChatMember.");
    }
    s_.observe(get(m, "user"));
    s_.membership(uid, present(m), text(m, "status"));
    return m;
}

void Bot::require_sponsor(Id uid)
{
    if (!exists(s_.active_owner(uid)))
    {
        throw RuleError("Рекомендовать может только подтверждённый собственник.");
    }
    if (!present(live(uid)) || !s_.can_recommend(uid))
    {
        throw RuleError("Для выдачи или изменения рекомендаций необходимо состоять в группе.");
    }
}

J Bot::manual_user(Id uid, bool picked)
{
    const auto known = s_.user(uid);
    if (b(known, "is_bot") || b(known, "blocked"))
    {
        throw RuleError("Выбранный аккаунт нельзя верифицировать.");
    }
    J account;
    try
    {
        auto member = live(uid);
        account = get(member, "user");
        if (!present(member) && !b(known, "started") && !picked)
        {
            throw RuleError("Аккаунт недоступен по ID. Выберите пользователя средствами Telegram.");
        }
    }
    catch (const ApiError& e)
    {
        if (e.api != 400 || e.transport)
        {
            throw;
        }
        if (b(known, "started"))
        {
            account = api_.call("getChat", {{"chat_id", uid}});
            if (n(account, "id") != uid || text(account, "type") != "private")
            {
                throw RuleError("Не удалось подтвердить аккаунт пользователя.");
            }
        }
        else if (picked)
        {
            // Telegram сам передал ID человека из запроса с user_is_bot=false.
            // Bot API может не знать этот аккаунт; отсутствие сетевого доступа не означает членство.
            account = O{{"id", uid}, {"is_bot", false}};
        }
        else
        {
            throw RuleError("Аккаунт недоступен по ID. Выберите пользователя средствами Telegram.");
        }
    }
    if (n(account, "id") != uid || b(account, "is_bot") || b(s_.user(uid), "is_bot") ||
        b(s_.user(uid), "blocked"))
    {
        throw RuleError("Выбранный аккаунт нельзя верифицировать.");
    }
    s_.observe(account);
    return account;
}

J Bot::manual_account(Id actor, Id target, bool picked)
{
    auto account = manual_user(target, picked);
    const auto& selected = navigation_[actor].picked_account;
    if (picked && !get(account, "first_name").is_string() && n(selected, "id") == target)
    {
        // Имя из users_shared используется как представление выбора, а не доказательство
        // актуальности username. До подтверждения согласия оно не попадает в реестр.
        account = selected;
    }
    return account;
}

Id Bot::manual_target(std::string_view value)
{
    if (value.starts_with('@'))
    {
        throw RuleError("Глобальный поиск @имени через Bot API недоступен. Нажмите «Выбрать пользователя» "
                        "и найдите аккаунт по имени или @username в Telegram.");
    }
    const auto uid = uid_value(value);
    manual_user(uid);
    return uid;
}

Id Bot::registry_target(std::string_view value)
{
    auto name = std::string(value.substr(1));
    if (!value.starts_with('@') || !std::regex_match(name, std::regex("[A-Za-z0-9_]{1,32}")))
    {
        throw RuleError("Введите известное реестру @имя пользователя или числовой Telegram ID.");
    }
    Id match = 0;
    for (const auto& u : s_.all("SELECT id FROM users WHERE username=? COLLATE NOCASE AND consent_at IS NOT NULL",
                                {name}))
    {
        const auto uid = n(u, "id");
        // Для локального поиска не требуется членство или личный чат, но имя должно
        // быть подтверждено текущим объектом пользователя, а не только записью SQLite.
        J account;
        try
        {
            account = get(live(uid), "user");
        }
        catch (const ApiError& e)
        {
            if (e.api != 400 || e.transport) throw;
            if (!b(s_.user(uid), "started")) continue;
            account = api_.call("getChat", {{"chat_id", uid}});
            if (n(account, "id") != uid || text(account, "type") != "private") continue;
            s_.observe(account);
        }
        if (lower(text(account, "username")) == lower(name))
        {
            if (match)
            {
                throw RuleError("Имя неоднозначно. Укажите числовой ID записи реестра.");
            }
            match = uid;
        }
    }
    if (!match)
    {
        throw RuleError("Имя не подтверждено в реестре. Это не глобальный поиск Telegram.");
    }
    return match;
}

void Bot::validate_group()
{
    auto c = api_.call("getChat", {{"chat_id", cfg_.group}});
    if (n(c, "id") != cfg_.group || text(c, "type") != "supergroup" || !text(c, "username").empty() ||
        !arr(get(c, "active_usernames")).empty() || b(get(c, "permissions"), "can_invite_users"))
    {
        throw RuleError("Нужна закрытая супергруппа; приглашение обычными участниками запрещено.");
    }
    auto owner = live(cfg_.owner);
    auto uname = text(get(owner, "user"), "username");
    if (text(owner, "status") != "creator" || uname.empty() ||
        (!cfg_.owner_username.empty() && lower(uname) != lower(cfg_.owner_username)))
    {
        throw RuleError("Проверьте владельца группы и его публичное имя пользователя.");
    }
    contact_url_ = "https://t.me/" + uname;
    auto bot = live(n(me_, "id"));
    if (text(bot, "status") != "administrator" || !b(bot, "can_restrict_members") ||
        !b(bot, "can_invite_users"))
    {
        throw RuleError("Боту нужны права приглашения и ограничения участников.");
    }
}

std::string Bot::role(Id uid)
{
    // Локальный ID владельца недостаточен: право должно существовать и в Telegram.
    if (uid == cfg_.owner)
    {
        return text(live(uid), "status") == "creator" ? "owner" : "user";
    }
    // Администратор группы получает управление ботом только после явного делегирования.
    if (exists(s_.one("SELECT 1 FROM admins WHERE user_id=?", {uid})) && !b(s_.user(uid), "blocked") &&
        text(live(uid), "status") == "administrator")
    {
        return "admin";
    }
    return "user";
}

void Bot::require(Id uid, bool owner_only)
{
    auto r = role(uid);
    if (r != "owner" && (owner_only || r != "admin"))
    {
        throw RuleError("Недостаточно полномочий.");
    }
}

std::string Bot::house(std::string_view k)
{
    auto p = cfg_.houses.if_contains(k);
    if (!p)
    {
        throw RuleError("Выберите дом из списка.");
    }
    return str(*p);
}

std::string Bot::place(const J& r)
{
    return house(text(r, "house")) + ", кв. " + text(r, "apartment");
}

std::string Bot::label(Id uid)
{
    if (!uid)
    {
        return "ожидается";
    }
    const auto u = s_.user(uid);
    auto name = text(u, "name"), username = text(u, "username");
    for (auto& c : name)
    {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    if (!username.empty())
    {
        name += name.empty() ? "@" + username : " (@" + username + ")";
    }
    return name.empty() ? "Участник " + idstr(uid) : name;
}

void Bot::append_user(ScreenText& msg, Id uid, bool detail)
{
    auto name = label(uid);
    if (uid > 0)
    {
        msg.entities.push_back(O{{"type", "text_link"}, {"offset", utf16_size(msg.body)},
                                 {"length", utf16_size(name)}, {"url", "tg://user?id=" + idstr(uid)}});
    }
    msg.body += name;
    if (detail && uid > 0)
    {
        msg.body += " (ID " + idstr(uid) + ")";
    }
}

void Bot::policy(Id uid)
{
    // Имя до согласия берём только из текущего события, не сохраняем его в реестре.
    auto name = screen_.user == uid ? screen_.first_name : std::string{};
    if (utf8_length(name) > 100)
    {
        name.clear();
    }
    std::string msg = name.empty() ? "Здравствуйте!\n\n" : "Здравствуйте, " + name + "!\n\n";
    if (text(s_.flow(uid), "step") == "claim")
    {
        msg += "Вы перешли по индивидуальному приглашению. После согласия бот проверит ссылку. "
            "Вам нужно будет подтвердить категорию, а собственнику — вашу кандидатуру.\n\n";
    }
    else
    {
        msg += "Это бот закрытой группы жителей ЖК. Если вы собственник, подайте заявку на проверку ЕГРН. "
            "Если вы член семьи, арендатор или другое рекомендованное лицо, попросите собственника "
            "прислать индивидуальную ссылку.\n\n";
    }
    msg += std::string("Ознакомьтесь с условиями обработки данных, прежде чем продолжить.\n\n"
        "Доступ в группу предоставляется подтверждённым собственникам и рекомендованным ими "
        "лицам. Бот хранит Telegram ID, имя профиля, @username при наличии, дом и квартиру собственника, статус проверки, "
        "сроки, категории и связи рекомендаций, журнал действий. Не отправляйте выписки в бот: "
        "документы проверяет лично владелец группы. Данные доступны владельцу и уполномоченным "
        "администраторам. Для исправления или удаления данных обращайтесь к владельцу.");
    if (!cfg_.policy_url.empty())
    {
        msg += "\nПравила: " + cfg_.policy_url;
    }
    send(uid, msg,
         {row(button("Согласен, продолжить", "consent")), row(button("Не согласен", "decline")),
          row(link("Владелец группы", contact_url_))});
}

void Bot::menu(Id uid)
{
    auto u = s_.user(uid);
    if (!exists(get(u, "consent_at")))
    {
        policy(uid);
        return;
    }
    s_.flow(uid, O{});
    navigation_[uid].picked_account = {};
    navigation_[uid].directory_name.clear();
    s_.expire();
    auto o = s_.active_owner(uid), r = s_.valid_rec(uid), a = s_.application(uid);
    A rows;
    std::string msg;
    if (b(u, "blocked"))
    {
        msg = "Доступ заблокирован. Обратитесь к владельцу группы.";
    }
    else if (exists(o))
    {
        msg = "Вы — подтверждённый собственник.\n" + place(o) + "\nДействует до " +
              date_text(n(o, "expires")) + ".\nРекомендации: " + idstr(s_.occupied(uid)) + " из 4.";
        bool member = false;
        try
        {
            member = present(live(uid)) && s_.can_recommend(uid);
        }
        catch (const ApiError& e)
        {
            std::cerr << "Членство собственника не подтверждено: " << e.what() << '\n';
        }
        if (member)
        {
            rows.push_back(row(button("Рекомендовать человека", "newrec")));
        }
        else
        {
            msg += "\nНовые рекомендации доступны только участникам группы.";
        }
        rows.push_back(row(button("Мои рекомендации", "myrecs")));
        if (n(o, "expires") <= s_.time() + 30 * DAY)
        {
            rows.push_back(row(button("Продлить верификацию", "ownrenewask")));
        }
        rows.push_back(row(button("Сообщить об утрате собственности", "saleask")));
    }
    else if (exists(r))
    {
        msg = "Вы допущены по рекомендации. Категория: " + cat_name(text(r, "category")) + ".";
        rows.push_back(row(button("Мои основания для доступа", "incoming")));
        rows.push_back(row(button("Я собственник, пройти проверку", "apply")));
    }
    else if (text(a, "status") == "pending")
    {
        msg = "Заявка рассматривается.\n" + place(a) + "\n" + method_name(text(a, "method"));
    }
    else
    {
        msg = "Подтвердите право собственности или получите индивидуальную рекомендацию.";
        rows.push_back(row(button("Я собственник, пройти проверку", "apply")));
    }
    // Право доступа не равно членству; фактическое членство уточняется при формировании кнопок.
    if (s_.eligible(uid))
    {
        rows.push_back(row(button("Войти в группу / проверить доступ", "join")));
    }
    if (exists(s_.one("SELECT 1 FROM recommendations WHERE candidate=? AND (status='claimed' OR "
                      "(status='active' AND pending_category IS NOT NULL))",
                      {uid})))
    {
        rows.push_back(row(button("Ожидающие рекомендации", "incoming")));
    }
    if (role(uid) != "user")
    {
        rows.push_back(row(button("Администрирование", "admin")));
    }
    if (cfg_.neighbor_features_test_only || exists(s_.profile(uid)))
    {
        if (s_.eligible(uid) || exists(s_.profile(uid)))
            rows.push_back(row(button("Мой профиль", "profile_open")));
        if (cfg_.neighbor_features_test_only && s_.eligible(uid))
            rows.push_back(row(button("Контактная книга соседей", "directory_open")));
        rows.push_back(row(button("Персональные данные", "privacy_open")));
    }
    rows.push_back(row(button("Мои данные / ID", "mydata")));
    rows.push_back(row(link("Связаться с владельцем", contact_url_)));
    send(uid, msg, rows);
}

void Bot::application(Id uid)
{
    if (b(s_.user(uid), "blocked") || exists(s_.active_owner(uid)) ||
        text(s_.application(uid), "status") == "pending")
    {
        throw RuleError("Подача заявки недоступна.");
    }
    s_.flow(uid, O{{"step", "house"}});
    A rows;
    for (const auto& kv : cfg_.houses)
    {
        rows.push_back(row(button(str(kv.value()), "house:" + std::string(kv.key()))));
    }
    rows.push_back(row(button("Отмена", "menu")));
    send(uid, "Выберите дом:", rows);
}

void Bot::category_menu(Id uid, Id rid)
{
    require_sponsor(uid);
    if (!rid && s_.occupied(uid) >= 4)
    {
        throw RuleError("Все четыре места заняты.");
    }
    if (rid)
    {
        auto r = s_.rec(rid);
        if (n(r, "sponsor") != uid || text(r, "status") != "active")
        {
            throw RuleError("Рекомендация недоступна.");
        }
    }
    // Новая метка связывает выбор категории с конкретным черновиком, а не со старой кнопкой.
    auto nonce = random_hex(8);
    s_.flow(uid,
            O{{"step", "category"},
              {"rid", rid},
              {"nonce", nonce}});
    A rows;
    for (const auto& kv : categories)
    {
        rows.push_back(row(button(str(kv.value()), "category:" + idstr(rid) + ":" + std::string(kv.key()) +
                                                   ":" + nonce)));
    }
    rows.push_back(row(button("Отмена", "rec_cancel:" + nonce)));
    send(uid, "Кем вам приходится приглашённый человек?", rows);
}

void Bot::pledge(Id uid, Id rid, std::string category, std::string reason)
{
    require_sponsor(uid);
    reason = check_category(category, std::move(reason));
    auto nonce = random_hex(8);
    s_.flow(
        uid,
        O{{"step", "pledge"},
          {"rid", rid},
          {"category", category},
          {"reason", reason},
          {"nonce", nonce}});
    send(uid,
         "Категория: " + cat_name(category) + (reason.empty() ? "" : "\nОснование: " + reason) +
         "\nПодтвердите, что знаете этого человека и рекомендуете его под свою ответственность.",
         {row(button("Подтверждаю", "pledge:" + nonce)), row(button("Назад", "rec_back:" + nonce)),
          row(button("Отмена", "rec_cancel:" + nonce))});
}

void Bot::claim(Id uid, std::string_view hash)
{
    auto invitation = s_.one("SELECT sponsor FROM recommendations WHERE token_hash=?", {hash});
    if (!exists(invitation))
    {
        throw RuleError("Приглашение недействительно или истекло.");
    }
    require_sponsor(n(invitation, "sponsor"));
    auto rid = s_.claim_digest(uid, hash);
    s_.flow(uid, O{});
    show_rec(uid, rid);
}

void Bot::show_rec(Id uid, Id rid)
{
    s_.expire();
    auto r = s_.rec(rid);
    auto sponsor = n(r, "sponsor"), candidate = n(r, "candidate");
    auto status = text(r, "status");
    if (uid != sponsor && uid != candidate)
    {
        throw RuleError("Рекомендация недоступна.");
    }
    bool sponsor_member = false;
    if (uid == sponsor && exists(s_.active_owner(uid)))
    {
        try
        {
            sponsor_member = present(live(uid)) && s_.can_recommend(uid);
        }
        catch (const ApiError& e)
        {
            std::cerr << e.what() << '\n';
        }
        r = s_.rec(rid);
        status = text(r, "status");
    }
    ScreenText display("Рекомендация №" + idstr(rid) + "\nСобственник: ");
    // Префикс предупреждения вставляем до сущностей, чтобы сохранить смещения UTF-16.
    if (status == "claimed" && uid == candidate && !b(r, "accepted"))
    {
        display.body = "Вы получили индивидуальную рекомендацию. Проверьте данные и подтвердите категорию. "
                       "Доступ появится только после решения собственника.\n\n" + display.body;
    }
    append_user(display, sponsor);
    display.body += "\n" + place(s_.owner(sponsor)) + "\nПриглашённый: ";
    append_user(display, candidate);
    display.body += "\nКатегория: " + cat_name(text(r, "category")) + "\n";
    auto& msg = display.body;
    auto reason = text(r, "reason");
    if (!reason.empty())
    {
        msg += "Основание: " + reason + "\n";
    }
    A rows;
    if (status == "open")
    {
        msg += "Ожидается переход по ссылке до " + date_text(n(r, "invite_expires")) +
            ".\nСсылка находится в сообщении о создании приглашения. Если оно потеряно, "
            "отзовите приглашение и создайте новое.";
    }
    if (status == "claimed")
    {
        msg += b(r, "accepted")
                   ? "Категория подтверждена кандидатом. Ожидается решение собственника."
                   : "Ожидается подтверждение категории кандидатом.";
        if (uid == candidate && !b(r, "accepted"))
        {
            rows.push_back(row(button("Подтверждаю категорию", "accept:" + idstr(rid))));
        }
        if (uid == sponsor && sponsor_member && b(r, "accepted"))
        {
            rows.push_back(row(button("Подтвердить кандидата", "confirm:" + idstr(rid))));
        }
    }
    if (status == "active")
    {
        msg += "Действует до " + date_text(n(r, "expires"));
        if (uid == sponsor && sponsor_member)
        {
            if (n(r, "expires") <= s_.time() + 30 * DAY)
            {
                rows.push_back(row(button("Продлить", "renew:" + idstr(rid))));
            }
            rows.push_back(row(button("Изменить категорию", "change:" + idstr(rid))));
        }
        if (!text(r, "pending_category").empty())
        {
            msg += "\nПредложена новая категория: " + cat_name(text(r, "pending_category")) + " " +
                text(r, "pending_reason");
            if (uid == candidate)
            {
                auto base = idstr(rid) + ":" + idstr(n(r, "pending_revision"));
                rows.push_back(row(button("Согласен с изменением", "decide:" + base + ":1")));
                rows.push_back(row(button("Не согласен", "decide:" + base + ":0")));
            }
        }
    }
    if (status == "open" || status == "claimed" || status == "active")
    {
        rows.push_back(row(button(
            uid == candidate
                ? "Отказаться"
                : (status == "claimed" && b(r, "accepted"))
                ? "Отклонить кандидата"
                : status == "active"
                ? "Отозвать рекомендацию"
                : "Отозвать приглашение",
            "revokeask:" + idstr(rid))));
    }
    else
    {
        msg += "\nНе действует.";
    }
    rows.push_back(row(button("Главное меню", "menu")));
    send(uid, std::move(display), rows);
}

void Bot::list_recs(Id uid, bool incoming)
{
    s_.expire();
    auto rows_db = s_.all(incoming
                              ? "SELECT * FROM recommendations WHERE candidate=? AND status IN "
                              "('claimed','active') ORDER BY id DESC LIMIT 50"
                              : "SELECT * FROM recommendations WHERE sponsor=? AND status IN "
                              "('open','claimed','active') ORDER BY id DESC",
                          {uid});
    A rows;
    for (const auto& r : rows_db)
    {
        auto id = n(r, "id");
        rows.push_back(
            row(button("№" + idstr(id) + " — " + (n(r, "candidate") ?
                       label(incoming ? n(r, "sponsor") : n(r, "candidate")) + " — " : "") +
                       cat_name(text(r, "category")) + " — " + rec_status(text(r, "status"), b(r, "accepted")), "rec:" + idstr(id))));
    }
    rows.push_back(row(button("Главное меню", "menu")));
    send(uid, incoming ? "Ваши рекомендации:" : "Занято " + idstr(s_.occupied(uid)) + " из 4.", rows);
}

void Bot::admin_menu(Id uid)
{
    require(uid);
    s_.flow(uid, O{});
    navigation_[uid].picked_account = {};
    send(uid, "Администрирование. /help — все команды.",
         {row(button("Заявки", "apps")), row(button("Ручная верификация", "manual")),
          row(button("Собственники", "owners")), row(button("Рекомендации", "registryrecs")),
          row(button("Все жители", "residents:0")), row(button("Состояние", "status")), row(button("Главное меню", "menu"))});
}

void Bot::render_view(Id uid, const std::string& route)
{
    const bool previous = screen_.navigation_view;
    screen_.navigation_view = true;
    try
    {
        if (route == "menu")
        {
            menu(uid);
        }
        else if (route == "admin")
        {
            admin_menu(uid);
        }
        else if (route == "myrecs" || route == "incoming")
        {
            list_recs(uid, route == "incoming");
        }
        else if (route == "mydata")
        {
            auto o = s_.owner(uid);
            send(uid,
                 "Ваш Telegram ID: " + idstr(uid) +
                 (exists(o) ? "\n" + place(o) + "\nДействует до " + date_text(n(o, "expires")) : "") +
                 (uid == cfg_.owner ? "" : "\nДля изменения или удаления данных свяжитесь с владельцем."),
                 back());
        }
        else if (route.starts_with("rec:"))
        {
            show_rec(uid, uid_value(route.substr(4)));
        }
        else if (route.starts_with("app:"))
        {
            app_detail(uid, uid_value(route.substr(4)));
        }
        else if (route.starts_with("residents:"))
        {
            admin_residents(uid, integer(route.substr(10), 0, 100000));
        }
        else if (route.starts_with("resident:"))
        {
            screen_.private_data = true;
            require(uid);
            s_.flow(uid, O{});
            command(uid, {"/find", route.substr(9)});
        }
        else if (route == "apps" || route == "owners" || route == "registryrecs" || route == "status")
        {
            command(uid, {route == "registryrecs" ? "/recs" : "/" + route});
        }
        else
        {
            throw RuleError("Раздел недоступен. Откройте главное меню.");
        }
    }
    catch (...)
    {
        screen_.navigation_view = previous;
        throw;
    }
    screen_.navigation_view = previous;
}

void Bot::open_view(Id uid, std::string route)
{
    auto& nav = navigation_[uid];
    const auto previous = nav;
    if (route == "menu")
    {
        nav.history.clear();
    }
    else if (route != nav.route && !(route.starts_with("residents:") && nav.route.starts_with("residents:")))
    {
        // Сохраняем только маршрут, а не копию данных или кнопок.
        nav.history.push_back(nav.route.empty() ? "menu" : nav.route);
        if (nav.history.size() > 12)
        {
            nav.history.erase(nav.history.begin());
        }
    }
    if (nav.route != route || nav.revision.empty())
    {
        nav.revision = random_hex(6);
    }
    nav.route = std::move(route);
    try
    {
        render_view(uid, nav.route);
    }
    catch (...)
    {
        nav = previous;
        throw;
    }
}

void Bot::previous_view(Id uid, std::string_view revision)
{
    auto& nav = navigation_[uid];
    if (screen_.message <= 0 || nav.message != screen_.message ||
        nav.history.empty() || revision != nav.revision)
    {
        throw RuleError("Эта кнопка устарела. Откройте главное меню.");
    }
    const auto previous = nav;
    auto route = nav.history.back();
    nav.history.pop_back();
    nav.route = std::move(route);
    nav.revision = random_hex(6);
    try
    {
        render_view(uid, nav.route);
    }
    catch (const RuleError&)
    {
        // За время навигации права или запись могли измениться: возвращаем к безопасному меню.
        nav = previous;
        open_view(uid, "menu");
    }
    catch (...)
    {
        nav = previous;
        throw;
    }
}

void Bot::app_detail(Id uid, Id target)
{
    require(uid);
    auto a = s_.application(target);
    if (text(a, "status") != "pending")
    {
        throw RuleError("Нет ожидающей заявки.");
    }
    ScreenText display("");
    append_user(display, target, true);
    display.body += "\n" + place(a) + "\n" + method_name(text(a, "method")) + "\nПодана " +
        date_text(n(a, "submitted"));
    send(uid, std::move(display),
         {row(button("Подтвердить после проверки", "review:" + idstr(target))),
          row(button("Отклонить", "rejectask:" + idstr(target))), row(button("Администрирование", "admin"))});
}

void Bot::manual_prompt(Id actor, O state, std::string_view step, std::string_view error)
{
    require(actor);
    // Каждому экрану соответствует новый идентификатор: старые кнопки не меняют текущий черновик.
    auto nonce = random_hex(8);
    state["step"] = step;
    state["nonce"] = nonce;
    state.erase("date");
    state.erase("revision");
    state.erase("manual");
    A rows;
    std::string msg;
    if (step == "manual_target")
    {
        state.erase("target");
        state.erase("picked");
        state.erase("request_id");
        navigation_[actor].picked_account = {};
        state.erase("house");
        state.erase("apartment");
        state.erase("method");
        msg = "Кого подтверждаем?\n\nВыберите аккаунт в Telegram: поиск по имени, @username или контактам. "
              "Предварительный запуск бота пользователем не требуется.\n"
              "Для известного аккаунта также можно ввести числовой Telegram ID.";
        rows.push_back(row(button("Подтвердить себя", "manual_self:" + nonce)));
        rows.push_back(row(button("Выбрать пользователя", "manual_pick:" + nonce)));
    }
    else if (step == "manual_pick")
    {
        const Id request = std::stoll(random_hex(4), nullptr, 16) & 0x7fffffff;
        state["request_id"] = request;
        s_.flow(actor, state);
        msg = "Выберите пользователя в Telegram или нажмите «Отмена выбора».";
        const auto base = msg;
        if (!error.empty()) msg += "\n\nОшибка: " + std::string(error);
        send(actor, msg, {}, 0,
             O{{"keyboard", A{row(O{{"text", "Выбрать аккаунт"},
                                   {"request_users", O{{"request_id", request}, {"user_is_bot", false},
                                                       {"max_quantity", 1}, {"request_name", true},
                                                       {"request_username", true}}}}),
                              row(O{{"text", "Отмена выбора"}})}},
               {"resize_keyboard", true}, {"one_time_keyboard", true}});
        if (!error.empty()) navigation_[actor].content["text"] = base;
        return;
    }
    else if (step == "manual_house")
    {
        state.erase("house");
        state.erase("apartment");
        state.erase("method");
        auto target = n(state, "target");
        auto name = label(target);
        const auto& selected = navigation_[actor].picked_account;
        if (b(state, "picked") && n(selected, "id") == target)
        {
            auto selected_name = trim(text(selected, "first_name") + " " + text(selected, "last_name"));
            if (!selected_name.empty()) name = selected_name;
        }
        msg = "Собственник: " + name + "\nВыберите дом:";
        for (const auto& kv : cfg_.houses)
        {
            rows.push_back(
                row(button(str(kv.value()), "manual_house:" + nonce + ":" + std::string(kv.key()))));
        }
    }
    else if (step == "manual_apartment")
    {
        state.erase("apartment");
        state.erase("method");
        msg = house(text(state, "house")) + "\nВведите номер квартиры, например 137 или 137А.";
    }
    else if (step == "manual_method")
    {
        state.erase("method");
        msg = place(state) + "\nКак проверены документы?";
        rows.push_back(row(button("ЕГРН предъявлена лично", "manual_method:" + nonce + ":personal")));
        rows.push_back(row(button("Получена копия ЕГРН онлайн", "manual_method:" + nonce + ":online")));
    }
    else if (step == "manual_date")
    {
        msg = "Введите дату выдачи выписки ЕГРН в формате ДД.ММ.ГГГГ.\n"
            "Выписка должна быть не старше трёх календарных месяцев.";
    }
    else
    {
        throw RuleError("Начните ручную верификацию заново.");
    }
    if (step != "manual_target")
    {
        rows.push_back(row(button("Назад", "manual_back:" + nonce)));
    }
    rows.push_back(row(button("Отмена", "manual_cancel:" + nonce)));
    s_.flow(actor, state);
    const auto base = msg;
    if (!error.empty()) msg += "\n\nОшибка: " + std::string(error);
    send(actor, msg, rows);
    if (!error.empty()) navigation_[actor].content["text"] = base;
}

void Bot::manual_callback(Id actor, const std::vector<std::string>& a)
{
    require(actor);
    auto f = s_.flow(actor);
    const auto step = text(f, "step");
    const bool final = step == "verify_confirm" && b(f, "manual");
    const auto cmd = a[0];
    require_size(a, cmd == "manual_house" || cmd == "manual_method" ? 3 : 2);
    if ((!step.starts_with("manual_") && !final) || text(f, "nonce") != a[1])
    {
        throw RuleError("Эта кнопка устарела. Используйте последнее сообщение ручной верификации.");
    }
    auto state = f.as_object();
    if (cmd == "manual_cancel")
    {
        admin_menu(actor);
    }
    else if (cmd == "manual_back")
    {
        if (final)
        {
            manual_prompt(actor, state, text(f, "method") == "online" ? "manual_date" : "manual_method");
        }
        else if (step == "manual_date")
        {
            manual_prompt(actor, state, "manual_method");
        }
        else if (step == "manual_method")
        {
            manual_prompt(actor, state, "manual_apartment");
        }
        else if (step == "manual_apartment")
        {
            manual_prompt(actor, state, "manual_house");
        }
        else if (step == "manual_house")
        {
            manual_prompt(actor, state, "manual_target");
        }
        else
        {
            throw RuleError("Вы на первом шаге.");
        }
    }
    else if (cmd == "manual_pick" && step == "manual_target")
    {
        manual_prompt(actor, state, "manual_pick");
    }
    else if (cmd == "manual_self" && step == "manual_target")
    {
        state["target"] = actor;
        state.erase("picked");
        navigation_[actor].picked_account = {};
        manual_prompt(actor, state, "manual_house");
    }
    else if (cmd == "manual_house" && step == "manual_house")
    {
        house(a[2]);
        state["house"] = a[2];
        manual_prompt(actor, state, "manual_apartment");
    }
    else if (cmd == "manual_method" && step == "manual_method")
    {
        if (a[2] == "personal")
        {
            verify_prompt(actor, n(f, "target"), text(f, "house"), text(f, "apartment"), "personal", "", 0,
                          true);
        }
        else if (a[2] == "online")
        {
            state["method"] = "online";
            manual_prompt(actor, state, "manual_date");
        }
        else
        {
            throw RuleError("Выберите способ проверки кнопкой.");
        }
    }
    else
    {
        throw RuleError("Эта кнопка устарела. Используйте последнее сообщение ручной верификации.");
    }
}

void Bot::verify_prompt(Id actor, Id target, std::string h, std::string a, std::string method,
                        std::string date, Id revision, bool manual)
{
    require(actor);
    const auto previous = s_.flow(actor);
    const bool picked = manual && n(previous, "target") == target && b(previous, "picked");
    const auto account = manual_account(actor, target, picked);
    house(h);
    a = cfg_.checked_apartment(h, a);
    if (method != "personal" && method != "online")
    {
        throw RuleError("Способ: personal или online.");
    }
    if (method == "online")
    {
        document_date(date, s_.time());
    }
    else
    {
        date.clear();
    }
    auto nonce = random_hex(8);
    // Подтверждение двухфазное: здесь сохраняем только черновик, запись собственника — по verifyok.
    s_.flow(actor, O{{"step", "verify_confirm"},
                     {"target", target},
                     {"house", h},
                     {"apartment", a},
                     {"method", method},
                     {"date", date},
                     {"revision", revision},
                     {"manual", manual},
                     {"picked", picked},
                     {"nonce", nonce}});
    const auto limit = s_.apartment_owner_limit(h, a);
    const auto used = s_.apartment_owner_count(h, a, target);
    A rows;
    if ((limit && used < limit) || (!limit && !cfg_.has_apartments(h)))
        rows.push_back(row(button("Подтверждаю собственника", "verifyok:" + nonce)));
    rows.push_back(row(button(limit ? "Изменить число собственников" : "Указать число собственников",
                              "verify_limit:" + nonce)));
    if (manual)
    {
        rows.push_back(row(button("Назад", "manual_back:" + nonce)));
    }
    rows.push_back(row(button("Отмена", manual ? "manual_cancel:" + nonce : "menu")));
    ScreenText display("Подтвердите: личность, Telegram ID и право собственности проверены; согласие получено.\n");
    auto name = trim(text(account, "first_name") + " " + text(account, "last_name"));
    if (utf8_length(name) > 100 || name.empty()) name = label(target);
    for (auto& c : name) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    auto username = text(account, "username");
    if (!username.empty() && username.size() <= 32 &&
        username.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos &&
        name.find("@" + username) == std::string::npos)
    {
        name += " (@" + username + ")";
    }
    display.entities.push_back(O{{"type", "text_link"}, {"offset", utf16_size(display.body)},
                                 {"length", utf16_size(name)}, {"url", "tg://user?id=" + idstr(target)}});
    display.body += name + " (ID " + idstr(target) + ")";
    display.body += "\n" + house(h) + ", кв. " + a + "\n" + method_name(method) +
        (date.empty() ? "" : "\nДата выписки: " + date);
    display.body += "\nСобственников в реестре (без выбранного): " + idstr(used) +
        "\nЧисло собственников по документам: " + (limit ? idstr(limit) : "не задано");
    if (!cfg_.has_apartments(h)) display.body += "\nСправочник квартир корпуса пока не заполнен.";
    if (limit && used >= limit) display.body += "\nЛимит достигнут. Проверьте документы и записи собственников.";
    if (!limit && cfg_.has_apartments(h)) display.body += "\nУкажите число собственников по проверенным документам.";
    send(actor, std::move(display), rows);
}

void Bot::pause()
{
    s_.set("enforce", 0);
    s_.set("arm_until", 0);
}

void Bot::count_check()
{
    if (!s_.number("snapshot_at"))
    {
        throw RuleError("Не импортирован проверенный состав участников.");
    }
    auto local = n(s_.one("SELECT COUNT(*) AS cnt FROM users WHERE present=1"), "cnt");
    auto remote = num(api_.call("getChatMemberCount", {{"chat_id", cfg_.group}}));
    if (local != remote || remote <= 0)
    {
        throw RuleError("Состав не совпадает: реестр " + idstr(local) + ", Telegram " + idstr(remote) +
                        ". Нужен новый импорт.");
    }
}

A Bot::candidates()
{
    A out;
    for (const auto& u : s_.all("SELECT id FROM users WHERE present=1 ORDER BY id"))
    {
        auto id = n(u, "id");
        auto reason = s_.exclusion_reason(id);
        if (!reason.empty())
        {
            out.push_back(O{{"id", id},
                            {"reason", reason}});
        }
    }
    return out;
}

std::string Bot::preview_hash()
{
    // Код включения контроля привязан не только к количеству, но и к идентичности состава и кандидатов.
    return digest(
        json::serialize(O{{"snapshot", s_.number("snapshot_at")},
                          {"end", s_.number("primary_end")},
                          {"candidates", candidates()},
                          {"present", s_.all("SELECT id FROM users WHERE present=1 ORDER BY id")}}));
}

void Bot::list_candidates(Id uid, Id page, std::string prefix)
{
    require(uid, true);
    auto list = candidates();
    std::string msg = std::move(prefix) +
        "Кандидаты на исключение: " + idstr(list.size()) + ". Страница " + idstr(page + 1) + ".\n";
    auto start = std::size_t(page) * 25;
    for (std::size_t i = start; i < list.size() && i < start + 25; ++i)
    {
        msg += idstr(n(list[i], "id")) + " — " + text(list[i], "reason") + "\n";
    }
    send(uid, msg);
}

void Bot::command(Id uid, const std::vector<std::string>& args)
{
    auto cmd = args[0];
    if (cmd == "/help" || cmd == "/admin")
    {
        require(uid);
        send(uid, "/apps — заявки\n/verify ID ДОМ КВАРТИРА personal\n/verify ID ДОМ КВАРТИРА online "
             "ГГГГ-ММ-ДД\n/reject ID — отказ\n/revokeowner ID — отзыв\n/find ID/@имя — реестр\n/owners "
             "[страница] — собственники\n/recs [страница] — рекомендации\n/delegate ID, /undelegate ID "
             "— полномочия\n/link — приглашение с заявкой\n/begin ДНИ — первичная проверка\n/extend ДНИ "
             "— продлить общий срок\n/grace ID ДНИ — отсрочка\n/preview, /candidates СТР, /arm КОД, "
             "/pause\n/block ID, /unblock ID\n/set КЛЮЧ ЧИСЛО — сроки\n/ownerlimit ДОМ КВАРТИРА ЧИСЛО — лимит собственников\n/status — состояние");
        return;
    }
    if (cmd == "/verify")
    {
        require(uid);
        if (args.size() != 5 && args.size() != 6)
        {
            throw RuleError("/verify ID ДОМ КВАРТИРА personal или online ГГГГ-ММ-ДД");
        }
        if ((args[4] == "personal" && args.size() != 5) || (args[4] == "online" && args.size() != 6))
        {
            throw RuleError("Неверный формат даты или способа проверки.");
        }
        verify_prompt(uid, manual_target(args[1]), args[2], args[3], args[4], args.size() == 6 ? args[5] : "");
        return;
    }
    if (cmd == "/ownerlimit")
    {
        require(uid);
        require_size(args, 4);
        const auto apartment = cfg_.checked_apartment(args[1], args[2]);
        const auto limit = integer(args[3], 1, 100000);
        s_.set_apartment_owner_limit(uid, args[1], apartment, limit);
        s_.flow(uid, O{});
        send(uid, house(args[1]) + ", кв. " + apartment + "\nЧисло собственников по документам: " + idstr(limit),
             {row(button("Администрирование", "admin")), row(button("Главное меню", "menu"))});
        return;
    }
    if (cmd == "/apps")
    {
        require(uid);
        A rows;
        for (const auto& a :
             s_.all("SELECT * FROM applications WHERE status='pending' ORDER BY submitted LIMIT 40"))
        {
            rows.push_back(row(
                button(label(n(a, "user_id")) + " — " + place(a), "app:" + idstr(n(a, "user_id")))));
        }
        rows.push_back(row(button("Администрирование", "admin")));
        rows.push_back(row(button("Главное меню", "menu")));
        send(uid, "Ожидающие заявки (первые 40):", rows);
        return;
    }
    if (cmd == "/reject")
    {
        require(uid);
        require_size(args, 2);
        auto target = uid_value(args[1]);
        app_detail(uid, target);
        return;
    }
    if (cmd == "/owners" || cmd == "/recs")
    {
        require(uid);
        if (args.size() > 2)
        {
            throw RuleError("Укажите страницу, начиная с 0.");
        }
        auto page = args.size() == 2 ? integer(args[1], 0, 100000) : 0;
        ScreenText msg(cmd == "/owners" ? "Собственники:\n" : "Рекомендации:\n");
        if (cmd == "/owners")
        {
            for (auto& o : s_.all("SELECT * FROM owners ORDER BY user_id LIMIT 20 OFFSET ?", {page * 20}))
            {
                append_user(msg, n(o, "user_id"));
                msg.body += " — " + place(o) + " — " +
                    (exists(s_.active_owner(n(o, "user_id")))
                         ? "до " + date_text(n(o, "expires"))
                         : "не действует") +
                    " — " + (n(s_.user(n(o, "user_id")), "present") == 1 ? "в группе" :
                               n(s_.user(n(o, "user_id")), "present") == 0 ? "вне группы" : "членство неизвестно") +
                    "\n";
            }
        }
        else
        {
            for (auto& r :
                 s_.all("SELECT * FROM recommendations ORDER BY id DESC LIMIT 20 OFFSET ?", {page * 20}))
            {
                msg.body += "№" + idstr(n(r, "id")) + " ";
                append_user(msg, n(r, "sponsor"));
                msg.body += " → ";
                append_user(msg, n(r, "candidate"));
                msg.body += " " + cat_name(text(r, "category")) + " " +
                    rec_status(text(r, "status"), b(r, "accepted")) + "\n";
            }
        }
        send(uid, msg);
        return;
    }
    if (cmd == "/find")
    {
        require(uid);
        require_size(args, 2);
        auto target = args[1].starts_with('@') ? registry_target(args[1]) : uid_value(args[1]);
        auto u = s_.user(target), o = s_.owner(target);
        ScreenText display("");
        append_user(display, target, true);
        auto& msg = display.body;
        msg += "\nДопуск: " + std::string(s_.eligible(target) ? "да" : "нет") +
               "; членство: " + text(u, "status");
        if (exists(o))
        {
            msg += "\n" + place(o) + "; до " + date_text(n(o, "expires"));
            const auto h = text(o, "house");
            try
            {
                const auto apartment = cfg_.checked_apartment(h, text(o, "apartment"));
                if (const auto floor = cfg_.apartment_floor(h, apartment)) msg += "\nЭтаж: " + idstr(*floor);
                const auto limit = s_.apartment_owner_limit(h, apartment);
                msg += "\nСобственников квартиры (неотозванные записи): " + idstr(s_.apartment_owner_count(h, apartment)) +
                    " из " + (limit ? idstr(limit) : "не задано");
            }
            catch (const RuleError&) { msg += "\nАдрес требует сверки со справочником."; }
        }
        for (const auto& r : s_.all("SELECT * FROM recommendations WHERE (sponsor=? OR candidate=?) AND "
                                    "status IN ('active','claimed','open') LIMIT 40",
                                    {target, target}))
        {
            msg += "\n№" + idstr(n(r, "id")) + " ";
            append_user(display, n(r, "sponsor"));
            msg += " → ";
            append_user(display, n(r, "candidate"));
            msg += " " + cat_name(text(r, "category")) + " " + rec_status(text(r, "status"), b(r, "accepted"));
        }
        send(uid, std::move(display));
        return;
    }
    if (cmd == "/status")
    {
        admin_status(uid);
        return;
    }
    // Остальные команды относятся исключительно к владельцу, а не делегированному администратору.
    require(uid, true);
    if (cmd == "/delegate" || cmd == "/undelegate")
    {
        require_size(args, 2);
        auto target = uid_value(args[1]);
        if (cmd == "/delegate")
        {
            auto m = live(target);
            if (text(m, "status") != "administrator" || b(get(m, "user"), "is_bot") ||
                b(s_.user(target), "blocked"))
            {
                throw RuleError("Нужен действующий администратор-человек.");
            }
            s_.execute("INSERT OR IGNORE INTO admins VALUES (?)", {target});
        }
        else
        {
            s_.execute("DELETE FROM admins WHERE user_id=?", {target});
        }
        s_.audit(uid, cmd.substr(1), target);
        send(uid, "Полномочия обновлены.");
        return;
    }
    if (cmd == "/link")
    {
        validate_group();
        auto old = s_.setting("join_link");
        if (!old.empty())
        {
            api_.call("revokeChatInviteLink",
                      {{"chat_id", cfg_.group},
                       {"invite_link", old}});
        }
        auto result = api_.call(
            "createChatInviteLink",
            {{"chat_id", cfg_.group},
             {"name", "Проверенные участники"},
             {"creates_join_request", true}});
        auto url = text(result, "invite_link");
        if (url.empty())
        {
            throw RuleError("Telegram не вернул ссылку.");
        }
        s_.set("join_link", url);
        send(uid, "Новая ссылка с заявкой создана. QR-код должен вести на бота: " + start_url_ +
                  "\nСтарые приглашения других администраторов отзовите вручную.");
        return;
    }
    if (cmd == "/begin")
    {
        if (args.size() > 2)
        {
            throw RuleError("/begin ДНИ");
        }
        auto days = args.size() == 2 ? integer(args[1], 1, 365) : s_.number("primary_days");
        validate_group();
        check_poll_gap();
        count_check();
        if (s_.number("primary_end"))
        {
            throw RuleError("Кампания уже начата. /extend для продления.");
        }
        pause();
        Store::Tx tx(s_);
        // Отмечаем только участников на момент запуска кампании; новые входы отсрочку не получают.
        s_.execute("UPDATE users SET legacy=1 WHERE present=1");
        s_.set("primary_end", s_.time() + days * DAY);
        s_.audit(uid, "begin");
        tx.commit();
        send(cfg_.group, "Начата обязательная верификация. Срок: " + date_text(s_.number("primary_end")) +
                         ". Откройте бота: " + start_url_);
        send(uid, "Кампания начата. Автоисключение выключено.");
        return;
    }
    if (cmd == "/extend")
    {
        require_size(args, 2);
        auto end = s_.number("primary_end");
        if (!end)
        {
            throw RuleError("Кампания не начата.");
        }
        pause();
        s_.set("primary_end", std::max(end, s_.time()) + integer(args[1], 1, 365) * DAY);
        s_.audit(uid, "extend");
        send(uid, "Новый срок: " + date_text(s_.number("primary_end")) + ". Автоисключение выключено.");
        return;
    }
    if (cmd == "/grace")
    {
        require_size(args, 3);
        auto target = uid_value(args[1]);
        s_.ensure(target);
        s_.execute("UPDATE users SET grace_until=? WHERE id=?",
                   {s_.time() + integer(args[2], 1, 365) * DAY, target});
        s_.audit(uid, "grace", target);
        send(uid, "Отсрочка назначена.");
        return;
    }
    if (cmd == "/candidates")
    {
        if (args.size() > 2)
        {
            throw RuleError("/candidates СТР");
        }
        list_candidates(uid, args.size() == 2 ? integer(args[1], 0, 100000) : 0);
        return;
    }
    if (cmd == "/preview")
    {
        pause();
        validate_group();
        check_poll_gap();
        count_check();
        if (!s_.number("primary_end") || s_.time() < s_.number("primary_end"))
        {
            throw RuleError("Дождитесь окончания первичной проверки.");
        }
        s_.expire();
        // Включение требует свежего предварительного просмотра, ограниченного десятью минутами.
        auto code = random_hex(4);
        s_.set("arm_hash", digest(code));
        s_.set("arm_preview", preview_hash());
        s_.set("arm_until", s_.time() + 600);
        list_candidates(uid, 0, "Сохраните код перед переходом к другим страницам /candidates. Код действует 10 минут: /arm " + code +
                  "\nПеред включением проверьте резервную копию и удаление истории сообщений на тестовой "
                  "группе.\n\n");
        return;
    }
    if (cmd == "/arm")
    {
        require_size(args, 2);
        validate_group();
        check_poll_gap();
        count_check();
        s_.expire();
        if (!s_.number("primary_end") || s_.time() < s_.number("primary_end") ||
            s_.number("arm_until") <= s_.time() || s_.setting("arm_hash") != digest(args[1]) ||
            s_.setting("arm_preview") != preview_hash())
        {
            pause();
            throw RuleError("Код истёк или состав изменился. Получите новый /preview.");
        }
        // Разрешение одноразовое: повторное включение требует нового просмотра.
        s_.set("enforce", 1);
        s_.set("arm_until", 0);
        s_.audit(uid, "arm");
        send(uid, "Автоисключение включено. /pause — остановить.");
        return;
    }
    if (cmd == "/pause")
    {
        pause();
        s_.audit(uid, "pause");
        send(uid, "Автоисключение выключено.");
        return;
    }
    if (cmd == "/block" || cmd == "/unblock" || cmd == "/revokeowner")
    {
        require_size(args, 2);
        auto target = uid_value(args[1]);
        if (target == cfg_.owner || target == n(me_, "id"))
        {
            throw RuleError("Владелец и бот защищены.");
        }
        auto m = live(target);
        if (privileged(m))
        {
            throw RuleError("Сначала снимите административные полномочия в Telegram.");
        }
        auto nonce = random_hex(8);
        s_.flow(uid,
                O{{"step", "admin_action"},
                  {"action", cmd},
                  {"target", target},
                  {"nonce", nonce}});
        send(uid,
             "Подтвердите " + cmd + " для ID " + idstr(target) +
             ". Отзыв/блокировка прекращает рекомендации.",
             {row(button("Подтвердить", "adminok:" + nonce)), row(button("Отмена", "menu"))});
        return;
    }
    if (cmd == "/set")
    {
        require_size(args, 3);
        if (!defaults.contains(args[1]))
        {
            throw RuleError("Неизвестный параметр срока.");
        }
        s_.set(args[1], integer(args[2], 1, args[1] == "invite_hours" ? 720 : 3650));
        s_.audit(uid, "set", 0, args[1]);
        send(uid, "Срок обновлён для будущих операций.");
        return;
    }
    throw RuleError("Неизвестная команда. /help — список команд.");
}

void Bot::callback(Id uid, std::string_view data)
{
    auto a = split(data, ':');
    if (a.empty())
    {
        return;
    }
    auto cmd = a[0];
    auto u = s_.user(uid);
    auto f = s_.flow(uid);
    auto step = text(f, "step");
    // При переходе по ссылке сначала получаем согласие; черновик содержит только хеш секрета.
    if (cmd == "consent")
    {
        s_.consent(uid);
        if (exists(screen_.account))
        {
            s_.observe(screen_.account, true);
        }
        if (step == "claim")
        {
            claim(uid, text(f, "hash"));
            return;
        }
        open_view(uid, "menu");
        return;
    }
    if (cmd == "decline")
    {
        s_.flow(uid, O{});
        send(uid, "Без согласия проверка не проводится. /start — вернуться.");
        return;
    }
    if (profile_callback(uid, a))
    {
        return;
    }
    if (!exists(get(u, "consent_at")))
    {
        policy(uid);
        return;
    }
    if (b(u, "blocked"))
    {
        send(uid, "Доступ заблокирован.");
        return;
    }
    if (cmd == "navback")
    {
        require_size(a, 2);
        previous_view(uid, a[1]);
        return;
    }
    if (cmd == "residents" || cmd == "resident")
    {
        require(uid);
        require_size(a, 2);
        open_view(uid, cmd + ":" + idstr(cmd == "residents" ? integer(a[1], 0, 100000) : uid_value(a[1])));
        return;
    }
    if (cmd == "menu" || cmd == "mydata" || cmd == "myrecs" || cmd == "incoming" ||
        cmd == "admin" || cmd == "apps" || cmd == "owners" || cmd == "registryrecs" ||
        cmd == "status" || cmd == "rec" || cmd == "app")
    {
        if (cmd == "rec" || cmd == "app")
        {
            require_size(a, 2);
            open_view(uid, cmd + ":" + idstr(uid_value(a[1])));
        }
        else
        {
            require_size(a, 1);
            open_view(uid, cmd);
        }
        return;
    }

    if (cmd == "apply")
    {
        application(uid);
        return;
    }
    if (cmd == "house")
    {
        require_size(a, 2);
        if (step != "house")
        {
            throw RuleError("Начните подачу заявки заново.");
        }
        house(a[1]);
        s_.flow(uid,
                O{{"step", "apartment"},
                  {"house", a[1]}});
        send(uid, "Введите номер квартиры.", back());
        return;
    }
    if (cmd == "method")
    {
        require_size(a, 2);
        if (step != "method")
        {
            throw RuleError("Начните подачу заявки заново.");
        }
        s_.apply(uid, text(f, "house"), cfg_.checked_apartment(text(f, "house"), text(f, "apartment")), a[1]);
        s_.flow(uid, O{});
        send(uid,
             "Заявка принята. " +
             std::string(a[1] == "personal"
                             ? "Лично покажите владельцу выписку ЕГРН."
                             : "Пришлите владельцу в личные сообщения электронную или сканированную "
                             "копию ЕГРН не старше трёх календарных месяцев.") +
             "\nСообщите Telegram ID: " + idstr(uid) + ". В бот документы не отправляйте.",
             {row(link("Связаться с владельцем", contact_url_)), row(button("Главное меню", "menu"))});
        notify(cfg_.owner, "Новая заявка: " + label(uid) + "\n" + place(s_.application(uid)),
               {row(button("Рассмотреть", "app:" + idstr(uid)))});
        for (const auto& admin : s_.all("SELECT user_id FROM admins"))
        {
            auto id = n(admin, "user_id");
            if (role(id) == "admin")
            {
                notify(id, "Новая заявка: " + label(uid),
                       {row(button("Рассмотреть", "app:" + idstr(uid)))});
            }
        }
        return;
    }
    if (cmd == "newrec")
    {
        category_menu(uid);
        return;
    }
    if (cmd == "change")
    {
        require_size(a, 2);
        category_menu(uid, uid_value(a[1]));
        return;
    }
    if (cmd == "rec_back" || cmd == "rec_cancel")
    {
        require_size(a, 2);
        if ((step != "category" && step != "reason" && step != "pledge") ||
            text(f, "nonce").empty() || text(f, "nonce") != a[1])
        {
            throw RuleError("Эта кнопка устарела. Используйте последний экран рекомендации.");
        }
        if (cmd == "rec_cancel")
        {
            menu(uid);
        }
        else if (step == "reason" || step == "pledge")
        {
            category_menu(uid, n(f, "rid"));
        }
        else
        {
            throw RuleError("Вы на первом шаге.");
        }
        return;
    }
    if (cmd == "category")
    {
        require_sponsor(uid);
        // Незавершённый диалог прежней версии не содержал nonce; принимаем старую кнопку только для него.
        auto old = text(f, "nonce").empty();
        require_size(a, old ? 3 : 4);
        auto rid = integer(a[1], 0, INT64_MAX);
        if (step != "category" || n(f, "rid") != rid || !categories.contains(a[2]) ||
            (!old && text(f, "nonce") != a[3]))
        {
            throw RuleError("Начните выбор категории заново.");
        }
        if (a[2] == "other")
        {
            auto nonce = random_hex(8);
            s_.flow(uid,
                    O{{"step", "reason"},
                      {"rid", rid},
                      {"nonce", nonce}});
            send(uid, "Введите основание (1–160 символов).",
                 {row(button("Назад", "rec_back:" + nonce)), row(button("Отмена", "rec_cancel:" + nonce))});
        }
        else
        {
            pledge(uid, rid, a[2], "");
        }
        return;
    }
    if (cmd == "pledge")
    {
        require_sponsor(uid);
        require_size(a, 2);
        if (step != "pledge" || text(f, "nonce") != a[1])
        {
            throw RuleError("Начните рекомендацию заново.");
        }
        auto rid = n(f, "rid");
        // Один сценарий выбора категории обслуживает как создание ссылки, так и изменение существующей записи.
        if (rid)
        {
            auto target = s_.change_rec(uid, rid, text(f, "category"), text(f, "reason"));
            s_.flow(uid, O{});
            notify(target, "Собственник предложил изменить категорию рекомендации.",
                   {row(button("Просмотреть", "rec:" + idstr(rid)))});
            send(uid, "Предложение отправлено.", back());
        }
        else
        {
            auto [new_id, token] = s_.new_invite(uid, text(f, "category"), text(f, "reason"));
            s_.flow(uid, O{});
            auto url = start_url_ + "?start=r_" + token;
            send(uid,
                 "Приглашение №" + idstr(new_id) + ". Передайте ссылку только этому человеку.\n" +
                 url + "\nДействует " + idstr(s_.number("invite_hours")) +
                 " ч. После согласия кандидата подтвердите его.",
                 {row(link("Поделиться приглашением", "https://t.me/share/url?url=" + url_encode(url) +
                                                      "&text=" + url_encode(
                                                          "Индивидуальное приглашение в закрытую группу жителей ЖК."))),
                  row(button("Отозвать приглашение", "revokeask:" + idstr(new_id))),
                  row(button("Мои рекомендации", "myrecs")), row(button("Главное меню", "menu"))}, new_id);
        }
        return;
    }

    if (cmd == "accept")
    {
        require_size(a, 2);
        auto rid = uid_value(a[1]);
        const auto rec = s_.rec(rid);
        if (n(rec, "candidate") != uid)
        {
            throw RuleError("Приглашение недоступно.");
        }
        require_sponsor(n(rec, "sponsor"));
        auto sponsor = s_.accept(uid, rid);
        notify(sponsor, "Кандидат " + label(uid) + " подтвердил категорию.",
               {row(button("Просмотреть кандидата", "rec:" + idstr(rid)))});
        show_rec(uid, rid);
        return;
    }
    if (cmd == "confirm")
    {
        require_size(a, 2);
        require_sponsor(uid);
        auto rid = uid_value(a[1]), candidate = s_.confirm(uid, rid);
        auto url = s_.setting("join_link");
        auto state = s_.user(candidate);
        A rows;
        if (url.empty())
        {
            rows.push_back(row(button("Попробовать снова", "join")));
        }
        else if (b(state, "managed_ban") || text(state, "status") == "kicked")
        {
            // Ранее исключённому участнику нужен штатный путь проверки и снятия только своей блокировки.
            rows.push_back(row(button("Войти в группу", "join")));
        }
        else
        {
            rows.push_back(row(link("Войти в группу", url)));
        }
        rows.push_back(row(button("Главное меню", "menu")));
        notify(candidate, "Рекомендация подтверждена.", rows);
        show_rec(uid, rid);
        return;
    }
    if (cmd == "decide")
    {
        require_size(a, 4);
        const auto rid = uid_value(a[1]);
        const auto rec = s_.rec(rid);
        if (n(rec, "candidate") != uid)
        {
            throw RuleError("Предложение недоступно.");
        }
        require_sponsor(n(rec, "sponsor"));
        s_.decide_change(uid, rid, integer(a[2], 1, INT64_MAX), integer(a[3], 0, 1) == 1);
        show_rec(uid, uid_value(a[1]));
        return;
    }
    if (cmd == "renew")
    {
        require_size(a, 2);
        require_sponsor(uid);
        s_.renew_rec(uid, uid_value(a[1]));
        show_rec(uid, uid_value(a[1]));
        return;
    }
    if (cmd == "revokeask")
    {
        require_size(a, 2);
        auto rid = uid_value(a[1]);
        s_.expire();
        auto r = s_.rec(rid);
        if (uid != n(r, "candidate") && uid != n(r, "sponsor"))
        {
            throw RuleError("Недостаточно полномочий.");
        }
        auto status = text(r, "status");
        bool invitation = status == "open" || status == "claimed";
        if (!invitation && status != "active")
        {
            throw RuleError("Рекомендация уже не действует.");
        }
        bool sponsor = uid == n(r, "sponsor");
        const bool reject_candidate = sponsor && status == "claimed" && b(r, "accepted");
        auto action = reject_candidate
                          ? "Отклонить кандидата №"
                          : sponsor
                          ? (invitation ? "Отозвать приглашение №" : "Отозвать рекомендацию №")
                          : (invitation ? "Отказаться от приглашения №" : "Отказаться от рекомендации №");
        send(uid,
             action + idstr(rid) +
             (reject_candidate
                  ? "? Кандидат не получит доступ, место для рекомендации освободится."
                  : invitation
                  ? "? Ссылка перестанет действовать, место для рекомендации освободится."
                  : "? При отсутствии другого основания участник утратит доступ."),
             {row(button(reject_candidate ? "Отклонить" : sponsor ? "Отозвать" : "Отказаться",
                         "revoke:" + idstr(rid) + (invitation ? ":invite" : ":active"))),
              row(button("Отмена", "rec:" + idstr(rid)))});
        return;
    }
    if (cmd == "revoke")
    {
        if (a.size() != 2 && a.size() != 3)
        {
            throw RuleError("Повторите выбор рекомендации.");
        }
        auto rid = uid_value(a[1]);
        s_.expire();
        auto r = s_.rec(rid);
        auto status = text(r, "status");
        // Старые кнопки предупреждали об утрате доступа. Для новых проверяем, что предупреждение
        // всё ещё соответствует состоянию: приглашение могло стать действующей рекомендацией.
        if (a.size() == 3 && !((a[2] == "active" && status == "active") ||
                               (a[2] == "invite" && (status == "open" || status == "claimed"))))
        {
            throw RuleError(
                "Состояние рекомендации изменилось. Откройте её и подтвердите действие повторно.");
        }
        auto candidate = s_.revoke_rec(uid, rid);
        auto other = uid == candidate ? n(r, "sponsor") : candidate;
        if (other)
        {
            notify(other, uid == n(r, "sponsor") && status == "claimed" && b(r, "accepted")
                              ? "Собственник отклонил вашу кандидатуру."
                              : "Рекомендация №" + idstr(rid) + " отозвана.");
        }
        send(uid, (uid == n(r, "sponsor") && status == "claimed" && b(r, "accepted"))
                      ? "Кандидат отклонён."
                      : status == "active"
                      ? "Рекомендация отозвана."
                      : "Приглашение отозвано.",
             {row(button(uid == n(r, "sponsor") ? "Мои рекомендации" : "Мои основания для доступа",
                         uid == n(r, "sponsor") ? "myrecs" : "incoming")),
              row(button("Главное меню", "menu"))});
        return;
    }
    if (cmd == "ownrenewask")
    {
        send(
            uid,
            "Подтверждаете, что по-прежнему являетесь собственником? Это декларация, не новая проверка ЕГРН.",
            {row(button("Подтверждаю", "ownrenew")), row(button("Отмена", "menu"))});
        return;
    }
    if (cmd == "ownrenew")
    {
        s_.renew_owner(uid);
        menu(uid);
        return;
    }
    if (cmd == "saleask")
    {
        send(uid, "Утратили право собственности? Статус и все ваши рекомендации будут отозваны.",
             {row(button("Подтверждаю утрату", "sale")), row(button("Отмена", "menu"))});
        return;
    }
    if (cmd == "sale")
    {
        s_.revoke_owner(uid, uid);
        for (const auto& p : s_.clear_stale_profile_addresses()) invalidate_directory(n(p, "user_id"));
        notify(cfg_.owner, "Собственник " + label(uid) + " сообщил об утрате собственности.");
        menu(uid);
        return;
    }
    if (cmd == "join")
    {
        access(uid, true);
        return;
    }

    if (cmd == "manual")
    {
        manual_prompt(uid, O{}, "manual_target");
        return;
    }
    if (cmd.starts_with("manual_"))
    {
        manual_callback(uid, a);
        return;
    }

    if (cmd == "review")
    {
        require(uid);
        require_size(a, 2);
        auto target = uid_value(a[1]);
        auto app = s_.application(target);
        if (text(app, "status") != "pending")
        {
            throw RuleError("Заявка уже обработана.");
        }
        if (text(app, "method") == "online")
        {
            s_.flow(uid,
                    O{{"step", "docdate"},
                      {"target", target},
                      {"revision", n(app, "revision")}});
            send(uid, "Введите дату выдачи проверенной выписки ГГГГ-ММ-ДД.", back());
        }
        else
        {
            verify_prompt(uid, target, text(app, "house"), text(app, "apartment"), "personal", "",
                          n(app, "revision"));
        }
        return;
    }
    if (cmd == "verify_limit" || cmd == "verify_limit_back")
    {
        require(uid);
        require_size(a, 2);
        if (text(f, "nonce") != a[1] ||
            (cmd == "verify_limit" ? step != "verify_confirm" : step != "verify_owner_limit"))
            throw RuleError("Кнопка устарела. Повторите проверку.");
        if (cmd == "verify_limit_back")
            verify_prompt(uid, n(f, "target"), text(f, "house"), text(f, "apartment"),
                          text(f, "method"), text(f, "date"), n(f, "revision"), b(f, "manual"));
        else
        {
            auto next = f.as_object();
            next["step"] = "verify_owner_limit";
            next["nonce"] = random_hex(8);
            s_.flow(uid, next);
            send(uid, place(f) + "\nУкажите общее число собственников по проверенным документам. "
                 "Оно будет сохранено для квартиры, независимо от последующего подтверждения аккаунта. "
                 "Учитывайте и тех, кто не вступает в чат.",
                 {row(button("Назад", "verify_limit_back:" + text(next, "nonce"))), row(button("Отмена", "admin"))});
        }
        return;
    }
    if (cmd == "verifyok")
    {
        require(uid);
        require_size(a, 2);
        if (step != "verify_confirm" || text(f, "nonce") != a[1])
        {
            throw RuleError("Повторите проверку.");
        }
        auto target = n(f, "target");
        // Повторно проверяем редакцию заявки: другой администратор мог уже принять решение.
        if (n(f, "revision"))
        {
            auto app = s_.application(target);
            if (text(app, "status") != "pending" || n(app, "revision") != n(f, "revision"))
            {
                throw RuleError("Заявка изменилась. Рассмотрите её повторно.");
            }
        }
        auto account = manual_account(uid, target, b(f, "manual") && b(f, "picked"));
        const auto h = text(f, "house");
        const auto apartment = cfg_.checked_apartment(h, text(f, "apartment"));
        for (const auto& p : s_.clear_stale_profile_addresses()) invalidate_directory(n(p, "user_id"));
        s_.verify(uid, target, h, apartment, text(f, "method"), text(f, "date"), cfg_.has_apartments(h));
        for (const auto& p : s_.clear_stale_profile_addresses()) invalidate_directory(n(p, "user_id"));
        s_.observe(account);
        navigation_[uid].picked_account = {};
        s_.flow(uid, O{});
        if (target != uid)
        {
            notify(target, "Вы подтверждены как собственник.",
                   {row(button("Главное меню", "menu")), row(button("Войти в группу", "join"))});
        }
        send(uid, "Собственник подтверждён: " + label(target) + "\n" + place(s_.owner(target)),
             {row(button("Подтвердить ещё собственника", "manual")),
              row(button("Администрирование", "admin")), row(button("Главное меню", "menu"))});
        return;
    }
    if (cmd == "rejectask")
    {
        require(uid);
        require_size(a, 2);
        auto target = uid_value(a[1]);
        auto app = s_.application(target);
        if (text(app, "status") != "pending")
        {
            throw RuleError("Нет ожидающей заявки.");
        }
        send(uid, "Отклонить заявку " + label(target) + "?",
             {row(button("Отклонить", "reject:" + idstr(target) + ":" + idstr(n(app, "revision")))),
              row(button("Отмена", "admin"))});
        return;
    }
    if (cmd == "reject")
    {
        require(uid);
        require_size(a, 3);
        auto target = uid_value(a[1]);
        if (n(s_.application(target), "revision") != integer(a[2], 1, INT64_MAX))
        {
            throw RuleError("Заявка изменилась.");
        }
        s_.reject(uid, target);
        notify(target, "Заявка отклонена. Свяжитесь с владельцем.");
        send(uid, "Заявка отклонена.", back());
        return;
    }
    if (cmd == "adminok")
    {
        require(uid, true);
        require_size(a, 2);
        if (step != "admin_action" || text(f, "nonce") != a[1])
        {
            throw RuleError("Повторите команду.");
        }
        auto target = n(f, "target");
        auto action = text(f, "action");
        // Права цели могли измениться после показа подтверждения; проверяем их заново.
        if (target == cfg_.owner || target == n(me_, "id") || privileged(live(target)))
        {
            throw RuleError("Администратор защищён.");
        }
        if (action == "/revokeowner")
        {
            s_.revoke_owner(uid, target);
            for (const auto& p : s_.clear_stale_profile_addresses()) invalidate_directory(n(p, "user_id"));
        }
        else if (action == "/block" || action == "/unblock")
        {
            s_.block(uid, target, action == "/block");
            for (const auto& p : s_.clear_stale_profile_addresses()) invalidate_directory(n(p, "user_id"));
        }
        else
        {
            throw RuleError("Неизвестное действие.");
        }
        s_.flow(uid, O{});
        notify(target, "Статус доступа изменён владельцем группы.", back());
        send(uid, "Действие зарегистрировано. Исключение выполняется только при включённом контроле.",
             back());
        return;
    }
    throw RuleError("Кнопка устарела. /start — открыть меню.");
}

void Bot::message(const J& m)
{
    auto chat = get(m, "chat"), user = get(m, "from");
    if (!exists(user) || b(user, "is_bot") || exists(get(m, "sender_chat")))
    {
        return;
    }
    auto uid = n(user, "id");
    auto msg = trim(text(m, "text"));
    auto args = split(msg);
    if (text(chat, "type") != "private")
    {
        return;
    } // Переписка группы не обрабатывается и не сохраняется.
    if (uid <= 0 || n(chat, "id") != uid)
    {
        return;
    }
    s_.observe(user, true);
    // Сервисное сообщение выбора должно соответствовать текущему запросу, а не старому экрану.
    if (exists(get(m, "users_shared")))
    {
        require(uid);
        auto state = s_.flow(uid);
        auto shared = get(m, "users_shared");
        auto users = arr(get(shared, "users"));
        if (text(state, "step") != "manual_pick" ||
            !get(shared, "request_id").is_int64() || n(shared, "request_id") != n(state, "request_id") ||
            users.size() != 1)
        {
            throw RuleError("Выбор устарел. Начните ручную верификацию заново.");
        }
        auto target = uid_value(idstr(n(users.front(), "user_id")));
        const auto account = manual_user(target, true);
        O selected{{"id", target}, {"is_bot", false}};
        for (const auto key : {"first_name", "last_name", "username"})
        {
            const auto value = text(users.front(), key);
            if (!value.empty() && utf8_length(value) <= 100) selected[key] = value;
        }
        // Полный объект User имеет приоритет над метаданными выбора.
        navigation_[uid].picked_account = get(account, "first_name").is_string() ? account : J(selected);
        auto next = state.as_object();
        next["target"] = target;
        next["picked"] = true;
        next.erase("request_id");
        manual_prompt(uid, next, "manual_house");
        return;
    }
    if (!args.empty() && args[0].starts_with('/'))
    {
        auto at = args[0].find('@');
        if (at != std::string::npos)
        {
            if (lower(args[0].substr(at + 1)) != lower(text(me_, "username")))
            {
                return;
            }
            args[0].resize(at);
        }
        if (args.size() == 1 && (args[0] == "/profile" || args[0] == "/privacy" || args[0] == "/directory"))
        {
            profile_callback(uid, {args[0] == "/profile" ? "profile_open" : args[0] == "/privacy" ? "privacy_open" : "directory_open"});
            return;
        }
        if (args[0] == "/id")
        {
            send(uid, "Ваш Telegram ID: " + idstr(uid));
            return;
        }
        if (args[0] == "/start")
        {
            if (args.size() == 2 && std::regex_match(args[1], std::regex("r_[0-9a-f]{48}")))
            {
                // Не сохраняем исходный секрет приглашения даже в незавершённом диалоге.
                auto hash = digest(args[1].substr(2));
                if (!exists(get(s_.user(uid), "consent_at")))
                {
                    s_.flow(uid,
                            O{{"step", "claim"},
                              {"hash", hash}});
                    policy(uid);
                }
                else
                {
                    claim(uid, hash);
                }
            }
            else if (args.size() == 1)
            {
                open_view(uid, "menu");
            }
            else
            {
                send(uid, "Неверный формат ссылки приглашения. Попросите собственника прислать её заново.",
                     back());
            }
            return;
        }
        if (args[0].starts_with("/start"))
        {
            send(uid, "Неверный формат команды /start. Откройте исходную ссылку приглашения.", back());
            return;
        }
        if (!exists(get(s_.user(uid), "consent_at")))
        {
            policy(uid);
            return;
        }
        if (args.size() == 1 && (args[0] == "/status" || args[0] == "/owners" || args[0] == "/recs" || args[0] == "/apps"))
        {
            require(uid);
            s_.flow(uid, O{});
            auto& nav = navigation_[uid];
            nav.history.clear();
            nav.route = args[0] == "/recs" ? "registryrecs" : args[0].substr(1);
            nav.revision = random_hex(6);
            render_view(uid, nav.route);
        }
        else
        {
            command(uid, args);
        }
        return;
    }
    if (profile_message(uid, m, msg))
    {
        return;
    }
    if (msg.empty())
    {
        // Вложения не заменяют текущий экран и не меняют черновик.
        notify(uid, uid == cfg_.owner
                        ? "Документы в бот не отправляйте."
                        : "Документы в бот не отправляйте. Передайте их владельцу лично "
                        "или в личных сообщениях.",
               {row(link("Владелец группы", contact_url_))});
        return;
    }
    auto f = s_.flow(uid);
    auto step = text(f, "step");
    if (!exists(get(s_.user(uid), "consent_at")))
    {
        policy(uid);
        return;
    }
    if (b(s_.user(uid), "blocked"))
    {
        throw RuleError("Доступ заблокирован.");
    }
    if (step == "apartment")
    {
        s_.flow(uid,
                O{{"step", "method"},
                  {"house", text(f, "house")},
                  {"apartment", cfg_.checked_apartment(text(f, "house"), msg)}});
        send(uid, "Как вы предъявите ЕГРН?",
             {row(button("Лично владельцу", "method:personal")),
              row(button("Электронная / скан-копия владельцу", "method:online")),
              row(button("Отмена", "menu"))});
        return;
    }
    if (step == "reason")
    {
        pledge(uid, n(f, "rid"), "other", msg);
        return;
    }
    if (step == "verify_owner_limit")
    {
        require(uid);
        const auto h = text(f, "house");
        const auto apartment = cfg_.checked_apartment(h, text(f, "apartment"));
        if (n(f, "revision"))
        {
            auto app = s_.application(n(f, "target"));
            if (text(app, "status") != "pending" || n(app, "revision") != n(f, "revision"))
                throw RuleError("Заявка изменилась. Рассмотрите её повторно.");
        }
        if (text(f, "method") == "online") document_date(text(f, "date"), s_.time());
        s_.set_apartment_owner_limit(uid, h, apartment, integer(msg, 1, 100000));
        verify_prompt(uid, n(f, "target"), h, apartment, text(f, "method"), text(f, "date"),
                      n(f, "revision"), b(f, "manual"));
        return;
    }
    if (step == "verify_confirm" && b(f, "manual"))
    {
        require(uid);
        throw RuleError("Проверьте данные и выберите действие кнопкой.");
    }
    if (step == "manual" || step.starts_with("manual_"))
    {
        require(uid);
        auto state = f.as_object();
        if (step == "manual")
        {
            // Незавершённый диалог предыдущей версии.
            manual_prompt(uid, O{}, "manual_target");
        }
        else if (step == "manual_target")
        {
            state["target"] = manual_target(msg);
            state.erase("picked");
            manual_prompt(uid, state, "manual_house");
        }
        else if (step == "manual_pick")
        {
            if (msg != "Отмена выбора")
            {
                throw RuleError("Выберите аккаунт штатной кнопкой Telegram или отмените выбор.");
            }
            manual_prompt(uid, O{}, "manual_target");
        }
        else if (step == "manual_apartment")
        {
            state["apartment"] = cfg_.checked_apartment(text(f, "house"), msg);
            manual_prompt(uid, state, "manual_method");
        }
        else if (step == "manual_date")
        {
            // В интерфейсе принимаем привычный формат; в реестре сохраняем ISO 8601.
            auto date = msg;
            if (date.size() == 10 && date[2] == '.' && date[5] == '.')
            {
                date = date.substr(6, 4) + "-" + date.substr(3, 2) + "-" + date.substr(0, 2);
            }
            verify_prompt(uid, n(f, "target"), text(f, "house"), text(f, "apartment"), "online", date, 0,
                          true);
        }
        else
        {
            throw RuleError("Выберите вариант кнопкой в последнем сообщении.");
        }
        return;
    }
    if (step == "docdate")
    {
        require(uid);
        auto target = n(f, "target");
        auto app = s_.application(target);
        if (text(app, "status") != "pending" || n(app, "revision") != n(f, "revision"))
        {
            throw RuleError("Заявка изменилась.");
        }
        verify_prompt(uid, target, text(app, "house"), text(app, "apartment"), "online", msg,
                      n(app, "revision"));
        return;
    }
    menu(uid);
}

void Bot::resolve_join(Id uid)
{
    if (!b(s_.user(uid), "join_pending"))
    {
        return;
    }
    validate_group();
    // Снятие ранее наложенной ботом блокировки — отдельный сценарий access(), не одобрение заявки.
    bool grant = s_.eligible(uid) && !b(s_.user(uid), "managed_ban");
    try
    {
        api_.call(grant ? "approveChatJoinRequest" : "declineChatJoinRequest",
                  {{"chat_id", cfg_.group},
                   {"user_id", uid}});
        s_.execute("UPDATE users SET join_pending=0,retry_at=0 WHERE id=?", {uid});
        if (grant)
        {
            s_.membership(uid, true, "member");
        }
        s_.audit(0, grant ? "join_approved" : "join_declined", uid);
        notify(uid,
               grant
                   ? "Заявка на вступление одобрена."
                   : "Нет действующего основания для доступа. Пройдите проверку или получите рекомендацию.",
               back());
    }
    catch (const ApiError& e)
    {
        // Ответ 400 считаем завершением локальной обработки заявки; прочие ошибки допускают повтор.
        if (e.api == 400)
        {
            s_.execute("UPDATE users SET join_pending=0 WHERE id=?", {uid});
            return;
        }
        s_.execute("UPDATE users SET retry_at=? WHERE id=?", {s_.time() + std::max(60, e.retry_after), uid});
        throw;
    }
}

void Bot::join(const J& event)
{
    if (n(get(event, "chat"), "id") != cfg_.group)
    {
        return;
    }
    auto uid = s_.observe(get(event, "from"));
    if (b(s_.user(uid), "present"))
    {
        try
        {
            if (present(live(uid)))
            {
                // Повторное событие об уже вступившем участнике не требует второго одобрения.
                return;
            }
        }
        catch (const ApiError& e)
        {
            // При временном сбое проверки не теряем заявку: повтор выполнит tick().
            if (e.api != 400)
            {
                s_.execute("UPDATE users SET join_pending=1,retry_at=? WHERE id=?",
                           {s_.time() + std::max(60, e.retry_after), uid});
                throw;
            }
        }
    }
    s_.execute("UPDATE users SET join_pending=1,retry_at=0 WHERE id=?", {uid});
    resolve_join(uid);
}

void Bot::member_update(const J& event)
{
    if (n(get(event, "chat"), "id") != cfg_.group)
    {
        return;
    }
    // Не перезаписываем импортированный состав событиями, произошедшими до его проверки.
    if (n(event, "date") && n(event, "date") < s_.number("snapshot_at"))
    {
        return;
    }
    auto m = get(event, "new_chat_member");
    auto uid = s_.observe(get(m, "user"));
    s_.membership(uid, present(m), text(m, "status"));
    if (!present(m)) close_directory(uid);
    // Внешняя блокировка имеет приоритет: бот не вправе автоматически отменять решение администратора.
    if (text(m, "status") == "kicked" && n(get(event, "from"), "id") != n(me_, "id"))
    {
        s_.execute("UPDATE users SET managed_ban=0 WHERE id=?", {uid});
    }
    if (uid == cfg_.owner || uid == n(me_, "id"))
    {
        try
        {
            validate_group();
        }
        catch (...)
        {
            pause();
            throw;
        }
    }
    if (present(m) && !present(get(event, "old_chat_member")) && !privileged(m) && !s_.eligible(uid))
    {
        notify(uid, "Для доступа пройдите проверку.", back());
        if (s_.number("primary_end"))
        {
            notify(cfg_.owner, "Непроверенный участник ID " + idstr(uid) +
                               " вступил вне механизма заявок. Проверьте приглашения.");
        }
    }
}

void Bot::access(Id uid, bool interactive)
{
    if (!s_.eligible(uid))
    {
        throw RuleError("Нет действующего основания для доступа.");
    }
    validate_group();
    auto u = s_.user(uid);
    J m;
    try
    {
        m = live(uid);
    }
    catch (const ApiError& e)
    {
        if (e.api != 400 || b(u, "managed_ban"))
        {
            throw;
        }
        m = O{{"status", "left"}};
    }
    if (present(m))
    {
        if (interactive)
        {
            send(uid, "Вы уже состоите в группе.", back());
        }
        return;
    }
    if (text(m, "status") == "kicked")
    {
        // Без записи об успешном собственном исключении бот не снимает блокировку.
        if (!b(u, "managed_ban"))
        {
            if (interactive)
            {
                send(uid, "Действует административная блокировка в Telegram. Обратитесь к владельцу.");
            }
            return;
        }
        if (!s_.eligible(uid))
        {
            throw RuleError("Нет действующего основания для доступа.");
        }
        api_.call("unbanChatMember",
                  {{"chat_id", cfg_.group},
                   {"user_id", uid},
                   {"only_if_banned", true}});
        s_.execute("UPDATE users SET managed_ban=0 WHERE id=?", {uid});
        s_.membership(uid, false, "left");
        s_.audit(0, "unban_after_verification", uid);
    }
    else if (b(u, "managed_ban"))
    {
        s_.execute("UPDATE users SET managed_ban=0 WHERE id=?", {uid});
    }
    if (b(s_.user(uid), "join_pending"))
    {
        resolve_join(uid);
        return;
    }
    if (interactive)
    {
        auto url = s_.setting("join_link");
        if (url.empty())
        {
            send(uid, "Вы подтверждены. Владелец ещё не настроил ссылку на группу.",
                 {row(button("Попробовать снова", "join")),
                  row(button("Главное меню", "menu"))});
        }
        else
        {
            send(uid, "Вы подтверждены. Откройте группу по кнопке.",
                 {row(link("Войти в группу", url)),
                  row(button("Главное меню", "menu"))});
        }
    }
}

void Bot::dispatch(const J& up)
{
    screen_ = {};
    // Контекст редактирования действует только для одного события, включая выход по исключению.
    struct ResetScreen
    {
        ScreenContext& context;

        ~ResetScreen()
        {
            context = {};
        }
    } reset{screen_};
    Id uid = 0;
    try
    {
        if (exists(get(up, "message")))
        {
            auto m = get(up, "message");
            auto user = get(m, "from");
            if (text(get(m, "chat"), "type") == "private" && n(user, "id") > 0 &&
                n(get(m, "chat"), "id") == n(user, "id") && !b(user, "is_bot") &&
                !exists(get(m, "sender_chat")))
            {
                uid = n(user, "id");
                screen_.user = uid;
                const auto step = text(s_.flow(uid), "step");
                screen_.private_data = step.starts_with("profile_") || step.starts_with("directory_") || step == "privacy";
                screen_.account = user;
                screen_.first_name = text(user, "first_name");
            }
            message(m);
            if (uid > 0)
            {
                erase_message(uid, n(m, "message_id"));
            }
        }
        else if (exists(get(up, "callback_query")))
        {
            auto q = get(up, "callback_query"), m = get(q, "message"), user = get(q, "from");
            try
            {
                api_.call("answerCallbackQuery", {{"callback_query_id", text(q, "id")}});
            }
            catch (const ApiError& e)
            {
                std::cerr << e.what() << '\n';
            }
            if (text(get(m, "chat"), "type") != "private" || n(get(m, "chat"), "id") != n(user, "id") ||
                b(user, "is_bot"))
            {
                return;
            }
            uid = s_.observe(user, true);
            screen_.user = uid;
            const auto step = text(s_.flow(uid), "step");
            screen_.private_data = step.starts_with("profile_") || step.starts_with("directory_") || step == "privacy";
            screen_.first_name = text(user, "first_name");
            screen_.account = user;
            // Ссылку приглашения нельзя восстановить из хеша в базе. Оставляем это сообщение
            // доступным и после перехода в другое меню, в том числе после перезапуска.
            auto body = text(m, "text");
            const auto mid = n(m, "message_id");
            const auto state = s_.user(uid);
            const bool own_message = n(get(m, "from"), "id") == n(me_, "id");
            const bool protected_invite = body.find(start_url_ + "?start=r_") != std::string::npos;
            const auto data = text(q, "data");
            if (own_message && mid > 0 && !protected_invite)
            {
                screen_.callback_message = mid;
                const bool widget = exists(get(m, "widget"));
                if (n(state, "screen_message") == mid && n(state, "screen_kind") == 1 && (!body.empty() || widget))
                {
                    screen_.message = mid;
                    screen_.active_message = m;
                    // Виджеты содержат административную статистику; не воспроизводим её в диагностике.
                    screen_.private_data |= widget;
                }
            }
            // Старое сообщение может открыть актуальный раздел, но не подтверждать действие.
            // На действующем экране мастер дополнительно проверяет nonce/редакцию.
            if (mid > 0 && mid != n(state, "screen_message"))
            {
                auto command = split(data, ':');
                const auto cmd = command.empty() ? std::string{} : command[0];
                const bool navigation = cmd == "menu" || cmd == "admin" || cmd == "mydata" ||
                    cmd == "myrecs" || cmd == "incoming" || cmd == "apps" || cmd == "app" ||
                    cmd == "rec" || cmd == "owners" || cmd == "registryrecs" || cmd == "status" ||
                    cmd == "join" || cmd == "ownrenewask" || cmd == "revokeask" || cmd == "apply" ||
                    cmd == "manual" || cmd == "profile_open" || cmd == "privacy_open" || cmd == "directory_open";
                if (!navigation)
                {
                    throw RuleError("Эта кнопка устарела. Откройте актуальный раздел.");
                }
            }
            callback(uid, data);
        }
        else if (exists(get(up, "chat_join_request")))
        {
            join(get(up, "chat_join_request"));
        }
        else if (exists(get(up, "chat_member")))
        {
            member_update(get(up, "chat_member"));
        }
        else if (exists(get(up, "my_chat_member")))
        {
            member_update(get(up, "my_chat_member"));
        }
    }
    catch (const RuleError& e)
    {
        if (uid > 0)
        {
            erase_message(uid, n(get(up, "message"), "message_id"));
            auto f = s_.flow(uid);
            const auto step = text(f, "step");
            // Ошибка ввода не должна уничтожать черновик или экран, с которого его можно продолжить.
            if (step.starts_with("manual_") || (step == "verify_confirm" && b(f, "manual")) ||
                step == "category" || step == "reason" || step == "pledge")
            {
                feedback(uid, std::string(e.what()) + "\nИсправьте ввод или используйте кнопки последнего шага.");
            }
            else
            {
                feedback(uid, e.what());
            }
        }
        else
        {
            pause();
            std::cerr << "Проверка события: " << e.what() << '\n';
        }
    }
    catch (const ApiError& e)
    {
        std::cerr << e.what() << '\n';
        if (uid > 0)
        {
            if (e.api != 429 && e.http != 429)
            {
                feedback(uid, "Ошибка связи с Telegram. Повторите действие.");
            }
        }
    }
    // После обработки событий срока/отзыва не оставляем уже бесполезные ссылки.
    cleanup_invites();
}

void Bot::remove(Id uid)
{
    if (!s_.number("enforce"))
    {
        return;
    }
    auto reason = s_.exclusion_reason(uid);
    if (reason.empty())
    {
        return;
    }
    try
    {
        // Перед каждым исключением заново проверяем настройки группы, полноту состава и роль участника.
        validate_group();
        count_check();
        auto m = live(uid);
        if (!present(m) || privileged(m))
        {
            return;
        }
        reason = s_.exclusion_reason(uid);
        if (reason.empty())
        {
            return;
        }
        // Не отмечаем результат заранее. При неоднозначном результате автоматическое снятие бана запрещено.
        s_.audit(0, "ban_requested", uid, reason);
        api_.call("banChatMember",
                  {{"chat_id", cfg_.group},
                   {"user_id", uid},
                   {"revoke_messages", false}});
        // Фиксируем принадлежность блокировки и членство вместе только после успешного ответа Telegram.
        Store::Tx tx(s_);
        s_.execute("UPDATE users SET managed_ban=1 WHERE id=?", {uid});
        s_.membership(uid, false, "kicked");
        s_.audit(0, "ban_completed", uid, reason);
        tx.commit();
        notify(
            uid,
            "Вы исключены: " +
            std::string(reason == "blocked"
                            ? "административная блокировка."
                            : "нет действующего основания для доступа. После проверки можно вернуться."),
            back());
    }
    catch (const ApiError& e)
    {
        s_.execute("UPDATE users SET retry_at=? WHERE id=?", {s_.time() + std::max(60, e.retry_after), uid});
        s_.audit(0, "ban_failed", uid, std::to_string(e.api));
        pause();
        notify(cfg_.owner,
               "Ошибка исключения; автоисключение выключено. Проверьте журнал и состояние группы.");
        std::cerr << e.what() << '\n';
    }
    catch (const RuleError& e)
    {
        pause();
        notify(cfg_.owner, "Автоисключение выключено: " + std::string(e.what()));
    }
}

bool Bot::notice(std::string key, Id uid, std::string msg, A rows)
{
    if (exists(s_.one("SELECT 1 FROM notices WHERE key=? AND user_id=?", {key, uid})))
    {
        return false;
    }
    if (uid != cfg_.group && !b(s_.user(uid), "started"))
    {
        return false;
    }
    // Одна попытка на каждый этап напоминания. Ошибка видна в журнале;
    // следующие этапы не блокируются недоступным личным чатом.
    bool delivered = notify(uid, std::move(msg), std::move(rows));
    s_.execute("INSERT OR IGNORE INTO notices VALUES (?,?)", {key, uid});
    if (!delivered)
    {
        s_.audit(0, "notice_failed", uid, key);
    }
    return true;
}

void Bot::reminders()
{
    const auto t = s_.time(), end = s_.number("primary_end");
    // Ограничиваем число обработанных этапов напоминаний за проход, чтобы не задерживать опрос.
    int budget = 20;
    if (t < end)
    {
        for (auto days : {1, 7, 15})
        {
            if (end - t <= days * DAY)
            {
                budget -= notice("primary:" + idstr(end) + ":" + idstr(days), cfg_.group,
                                 "До конца проверки не более " + idstr(days) + " сут. Срок: " +
                                 date_text(end) + ". " + start_url_);
                break;
            }
        }
    }
    for (const auto& o : s_.all(
             "SELECT * FROM owners WHERE revoked=0 AND expires>? AND expires<=? ORDER BY expires",
             {t, t + 30 * DAY}))
    {
        if (budget <= 0)
        {
            return;
        }
        auto uid = n(o, "user_id"), e = n(o, "expires");
        if (!exists(s_.active_owner(uid)))
        {
            continue;
        }
        for (auto days : {1, 7, 30})
        {
            if (e - t <= days * DAY)
            {
                budget -= notice("owner:" + idstr(e) + ":" + idstr(days), uid,
                                 "Верификация истекает " + date_text(e) +
                                 ". Подтвердите сохранение права собственности.",
                                 {row(button("Продлить", "ownrenewask"))});
                break;
            }
        }
    }
    for (const auto& r : s_.all("SELECT * FROM recommendations WHERE status='active' AND expires>? AND "
                                "expires<=? ORDER BY expires", {t, t + 30 * DAY}))
    {
        if (budget <= 0)
        {
            return;
        }
        auto rid = n(r, "id"), e = n(r, "expires");
        for (auto days : {1, 7, 30})
        {
            if (e - t <= days * DAY)
            {
                budget -= notice("rec:" + idstr(rid) + ":" + idstr(e) + ":" + idstr(days), n(r, "sponsor"),
                                 "Рекомендация №" + idstr(rid) + " для " + label(n(r, "candidate")) +
                                 " истекает " + date_text(e),
                                 {row(button("Продлить", "renew:" + idstr(rid))),
                                  row(button("Отозвать", "revokeask:" + idstr(rid)))});
                break;
            }
        }
    }
    for (const auto& a : s_.all(
             "SELECT * FROM applications WHERE status='pending' AND submitted<=? ORDER BY submitted",
             {t - s_.number("review_days") * DAY}))
    {
        if (budget <= 0)
        {
            return;
        }
        budget -= notice("overdue:" + idstr(n(a, "user_id")) + ":" + idstr(n(a, "submitted")), cfg_.owner,
                         "Просрочено рассмотрение заявки: " + label(n(a, "user_id")),
                         {row(button("Рассмотреть", "app:" + idstr(n(a, "user_id"))))});
    }
    if (end && t >= end)
    {
        for (auto& u : s_.all("SELECT id FROM users WHERE present=1 AND status='administrator' AND is_bot=0"))
        {
            if (budget <= 0)
            {
                return;
            }
            auto uid = n(u, "id");
            if (!s_.eligible(uid))
            {
                budget -= notice("admin:" + idstr(uid) + ":" + idstr(t / (7 * DAY)), cfg_.owner,
                                 "Администратор ID " + idstr(uid) +
                                 " не верифицирован. Автоматическое исключение запрещено.");
            }
        }
    }
}

void Bot::check_poll_gap()
{
    // Запас до 24 часов хранения событий Telegram: при потере непрерывности доверять составу нельзя.
    auto last = std::max(s_.number("last_poll_at"), s_.number("snapshot_at"));
    if (s_.number("snapshot_at") && last && (s_.time() - last >= 23 * 3600 || s_.time() < last))
    {
        s_.set("snapshot_at", 0);
        pause();
        // За время потери событий администратор мог изменить ранее наложенную блокировку.
        // Повторный допуск после такого перерыва требует ручного снятия блокировки Telegram.
        s_.execute("UPDATE users SET managed_ban=0 WHERE managed_ban=1");
        s_.audit(0, "snapshot_invalidated_poll_gap");
        notify(cfg_.owner, "Состав мог устареть из-за перерыва в получении событий. Нужен новый импорт.");
    }
}

void Bot::tick()
{
    s_.expire();
    // Истечение добровольного согласия не должно зависеть от доступности Telegram.
    if (s_.time() >= s_.number("last_poll_at"))
    {
        for (const auto& p : s_.expire_profiles()) invalidate_directory(n(p, "user_id"));
        for (const auto& p : s_.clear_stale_profile_addresses()) invalidate_directory(n(p, "user_id"));
    }
    cleanup_invites();
    cleanup_messages();
    check_poll_gap();
    try
    {
        validate_group();
    }
    catch (const std::exception& e)
    {
        pause();
        std::cerr << "Проверка группы: " << e.what() << '\n';
        return;
    }
    reminders();
    profile_tick();
    // Ограничиваем число сетевых операций допуска за проход; отложенные ошибки повторяем позже.
    int access_budget = 5;
    for (auto& u : s_.all("SELECT id FROM users WHERE (join_pending=1 OR managed_ban=1) AND retry_at<=? "
                          "ORDER BY join_pending DESC,retry_at,id", {s_.time()}))
    {
        auto uid = n(u, "id");
        if (!s_.eligible(uid) && !b(s_.user(uid), "join_pending"))
        {
            continue;
        }
        if (access_budget-- <= 0)
        {
            break;
        }
        try
        {
            if (s_.eligible(uid))
            {
                access(uid, false);
            }
            else if (b(s_.user(uid), "join_pending"))
            {
                resolve_join(uid);
            }
        }
        catch (const ApiError& e)
        {
            s_.execute("UPDATE users SET retry_at=? WHERE id=?",
                       {s_.time() + std::max(60, e.retry_after), uid});
            std::cerr << e.what() << '\n';
        }
    }
    if (!s_.number("enforce"))
    {
        return;
    }
    try
    {
        count_check();
    }
    catch (const std::exception& e)
    {
        pause();
        notify(cfg_.owner, "Автоисключение остановлено: " + std::string(e.what()));
        return;
    }
    // Ограничиваем пакет исключений; любой отказ может выключить дальнейшую обработку.
    int done = 0;
    for (const auto& c : candidates())
    {
        auto uid = n(c, "id");
        if (n(s_.user(uid), "retry_at") > s_.time())
        {
            continue;
        }
        remove(uid);
        if (++done >= 5 || !s_.number("enforce"))
        {
            break;
        }
    }
}

void Bot::import_snapshot(const J& p)
{
    pause();
    s_.set("snapshot_at", 0);
    validate_group();
    auto t = s_.time(), exported = n(p, "exported_at");
    auto count = num(api_.call("getChatMemberCount", {{"chat_id", cfg_.group}}));
    auto members = arr(get(p, "members"));
    if (n(p, "chat_id") != cfg_.group || n(p, "owner_id") != cfg_.owner || exported <= 0 || t < exported ||
        t - exported > 1800 || count <= 0 || Id(members.size()) != count || n(p, "count_before") != count ||
        n(p, "count_after") != count)
    {
        throw RuleError("Неверный, неполный или устаревший состав.");
    }
    // Проверяем все записи через API до записи снимка, исключая дубликаты и посторонние ID.
    std::set<Id> seen;
    A checked;
    for (const auto& u : members)
    {
        auto uid = n(u, "id");
        if (uid <= 0 || uid >= (Id(1) << 52) || !seen.insert(uid).second || !get(u, "is_bot").is_bool())
        {
            throw RuleError("Некорректная запись состава.");
        }
        auto m = api_.call("getChatMember",
                           {{"chat_id", cfg_.group},
                            {"user_id", uid}});
        if (!present(m) || n(get(m, "user"), "id") != uid || b(get(m, "user"), "is_bot") != b(u, "is_bot"))
        {
            throw RuleError("Состав изменился; ID " + idstr(uid) + " не прошёл проверку.");
        }
        checked.push_back(m);
    }
    if (!seen.contains(cfg_.owner) || !seen.contains(n(me_, "id")) ||
        num(api_.call("getChatMemberCount", {{"chat_id", cfg_.group}})) != count)
    {
        throw RuleError("Состав изменился либо отсутствует владелец/бот.");
    }
    Store::Tx tx(s_);
    // Заменяем только сведения о членстве. Основания доступа, заявки и историю не удаляем.
    s_.execute("CREATE TEMP TABLE IF NOT EXISTS incoming_members(id INTEGER PRIMARY KEY)");
    s_.execute("DELETE FROM incoming_members");
    for (const auto& m : checked)
    {
        auto uid = s_.observe(get(m, "user"));
        s_.execute("INSERT INTO incoming_members VALUES (?)", {uid});
        s_.membership(uid, true, text(m, "status"));
        s_.execute("UPDATE users SET managed_ban=0 WHERE id=?", {uid});
    }
    for (const auto& u : s_.all("SELECT id FROM users WHERE present=1 AND id NOT IN (SELECT id FROM incoming_members)"))
    {
        s_.membership(n(u, "id"), false, "left");
    }
    s_.set("snapshot_at", s_.time());
    s_.audit(cfg_.owner, "snapshot_import", 0, idstr(count));
    tx.commit();
}

void Bot::import_ids(std::string_view ids)
{
    pause();
    s_.set("snapshot_at", 0);
    validate_group();
    const auto count = num(api_.call("getChatMemberCount", {{"chat_id", cfg_.group}}));
    if (count <= 0 || count > 100)
    {
        throw RuleError("Ручной импорт предназначен только для небольших групп (до 100 участников).");
    }
    A members;
    std::set<Id> seen;
    for (auto line : split(ids, '\n'))
    {
        line = trim(line);
        if (line.empty() || line.starts_with('#'))
        {
            continue;
        }
        auto uid = uid_value(line);
        if (!seen.insert(uid).second)
        {
            throw RuleError("ID повторяется.");
        }
        auto m = api_.call("getChatMember",
                           {{"chat_id", cfg_.group},
                            {"user_id", uid}});
        if (!present(m) || n(get(m, "user"), "id") != uid)
        {
            throw RuleError("ID не является участником: " + idstr(uid));
        }
        members.push_back(O{{"id", uid},
                            {"is_bot", b(get(m, "user"), "is_bot")}});
    }
    // Для ручного импорта используем тот же путь окончательной проверки, что и для внешнего снимка.
    import_snapshot(O{{"chat_id", cfg_.group},
                      {"owner_id", cfg_.owner},
                      {"exported_at", s_.time()},
                      {"count_before", count},
                      {"count_after", count},
                      {"members", members}});
}

void discover(Api& api, const J& me, std::function<bool()> running)
{
    std::cout << "Режим настройки. /id — личный чат; /groupid@" << text(me, "username")
        << " — в группе от владельца. Доступом бот не управляет.\n"
        << std::flush;
    Id offset = 0;
    while (running())
    {
        try
        {
            auto updates = api.call("getUpdates",
                                    {{"offset", offset},
                                     {"timeout", 5},
                                     {"allowed_updates", A{"message"}}});
            for (const auto& up : arr(updates))
            {
                offset = n(up, "update_id") + 1;
                auto m = get(up, "message"), chat = get(m, "chat"), u = get(m, "from");
                auto uid = n(u, "id");
                auto args = split(text(m, "text"));
                if (!uid || args.empty() || exists(get(m, "sender_chat")) || b(u, "is_bot"))
                {
                    continue;
                }
                auto cmd = args[0];
                auto at = cmd.find('@');
                if (at != std::string::npos)
                {
                    if (lower(cmd.substr(at + 1)) != lower(text(me, "username")))
                    {
                        continue;
                    }
                    cmd.resize(at);
                }
                if (cmd == "/id" && text(chat, "type") == "private")
                {
                    api.call("sendMessage",
                             {{"chat_id", uid},
                              {"text", "Ваш Telegram ID: " + idstr(uid)}});
                }
                else if (cmd == "/groupid" &&
                         (text(chat, "type") == "supergroup" || text(chat, "type") == "group"))
                {
                    auto id = n(chat, "id");
                    auto member = api.call("getChatMember",
                                           {{"chat_id", id},
                                            {"user_id", uid}});
                    if (text(member, "status") == "creator")
                    {
                        std::cout << "group_id=" << id << "; owner_id=" << uid
                            << "; type=" << text(chat, "type") << std::endl;
                        api.call("sendMessage",
                                 {{"chat_id", id},
                                  {"text", "ID группы: " + idstr(id) + ". ID владельца выведен в консоль."}});
                    }
                }
            }
        }
        catch (const ApiError& e)
        {
            std::cerr << e.what() << '\n';
            std::this_thread::sleep_for(std::chrono::seconds(api_retry_delay(e, 3)));
        }
    }
}
} // namespace jk
