/**
 * @file bot.hpp
 * @brief Интерфейс прикладного управления ботом.
 *
 * Bot связывает события Telegram, пользовательские диалоги и реестр Store.
 * Права доступа вычисляются по реестру; фактические полномочия и членство
 * уточняются через Api. Все обработчики вызываются последовательно.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#pragma once

#include "config.hpp"
#include "store.hpp"
#include "telegram.hpp"
#include <map>
#include <vector>

namespace jk
{
/**
 * @brief Прикладной контроллер бота.
 * Api и Store передаются по ссылке и должны существовать дольше Bot.
 * Пользовательские черновики принадлежат реестру, контекст отображения — этому объекту.
 */
class Bot
{
    /// @brief Неизменяемые по сценарию параметры текущего экземпляра.
    Config cfg_;
    /// @brief Транспорт Telegram; заменяется имитацией при испытаниях.
    Api& api_;
    /// @brief Постоянный реестр и источник прикладного времени.
    Store& s_;
    /// @brief Проверенный объект текущего бота из getMe.
    J me_;
    /// @brief Ссылки на бота и владельца; контакт уточняется при проверке группы.
    std::string start_url_, contact_url_;
    // Контекст одного события. Идентификаторы экрана хранятся отдельно от черновика допуска.
    struct ScreenContext
    {
        Id user{}, message{}, callback_message{};
        std::string first_name;
        J account, active_message;
        bool navigation_view{}, private_data{};
    } screen_;

    /// @brief Текст экрана, явные сущности и необязательный доверенный HTML-виджет.
    /// HTML формируется приложением, а текст используется также как полная резервная подпись.
    struct ScreenText
    {
        std::string body;
        A entities;
        std::string widget_html;
        ScreenText(std::string value) : body(std::move(value)) {}
        ScreenText(const char* value) : body(value) {}
        /// @brief Добавить выделенный фрагмент с учётом смещений UTF-16 Telegram.
        void append_bold(std::string_view value);
    };

    /// @brief Маршрут возврата и идентификатор только активного навигационного экрана.
    struct Navigation
    {
        Id message{};
        std::string route, revision, fingerprint;
        std::vector<std::string> history;
        // Только в памяти: исходное содержимое активного экрана для диагностики ввода
        // и выбранный через Telegram аккаунт до согласия проверяемого.
        O content;
        J picked_account;
        // Строка поиска может содержать персональные данные, не сохраняем её в SQLite.
        std::string directory_name;
        bool private_data{};
    };

    /// @brief Экран и история навигации в памяти; допуском владеет Store.
    std::map<Id, Navigation> navigation_;

    /// @brief Сформировать параметры сообщения и отфильтровать неуместные кнопки для получателя.
    O message_args(Id uid, ScreenText text, A rows);

    /**
     * @brief Доставить новый экран и удалить заменённый; редактирование текстового экрана сохраняет ID.
     * Виджет доставляется новым сообщением; при окончательном отказе API возможен текстовый вариант.
     * @param invite ID рекомендации, если сообщение содержит невосстановимую ссылку.
     * @param reply Необязательная временная клавиатура штатного выбора пользователя.
     */
    void send(Id uid, ScreenText text, A rows = {}, Id invite = 0, O reply = {});

    /// @brief Удалить сообщение в личном чате; при отказе снять известные кнопки устаревшего экрана.
    bool erase_message(Id uid, Id message, bool inline_keyboard = false);

    /// @brief Повторить ограниченное число ранее неудачных удалений без хранения текста сообщений.
    void cleanup_messages();

    /// @brief Показать ошибку на активном экране, сохранив черновик и доступные кнопки.
    void feedback(Id uid, std::string text);

    /// @brief Удалить утратившие назначение сообщения с индивидуальными ссылками (ограниченная пачка).
    void cleanup_invites();

    /**
     * @brief Отправить отдельное уведомление, не меняя экран диалога.
     * @return Признак успешного вызова API; для не запустивших бота пользователей — false.
     */
    bool notify(Id uid, ScreenText text, A rows = {});

    /// @brief Показать раздел по текущим данным Store, не из кеша сообщений.
    void render_view(Id uid, const std::string& route);

    /// @brief Открыть раздел, сохранив маршрут возврата; главное меню сбрасывает его.
    void open_view(Id uid, std::string route);

    /// @brief Вернуться к предыдущему разделу с повторной проверкой прав и статусов.
    void previous_view(Id uid, std::string_view revision);

    /// @brief Запросить актуальное членство пользователя и обновить реестр.
    J live(Id uid);

    /// @brief Проверить действующее основание и актуальное членство собственника перед изменением рекомендаций.
    void require_sponsor(Id uid);

