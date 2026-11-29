/**
 * @file store.cpp
 * @brief Реализация реестра SQLite и жизненного цикла оснований допуска.
 *
 * Реестр содержит участников, собственников, заявки, рекомендации, параметры
 * кампании и журнал. Действительность оснований определяется сроком и статусом;
 * история отозванных записей сохраняется. Хранилище не выполняет сетевые запросы.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#include "store.hpp"
#include <memory>

namespace jk
{
// Стабильные ключи сохраняются в БД; русские подписи предназначены только для интерфейса.
const O categories{{"spouse", "Супруг / супруга"},
                   {"child", "Сын / дочь"},
                   {"parent", "Родитель"},
                   {"relative", "Другой родственник"},
                   {"tenant", "Арендатор"},
                   {"other", "Иное лицо"}};
// Сроки применяются к новым операциям, не пересчитывая уже выданные основания.
const O defaults{{"primary_days", 30},
                 {"review_days", 14},
                 {"owner_days", 365},
                 {"family_days", 365},
                 {"tenant_days", 180},
                 {"other_days", 90},
                 {"invite_hours", 72}};
// Схема перенесена из исходного проекта, но новая программа использует отдельный каталог данных.
// users.present: -1 — неизвестно, 0 — отсутствует, 1 — состоит в группе.
// legacy отмечает участников на старте первичной проверки, managed_ban — блокировку бота.
// owners и recommendations хранят основание доступа отдельно от членства;
// flow — черновик диалога, notices — учёт обработанных этапов напоминаний.
// Состояния рекомендации: open → claimed → active; конечные revoked и expired.
// Согласие кандидата внутри claimed фиксируется отдельно, без предоставления доступа.
static const char* schema = R"SQL(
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
CREATE TABLE IF NOT EXISTS message_cleanup(user_id INTEGER NOT NULL, message_id INTEGER NOT NULL,
    inline_keyboard INTEGER NOT NULL, retry_at INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY(user_id,message_id));

)SQL";

/// @brief Преобразовать код SQLite в исключение без вывода SQL и значений параметров.
static void check(int code, sqlite3* db)
{
    if (code != SQLITE_OK)
    {
        throw std::runtime_error("SQLite: код " + std::to_string(code) + "; " +
                                 sqlite3_errstr(sqlite3_extended_errcode(db)));
    }
}

/// @brief Преобразовать платформенный путь в UTF-8, требуемый SQLite.
static std::string path8(const std::filesystem::path& p)
{
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
}

/**
 * @brief Подготовить SQL и связать параметры с проверкой числа и типов; выражения SQL
 * задаются кодом, пользовательские значения передаются отдельно.
 * @return Владеющий объект, автоматически завершающий подготовленный запрос.
 */
static auto statement(sqlite3* db, const char* sql, std::initializer_list<json::value_ref> args)
{
    sqlite3_stmt* raw = nullptr;
    const int rc = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> s(raw, sqlite3_finalize);
    check(rc, db);
    if (sqlite3_bind_parameter_count(raw) != int(args.size()))
    {
        throw std::runtime_error("SQLite: неверное количество параметров.");
    }
    int i = 0;
    for (const auto& ref : args)
    {
        const J a = ref;
        ++i;
        int r;
        if (a.is_null())
        {
            r = sqlite3_bind_null(raw, i);
        }
        else if (a.is_string())
        {
            auto& v = a.as_string();
            r = sqlite3_bind_text(raw, i, v.data(), int(v.size()), SQLITE_TRANSIENT);
        }
        else if (a.is_int64() || a.is_uint64() || a.is_bool())
        {
            r = sqlite3_bind_int64(raw, i, a.is_bool() ? a.as_bool() : num(a));
        }
        else
        {
            throw std::runtime_error("SQLite: неподдерживаемый тип параметра.");
        }
        check(r, db);
    }
    return s;
}

