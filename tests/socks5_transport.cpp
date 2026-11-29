/**
 * @file socks5_transport.cpp
 * @brief Автономная проверка маршрута libcurl через локальную имитацию SOCKS5.
 *
 * Проверяем TCP и (Linux) AF_UNIX, доменное имя, RFC 1929, отказ и отсутствие обхода NO_PROXY.
 * Имитация намеренно отклоняет CONNECT до TLS: настоящий токен не используется.
 *
 * @author Мизикин Владислав
 * @date 29.11.2026
 */

#include "telegram.hpp"
#include <boost/asio.hpp>
#include <curl/curl.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <thread>
#include <type_traits>
#ifdef __linux__
#include <cstdlib>
#endif

namespace
{
namespace asio = boost::asio;
using asio::ip::tcp;
using Error = boost::system::error_code;
using namespace std::chrono_literals;

/// @brief Ограниченный по времени сервер SOCKS5; проверяет только один запрос CONNECT.
template <class Protocol>
class TestProxy
{
    asio::io_context io_;
    typename Protocol::acceptor acceptor_;
    typename Protocol::socket socket_{io_};
    asio::steady_timer timer_{io_};
    std::array<unsigned char, 512> buf_{};
    // Ответы без аутентификации и с отказом CONNECT, соответственно.
    std::array<unsigned char, 2> greeting_{5, 0};
    std::array<unsigned char, 2> auth_reply_{1, 1};
    bool auth_required_{};
    bool auth_seen_{};
    bool auth_ok_{};
    static constexpr std::string_view user_ = "proxy-test";
    static constexpr std::string_view password_ = "secret-test-123";
    const std::array<unsigned char, 10> refused_{5, 5, 0, 1, 0, 0, 0, 0, 0, 0};
    bool matched_{};

    /// @brief Остановить ожидание и закрыть все дескрипторы независимо от стадии обмена.
    void finish()
    {
        Error ignored;
        acceptor_.close(ignored);
        socket_.close(ignored);
        // Перегрузка cancel(error_code&) удалена в новых версиях Boost.Asio.
        timer_.cancel();
    }

    /// @brief Проверить адрес назначения: SOCKS5 ATYP=DOMAIN и HTTPS-порт 443.
    void connect_request()
    {
        asio::async_read(socket_, asio::buffer(buf_.data(), 5), [this](Error ec, std::size_t)
        {
            if (ec || buf_[0] != 5 || buf_[1] != 1 || buf_[2] != 0 || buf_[3] != 3 || !buf_[4])
                return finish();
            const std::size_t len = buf_[4];
            asio::async_read(socket_, asio::buffer(buf_.data(), len + 2), [this, len](Error e, std::size_t)
            {
                if (e)
                    return finish();
                const std::string host(reinterpret_cast<const char*>(buf_.data()), len);
                matched_ = host == "api.telegram.org" && buf_[len] == 1 && buf_[len + 1] == 187;
                asio::async_write(socket_, asio::buffer(refused_), [this](Error, std::size_t)
                {
                    finish();
                });
            });
        });
    }

    /// @brief Принять запрос RFC 1929 и проверить оба поля до разрешения CONNECT.
    void authenticate()
    {
        asio::async_read(socket_, asio::buffer(buf_.data(), 2), [this](Error ec, std::size_t)
        {
            if (ec || buf_[0] != 1 || !buf_[1])
                return finish();
            const std::size_t len = buf_[1];
            asio::async_read(socket_, asio::buffer(buf_.data(), len + 1), [this, len](Error e, std::size_t)
            {
                if (e || !buf_[len])
                    return finish();
                const bool correct_user = std::string_view(reinterpret_cast<const char*>(buf_.data()), len) == user_;
                const std::size_t plen = buf_[len];
                asio::async_read(socket_, asio::buffer(buf_.data(), plen), [this, correct_user, plen](Error err, std::size_t)
                {
                    if (err)
                        return finish();
                    auth_seen_ = true;
                    auth_ok_ = correct_user && std::string_view(reinterpret_cast<const char*>(buf_.data()), plen) == password_;
                    auth_reply_[1] = auth_ok_ ? 0 : 1;
                    asio::async_write(socket_, asio::buffer(auth_reply_), [this](Error er, std::size_t)
                    {
                        if (er || !auth_ok_)
                            return finish();
                        connect_request();
                    });
                });
            });
        });
    }

