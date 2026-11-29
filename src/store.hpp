/**
 * @file store.hpp
 * @brief Интерфейс постоянного реестра и правил допуска.
 *
 * Store хранит основания для доступа отдельно от фактического членства.
 * Изменения связанных сущностей выполняются транзакционно; проверка полномочий
 * администратора и сетевые действия относятся к вызывающему модулю Bot.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#pragma once

#include "util.hpp"
#include <functional>
#include <sqlite3.h>

namespace jk
{
/// @brief Допустимые ключи категорий и отображаемые наименования.
extern const O categories;
/// @brief Начальные сроки (в сутках, кроме invite_hours); применяются при создании настроек.
extern const O defaults;

/**
 * @brief Владелец соединения SQLite и состояния прикладного реестра.
 * Не проверяет административные полномочия в Telegram: вызывающий код обязан
 * проверить их перед административными изменениями. Ожидаемые отказы — RuleError.
 */
class Store
{
    /// @brief Единственное соединение с базой, принадлежащее экземпляру Store.
    sqlite3* db_{};
    /// @brief Источник времени Unix; подменяется в испытаниях.
    std::function<Id()> clock_;

public:
    /**
     * @brief Открыть или создать базу, проверить версию схемы, заполнить отсутствующие настройки.
     * @param file Путь к SQLite или :memory: для временного реестра.
     * @param clock Источник времени в секундах Unix.
     */
    explicit Store(const std::filesystem::path& file, std::function<Id()> clock = now);

    /// @brief Закрыть принадлежащее объекту соединение.
    ~Store();

    Store(const Store&) = delete;

    Store& operator=(const Store&) = delete;

    /**
     * @brief Транзакция BEGIN IMMEDIATE с автоматическим откатом до явного commit().
     * Не предназначена для вложенных транзакций на том же соединении.
     */
    class Tx
    {
        Store& s_;
        bool committed_{};

    public:
        /// @brief Начать транзакцию записи и зарезервировать доступ к записи.
        explicit Tx(Store& s);

        /// @brief Откатить незавершённую транзакцию; исключения отката не распространяются.
        ~Tx();

        /// @brief Зафиксировать изменения и отключить автоматический откат.
        void commit();

        Tx(const Tx&) = delete;
    };

    /// @brief Получить текущее время от внедрённого источника.
    Id time() const
    {
        return clock_();
    }

    /**
     * @brief Выполнить SQL-запрос с позиционными параметрами.
     * @return Массив объектов по строкам результата; поддерживаются INTEGER, TEXT и NULL.
     */
    A all(const char* sql, std::initializer_list<json::value_ref> args = {});

    /// @brief Вернуть первую строку SQL-запроса или JSON null; уникальность результата не проверяется.
    J one(const char* sql, std::initializer_list<json::value_ref> args = {});

    /**
     * @brief Выполнить SQL без строк результата.
     * @return Число изменений по sqlite3_changes().
     */
    Id execute(const char* sql, std::initializer_list<json::value_ref> args = {});

    /// @brief Получить строковое значение настройки или def при отсутствии ключа.
    std::string setting(std::string_view key, std::string_view def = {});

    /// @brief Прочитать целочисленную настройку; отсутствующий ключ даёт 0.
    Id number(std::string_view key);

    /// @brief Создать или заменить строковое значение настройки.
    void set(std::string_view key, std::string_view val);

    /// @brief Сохранить целочисленную настройку в строковом виде.
    void set(std::string_view key, Id val)
    {
        set(key, std::to_string(val));
    }

    /**
     * @brief Привязать реестр к группе, владельцу и боту.
     * @throws RuleError Если ранее сохранённый ненулевой идентификатор не совпадает.
     */
    void bind(Id group, Id owner, Id bot);

    /// @brief Добавить запись журнала; actor=0 означает системное действие, subject=0 — отсутствие цели.
    void audit(Id actor, std::string_view action, Id subject = 0, std::string_view detail = {});

    /// @brief Создать минимальную запись пользователя, если её нет; проверить диапазон Telegram ID.
    void ensure(Id uid);

    /**
     * @brief Обновить признаки аккаунта по объекту User Telegram.
     * @param user Объект пользователя.
     * @param started Признак обращения в личном чате; сохраняется при последующих наблюдениях.
     * @return Telegram ID. Имя и username обновляются по полному объекту User после согласия.
     */
    Id observe(const J& user, bool started = false);

    /// @brief Прочитать запись пользователя или null при отсутствии.
    J user(Id uid);

    /// @brief Зафиксировать первое согласие; повторное обращение не изменяет исходную дату.
    void consent(Id uid);

