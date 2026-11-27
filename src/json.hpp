#pragma once
// Вспомогательные операции JSON. 27.11.2026. Мизикин Владислав.
#include <boost/json.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <stdexcept>
namespace jk
{
namespace json = boost::json;
using J = json::value;
using O = json::object;
using A = json::array;
using Id = std::int64_t;
inline const J& get(const J& j, std::string_view k)
{
    static const J null;
    if (auto o = j.if_object())
        if (auto p = o->if_contains(k))
            return *p;
    return null;
}
inline std::string str(const J& j)
{
    return j.is_string() ? std::string(j.as_string()) : std::string{};
}
inline std::string text(const J& j, std::string_view k)
{
    return str(get(j, k));
}
inline Id num(const J& j)
{
    if (j.is_int64())
        return j.as_int64();
    if (j.is_uint64() && j.as_uint64() <= INT64_MAX)
        return static_cast<Id>(j.as_uint64());
    return 0;
}
inline Id n(const J& j, std::string_view k)
{
    return num(get(j, k));
}
inline bool truth(const J& j)
{
    return j.is_bool() ? j.as_bool() : num(j) != 0;
}
inline bool b(const J& j, std::string_view k)
{
    return truth(get(j, k));
}
inline bool exists(const J& j)
{
    return !j.is_null();
}
inline const A& arr(const J& j)
{
    static const A empty;
    return j.is_array() ? j.as_array() : empty;
}
inline J button(std::string_view title, std::string_view callback)
{
    return O{{"text", title}, {"callback_data", callback}};
}
inline J link(std::string_view title, std::string_view url)
{
    return O{{"text", title}, {"url", url}};
}
inline A row(J x)
{
    return A{std::move(x)};
}
struct RuleError : std::runtime_error
{
    using std::runtime_error::runtime_error;
};
} // namespace jk
