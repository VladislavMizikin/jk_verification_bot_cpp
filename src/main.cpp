// Точка входа и служебные режимы. 27.11.2026. Мизикин Владислав.
#include "bot.hpp"
#include <boost/system/system_error.hpp>
#include <algorithm>
#include <csignal>
#include <iostream>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/stat.h>
#endif
namespace
{
volatile std::sig_atomic_t running = 1;
void stop(int)
{
    running = 0;
}
} // namespace
#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
#else
int main(int argc, char** argv)
{
#endif
    using namespace jk;
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#else
    umask(0077);
#endif
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    try
    {
        std::filesystem::path config = "config.json", file;
        std::string mode = "run";
        bool native_ca = false;
        for (int i = 1; i < argc; ++i)
        {
            auto a = std::filesystem::path(argv[i]).string();
            if (a == "--help")
            {
                std::cout
                    << "jk_bot --config PATH [--ca-native] "
                       "[--check | --import FILE | --import-ids FILE | --backup FILE]\n"
                    << "--ca-native: дополнительно использовать системное хранилище CA (Windows).\n";
                return 0;
            }
            if (a == "--config" && i + 1 < argc)
                config = std::filesystem::path(argv[++i]);
            else if (a == "--ca-native" && !native_ca)
                native_ca = true;
            else if (a == "--check" && mode == "run")
                mode = "check";
            else if ((a == "--import" || a == "--import-ids" || a == "--backup") && i + 1 < argc &&
                     mode == "run")
            {
                mode = a.substr(2);
                file = std::filesystem::path(argv[++i]);
            }
            else
                throw RuleError("Неизвестный аргумент или отсутствует значение. --help");
        }
        if (native_ca && mode == "backup")
            throw RuleError("--ca-native не применяется при резервном копировании.");
        auto cfg = load_config(config);
        if (mode == "backup")
        {
            InstanceLock lock(cfg.data_dir / "instance_cpp.lock");
            auto p = cfg.data_dir / "registry_cpp.sqlite3";
            if (!std::filesystem::exists(p))
                throw RuleError("База ещё не создана.");
            Store s(p);
            s.backup(file);
            std::cout << "Резервная копия создана.\n";
            return 0;
        }
        Telegram api(get_token(config), native_ca);
        std::cout << "libcurl " << Telegram::backend()
                  << "\nCA: " << (native_ca ? "штатное хранилище libcurl + Windows ROOT/CA"
                                            : "штатные настройки libcurl")
                  << "\nПроверка getMe...\n" << std::flush;
        auto me = api.call("getMe");
        if (!b(me, "is_bot") || n(me, "id") <= 0 || text(me, "username").empty())
            throw std::runtime_error("getMe: некорректный результат.");
        std::cout << "API OK. Бот @" << text(me, "username") << "; ID " << n(me, "id") << "\n" << std::flush;
        if (mode == "check")
            return 0;
        InstanceLock lock(cfg.data_dir / "instance_cpp.lock");
        if (!cfg.group && !cfg.owner)
        {
            if (mode != "run")
                throw RuleError("Сначала настройте группу и владельца.");
            discover(api, me, [] { return running != 0; });
            return 0;
        }
        Store s(cfg.data_dir / "registry_cpp.sqlite3");
        Bot bot(cfg, api, s, me);
        bot.validate_group();
        bot.check_poll_gap();
        if (mode == "import" || mode == "import-ids")
        {
            if (mode == "import")
                bot.import_snapshot(json::parse(read_text(file)));
            else
                bot.import_ids(read_text(file));
            std::cout << "Состав импортирован. Автоисключение выключено.\n";
            return 0;
        }
        std::cout << "Бот запущен. Автоисключение: " << (s.number("enforce") ? "включено" : "выключено")
                  << "\n"
                  << std::flush;
        auto offset = s.number("update_offset");
        auto next = std::chrono::steady_clock::now();
        while (running)
        {
            try
            {
                auto updates =
                    api.call("getUpdates", {{"offset", offset},
                                            {"timeout", 3},
                                            {"allowed_updates", A{"message", "callback_query", "chat_member",
                                                                  "my_chat_member", "chat_join_request"}}});
                if (!updates.is_array())
                    throw std::runtime_error("Некорректный результат getUpdates.");
                bot.check_poll_gap();
                s.set("last_poll_at", s.time());
                for (const auto& update : arr(updates))
                {
                    if (!running)
                        break;
                    bot.dispatch(update);
                    offset = n(update, "update_id") + 1;
                    s.set("update_offset", offset);
                }
                if (running && arr(updates).size() < 100 && std::chrono::steady_clock::now() >= next)
                {
                    next = std::chrono::steady_clock::now() + std::chrono::seconds(cfg.tick_seconds);
                    bot.tick();
                }
            }
            catch (const ApiError& e)
            {
                std::cerr << e.what() << '\n';
                s.set("enforce", 0);
                s.set("arm_until", 0);
                std::this_thread::sleep_for(std::chrono::seconds(std::clamp(e.retry_after, 3, 60)));
            }
            catch (...)
            {
                s.set("enforce", 0);
                s.set("arm_until", 0);
                throw;
            }
        }
        std::cout << "Остановлено пользователем.\n";
    }
    catch (const boost::system::system_error&)
    {
        std::cerr << "Ошибка разбора JSON. Проверьте формат конфигурации или ответ API.\n";
        return 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
