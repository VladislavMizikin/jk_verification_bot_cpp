/**
 * @file util.cpp
 * @brief Реализация общих операций и блокировки экземпляра.
 *
 * Календарные проверки используют московскую дату, секреты формируются
 * OpenSSL, а блокировка каталога данных реализована средствами ОС.
 *
 * @author Мизикин Владислав
 * @date 27.11.2026
 */

#include "util.hpp"
#include <chrono>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <openssl/evp.h>
#include <openssl/rand.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN

#include <windows.h>

#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
namespace jk
{
using namespace std::chrono;

Id now()
{
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string date_text(Id ts)
{
    if (!ts)
    {
        return "—";
    }
    // Для всех жителей применяется единая московская дата, независимо от часового пояса устройства.
    const auto local = sys_seconds{seconds{ts + 10800}};
    const auto d = floor<days>(local);
    const year_month_day y{d};
    const hh_mm_ss h{local - d};
    std::ostringstream s;
    s << std::setfill('0') << std::setw(2) << unsigned(y.day()) << '.' << std::setw(2) << unsigned(y.month())
        << '.' << int(y.year()) << ' ' << std::setw(2) << h.hours().count() << ':' << std::setw(2)
        << h.minutes().count() << " МСК";
    return s.str();
}

std::string document_date(std::string_view v, Id ts)
{
    if (v.size() != 10 || v[4] != '-' || v[7] != '-')
    {
        throw RuleError("Дата выписки: ГГГГ-ММ-ДД.");
    }
    const year_month_day issued{year{int(integer(v.substr(0, 4), 1, 9999))},
                                month{unsigned(integer(v.substr(5, 2), 1, 12))},
                                day{unsigned(integer(v.substr(8, 2), 1, 31))}};
    if (!issued.ok())
    {
        throw RuleError("Некорректная дата выписки.");
    }
    const year_month_day today{floor<days>(sys_seconds{seconds{ts + 10800}})};
    // Именно календарные месяцы, а не 90 суток. Несуществующее число переносим на конец месяца.
    auto oldest = today - months{3};
    if (!oldest.ok())
    {
        oldest = year_month_day{oldest.year() / oldest.month() / last};
    }
    if (sys_days{issued} < sys_days{oldest} || sys_days{issued} > sys_days{today})
    {
        throw RuleError("Нужна выписка не старше трёх календарных месяцев, без будущей даты.");
    }
    return std::string(v);
}

std::string trim(std::string s)
{
    const auto a = s.find_first_not_of(" \r\n\t");
    if (a == std::string::npos)
    {
        return {};
    }
    return s.substr(a, s.find_last_not_of(" \r\n\t") - a + 1);
}

Id integer(std::string_view s, Id min, Id max)
{
    Id i{};
    auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), i);
    if (e != std::errc{} || p != s.data() + s.size() || i < min || i > max)
    {
        throw RuleError("Некорректное целое число.");
    }
    return i;
}

std::vector<std::string> split(std::string_view s, char delim)
{
    std::vector<std::string> r;
    std::size_t p = 0;
    while (p <= s.size())
    {
        auto q = s.find(delim, p);
        auto part = s.substr(p, q == s.npos ? s.size() - p : q - p);
        if (!part.empty())
        {
            r.emplace_back(part);
        }
        if (q == s.npos)
        {
            break;
        }
        p = q + 1;
    }
    return r;
}

/// @brief Представить байты в компактном ASCII-формате, пригодном для параметра start Telegram.
static std::string hex(const unsigned char* p, std::size_t n)
{
    static constexpr char h[] = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i)
    {
        s += h[p[i] >> 4];
        s += h[p[i] & 15];
    }
    return s;
}

std::string random_hex(std::size_t bytes)
{
    if (bytes > 64)
    {
        throw std::runtime_error("Неверный размер случайного значения.");
    }
    unsigned char buf[64];
    if (RAND_bytes(buf, int(bytes)) != 1)
    {
        throw std::runtime_error("Не удалось получить криптографически стойкое случайное значение.");
    }
    return hex(buf, bytes);
}

std::string digest(std::string_view v)
{
    unsigned char buf[EVP_MAX_MD_SIZE];
    unsigned len = 0;
    if (EVP_Digest(v.data(), v.size(), buf, &len, EVP_sha256(), nullptr) != 1)
    {
        throw std::runtime_error("Ошибка SHA-256.");
    }
    return hex(buf, len);
}

std::string read_text(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f)
    {
        throw std::runtime_error("Не удалось открыть файл настроек или данных.");
    }
    std::string s{std::istreambuf_iterator<char>(f), {}};
    // Файлы, сохранённые Windows-редактором с BOM, должны разбираться как обычный UTF-8.
    if (s.starts_with("\xef\xbb\xbf"))
    {
        s.erase(0, 3);
    }
    return s;
}

std::size_t utf8_length(std::string_view s)
{
    std::size_t count = 0;
    for (unsigned char c : s)
    {
        if ((c & 0xc0) != 0x80)
        {
            ++count;
        }
    }
    return count;
}

/// @brief Платформенный дескриптор блокировки; освобождается также при ошибке конструктора.
struct InstanceLock::Impl
{
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
#else
    int fd = -1;
#endif

    ~Impl()
    {
#ifdef _WIN32
        if (handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(handle);
        }
#else
        if (fd >= 0)
            close(fd);
#endif
    }
};

InstanceLock::InstanceLock(const std::filesystem::path& p)
{
    // Локальный владелец дескриптора обеспечивает освобождение при неудачном захвате.
    auto tmp = std::make_unique<Impl>();
    std::filesystem::create_directories(p.parent_path());
#ifdef _WIN32
    tmp->handle = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (tmp->handle == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error(
            "Не удалось заблокировать каталог данных; возможно, работает другой экземпляр.");
    }
#else
    tmp->fd = open(p.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (tmp->fd<0 || flock(tmp->fd, LOCK_EX | LOCK_NB) < 0)
        throw std::runtime_error(
            "Не удалось заблокировать каталог данных; возможно, работает другой экземпляр.");
#endif
    impl_ = tmp.release();
}

InstanceLock::~InstanceLock()
{
    delete impl_;
}
} // namespace jk
