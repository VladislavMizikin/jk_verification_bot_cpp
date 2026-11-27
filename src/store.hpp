#pragma once
// Реестр и правила доступа. 27.11.2026. Мизикин Владислав.
#include "util.hpp"
#include <functional>
#include <sqlite3.h>
namespace jk
{
extern const O categories;
extern const O defaults;
class Store
{
    sqlite3* db_{};
    std::function<Id()> clock_;

  public:
    explicit Store(const std::filesystem::path& file, std::function<Id()> clock = now);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    class Tx
    {
        Store& s_;
        bool committed_{};

      public:
        explicit Tx(Store& s);
        ~Tx();
        void commit();
        Tx(const Tx&) = delete;
    };
    Id time() const
    {
        return clock_();
    }
    A all(const char* sql, std::initializer_list<json::value_ref> args = {});
    J one(const char* sql, std::initializer_list<json::value_ref> args = {});
    Id execute(const char* sql, std::initializer_list<json::value_ref> args = {});
    std::string setting(std::string_view key, std::string_view def = {});
    Id number(std::string_view key);
    void set(std::string_view key, std::string_view val);
    void set(std::string_view key, Id val)
    {
        set(key, std::to_string(val));
    }
    void bind(Id group, Id owner, Id bot);
    void audit(Id actor, std::string_view action, Id subject = 0, std::string_view detail = {});
    void ensure(Id uid);
    Id observe(const J& user, bool started = false);
    J user(Id uid);
    void consent(Id uid);
    J flow(Id uid);
    void flow(Id uid, const J& state);
    void membership(Id uid, bool present, std::string_view status);
    J owner(Id uid);
    J active_owner(Id uid);
    J application(Id uid);
    void apply(Id uid, std::string_view house, std::string_view apartment, std::string_view method);
    void verify(Id actor, Id uid, std::string_view house, std::string_view apartment, std::string_view method,
                std::string_view doc_date = {});
    void reject(Id actor, Id uid);
    void renew_owner(Id uid);
    void revoke_owner(Id actor, Id uid);
    void expire();
    Id occupied(Id uid);
    Id duration(std::string_view category);
    std::pair<Id, std::string> new_invite(Id uid, std::string_view category, std::string reason = {});
    J rec(Id rid);
    Id claim(Id uid, std::string_view token);
    Id claim_digest(Id uid, std::string_view hash);
    Id accept(Id uid, Id rid);
    Id confirm(Id uid, Id rid);
    Id revoke_rec(Id actor, Id rid);
    void renew_rec(Id uid, Id rid);
    Id change_rec(Id uid, Id rid, std::string_view category, std::string reason = {});
    void decide_change(Id uid, Id rid, Id revision, bool agree);
    J valid_rec(Id uid);
    bool eligible(Id uid);
    std::string exclusion_reason(Id uid);
    void block(Id actor, Id uid, bool blocked);
    void backup(const std::filesystem::path& destination);
};
std::string check_category(std::string_view category, std::string reason);
} // namespace jk