    /// @brief Прочитать сохранённый черновик текущего диалога; для неизвестного ID — пустой объект.
    J flow(Id uid);

    /// @brief Сохранить черновик диалога; пустой объект завершает его.
    void flow(Id uid, const J& state);

    /// @brief Обновить членство; при отсутствии аннулировать незавершённые приглашения и смену категории.
    void membership(Id uid, bool present, std::string_view status);

    /// @brief Прочитать запись о собственнике независимо от действительности.
    J owner(Id uid);

    /// @brief Получить действующую запись незаблокированного собственника-человека или null.
    J active_owner(Id uid);

    /// @brief Локальная проверка права выдавать/изменять рекомендации. Bot обязан уточнить членство через API.
    bool can_recommend(Id uid);

    /// @brief Прочитать последнюю заявку пользователя независимо от её статуса.
    J application(Id uid);

    /**
     * @brief Создать ожидающую заявку с выбранным способом проверки.
     * Повторная заявка после завершения предыдущей увеличивает номер редакции.
     */
    void apply(Id uid, std::string_view house, std::string_view apartment, std::string_view method);

    /**
     * @brief Зафиксировать ручное подтверждение права собственности.
     * @param actor ID проверившего лица; его полномочия проверяет вызывающий код.
     * @param uid ID проверяемого пользователя.
     * @param house Проверенный ключ дома.
     * @param apartment Проверенный номер квартиры.
     * @param method personal либо online.
     * @param doc_date Дата выписки ГГГГ-ММ-ДД, обязательна для online.
     * @param require_limit Требовать ранее установленное число собственников для квартиры.
     * @note Вызывающий код подтверждает личность, документы и согласие пользователя;
     * метод не проверяет подлинность ЕГРН. Просроченные рекомендации не восстанавливаются.
     */
    void verify(Id actor, Id uid, std::string_view house, std::string_view apartment, std::string_view method,
                std::string_view doc_date = {}, bool require_limit = false);

    /// @brief Сколько неотозванных записей собственности относится к квартире, исключая указанный ID.
    /// Истечение срока верификации и выход из группы сами по себе не подтверждают утрату собственности.
    Id apartment_owner_count(std::string_view house, std::string_view apartment, Id exclude = 0);
    /// @brief Установленное администратором число собственников; 0 — ещё не установлено.
    Id apartment_owner_limit(std::string_view house, std::string_view apartment);
    /// @brief Зафиксировать число собственников по проверенным документам; ниже занятого числа не допускается.
    void set_apartment_owner_limit(Id actor, std::string_view house, std::string_view apartment, Id limit);

    /// @brief Отклонить ожидающую заявку и зарегистрировать решение проверяющего.
    void reject(Id actor, Id uid);

    /// @brief Продлить действующую верификацию по декларации собственника в последние 30 суток.
    void renew_owner(Id uid);

    /// @brief Отозвать запись собственника и все выданные им незавершённые и действующие рекомендации.
    void revoke_owner(Id actor, Id uid);

    /// @brief Зафиксировать истечение приглашений и рекомендаций, включая утративших действующего поручителя.
    void expire();

    /// @brief Число занятых мест собственника: открытые, принятые и действующие непросроченные записи.
    Id occupied(Id uid);

    /// @brief Получить настроенный срок для категории рекомендации в секундах.
    Id duration(std::string_view category);

    /**
     * @brief Зарезервировать одно из четырёх мест и создать одноразовое приглашение.
     * @param uid Действующий собственник.
     * @param category Ключ категории.
     * @param reason Обязательное основание для other.
     * @return ID рекомендации и исходный случайный секрет. В реестре сохраняется только хеш.
     */
    std::pair<Id, std::string> new_invite(Id uid, std::string_view category, std::string reason = {});

    /// @brief Прочитать рекомендацию по внутреннему ID независимо от состояния.
    J rec(Id rid);

    /// @brief Закрепить приглашение за кандидатом по исходному секрету. Возвращает ID рекомендации.
    Id claim(Id uid, std::string_view token);

    /**
     * @brief Закрепить приглашение за кандидатом по хешу секрета.
     * @return ID рекомендации. Повторный переход того же кандидата допустим до принятия категории.
     */
    Id claim_digest(Id uid, std::string_view hash);

    /**
     * @brief Зафиксировать согласие кандидата с категорией и удалить хеш приглашения.
     * @return ID рекомендующего собственника; допуск ещё не предоставляется.
     */
    Id accept(Id uid, Id rid);

    /**
     * @brief Активировать рекомендацию после согласия кандидата и решения действующего собственника.
     * @return ID кандидата.
     */
    Id confirm(Id uid, Id rid);