Store::Store(const std::filesystem::path& file, std::function<Id()> clock) : clock_(std::move(clock))
{
    if (file != ":memory:")
    {
        std::filesystem::create_directories(file.parent_path());
    }
    const int r =
        sqlite3_open_v2(path8(file).c_str(), &db_,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr);
    try
    {
        check(r, db_);
        check(sqlite3_exec(db_, "PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA busy_timeout=5000; PRAGMA secure_delete=ON;",
                           nullptr, nullptr, nullptr),
              db_);
        // Последовательные миграции дополняют прежний реестр; основания допуска и журнал не пересоздаются.
        // secure_delete очищает освобождаемые ячейки, но не заменяет шифрование/WAL и регламент резервирования.
        auto v = n(one("PRAGMA user_version"), "user_version");
        if (v < 0 || v > 4)
        {
            throw std::runtime_error("Неподдерживаемая версия базы.");
        }
        {
            Tx tx(*this);
            check(sqlite3_exec(db_, schema, nullptr, nullptr, nullptr), db_);
            if (v < 2)
            {
                execute("ALTER TABLE users ADD COLUMN username TEXT NOT NULL DEFAULT ''");
                execute("ALTER TABLE users ADD COLUMN screen_message INTEGER NOT NULL DEFAULT 0");
                execute("ALTER TABLE users ADD COLUMN screen_kind INTEGER NOT NULL DEFAULT 0");
                execute("ALTER TABLE users ADD COLUMN feedback_message INTEGER NOT NULL DEFAULT 0");
                execute("ALTER TABLE recommendations ADD COLUMN invite_message INTEGER NOT NULL DEFAULT 0");
                execute("CREATE INDEX IF NOT EXISTS users_username ON users(username COLLATE NOCASE)");
                execute("UPDATE recommendations SET status='revoked',token_hash=NULL,"
                        "pending_category=NULL,pending_reason=NULL WHERE status IN ('open','claimed') "
                        "AND sponsor IN (SELECT id FROM users WHERE present=0)");
                execute("UPDATE recommendations SET pending_category=NULL,pending_reason=NULL "
                        "WHERE status='active' AND sponsor IN (SELECT id FROM users WHERE present=0)");
                execute("PRAGMA user_version=2");
            }
            if (v < 3)
            {
                // Добровольный профиль отделён от оснований доступа и не создаётся при миграции.
                check(sqlite3_exec(db_, R"SQL(
CREATE TABLE neighbor_profiles(
    user_id INTEGER PRIMARY KEY REFERENCES users(id), consent_version INTEGER NOT NULL,
    consent_at INTEGER NOT NULL, expires INTEGER NOT NULL,
    full_name TEXT NOT NULL DEFAULT '', phone TEXT NOT NULL DEFAULT '', birthday TEXT NOT NULL DEFAULT '',
    share_name_at INTEGER, share_phone_at INTEGER, share_address_at INTEGER,
    house TEXT NOT NULL DEFAULT '', apartment TEXT NOT NULL DEFAULT '',
    birthday_mode TEXT NOT NULL DEFAULT 'off' CHECK(birthday_mode IN ('off','private','group')),
    birthday_consent_at INTEGER, last_greeting_day TEXT NOT NULL DEFAULT '');
CREATE VIEW neighbor_directory AS SELECT user_id,expires,
    CASE WHEN share_name_at IS NOT NULL THEN full_name ELSE '' END AS name,
    CASE WHEN share_phone_at IS NOT NULL THEN phone ELSE '' END AS phone,
    CASE WHEN share_address_at IS NOT NULL THEN house ELSE '' END AS house,
    CASE WHEN share_address_at IS NOT NULL THEN apartment ELSE '' END AS apartment
    FROM neighbor_profiles WHERE (share_name_at IS NOT NULL AND full_name<>'') OR
         (share_address_at IS NOT NULL AND house<>'' AND apartment<>'');
PRAGMA user_version=3;
)SQL", nullptr, nullptr, nullptr), db_);
            }
            if (v < 4)
            {
                // Число правообладателей известно только после просмотра документов; не выводим его из реестра.
                execute("CREATE TABLE apartment_owner_limits(house TEXT NOT NULL,apartment TEXT NOT NULL,"
                        "owner_limit INTEGER NOT NULL CHECK(owner_limit>0),PRIMARY KEY(house,apartment))");
                execute("PRAGMA user_version=4");
            }
            tx.commit();
        }
        // При перезапуске не перезаписываем сроки, изменённые владельцем.
        for (const auto& kv : defaults)
        {
            execute("INSERT OR IGNORE INTO settings VALUES (?,?)",
                    {kv.key(), std::to_string(num(kv.value()))});
        }
    }
    catch (...)
    {
        sqlite3_close(db_);
        db_ = nullptr;
        throw;
    }
}

Store::~Store()
{
    sqlite3_close(db_);
}

Store::Tx::Tx(Store& s) : s_(s)
{
    // Захват записи до чтения защищает составные проверки, в частности лимит рекомендаций.
    s_.execute("BEGIN IMMEDIATE");
}

Store::Tx::~Tx()
{
    if (!committed_)
    {
        try
        {
            s_.execute("ROLLBACK");
        }
        catch (...)
        {
        }
    }
}

void Store::Tx::commit()
{
    s_.execute("COMMIT");
    committed_ = true;
}

A Store::all(const char* sql, std::initializer_list<json::value_ref> args)
{
    auto s = statement(db_, sql, args);
    A rows;
    int r;
    while ((r = sqlite3_step(s.get())) == SQLITE_ROW)
    {
        O row;
        for (int i = 0; i < sqlite3_column_count(s.get()); ++i)
        {
            const char* k = sqlite3_column_name(s.get(), i);
            switch (sqlite3_column_type(s.get(), i))
            {
            case SQLITE_INTEGER:
                row[k] = Id(sqlite3_column_int64(s.get(), i));
                break;
            case SQLITE_TEXT:
            {
                auto p = reinterpret_cast<const char*>(sqlite3_column_text(s.get(), i));
                row[k] = std::string_view(p, sqlite3_column_bytes(s.get(), i));
                break;
            }
            case SQLITE_NULL:
                row[k] = nullptr;
                break;
            default:
                throw std::runtime_error("SQLite: неподдерживаемый тип результата.");
            }
        }
        rows.push_back(std::move(row));
    }
    if (r != SQLITE_DONE)
    {
        check(r, db_);
    }
    return rows;
}

J Store::one(const char* sql, std::initializer_list<json::value_ref> args)
{
    auto rows = all(sql, args);
    return rows.empty() ? J() : std::move(rows.front());
}

Id Store::execute(const char* sql, std::initializer_list<json::value_ref> args)
{
    auto s = statement(db_, sql, args);
    auto r = sqlite3_step(s.get());
    if (r != SQLITE_DONE)
    {
        check(r, db_);
    }
    return sqlite3_changes(db_);
}

std::string Store::setting(std::string_view k, std::string_view def)
{
    auto j = one("SELECT value FROM settings WHERE key=?", {k});
    return exists(j) ? text(j, "value") : std::string(def);
}

Id Store::number(std::string_view k)
{
    return integer(setting(k, "0"), INT64_MIN, INT64_MAX);
}

void Store::set(std::string_view k, std::string_view v)
{
    execute("INSERT INTO settings VALUES (?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value", {k, v});
}

void Store::bind(Id group, Id owner, Id bot)
{
    Tx tx(*this);
    for (auto [key, val] : {std::pair{"group_id", group}, {"owner_id", owner}, {"bot_id", bot}})
    {
        // Запрещаем использовать реестр другой группы или бота с новой конфигурацией.
        auto old = number(key);
        if (old && old != val)
        {
            throw RuleError("База привязана к другой группе, владельцу или боту.");
        }
        set(key, val);
    }
    tx.commit();
}

void Store::audit(Id actor, std::string_view action, Id subject, std::string_view details)
{
    execute("INSERT INTO audit(at,actor,action,subject,details) VALUES (?,?,?,?,?)",
            {time(), actor, action, subject ? J(subject) : J(), details});
}

void Store::ensure(Id uid)
{
    if (uid <= 0 || uid >= (Id(1) << 52))
    {
        throw RuleError("Некорректный Telegram ID.");
    }
    execute("INSERT OR IGNORE INTO users(id) VALUES (?)", {uid});
}

Id Store::observe(const J& u, bool started)
{
    auto uid = n(u, "id");
    ensure(uid);
    // До согласия допустима минимальная техническая запись без сохранения имени.
    auto name = trim(text(u, "first_name") + " " + text(u, "last_name"));
    if (utf8_length(name) > 100)
    {
        name = "";
    }
    // Объект User из Telegram — источник актуального имени. Отсутствующий username
    // после полного наблюдения означает, что старый псевдоним использовать нельзя.
    auto username = text(u, "username");
    if (username.size() > 32 || username.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)
    {
        username.clear();
    }
    const bool profile = get(u, "first_name").is_string();
    execute("UPDATE users SET is_bot=?,started=MAX(started,?),"
            "name=CASE WHEN consent_at IS NOT NULL AND ? THEN ? ELSE name END,"
            "username=CASE WHEN consent_at IS NOT NULL AND ? THEN ? ELSE username END WHERE id=?",
            {b(u, "is_bot"), started, profile, name, profile, username, uid});
    return uid;
}

J Store::user(Id uid)
{
    return one("SELECT * FROM users WHERE id=?", {uid});
}

void Store::consent(Id uid)
{
    ensure(uid);
    execute("UPDATE users SET consent_at=COALESCE(consent_at,?) WHERE id=?", {time(), uid});
}

J Store::flow(Id uid)
{
    auto u = user(uid);
    return exists(u) ? json::parse(text(u, "flow")) : J(O{});
}

void Store::flow(Id uid, const J& j)
{
    execute("UPDATE users SET flow=? WHERE id=?", {json::serialize(j), uid});
}

void Store::membership(Id uid, bool p, std::string_view status)
{
    // При импорте снимка работаем в уже открытой транзакции. При отдельном событии
    // членство и прекращение незавершённых приглашений фиксируются атомарно.
    std::unique_ptr<Tx> tx;
    if (sqlite3_get_autocommit(db_))
    {
        tx = std::make_unique<Tx>(*this);
    }
    ensure(uid);
    execute("UPDATE users SET present=?,status=?,join_pending=CASE WHEN ? THEN 0 ELSE join_pending "
            "END,legacy=CASE WHEN ? THEN legacy ELSE 0 END WHERE id=?",
            {p, status, p, p, uid});
    if (!p)
    {
        for (const auto& r : all("SELECT id,candidate FROM recommendations WHERE sponsor=? "
                                 "AND status IN ('open','claimed')", {uid}))
        {
            execute("UPDATE recommendations SET status='revoked',token_hash=NULL,"
                    "pending_category=NULL,pending_reason=NULL WHERE id=?", {n(r, "id")});
            audit(0, "invitation_sponsor_left", n(r, "candidate"), std::to_string(n(r, "id")));
        }
        // Действующие рекомендации сохраняем (вариант А); незавершённая смена категории отменяется.
        execute("UPDATE recommendations SET pending_category=NULL,pending_reason=NULL "
                "WHERE sponsor=? AND status='active'", {uid});
        auto step = text(flow(uid), "step");
        if (step == "category" || step == "reason" || step == "pledge")
        {
            flow(uid, O{});
        }
    }
    if (tx)
    {
        tx->commit();
    }
}

bool Store::can_recommend(Id uid)
{
    return exists(active_owner(uid)) && n(user(uid), "present") == 1;
}

J Store::owner(Id uid)
{
    return one("SELECT * FROM owners WHERE user_id=?", {uid});
}

J Store::active_owner(Id uid)
{
    return one("SELECT o.* FROM owners o JOIN users u ON u.id=o.user_id WHERE o.user_id=? AND o.revoked=0 "
               "AND o.expires>? AND u.blocked=0 AND u.is_bot=0",
               {uid, time()});
}

J Store::application(Id uid)
{
    return one("SELECT * FROM applications WHERE user_id=?", {uid});
}

void Store::apply(Id uid, std::string_view h, std::string_view a, std::string_view method)
{
    Tx tx(*this);
    auto u = user(uid);
    if (!exists(get(u, "consent_at")) || b(u, "blocked") || b(u, "is_bot") || exists(active_owner(uid)) ||
        text(application(uid), "status") == "pending")
    {
        throw RuleError("Подача заявки недоступна.");
    }
    if (method != "personal" && method != "online")
    {
        throw RuleError("Выберите способ проверки.");
    }
    execute("INSERT INTO applications(user_id,house,apartment,method,submitted,status,reviewed_by) VALUES "
            "(?,?,?,?,?,'pending',NULL) ON CONFLICT(user_id) DO UPDATE SET "
            "house=excluded.house,apartment=excluded.apartment,method=excluded.method,submitted=excluded."
            "submitted,status='pending',reviewed_by=NULL,revision=applications.revision+1",
            {uid, h, a, method, time()});
    audit(uid, "application", uid, method);
    tx.commit();
}

Id Store::apartment_owner_count(std::string_view h, std::string_view a, Id exclude)
{
    // В старых записях могли сохраниться начальные нули; не считаем их отдельным адресом.
    return n(one("SELECT COUNT(*) AS cnt FROM owners WHERE house=? AND ltrim(apartment,'0')=? "
                 "AND revoked=0 AND user_id<>?", {h, a, exclude}), "cnt");
}

Id Store::apartment_owner_limit(std::string_view h, std::string_view a)
{
    return n(one("SELECT owner_limit FROM apartment_owner_limits WHERE house=? AND apartment=?", {h, a}), "owner_limit");
}

void Store::set_apartment_owner_limit(Id actor, std::string_view h, std::string_view a, Id limit)
{
    Tx tx(*this);
    if (limit <= 0 || limit < apartment_owner_count(h, a))
        throw RuleError("Число собственников не может быть меньше количества неотозванных записей. Проверьте реестр.");
    execute("INSERT INTO apartment_owner_limits(house,apartment,owner_limit) VALUES(?,?,?) "
            "ON CONFLICT(house,apartment) DO UPDATE SET owner_limit=excluded.owner_limit", {h, a, limit});
    audit(actor, "apartment_owner_limit", 0, std::string(h) + "/" + std::string(a) + " " + std::to_string(limit));
    tx.commit();
}

void Store::verify(Id actor, Id uid, std::string_view h, std::string_view a, std::string_view method,
                   std::string_view doc, bool require_limit)
{
    if (method != "personal" && method != "online")
    {
        throw RuleError("Выберите способ проверки.");
    }
    auto t = time();
    J issued = method == "online" ? J(document_date(doc, t)) : J();
    // Сначала завершаем просроченные рекомендации, иначе новая верификация поручителя
    // могла бы сделать ранее недействительные рекомендации снова действующими.
    expire();
    Tx tx(*this);
    ensure(uid);
    auto u = user(uid);
    if (b(u, "blocked") || b(u, "is_bot"))
    {
        throw RuleError("Бот или заблокированный аккаунт не может быть собственником.");
    }
    const auto limit = apartment_owner_limit(h, a);
    if (!limit && require_limit)
        throw RuleError("Сначала укажите число собственников квартиры по документам.");
    if (limit && apartment_owner_count(h, a, uid) >= limit)
        throw RuleError("Достигнут лимит собственников квартиры. Проверьте документы и реестр.");
    consent(uid);
    execute("INSERT INTO owners VALUES (?,?,?,?,?,?,?,?,0) ON CONFLICT(user_id) DO UPDATE SET "
            "house=excluded.house,apartment=excluded.apartment,method=excluded.method,doc_date=excluded.doc_"
            "date,verified_by=excluded.verified_by,verified_at=excluded.verified_at,expires=excluded.expires,"
            "revoked=0",
            {uid, h, a, method, issued, actor, t, t + number("owner_days") * DAY});
    execute("UPDATE applications SET status='approved',reviewed_by=? WHERE user_id=?", {actor, uid});
    audit(actor, "verify", uid, std::string(h) + "/" + std::string(a) + " " + std::string(method));
    tx.commit();
}

void Store::reject(Id actor, Id uid)
{
    Tx tx(*this);
    if (!execute(
        "UPDATE applications SET status='rejected',reviewed_by=? WHERE user_id=? AND status='pending'",
        {actor, uid}))
    {
        throw RuleError("Нет ожидающей заявки.");
    }
    audit(actor, "reject", uid);
    tx.commit();
}

void Store::renew_owner(Id uid)
{
    Tx tx(*this);
    auto o = active_owner(uid);
    if (!exists(o) || n(o, "expires") > time() + 30 * DAY)
    {
        throw RuleError("Продление доступно в последние 30 дней действующей проверки.");
    }
    execute("UPDATE owners SET expires=? WHERE user_id=?", {time() + number("owner_days") * DAY, uid});
    audit(uid, "renew_owner_declaration", uid);
    tx.commit();
}

void Store::revoke_owner(Id actor, Id uid)
{
    Tx tx(*this);
    if (!exists(owner(uid)))
    {
        throw RuleError("Нет записи собственника.");
    }
    execute("UPDATE owners SET revoked=1 WHERE user_id=?", {uid});
    execute("UPDATE recommendations SET "
            "status='revoked',token_hash=NULL,pending_category=NULL,pending_reason=NULL WHERE sponsor=? AND "
            "status IN ('open','claimed','active')",
            {uid});
    audit(actor, "revoke_owner", uid);
    tx.commit();
}

void Store::expire()
{
    auto t = time();
    Tx tx(*this);
    auto rows = all(
        R"SQL(SELECT r.id,r.candidate FROM recommendations r WHERE (r.status IN ('open','claimed') AND r.invite_expires<=?) OR (r.status='active' AND r.expires<=?) OR (r.status IN ('open','claimed','active') AND NOT EXISTS (SELECT 1 FROM owners o JOIN users u ON u.id=o.user_id WHERE o.user_id=r.sponsor AND o.revoked=0 AND o.expires>? AND u.blocked=0 AND u.is_bot=0)))SQL",
        {t, t, t});
    for (const auto& r : rows)
    {
        execute("UPDATE recommendations SET "
                "status='expired',token_hash=NULL,pending_category=NULL,pending_reason=NULL WHERE id=?",
                {n(r, "id")});
        audit(0, "recommendation_expired", n(r, "candidate"), std::to_string(n(r, "id")));
    }
    tx.commit();
}

Id Store::occupied(Id uid)
{
    auto t = time();
    return n(one("SELECT COUNT(*) AS cnt FROM recommendations WHERE sponsor=? AND ((status IN "
                 "('open','claimed') AND invite_expires>?) OR (status='active' AND expires>?))",
                 {uid, t, t}),
             "cnt");
}

Id Store::duration(std::string_view c)
{
    return number(c == "tenant" ? "tenant_days" : c == "other" ? "other_days" : "family_days") * DAY;
}

std::string check_category(std::string_view c, std::string reason)
{
    if (!categories.contains(c))
    {
        throw RuleError("Выберите категорию.");
    }
    reason = trim(reason);
    if (c == "other" && (reason.empty() || utf8_length(reason) > 160))
    {
        throw RuleError("Для иного лица укажите основание (1–160 символов).");
    }
    return c == "other" ? reason : std::string{};
}

std::pair<Id, std::string> Store::new_invite(Id uid, std::string_view c, std::string reason)
{
    reason = check_category(c, std::move(reason));
    Tx tx(*this);
    if (!can_recommend(uid))
    {
        throw RuleError("Рекомендовать может только подтверждённый собственник.");
    }
    // Проверяем лимит внутри транзакции, учитывая также ещё не принятые приглашения.
    if (occupied(uid) >= 4)
    {
        throw RuleError("Все четыре места заняты.");
    }
    // Секрет доступен только при создании ссылки; хеш позволяет проверить её без хранения оригинала.
    auto token = random_hex(24);
    execute("INSERT INTO recommendations(sponsor,category,reason,token_hash,invite_expires,status,created) "
            "VALUES (?,?,?,?,?,'open',?)",
            {uid, c, reason, digest(token), time() + number("invite_hours") * 3600, time()});
    auto rid = Id(sqlite3_last_insert_rowid(db_));
    audit(uid, "invite", 0, std::to_string(rid));
    tx.commit();
    return {rid, token};
}

J Store::rec(Id rid)
{
    return one("SELECT * FROM recommendations WHERE id=?", {rid});
}

Id Store::claim(Id uid, std::string_view token)
{
    return claim_digest(uid, digest(token));
}

Id Store::claim_digest(Id uid, std::string_view hash)
{
    Tx tx(*this);
    auto u = user(uid), r = one("SELECT * FROM recommendations WHERE token_hash=?", {hash});
    auto status = text(r, "status");
    auto sponsor = n(r, "sponsor"), rid = n(r, "id");
    if (!exists(get(u, "consent_at")) || b(u, "blocked") || b(u, "is_bot") ||
        (status != "open" && status != "claimed") || n(r, "invite_expires") <= time() ||
        !can_recommend(sponsor))
    {
        throw RuleError("Приглашение недействительно или истекло.");
    }
    if (sponsor == uid)
    {
        throw RuleError("Нельзя рекомендовать себя.");
    }
    // Первый получатель закрепляет ссылку за своим ID; второй аккаунт использовать её не может.
    if (n(r, "candidate") && n(r, "candidate") != uid)
    {
        throw RuleError("Приглашение уже использовано.");
    }
    if (exists(one("SELECT 1 FROM recommendations WHERE sponsor=? AND candidate=? AND id<>? AND "
                   "((status='active' AND expires>?) OR (status='claimed' AND invite_expires>?))",
                   {sponsor, uid, rid, time(), time()})))
    {
        throw RuleError("Этот собственник уже рекомендовал вас.");
    }
    execute("UPDATE recommendations SET candidate=?,status='claimed' WHERE id=?", {uid, rid});
    audit(uid, "claim", uid, std::to_string(rid));
    tx.commit();
    return rid;
}

Id Store::accept(Id uid, Id rid)
{
    Tx tx(*this);
    auto r = rec(rid);
    auto sponsor = n(r, "sponsor");
    if (n(r, "candidate") != uid || text(r, "status") != "claimed" || n(r, "invite_expires") <= time() ||
        !can_recommend(sponsor) || b(user(uid), "blocked") || b(user(uid), "is_bot"))
    {
        throw RuleError("Приглашение недоступно.");
    }
    // Согласие завершает использование секрета, но не заменяет решение собственника.
    execute("UPDATE recommendations SET accepted=1,token_hash=NULL WHERE id=?", {rid});
    audit(uid, "accept_category", uid, std::to_string(rid));
    tx.commit();
    return sponsor;
}

Id Store::confirm(Id uid, Id rid)
{
    Tx tx(*this);
    auto r = rec(rid);
    auto candidate = n(r, "candidate");
    auto u = user(candidate);
    if (n(r, "sponsor") != uid || text(r, "status") != "claimed" || !b(r, "accepted") ||
        n(r, "invite_expires") <= time() || !can_recommend(uid) || !exists(get(u, "consent_at")) ||
        b(u, "blocked") || b(u, "is_bot"))
    {
        throw RuleError("Нет действующего подтверждения кандидата.");
    }
    // Срок рекомендации отсчитываем от окончательного решения собственника, а не от выдачи ссылки.
    execute("UPDATE recommendations SET status='active',expires=?,token_hash=NULL WHERE id=?",
            {time() + duration(text(r, "category")), rid});
    audit(uid, "confirm_recommendation", candidate, std::to_string(rid));
    tx.commit();
    return candidate;
}

Id Store::revoke_rec(Id actor, Id rid)
{
    Tx tx(*this);
    auto r = rec(rid);
    auto s = text(r, "status");
    if ((actor != n(r, "sponsor") && actor != n(r, "candidate")) ||
        (s != "open" && s != "claimed" && s != "active"))
    {
        throw RuleError("Рекомендация недоступна.");
    }
    execute("UPDATE recommendations SET "
            "status='revoked',token_hash=NULL,pending_category=NULL,pending_reason=NULL WHERE id=?",
            {rid});
    auto candidate = n(r, "candidate");
    audit(actor, "revoke_recommendation", candidate, std::to_string(rid));
    tx.commit();
    return candidate;
}

void Store::renew_rec(Id uid, Id rid)
{
    Tx tx(*this);
    auto r = rec(rid);
    auto e = n(r, "expires");
    if (n(r, "sponsor") != uid || text(r, "status") != "active" || !can_recommend(uid) ||
        e <= time() || e > time() + 30 * DAY)
    {
        throw RuleError("Продление доступно в последние 30 дней действия рекомендации.");
    }
    execute("UPDATE recommendations SET expires=? WHERE id=?", {time() + duration(text(r, "category")), rid});
    audit(uid, "renew_recommendation", n(r, "candidate"), std::to_string(rid));
    tx.commit();
}

Id Store::change_rec(Id uid, Id rid, std::string_view c, std::string reason)
{
    reason = check_category(c, std::move(reason));
    Tx tx(*this);
    auto r = rec(rid);
    if (n(r, "sponsor") != uid || text(r, "status") != "active" || n(r, "expires") <= time() ||
        !can_recommend(uid))
    {
        throw RuleError("Рекомендация недоступна.");
    }
    execute("UPDATE recommendations SET "
            "pending_category=?,pending_reason=?,pending_revision=pending_revision+1 WHERE id=?",
            {c, reason, rid});
    auto candidate = n(r, "candidate");
    audit(uid, "propose_category", candidate, std::to_string(rid));
    tx.commit();
    return candidate;
}

void Store::decide_change(Id uid, Id rid, Id revision, bool agree)
{
    Tx tx(*this);
    auto r = rec(rid);
    if (n(r, "candidate") != uid || text(r, "status") != "active" || text(r, "pending_category").empty() ||
        n(r, "pending_revision") != revision || n(r, "expires") <= time() ||
        !can_recommend(n(r, "sponsor")))
    {
        throw RuleError("Нет действующего предложения.");
    }
    // Смена категории может сократить срок; продление выполняется отдельной операцией.
    if (agree)
    {
        execute(
            "UPDATE recommendations SET category=pending_category,reason=pending_reason,expires=? WHERE id=?",
            {std::min(n(r, "expires"), time() + duration(text(r, "pending_category"))), rid});
    }
    execute("UPDATE recommendations SET pending_category=NULL,pending_reason=NULL WHERE id=?", {rid});
    audit(uid, agree ? "accept_change" : "decline_change", uid, std::to_string(rid));
    tx.commit();
}

J Store::valid_rec(Id uid)
{
    return one(
        R"SQL(SELECT r.* FROM recommendations r JOIN owners o ON o.user_id=r.sponsor JOIN users u ON u.id=o.user_id WHERE r.candidate=? AND r.status='active' AND r.expires>? AND o.revoked=0 AND o.expires>? AND u.blocked=0 AND u.is_bot=0 LIMIT 1)SQL",
        {uid, time(), time()});
}

bool Store::eligible(Id uid)
{
    auto u = user(uid);
    return exists(get(u, "consent_at")) && !b(u, "blocked") && !b(u, "is_bot") &&
           (exists(active_owner(uid)) || exists(valid_rec(uid)));
}

std::string Store::exclusion_reason(Id uid)
{
    auto u = user(uid);
    auto status = text(u, "status");
    // Сначала защищаем владельца, бота и администраторов; локальная оценка не отменяет проверку API.
    if (n(u, "present") != 1 || uid == number("owner_id") || uid == number("bot_id") ||
        status == "administrator" || status == "creator")
    {
        return {};
    }
    // Административная блокировка имеет приоритет над обычными основаниями и отсрочками.
    if (b(u, "blocked"))
    {
        return "blocked";
    }
    if (eligible(uid) || n(u, "grace_until") > time())
    {
        return {};
    }
    auto end = number("primary_end");
    auto a = application(uid);
    // Заявка, поданная прежним участником вовремя, защищает до решения проверяющего.
    // Повторная заявка после окончания кампании такой защиты не даёт.
    if (text(a, "status") == "pending" && end && n(a, "submitted") <= end && b(u, "legacy") &&
        !b(u, "is_bot"))
    {
        return {};
    }
    if (!end || (b(u, "legacy") && time() < end))
    {
        return {};
    }
    return "no_valid_access";
}

void Store::block(Id actor, Id uid, bool blocked)
{
    Tx tx(*this);
    ensure(uid);
    execute("UPDATE users SET blocked=?,retry_at=0 WHERE id=?", {blocked, uid});
    if (blocked)
    {
        execute("UPDATE owners SET revoked=1 WHERE user_id=?", {uid});
        execute(
            "UPDATE applications SET status='rejected',reviewed_by=? WHERE user_id=? AND status='pending'",
            {actor, uid});
        execute("UPDATE recommendations SET "
                "status='revoked',token_hash=NULL,pending_category=NULL,pending_reason=NULL WHERE (sponsor=? "
                "OR candidate=?) AND status IN ('open','claimed','active')",
                {uid, uid});
    }
    audit(actor, blocked ? "block" : "unblock", uid);
    tx.commit();
}

void Store::backup(const std::filesystem::path& destination)
{
    if (std::filesystem::exists(destination))
    {
        throw RuleError("Файл копии уже существует.");
    }
    sqlite3* out = nullptr;
    auto code = sqlite3_open_v2(path8(destination).c_str(), &out, SQLITE_OPEN_CREATE | SQLITE_OPEN_READWRITE,
                                nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> guard(out, sqlite3_close);
    check(code, out);
    // Копируем базу средствами SQLite, а не файл напрямую: часть данных может находиться в WAL.
    auto* bk = sqlite3_backup_init(out, "main", db_, "main");
    if (!bk)
    {
        throw std::runtime_error("Не удалось начать резервное копирование.");
    }
    code = sqlite3_backup_step(bk, -1);
    auto end = sqlite3_backup_finish(bk);
    if (code != SQLITE_DONE || end != SQLITE_OK)
    {
        throw std::runtime_error("Резервное копирование не завершено; копию не использовать.");
    }
}
} // namespace jk