    /// @brief Разрешить числовой ID для ручной проверки; глобальный поиск имени через Bot API недоступен.
    Id manual_target(std::string_view value);

    /// @brief Поиск по имени только в локальном административном реестре с актуальной проверкой.
    Id registry_target(std::string_view value);

    /**
     * @brief Проверить аккаунт для ручной верификации.
     * @param picked ID получен из актуального users_shared с фильтром user_is_bot=false.
     * При штатном выборе отсутствие доступа к аккаунту через Bot API не отменяет выбор;
     * числовой ввод без подтверждения Telegram такого исключения не имеет.
     */
    J manual_user(Id uid, bool picked = false);

    /// @brief Дополнить недоступное через API представление выбранным в Telegram профилем из памяти.
    J manual_account(Id actor, Id target, bool picked);

    /// @brief Определить административную роль по конфигурации, делегированию и текущим правам Telegram.
    std::string role(Id uid);

    /// @brief Проверить административные полномочия; owner_only запрещает делегированному администратору действие.
    void require(Id uid, bool owner_only = false);

    /// @brief Получить название дома по ключу справочника; неизвестный ключ отклоняется.
    std::string house(std::string_view key);

    /// @brief Сформировать отображаемый адрес из записи с ключом дома и квартирой.
    std::string place(const J& record);

    /// @brief Сформировать подпись по известному имени и username; ID служит запасным обозначением.
    std::string label(Id uid);

    /// @brief Добавить кликабельное имя профиля и, при подробном просмотре, числовой ID.
    void append_user(ScreenText& msg, Id uid, bool detail = false);

    /// @brief Показать приветствие и условия обработки данных, учитывая контекст приглашения.
    void policy(Id uid);

    /// @brief Сбросить черновик после согласия и построить меню по действующим основаниям и полномочиям.
    void menu(Id uid);

    /// @brief Закрепить приглашение по хешу, завершить черновик и показать его кандидату.
    void claim(Id uid, std::string_view hash);

    /// @brief Обработать кнопки добровольного профиля и справочника; false для остальных команд.
    bool profile_callback(Id uid, const std::vector<std::string>& args);
    /// @brief Обработать текст/свой контакт в текущем шаге добровольного профиля или поиска.
    bool profile_message(Id uid, const J& message, const std::string& value);
    /// @brief Показать дополнительные данные владельцу профиля, не завися от членства в группе.
    void profile_menu(Id uid);
    /// @brief Показать проект согласия на добровольное хранение отдельно от верификации.
    void profile_consent(Id uid);
    /// @brief Показать сведения о данных и способ обращения к оператору.
    void privacy_menu(Id uid);
    /// @brief Проверить тестовый режим, действующее основание и текущее членство получателя.
    void require_directory(Id uid);
    /// @brief Открыть поиск в контактной книге.
    void directory_menu(Id uid);
    /// @brief Показать страницу разрешённых карточек без телефонов и скрытых полей.
    void directory_results(Id uid, std::string_view house, std::string_view apartment, std::string_view name, Id page = 0);
    /// @brief Показать только разрешённые поля одной карточки с повторной сетевой проверкой получателя.
    void directory_detail(Id uid, Id target);
    /// @brief Аннулировать активный экран справочника и поставить сообщение в существующую очередь очистки.
    void close_directory(Id uid);
    /// @brief Убрать активные результаты поиска и карточки при отзыве согласия/изменении поля.
    void invalidate_directory(Id target);
    /// @brief Обработать истечение тестовых согласий и поздравления по московской дате.
    void profile_tick();

    /// @brief Начать подачу заявки собственника с выбора дома.
    void application(Id uid);

    /// @brief Начать выбор категории; rid=0 означает новое приглашение, иначе изменение рекомендации.
    void category_menu(Id uid, Id rid = 0);

    /// @brief Проверить категорию и показать подтверждение ответственности собственника.
    void pledge(Id uid, Id rid, std::string category, std::string reason);

    /// @brief Показать карточку рекомендации и доступные действия одной из её сторон.
    void show_rec(Id uid, Id rid);

    /// @brief Показать входящие (incoming=true) либо выданные пользователем рекомендации.
    void list_recs(Id uid, bool incoming);

    /// @brief Проверить административные полномочия и открыть меню управления.
    void admin_menu(Id uid);
    /// @brief Показать постраничный список известных людей с действующим допуском или членством.
    void admin_residents(Id uid, Id page);
    /// @brief Показать раздельную статистику участников, квартир и контроля доступа.
    void admin_status(Id uid);

    /// @brief Показать ожидающую заявку и действия проверяющего.
    void app_detail(Id uid, Id target);

