/**
 * @file bot_profile.cpp
 * @brief Диалоги добровольного профиля, контактной книги и поздравлений.
 *
 * Дополняет контроллер Bot без самостоятельного транспорта и хранилища.
 * Включается только для испытаний на условных данных. Все выдачи справочника
 * требуют актуального членства получателя и действующего основания допуска.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */
#include "bot.hpp"
#include <iostream>

namespace jk
{
namespace
{
constexpr std::string_view test_warning = "ТЕСТОВЫЙ РЕЖИМ. Используйте только вымышленные данные.\n\n";

/// @brief Кнопки выхода из дополнительных разделов не зависят от срока верификации.
A profile_back()
{
    return {row(button("Мой профиль", "profile_open")), row(button("Главное меню", "menu"))};
}

std::string field_title(std::string_view field)
{
    if (field == "name") return "ФИО";
    if (field == "phone") return "телефон";
    if (field == "birthday") return "день рождения";
    if (field == "address") return "адрес";
    throw RuleError("Неизвестное поле профиля.");
}

std::string profile_date(std::string value)
{
    return value.size() == 5 ? value.substr(3, 2) + "." + value.substr(0, 2) : "не указан";
}

std::string present_value(std::string value)
{
    return value.empty() ? "не указано" : value;
}

/// @brief Метка шага привязывает решение к экрану, а не к старой кнопке того же сообщения.
O step_state(std::string_view step)
{
    return O{{"step", step}, {"nonce", random_hex(8)}};
}

bool valid_field(std::string_view field)
{
    return field == "name" || field == "phone" || field == "birthday";
}
}

void Bot::profile_consent(Id uid)
{
    if (!cfg_.neighbor_features_test_only || !s_.eligible(uid))
        throw RuleError("Создание профиля доступно только в тестовом режиме при действующем основании допуска.");
    screen_.private_data = true;
    auto state = step_state("profile_consent");
    auto nonce = text(state, "nonce");
    s_.flow(uid, state);
    send(uid, std::string(test_warning) + "Отдельное согласие на добровольный профиль. Редакция 1.\n\n"
         "Я добровольно разрешаю хранить введённые ФИО, номер телефона, день и месяц рождения для контактной книги "
         "и поздравлений. Эти сведения не обязательны для верификации. Срок тестового согласия — 365 суток. "
         "Показ каждого поля соседям и поздравления требуют отдельного разрешения. Выход из группы сам по себе "
         "не прекращает согласие. Я могу удалить профиль или изменить разрешения независимо от членства. "
         "Тестовая база пока не зашифрована. Не вводите реальные данные. Продление требует повторного выбора разрешений.",
         {row(button("Согласен на тестовый профиль", "profile_accept:" + nonce)),
          row(button("Не согласен", "menu"))});
}

void Bot::profile_menu(Id uid)
{
    screen_.private_data = true;
    auto p = s_.profile(uid);
    if (!exists(p))
    {
        if (cfg_.neighbor_features_test_only && s_.eligible(uid))
        {
            profile_consent(uid);
            return;
        }
        s_.flow(uid, O{});
        send(uid, "Добровольный профиль отсутствует. Действующая верификация от него не зависит.",
             {row(button("Персональные данные", "privacy_open")), row(button("Главное меню", "menu"))});
        return;
    }
    auto state = step_state("profile_home");
    const auto nonce = text(state, "nonce");
    s_.flow(uid, state);
    const auto visibility = [&](const char* key) { return exists(get(p, key)) ? "разрешено" : "скрыто"; };
    std::string msg = std::string(test_warning) + "Мой профиль\nФИО: " + present_value(text(p, "full_name")) +
                      "\nТелефон: " + present_value(text(p, "phone")) + "\nДень рождения: " + profile_date(text(p, "birthday")) +
                      "\nСогласие до " + date_text(n(p, "expires")) +
                      "\n\nПоказ ФИО: " + visibility("share_name_at") +
                      "\nПоказ телефона: " + visibility("share_phone_at") +
                      "\nПоказ адреса: " + visibility("share_address_at") +
                      "\nПоздравления: " + (text(p, "birthday_mode") == "group" ? "в группе" :
                         text(p, "birthday_mode") == "private" ? "личные" : "выключены");
    if (exists(get(p, "share_address_at"))) msg += "\nРазрешённый адрес: " + place(p);
    const bool has_address = exists(s_.profile_address(uid));
    msg += "\nКарточка видна соседям только при разрешённом ФИО или адресе; телефон без них не ищется.";
    A rows;
    if (cfg_.neighbor_features_test_only)
    {
        rows.push_back(row(button("Указать ФИО", "profile_edit:" + nonce + ":name")));
        rows.push_back(row(button("Указать телефон", "profile_edit:" + nonce + ":phone")));
        rows.push_back(row(button("Указать день рождения", "profile_edit:" + nonce + ":birthday")));
        for (const auto field : {"name", "phone", "address"})
        {
            bool shared = exists(get(p, std::string("share_") + field + "_at"));
            if (std::string_view(field) == "address" && !shared && !has_address) continue;
            rows.push_back(row(button(std::string(shared ? "Запретить показывать: " : "Разрешить показывать: ") + field_title(field),
                              std::string(shared ? "profile_hide:" : "profile_share:") + nonce + ":" + field)));
        }
        rows.push_back(row(button("Настроить поздравления", "profile_birthday:" + nonce)));
        if (s_.eligible(uid)) rows.push_back(row(button("Продлить согласие", "profile_renew:" + nonce)));
    }
    for (const auto field : {"name", "phone", "birthday"})
    {
        const auto key = std::string_view(field) == "name" ? "full_name" : field;
        if (!text(p, key).empty())
            rows.push_back(row(button("Удалить " + field_title(field), "profile_remove:" + nonce + ":" + field)));
    }
    rows.push_back(row(button("Удалить дополнительные данные", "profile_delete:" + nonce)));
    rows.push_back(row(button("Персональные данные", "privacy_open")));
    rows.push_back(row(button("Главное меню", "menu")));
    send(uid, msg, rows);
}

void Bot::privacy_menu(Id uid)
{
    screen_.private_data = true;
    s_.flow(uid, O{{"step", "privacy"}});
    A rows;
    if (cfg_.neighbor_features_test_only || exists(s_.profile(uid)))
        rows.push_back(row(button("Мой профиль / удаление дополнительных данных", "profile_open")));
    if (!cfg_.policy_url.empty()) rows.push_back(row(link("Политика обработки данных", cfg_.policy_url)));
    rows.push_back(row(link("Обратиться к владельцу группы", contact_url_)));
    rows.push_back(row(button("Главное меню", "menu")));
    send(uid, "Персональные данные\nTelegram ID: " + std::to_string(uid) +
         "\nДанные верификации обрабатываются отдельно от добровольного профиля. Дополнительные сведения "
         "можно удалить в любое время, не покидая группу. Для запроса на удаление данных верификации "
         "и сведений из резервных копий обратитесь к владельцу группы для передачи запроса оператору. Выход из группы "
         "не прекращает согласие на добровольный профиль. Удаление профиля не отменяет ранее увиденные соседями сведения. "
         "Встроенный текст не заменяет утверждённую политику обработки данных.", rows);
}

void Bot::require_directory(Id uid)
{
    screen_.private_data = true;
    if (!cfg_.neighbor_features_test_only || !s_.eligible(uid) || !present(live(uid)) || !s_.eligible(uid))
        throw RuleError("Контактная книга доступна только верифицированным участникам группы в тестовом режиме.");
}

void Bot::directory_menu(Id uid)
{
    require_directory(uid);
    auto state = step_state("directory_home");
    auto nonce = text(state, "nonce");
    s_.flow(uid, state);
    A rows{row(button("Все жители", "directory_all:" + nonce))};
    for (const auto& kv : cfg_.houses)
        rows.push_back(row(button(str(kv.value()), "directory_house:" + nonce + ":" + std::string(kv.key()))));
    rows.push_back(row(button("Поиск по имени", "directory_name:" + nonce)));
    rows.push_back(row(button("Поиск по квартире", "directory_apartment:" + nonce)));
    rows.push_back(row(button("Главное меню", "menu")));
    send(uid, std::string(test_warning) + "Контактная книга соседей\nПоказываются только добровольно разрешённые сведения. "
         "Поиск по корпусу и квартире выполняется только среди открытых адресов. "
         "Карточки без открытого адреса находятся в конце списка «Все жители». "
         "Карточки могут принадлежать и жителям, вышедшим из чата. Используйте контакты только для общения между соседями.", rows);
}

void Bot::directory_results(Id uid, std::string_view h, std::string_view a, std::string_view name, Id page)
{
    require_directory(uid);
    auto found = s_.directory_page(h, a, name, page);
    auto state = step_state("directory_results");
    const auto nonce = text(state, "nonce");
    state["house"] = h;
    state["apartment"] = a;
    state["name_search"] = !name.empty();
    navigation_[uid].directory_name = std::string(name);
    state["page"] = page;
    s_.flow(uid, state);
    A rows;
    for (std::size_t i = 0; i < found.size() && i < 10; ++i)
    {
        const auto& p = found[i];
        auto title = text(p, "name");
        if (!text(p, "house").empty()) title += (title.empty() ? "" : " — ") + place(p);
        if (n(p, "user_id") == uid) title += " (Вы)";
        rows.push_back(row(button(title, "directory_card:" + nonce + ":" + std::to_string(n(p, "user_id")))));
    }
    if (page > 0) rows.push_back(row(button("Предыдущая страница", "directory_page:" + nonce + ":" + std::to_string(page - 1))));
    if (found.size() > 10) rows.push_back(row(button("Следующая страница", "directory_page:" + nonce + ":" + std::to_string(page + 1))));
    rows.push_back(row(button("Назад", "directory_open")));
    rows.push_back(row(button("Главное меню", "menu")));
    std::string msg = h.empty() && name.empty() ? "Все жители (контактная книга)" : "Результаты поиска";
    if (!h.empty()) msg += " — " + house(h) + (a.empty() ? "" : ", кв. " + std::string(a));
    msg += "\nСтраница " + std::to_string(page + 1) + "\n";
    msg += found.empty() ? "Нет карточек с разрешёнными данными по запросу." : "Выберите контактную карточку:";
    send(uid, msg, rows);
}

void Bot::directory_detail(Id uid, Id target)
{
    require_directory(uid);
    auto p = s_.directory_card(target);
    if (!exists(p)) throw RuleError("Карточка скрыта, удалена или срок согласия истёк.");
    // При возврате формируем ту же страницу заново, не восстанавливая старые персональные данные.
    auto state = s_.flow(uid).as_object();
    state["step"] = "directory_card";
    state["target"] = target;
    const auto nonce = random_hex(8);
    state["nonce"] = nonce;
    s_.flow(uid, state);
    std::string msg = uid == target ? "Ваша контактная карточка\n" : "Контактная карточка\n";
    if (!text(p, "name").empty()) msg += text(p, "name") + "\n";
    if (!text(p, "house").empty()) msg += "Адрес: " + place(p) + "\n";
    if (!text(p, "phone").empty()) msg += "Телефон: " + text(p, "phone") + "\n";
    A rows;
    if (uid != target) rows.push_back(row(link("Открыть профиль Telegram", "tg://user?id=" + std::to_string(target))));
    rows.push_back(row(button("Назад", "directory_return:" + nonce)));
    rows.push_back(row(button("Главное меню", "menu")));
    send(uid, msg, rows);
}

bool Bot::profile_callback(Id uid, const std::vector<std::string>& a)
{
    if (a.empty()) return false;
    const auto& cmd = a[0];
    if (!cmd.starts_with("profile_") && !cmd.starts_with("directory_") && cmd != "privacy_open") return false;
    screen_.private_data = true;
    if (cmd == "profile_open") { profile_menu(uid); return true; }
    if (cmd == "privacy_open") { privacy_menu(uid); return true; }
    if (cmd == "directory_open") { navigation_[uid].directory_name.clear(); directory_menu(uid); return true; }
    const auto f = s_.flow(uid);
    const auto step = text(f, "step");
    if (a.size() < 2 || a[1].empty() || a[1] != text(f, "nonce"))
        throw RuleError("Кнопка устарела. Откройте актуальный раздел.");
    if (cmd.starts_with("directory_"))
    {
        // Проверка выполняется даже для поиска и перехода к карточке из текущего результата.
        require_directory(uid);
        if (cmd == "directory_all" && step == "directory_home" && a.size() == 2)
            directory_results(uid, "", "", "");
        else if ((cmd == "directory_page" && step == "directory_results" && a.size() == 3) ||
                 (cmd == "directory_return" && step == "directory_card" && a.size() == 2))
        {
            const auto name = navigation_[uid].directory_name;
            if (b(f, "name_search") && name.empty())
                throw RuleError("Откройте поиск по имени заново.");
            directory_results(uid, text(f, "house"), text(f, "apartment"), name,
                              cmd == "directory_page" ? integer(a[2], 0, 100000) : n(f, "page"));
        }
        else if (cmd == "directory_house" && step == "directory_home" && a.size() == 3)
        {
            house(a[2]);
            directory_results(uid, a[2], "", "");
        }
        else if (cmd == "directory_name" && step == "directory_home" && a.size() == 2)
        {
            s_.flow(uid, O{{"step", "directory_name_input"}});
            send(uid, "Введите часть разрешённого имени (не менее двух символов).",
                 {row(button("Назад", "directory_open")), row(button("Главное меню", "menu"))});
        }
        else if (cmd == "directory_apartment" && step == "directory_home" && a.size() == 2)
        {
            auto next = step_state("directory_apartment_house");
            A rows;
            for (const auto& kv : cfg_.houses)
                rows.push_back(row(button(str(kv.value()), "directory_apartment_house:" + text(next, "nonce") + ":" + std::string(kv.key()))));
            rows.push_back(row(button("Назад", "directory_open")));
            s_.flow(uid, next);
            send(uid, "Выберите дом:", rows);
        }
        else if (cmd == "directory_apartment_house" && step == "directory_apartment_house" && a.size() == 3)
        {
            auto h = house(a[2]);
            s_.flow(uid, O{{"step", "directory_apartment_input"}, {"house", a[2]}});
            send(uid, h + "\nВведите номер квартиры:", {row(button("Назад", "directory_open"))});
        }
        else if (cmd == "directory_card" && step == "directory_results" && a.size() == 3)
            directory_detail(uid, integer(a[2], 1, (Id(1) << 52) - 1));
        else throw RuleError("Кнопка устарела. Откройте справочник заново.");
        return true;
    }
    auto p = s_.profile(uid);
    if (cmd == "profile_accept" && step == "profile_consent" && a.size() == 2)
    {
        if (!cfg_.neighbor_features_test_only) throw RuleError("Тестовый режим выключен.");
        s_.accept_profile(uid);
        invalidate_directory(uid);
        profile_menu(uid);
        return true;
    }
    if (!exists(p)) throw RuleError("Добровольный профиль отсутствует или срок согласия истёк.");
    // Удаление доступно и после выключения тестового режима, выхода или блокировки.
    if (cmd == "profile_delete" && step == "profile_home" && a.size() == 2)
    {
        auto next = step_state("profile_delete_confirm");
        s_.flow(uid, next);
        send(uid, "Удалить все дополнительные данные и согласия? Верификация сохранится. "
             "Уже просмотренные сведения и резервные копии автоматически не отзываются.",
             {row(button("Удалить профиль", "profile_delete_yes:" + text(next, "nonce"))), row(button("Отмена", "profile_open"))});
    }
    else if (cmd == "profile_delete_yes" && step == "profile_delete_confirm" && a.size() == 2)
    {
        s_.delete_profile(uid);
        invalidate_directory(uid);
        s_.flow(uid, O{});
        send(uid, "Дополнительный профиль и согласия удалены из рабочего реестра.",
             {row(button("Персональные данные", "privacy_open")), row(button("Главное меню", "menu"))});
    }
    else if (cmd == "profile_remove" && step == "profile_home" && a.size() == 3 && valid_field(a[2]))
    {
        s_.set_profile_field(uid, a[2], "");
        invalidate_directory(uid);
        profile_menu(uid);
    }
    else if (cmd == "profile_hide" && step == "profile_home" && a.size() == 3)
    {
        s_.share_profile_field(uid, a[2], false);
        invalidate_directory(uid);
        profile_menu(uid);
    }
    else
    {
        if (!cfg_.neighbor_features_test_only) throw RuleError("Тестовый режим выключен.");
        if (cmd == "profile_renew" && step == "profile_home" && a.size() == 2) profile_consent(uid);
        else if (cmd == "profile_edit" && step == "profile_home" && a.size() == 3 && valid_field(a[2]))
        {
            s_.flow(uid, O{{"step", "profile_input"}, {"field", a[2]}});
            if (a[2] == "phone")
            {
                send(uid, std::string(test_warning) + "Введите вымышленный номер в международном формате. "
                     "Кнопка контакта предназначена только для проверки на специально выделенном тестовом аккаунте.", {}, 0,
                     O{{"keyboard", A{row(O{{"text", "Поделиться своим номером"}, {"request_contact", true}}),
                                       row(O{{"text", "Отмена ввода"}})}}, {"resize_keyboard", true}, {"one_time_keyboard", true}});
            }
            else send(uid, std::string(test_warning) + (a[2] == "name" ? "Введите вымышленные фамилию, имя и при желании отчество." :
                                                       "Введите день и месяц в формате ДД.ММ, без года."), profile_back());
        }
        else if (cmd == "profile_share" && step == "profile_home" && a.size() == 3)
        {
            auto next = step_state("profile_share_confirm");
            next["field"] = a[2];
            std::string value;
            if (a[2] == "name") value = text(p, "full_name");
            else if (a[2] == "phone") value = text(p, "phone");
            else if (a[2] == "address")
            {
                auto address = s_.profile_address(uid);
                if (!exists(address)) throw RuleError("Нет подтверждённого адреса.");
                next["house"] = text(address, "house");
                next["apartment"] = text(address, "apartment");
                value = place(address);
            }
            else throw RuleError("Неизвестное поле.");
            if (value.empty()) throw RuleError("Сначала укажите значение поля.");
            s_.flow(uid, next);
            send(uid, "Отдельное разрешение на предоставление: " + field_title(a[2]) + "\n" + value +
                 "\nРазрешаю показывать это поле и ссылку на мой аккаунт Telegram верифицированным участникам группы. "
                 "Выход из группы не прекращает разрешение. Его можно отозвать в любое время. "
                 "Адрес из верификации не означает подтверждённое место проживания.",
                 {row(button("Разрешаю показывать", "profile_share_yes:" + text(next, "nonce"))), row(button("Отмена", "profile_open"))});
        }
        else if (cmd == "profile_share_yes" && step == "profile_share_confirm" && a.size() == 2)
        {
            s_.share_profile_field(uid, text(f, "field"), true, text(f, "house"), text(f, "apartment"));
            invalidate_directory(uid);
            profile_menu(uid);
        }
        else if (cmd == "profile_birthday" && step == "profile_home" && a.size() == 2)
        {
            auto next = step_state("profile_greeting_mode");
            auto nonce = text(next, "nonce");
            s_.flow(uid, next);
            send(uid, "Выберите режим поздравлений. Личное поздравление доступно и вне группы; "
                 "поздравление в группе — только при действующей верификации и членстве. "
                 "В группе указывается имя профиля Telegram, без телефона, квартиры и возраста.",
                 {row(button("Не поздравлять", "profile_greeting:" + nonce + ":off")),
                  row(button("Разрешаю личное поздравление", "profile_greeting:" + nonce + ":private")),
                  row(button("Разрешаю поздравление в группе", "profile_greeting:" + nonce + ":group")),
                  row(button("Отмена", "profile_open"))});
        }
        else if (cmd == "profile_greeting" && step == "profile_greeting_mode" && a.size() == 3)
        {
            s_.profile_greeting(uid, a[2]);
            profile_menu(uid);
        }
        else throw RuleError("Кнопка устарела. Откройте профиль заново.");
    }
    return true;
}

bool Bot::profile_message(Id uid, const J& message, const std::string& value)
{
    const auto f = s_.flow(uid);
    const auto step = text(f, "step");
    if (step == "profile_input")
    {
        screen_.private_data = true;
        if (value == "Отмена ввода") { profile_menu(uid); return true; }
        if (!cfg_.neighbor_features_test_only) throw RuleError("Тестовый режим выключен.");
        auto field = text(f, "field");
        auto input = value;
        const auto& contact = get(message, "contact");
        if (exists(contact))
        {
            if (field != "phone" || n(contact, "user_id") != uid)
                throw RuleError("Можно передать только собственный контакт Telegram.");
            input = text(contact, "phone_number");
        }
        if (input.empty()) throw RuleError("Введите значение текстом или отмените ввод.");
        s_.set_profile_field(uid, field, input);
        invalidate_directory(uid);
        profile_menu(uid);
        return true;
    }
    if (step == "directory_name_input" || step == "directory_apartment_input")
    {
        screen_.private_data = true;
        require_directory(uid);
        if (step == "directory_name_input")
        {
            if (utf8_length(value) < 2 || utf8_length(value) > 100)
                throw RuleError("Укажите от 2 до 100 символов имени.");
            directory_results(uid, "", "", value);
        }
        else
        {
            if (value.empty() || utf8_length(value) > 16) throw RuleError("Укажите номер квартиры.");
            directory_results(uid, text(f, "house"), cfg_.checked_apartment(text(f, "house"), value), "");
        }
        return true;
    }
    return false;
}

void Bot::close_directory(Id uid)
{
    if (!text(s_.flow(uid), "step").starts_with("directory_")) return;
    const auto u = s_.user(uid);
    auto mid = n(u, "screen_message");
    // Используем уже существующую постоянную очередь: нельзя блокировать отзыв согласия отправкой большого числа запросов.
    Store::Tx tx(s_);
    if (mid > 0)
        s_.execute("INSERT OR IGNORE INTO message_cleanup(user_id,message_id,inline_keyboard) VALUES(?,?,1)", {uid, mid});
    s_.execute("UPDATE users SET screen_message=0,screen_kind=0 WHERE id=?", {uid});
    s_.flow(uid, O{});
    tx.commit();
    navigation_.erase(uid);
}

void Bot::invalidate_directory(Id target)
{
    // Списки могут содержать изменённое имя или адрес, а карточки — телефон. Сами данные не копируются в очередь.
    for (const auto& u : s_.all("SELECT id,flow FROM users WHERE screen_message>0 AND flow LIKE '%directory_%'"))
    {
        auto f = json::parse(text(u, "flow"));
        auto step = text(f, "step");
        if (step == "directory_results" || (step == "directory_card" && n(f, "target") == target))
            close_directory(n(u, "id"));
    }
}

void Bot::profile_tick()
{
    // Не исполняем календарное действие по времени, заведомо меньшему ранее обработанного.
    if (s_.time() < s_.number("last_poll_at")) return;
    if (!cfg_.neighbor_features_test_only) return;
    const auto stamp = date_text(s_.time());
    if (stamp.size() < 10) return;
    const auto day = stamp.substr(6, 4) + "-" + stamp.substr(3, 2) + "-" + stamp.substr(0, 2);
    const auto month_day = day.substr(5);
    for (const auto& p : s_.birthday_candidates(month_day, day))
    {
        auto uid = n(p, "user_id");
        auto mode = text(p, "birthday_mode");
        try
        {
            bool allowed = mode == "private" && b(s_.user(uid), "started");
            if (mode == "group") allowed = s_.eligible(uid) && present(live(uid)) && s_.eligible(uid);
            // Фиксируем до отправки: при неопределённом сетевом результате повтор мог бы продублировать поздравление.
            if (!s_.claim_birthday(uid, month_day, day, mode) || !allowed) continue;
            if (mode == "group")
            {
                ScreenText msg("Поздравляем с днём рождения нашего соседа: ");
                append_user(msg, uid);
                msg.body += "! Желаем здоровья, благополучия и добрых соседей!";
                notify(cfg_.group, std::move(msg));
            }
            else notify(uid, "Поздравляем с днём рождения! Желаем здоровья, благополучия и добрых соседей!");
        }
        catch (const ApiError& e)
        {
            std::cerr << "Проверка поздравления: " << e.what() << '\n';
        }
    }
}
} // namespace jk