    /// @brief Принять приветствие SOCKS5 и выбрать требуемый метод аутентификации.
    void handshake()
    {
        asio::async_read(socket_, asio::buffer(buf_.data(), 2), [this](Error ec, std::size_t)
        {
            if (ec || buf_[0] != 5 || !buf_[1])
                return finish();
            const std::size_t len = buf_[1];
            asio::async_read(socket_, asio::buffer(buf_.data(), len), [this, len](Error e, std::size_t)
            {
                if (e || std::find(buf_.begin(), buf_.begin() + len, greeting_[1]) == buf_.begin() + len)
                    return finish();
                asio::async_write(socket_, asio::buffer(greeting_), [this](Error err, std::size_t)
                {
                    if (err)
                        return finish();
                    if (auth_required_)
                        authenticate();
                    else
                        connect_request();
                });
            });
        });
    }

public:
    /// @brief Выбрать проверку без аутентификации либо обязательный RFC 1929.
    TestProxy(bool auth, const typename Protocol::endpoint& endpoint)
        : acceptor_(io_, endpoint), auth_required_(auth) { greeting_[1] = auth ? 2 : 0; }

    /// @brief Адрес локального имитатора с назначенным ОС свободным портом.
    std::string address() const
    {
        if constexpr (std::is_same_v<Protocol, tcp>)
            return "socks5h://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port());
        else
            return "socks5h://localhost" + acceptor_.local_endpoint().path();
    }

    /// @brief Запустить один обмен; таймер не допускает зависания при регрессии маршрута.
    void serve()
    {
        timer_.expires_after(5s);
        timer_.async_wait([this](Error ec)
        {
            if (!ec)
                finish();
        });
        acceptor_.async_accept(socket_, [this](Error ec)
        {
            if (ec)
                return finish();
            handshake();
        });
        io_.run();
    }

    /// @brief Результат читается только после завершения потока сервера.
    bool matched() const { return matched_; }
    /// @brief Признаки обмена RFC 1929; доступны после завершения потока.
    bool auth_seen() const { return auth_seen_; }
    bool auth_ok() const { return auth_ok_; }
};
/// @brief Повторить одинаковые проверки для обоих способов доступа к прокси.
template <class Protocol, class Endpoint>
void test_transport(Endpoint endpoint)
{
    for (int scenario = 0; scenario < 3; ++scenario)
    {
        TestProxy<Protocol> proxy(scenario != 0, endpoint(scenario));
        jk::Socks5Auth auth;
        if (scenario != 0)
            auth = {"proxy-test", scenario == 1 ? "secret-test-123" : "wrong-test-password"};
        jk::Telegram api("0:invalid", false, proxy.address(), auth);
        std::jthread server([&proxy] { proxy.serve(); });
        bool rejected = false;
        try
        {
            api.call("getMe");
        }
        catch (const jk::ApiError& e)
        {
            const std::string diagnostic(e.what());
            rejected = e.transport != 0 && e.http == 0 && e.api == 0 &&
                       diagnostic.find("0:invalid") == std::string::npos &&
                       (auth.password.empty() || diagnostic.find(auth.password) == std::string::npos);
        }
        server.join();
        if (!rejected || proxy.matched() != (scenario != 2) ||
            proxy.auth_seen() != (scenario != 0) || proxy.auth_ok() != (scenario == 1))
            throw std::runtime_error("Не подтверждены маршрут SOCKS5, аутентификация или отказ без обхода.");
    }
}
} // namespace

/// @brief Проверить фактический обмен через SOCKS5 при NO_PROXY=* и отказах прокси.
int main()
{
    try
    {
        // Все запросы намеренно отклоняются до TLS; токен и пароль условные.
        test_transport<tcp>([](int) { return tcp::endpoint(asio::ip::address_v4::loopback(), 0); });
#ifdef __linux__
        // Отдельный каталог защищает от коллизий параллельных тестов и старых сокетов.
        char pattern[] = "/tmp/jk-socks5-test-XXXXXX";
        const char* name = mkdtemp(pattern);
        if (!name)
            throw std::runtime_error("Не удалось создать каталог испытания AF_UNIX.");
        const std::filesystem::path dir(name);
        struct Cleanup
        {
            std::filesystem::path dir;
            ~Cleanup() { std::error_code ec; std::filesystem::remove_all(dir, ec); }
        } cleanup{dir};
        using Local = asio::local::stream_protocol;
        test_transport<Local>([&](int scenario) { return Local::endpoint((dir / (std::to_string(scenario) + ".sock")).string()); });
        // Отсутствующий слушатель не приводит к попытке прямого HTTPS.
        jk::Telegram api("0:invalid", false, "socks5h://localhost" + (dir / "missing.sock").string());
        bool rejected = false;
        try { api.call("getMe"); }
        catch (const jk::ApiError& e) { rejected = e.transport == CURLE_COULDNT_CONNECT && e.http == 0 && e.api == 0; }
        if (!rejected)
            throw std::runtime_error("Не подтверждён отказ при отсутствии Unix-сокета.");
        std::cout << "SOCKS5 через AF_UNIX: обмен и отсутствие слушателя проверены.\n";
#endif
        std::cout << "SOCKS5: DNS на прокси, NO_PROXY не обходит маршрут; RFC 1929 и отказ проверены.\n";
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