    /// @brief Сохранить очередной шаг ручной проверки и сформировать кнопки с новой меткой черновика.
    void manual_prompt(Id actor, O state, std::string_view step, std::string_view error = {});

    /// @brief Обработать переход ручной проверки, повторно проверив полномочия и метку шага.
    void manual_callback(Id actor, const std::vector<std::string>& args);

    /**
     * @brief Подготовить окончательное подтверждение собственника, не меняя его статус.
     * @param actor Проверяющий.
     * @param target Проверяемый пользователь.
     * @param h Ключ дома.
     * @param a Номер квартиры.
     * @param method Способ проверки personal или online.
     * @param date Дата выписки для online (ГГГГ-ММ-ДД).
     * @param revision Редакция заявки; 0 — ручная проверка без привязки к заявке.
     * @param manual Признак пошагового ручного диалога с возвратом назад.
     */
    void verify_prompt(Id actor, Id target, std::string h, std::string a, std::string method,
                       std::string date, Id revision = 0, bool manual = false);

    /// @brief Обработать служебную команду; args содержит имя команды первым элементом.
    void command(Id uid, const std::vector<std::string>& args);

    /// @brief Обработать данные кнопки в контексте пользователя и сохранённого шага.
    void callback(Id uid, std::string_view data);

    /// @brief Обработать личное сообщение; сообщения группы и вложения в реестр не записываются.
    void message(const J& msg);

    /// @brief Зарегистрировать заявку на вступление только в настроенную группу и обработать её.
    void join(const J& event);

    /// @brief Применить актуальное событие членства; защитить внешние блокировки от автоснятия.
    void member_update(const J& event);

    /// @brief Одобрить либо отклонить ожидающую заявку по действующим основаниям доступа.
    void resolve_join(Id uid);

    /**
     * @brief Проверить право входа, снять только собственную управляемую блокировку и обработать заявку.
     * При interactive=true также показать пользователю результат или ссылку входа.
     */
    void access(Id uid, bool interactive);

    /// @brief Исключить кандидата только после повторных защитных проверок и при включённом контроле.
    void remove(Id uid);

    /**
     * @brief Выполнить не более одной попытки напоминания по ключу этапа и пользователю.
     * @return true, если этап обработан (в том числе при отказе отправки).
     */
    bool notice(std::string key, Id uid, std::string text, A rows = {});

    /// @brief Обработать напоминания по срокам с ограничением числа этапов за один проход.
    void reminders();

    /// @brief Проверить наличие снимка состава и совпадение числа участников с Telegram.
    void count_check();

    /// @brief Сформировать упорядоченный список локальных кандидатов на исключение с причинами.
    A candidates();

    /// @brief Вычислить хеш проверяемого состава, кандидатов, срока кампании и снимка.
    std::string preview_hash();

    /// @brief Показать владельцу страницу предварительного списка (25 записей, отсчёт с нуля).
    void list_candidates(Id uid, Id page, std::string prefix = {});

    /// @brief Выключить автоматическое исключение и аннулировать текущий код разрешения.
    void pause();

public:
    /// @brief Связать контроллер с реестром и транспортом; проверить идентификаторы и привязку базы.
    Bot(Config cfg, Api& api, Store& store, J me);

    /**
     * @brief Проверить закрытость супергруппы, настройки приглашений, владельца и права бота.
     * @throws RuleError При несовместимых настройках или недостаточных полномочиях.
     */
    void validate_group();

    /**
     * @brief Обработать одно событие Telegram с изолированным контекстом экрана.
     * Ожидаемые отказы сообщаются пользователю; неожиданные ошибки передаются основному циклу.
     */
    void dispatch(const J& update);

    /// @brief Аннулировать снимок и автоматическое исключение при длительной паузе или откате часов.
    void check_poll_gap();

    /// @brief Выполнить периодическое обслуживание: сроки, напоминания, заявки, повторный допуск и исключения.
    void tick();

    /**
     * @brief Проверить внешний снимок состава по Telegram и атомарно обновить реестр членства.
     * При отказе прежний снимок недействителен; автоисключение остаётся выключенным.
     */
    void import_snapshot(const J& payload);

    /**
     * @brief Импортировать список известных ID небольшой группы (не более 100 участников).
     * @param ids Строки с ID; пустые строки и строки с # игнорируются.
     */
    void import_ids(std::string_view ids);
};

/**
 * @brief Режим определения ID без реестра и управления доступом.
 * Команда /groupid принимается только от фактического владельца группы;
 * running определяет продолжение цикла опроса.
 */
void discover(Api& api, const J& me, std::function<bool()> running);
} // namespace jk
