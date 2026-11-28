/**
 * @file main.cpp
 * @brief Точка входа и управление жизненным циклом процесса.
 *
 * Разбирает аргументы, запускает проверку API, настройку, импорт, резервное
 * копирование или основной цикл. В рабочем режиме последовательно получает
 * события Telegram и вызывает периодическое обслуживание Bot.
 *
 * @author Мизикин Владислав
 * @date 28.11.2026
 */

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
// Обработчик сигнала только устанавливает флаг; ресурсы освобождаются обычным выходом из цикла.
volatile std::sig_atomic_t running = 1;

void stop(int)
{
    running = 0;
}
/**
 * @brief Дождаться доступности сети в постоянном контейнерном режиме.
 * @return false при запросе остановки; ошибки настройки и окончательные отказы API не скрываются.
 * Диагностические и разовые режимы сохраняют однократное выполнение. При отказе
 * проверки группы выключаем исключение и сбрасываем ожидающее подтверждение.
 */
template <class Action>
bool startup_network(Action action, bool wait, bool& degraded, jk::Store* store = nullptr)
{
    while (running)
    {
        try
        {
            action();
            return running != 0;
        }
        catch (const jk::ApiError& e)
        {
            if (!wait)
                throw;
            degraded = true;
            if (store)
            {
                store->set("enforce", 0);
                store->set("arm_until", 0);
            }
            // 401/403 и другие окончательные ответы не маскируем ожиданием готовности VPN.
            if (!e.transport && e.http != 429 && e.api != 429 && !(e.http >= 500 && e.http < 600))
                throw;
            const auto delay = std::clamp(e.retry_after, 5, 60);
            std::cerr << e.what() << "; ожидание готовности сети, повтор через " << delay << " с.\n";
            for (int i = 0; running && i < delay; ++i)
                std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
    return false;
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
    // Тексты и JSON используют UTF-8; на Windows настраиваем кодировку консоли.
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#else
    // Новые локальные файлы на Unix по умолчанию доступны только владельцу процесса.
    umask(0077);
#endif
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    try
    {
        std::filesystem::path config = "config.json", file;
        std::string mode = "run";
        bool native_ca = false;
        bool require_socks5 = false;
        bool config_selected = false;
        bool local_config = false;
        for (int i = 1; i < argc; ++i)
        {
            auto a = std::filesystem::path(argv[i]).string();
            if (a == "--help")
            {
                std::cout
                    << "jk_bot [--config PATH | --local-config] [--ca-native] [--require-socks5] "
                    "[--check | --import FILE | --import-ids FILE | --backup FILE]\n"
                    << "--local-config: настройки текущего пользователя вне каталога проекта.\n"
                    << "--ca-native: дополнительно использовать системное хранилище CA (Windows).\n"
                    << "--require-socks5: запрет сетевого запуска без socks5_proxy в конфигурации.\n";
                return 0;
            }
            if (a == "--config" && i + 1 < argc && !config_selected)
            {
                config = std::filesystem::path(argv[++i]);
                config_selected = true;
            }
            else if (a == "--local-config" && !config_selected)
            {
                config = local_config_path();
                config_selected = true;
                local_config = true;
            }
            else if (a == "--ca-native" && !native_ca)
                native_ca = true;
            else if (a == "--require-socks5" && !require_socks5)
                require_socks5 = true;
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
        // Локальный режим не создаёт конфигурацию и не подставляет файл из исходников.
        if (local_config && !std::filesystem::exists(config))
            throw RuleError("Локальный config.json отсутствует. "
                "Подготовьте настройки по README или укажите --config PATH.");
        auto cfg = load_config(config);
        // Резервное копирование не требует токена и сетевого подключения.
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
        // Явный аргумент сохраняет прежний контракт; локальная настройка переносит выбор доверия из IDE.
        native_ca = native_ca || cfg.native_ca;
        // Контейнерный запуск запрещён без явно заданного прокси; проверка до getMe и токена.
        if (require_socks5 && cfg.socks5_proxy.empty())
            throw RuleError("--require-socks5: задайте socks5_proxy в конфигурации.");
        const auto auth = load_socks5_auth(config, cfg.socks5_proxy);
        Telegram api(get_token(config), native_ca, cfg.socks5_proxy, auth);
        const bool wait_network = mode == "run" && require_socks5;
        std::cout << "libcurl " << Telegram::backend()
            << "\nCA: " << (native_ca
                                ? "штатное хранилище libcurl + Windows ROOT/CA"
                                : "штатные настройки libcurl")
            << "\nТранспорт: " << (cfg.socks5_proxy.empty()
                                      ? "штатные настройки libcurl"
                                      : "обязательный SOCKS5, DNS на прокси")
            << (cfg.socks5_proxy.starts_with("socks5h://localhost/") ? "; Unix-сокет" : "")
            << (auth.username.empty() ? "" : "; аутентификация SOCKS5")
            << "\nПроверка getMe...\n" << std::flush;
        J me;
        bool startup_degraded = false;
        if (!startup_network([&] { me = api.call("getMe"); }, wait_network, startup_degraded))
            return 0;
        if (!b(me, "is_bot") || n(me, "id") <= 0 || text(me, "username").empty())
            throw std::runtime_error("getMe: некорректный результат.");
        std::cout << "API OK. Бот @" << text(me, "username") << "; ID " << n(me, "id") << "\n" << std::flush;
        // Диагностический режим не открывает реестр и не управляет группой.
        if (mode == "check")
            return 0;
        // Один активный процесс на каталог данных, включая импорт и режим настройки.
        InstanceLock lock(cfg.data_dir / "instance_cpp.lock");
        if (!cfg.group && !cfg.owner)
        {
            if (mode != "run")
                throw RuleError("Сначала настройте группу и владельца.");
            discover(api, me, []
            {
                return running != 0;
            });
            return 0;
        }
        Store s(cfg.data_dir / "registry_cpp.sqlite3");
        Bot bot(cfg, api, s, me);
        // После сетевого сбоя до открытия реестра не возобновляем ранее разрешённое исключение.
        if (startup_degraded)
        {
            s.set("enforce", 0);
            s.set("arm_until", 0);
        }
        if (!startup_network([&] { bot.validate_group(); }, wait_network, startup_degraded, &s))
            return 0;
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
        // Сохраняемый offset позволяет продолжить опрос после перезапуска без запроса уже обработанных событий.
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
                    // Продвигаем offset только после возврата обработчика; это не гарантия ровно однократной доставки.
                    bot.dispatch(update);
                    offset = n(update, "update_id") + 1;
                    s.set("update_offset", offset);
                }
                // При полной пачке приоритет у событий Telegram, а не обслуживания сроков и исключений.
                if (running && arr(updates).size() < 100 && std::chrono::steady_clock::now() >= next)
                {
                    next = std::chrono::steady_clock::now() + std::chrono::seconds(cfg.tick_seconds);
                    bot.tick();
                }
            }
            // При сетевом отказе выключаем исключение; задержка ограничена даже при retry_after.
            catch (const ApiError& e)
            {
                std::cerr << e.what() << '\n';
                s.set("enforce", 0);
                s.set("arm_until", 0);
                for (int i = 0; running && i < std::clamp(e.retry_after, 3, 60); ++i)
                    std::this_thread::sleep_for(std::chrono::seconds(1));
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
