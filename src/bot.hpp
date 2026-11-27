#pragma once
// Сценарии взаимодействия и управления доступом. 27.11.2026. Мизикин Владислав.
#include "config.hpp"
#include "store.hpp"
#include "telegram.hpp"
#include <map>
namespace jk
{
class Bot
{
    Config cfg_;
    Api& api_;
    Store& s_;
    J me_;
    std::string start_url_, contact_url_;
    // Контекст текущего события и последние экраны незавершённых диалогов.
    // Не храним идентификаторы экранов в реестре допуска; после перезапуска отправляем новый экран.
    struct ScreenContext
    {
        Id user{}, message{};
        std::string first_name;
    } screen_;
    std::map<Id, Id> prompts_;
    O message_args(Id uid, std::string text, A rows);
    void send(Id uid, std::string text, A rows = {});
    bool notify(Id uid, std::string text, A rows = {});
    J live(Id uid);
    std::string role(Id uid);
    void require(Id uid, bool owner_only = false);
    std::string house(std::string_view key);
    std::string place(const J& record);
    std::string label(Id uid);
    void policy(Id uid);
    void menu(Id uid);
    void claim(Id uid, std::string_view hash);
    void application(Id uid);
    void category_menu(Id uid, Id rid = 0);
    void pledge(Id uid, Id rid, std::string category, std::string reason);
    void show_rec(Id uid, Id rid);
    void list_recs(Id uid, bool incoming);
    void admin_menu(Id uid);
    void app_detail(Id uid, Id target);
    void manual_prompt(Id actor, O state, std::string_view step);
    void manual_callback(Id actor, const std::vector<std::string>& args);
    void verify_prompt(Id actor, Id target, std::string h, std::string a, std::string method,
                       std::string date, Id revision = 0, bool manual = false);
    void command(Id uid, const std::vector<std::string>& args);
    void callback(Id uid, std::string_view data);
    void message(const J& msg);
    void join(const J& event);
    void member_update(const J& event);
    void resolve_join(Id uid);
    void access(Id uid, bool interactive);
    void remove(Id uid);
    bool notice(std::string key, Id uid, std::string text, A rows = {});
    void reminders();
    void count_check();
    A candidates();
    std::string preview_hash();
    void list_candidates(Id uid, Id page);
    void pause();

  public:
    Bot(Config cfg, Api& api, Store& store, J me);
    void validate_group();
    void dispatch(const J& update);
    void check_poll_gap();
    void tick();
    void import_snapshot(const J& payload);
    void import_ids(std::string_view ids);
};
void discover(Api& api, const J& me, std::function<bool()> running);
} // namespace jk