    /**
     * @brief Отозвать приглашение или рекомендацию по решению одной из её сторон.
     * @return ID кандидата или 0, если он ещё не определён.
     */
    Id revoke_rec(Id actor, Id rid);

    /// @brief Продлить действующую рекомендацию её собственником в последние 30 суток.
    void renew_rec(Id uid, Id rid);

    /**
     * @brief Создать предложение смены категории с новой редакцией, не меняя действующую категорию.
     * @return ID кандидата, которому требуется подтвердить предложение.
     */
    Id change_rec(Id uid, Id rid, std::string_view category, std::string reason = {});

    /**
     * @brief Принять или отклонить предложение конкретной редакции от имени кандидата.
     * При принятии срок не увеличивается сверх ранее установленного.
     */
    void decide_change(Id uid, Id rid, Id revision, bool agree);

    /// @brief Получить одно действующее основание по рекомендации действующего собственника или null.
    J valid_rec(Id uid);

    /**
     * @brief Вычислить право доступа: согласие, отсутствие блокировки и признака бота, действующее основание.
     * Не учитывает фактическое членство, административные исключения из проверки и отсрочки.
     */
    bool eligible(Id uid);

    /// @brief Версия и срок согласия тестового профиля; не являются утверждённым регламентом эксплуатации.
    static constexpr Id PROFILE_CONSENT_VERSION = 1;
    static constexpr Id PROFILE_TEST_DAYS = 365;

    /// @brief Действующая запись добровольного профиля (не основание допуска).
    J profile(Id uid);
    /// @brief Создать или продлить профиль только после явного согласия проверенного пользователя.
    void accept_profile(Id uid);
    /// @brief Записать проверенное добровольное поле name, phone или birthday; пустое значение удаляет его.
    void set_profile_field(Id uid, std::string_view field, std::string value);
    /// @brief Адрес собственной действующей верификации; адрес поручителя не предоставляется.
    J profile_address(Id uid);
    /// @brief Разрешить либо прекратить предоставление одного поля. Адрес сверяется с показанным при согласии.
    void share_profile_field(Id uid, std::string_view field, bool allow,
                             std::string_view house = {}, std::string_view apartment = {});
    /// @brief Установить отдельный режим поздравлений off, private или group.
    void profile_greeting(Id uid, std::string_view mode);
    /// @brief Удалить дополнительные данные и их согласия; основания допуска не меняются.
    void delete_profile(Id uid);
    /// @brief Удалить профили с истёкшим сроком; возвращает ID удалённых записей для очистки экранов.
    A expire_profiles();
    /// @brief Только разрешённые поля одной карточки; null при отсутствии действующего согласия.
    J directory_card(Id uid);
    /// @brief До 11 совпадений для поиска по разрешённому имени или адресу, без телефонов.
    A directory_search(std::string_view house, std::string_view apartment, std::string_view name);
    /// @brief Страница из 10 карточек и одна дополнительная для признака следующей страницы.
    /// Пустой фильтр предназначен для явного просмотра «Все жители»; только разрешённые поля, без телефонов.
    A directory_page(std::string_view house, std::string_view apartment, std::string_view name, Id page);
    /// @brief Сбросить разрешения на адрес при прекращении или изменении собственной верификации.
    /// Возвращает ID затронутых профилей для очистки экранов.
    A clear_stale_profile_addresses();
    /// @brief Кандидаты на поздравление по дню и месяцу; не выдаёт телефоны и адреса.
    A birthday_candidates(std::string_view month_day, std::string_view day);
    /// @brief Зафиксировать единственную попытку поздравления до сетевой отправки, с защитой от отката даты.
    bool claim_birthday(Id uid, std::string_view month_day, std::string_view day, std::string_view mode);

    /**
     * @brief Получить причину возможного исключения с учётом кампании, отсрочек и защищённых ролей.
     * @return Пустая строка при отсутствии оснований для исключения. Это локальная оценка,
     * перед сетевым исключением требуется актуальная проверка членства и полномочий.
     */
    std::string exclusion_reason(Id uid);

    /**
     * @brief Изменить административную блокировку в реестре. При блокировке отозвать основания и заявки;
     * снятие блокировки не восстанавливает их. Сетевое исключение выполняет Bot.
     */
    void block(Id actor, Id uid, bool blocked);

    /**
     * @brief Создать отдельную согласованную копию SQLite штатным API.
     * @param destination Путь к новому файлу; существующий файл не перезаписывается.
     */
    void backup(const std::filesystem::path& destination);
};

/**
 * @brief Проверить категорию и основание.
 * @return Нормализованное основание для other либо пустая строка для остальных категорий.
 */
std::string check_category(std::string_view category, std::string reason);
} // namespace jk
