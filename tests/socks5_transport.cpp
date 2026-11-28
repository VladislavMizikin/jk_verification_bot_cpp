/**
 * @file socks5_transport.cpp
 * @brief Автономная проверка маршрута libcurl через локальную имитацию SOCKS5.
 *
 * Проверяем передачу доменного имени прокси и отсутствие обхода через NO_PROXY.
 * Имитация намеренно отклоняет CONNECT до TLS: настоящий токен не используется.
 *
 * @author Мизикин Владислав
 * @date 28.11.2026
 */

#include "telegram.hpp"
#include <boost/asio.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <thread>

namespace
{
namespace asio = boost::asio;
using asio::ip::tcp;
using Error = boost::system::error_code;
using namespace std::chrono_literals;

/// @brief Ограниченный по времени сервер SOCKS5; проверяет только один запрос CONNECT.
class TestProxy
{
    asio::io_context io_;
    tcp::acceptor acceptor_{io_, {asio::ip::address_v4::loopback(), 0}};
    tcp::socket socket_{io_};
    asio::steady_timer timer_{io_};
    std::array<unsigned char, 512> buf_{};
    // Ответы без аутентификации и с отказом CONNECT, соответственно.
    const std::array<unsigned char, 2> greeting_{5, 0};
    const std::array<unsigned char, 10> refused_{5, 5, 0, 1, 0, 0, 0, 0, 0, 0};
    bool matched_{};

    /// @brief Остановить ожидание и закрыть все дескрипторы независимо от стадии обмена.
    void finish()
    {
        Error ignored;
        timer_.cancel(ignored);
        acceptor_.close(ignored);
        socket_.close(ignored);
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

    /// @brief Принять приветствие SOCKS5 и согласовать отсутствие аутентификации.
    void handshake()
    {
        asio::async_read(socket_, asio::buffer(buf_.data(), 2), [this](Error ec, std::size_t)
        {
            if (ec || buf_[0] != 5 || !buf_[1])
                return finish();
            const std::size_t len = buf_[1];
            asio::async_read(socket_, asio::buffer(buf_.data(), len), [this, len](Error e, std::size_t)
            {
                if (e || std::find(buf_.begin(), buf_.begin() + len, 0) == buf_.begin() + len)
                    return finish();
                asio::async_write(socket_, asio::buffer(greeting_), [this](Error err, std::size_t)
                {
                    if (err)
                        return finish();
                    connect_request();
                });
            });
        });
    }

public:
    /// @brief Адрес локального имитатора с назначенным ОС свободным портом.
    std::string address() const
    {
        return "socks5h://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port());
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
};
} // namespace

/// @brief Проверить фактический запрос через SOCKS5 при NO_PROXY=* и отказе прокси.
int main()
{
    try
    {
        TestProxy proxy;
        // Заведомо недействительный токен; даже при регрессии он не раскрывает секрет.
        jk::Telegram api("0:invalid", false, proxy.address());
        std::jthread server([&proxy] { proxy.serve(); });
        bool rejected = false;
        try
        {
            api.call("getMe");
        }
        catch (const jk::ApiError& e)
        {
            rejected = e.transport != 0 && e.http == 0 && e.api == 0 &&
                       std::string(e.what()).find("0:invalid") == std::string::npos;
        }
        server.join();
        if (!proxy.matched() || !rejected)
            throw std::runtime_error("Не подтверждён обязательный SOCKS5 с удалённым DNS и отказом транспорта.");
        std::cout << "SOCKS5: DNS на прокси, NO_PROXY не обходит заданный маршрут, CONNECT отклонён.\n";
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
