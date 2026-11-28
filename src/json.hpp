/**
 * @file json.hpp
 * @brief Типы JSON и безопасное чтение полей.
 *
 * Адаптер Boost.JSON используется на границах API, конфигурации и реестра.
 * Чтение отсутствующего поля возвращает пустое значение; эти функции
 * не заменяют проверку обязательных полей и типов на границах системы.
 *
 * @author Мизикин Владислав
 * @date 27.11.2026
 */

#pragma once

#include <boost/json.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <stdexcept>

namespace jk
{
namespace json = boost::json;
/// @brief Произвольное значение JSON.
using J = json::value;
/// @brief Объект JSON с именованными полями.
using O = json::object;
/// @brief Массив JSON.
using A = json::array;
/// @brief Знаковый 64-битный тип для идентификаторов, счётчиков и отметок времени.
using Id = std::int64_t;

/**
 * @brief Получить поле объекта без исключения при его отсутствии.
 * @return Ссылка на поле либо на неизменяемое пустое значение. Ссылка на поле
 * действительна, пока исходный объект существует и поле не изменено.
 */
inline const J& get(const J& j, std::string_view k)
{
    static const J null;
    if (auto o = j.if_object())
    {
        if (auto p = o->if_contains(k))
        {
            return *p;
        }
    }
    return null;
}

/// @brief Получить строку; для других типов вернуть пустую строку.
inline std::string str(const J& j)
{
    return j.is_string() ? std::string(j.as_string()) : std::string{};
}

/// @brief Прочитать строковое поле объекта; отсутствующее поле даёт пустую строку.
inline std::string text(const J& j, std::string_view k)
{
    return str(get(j, k));
}

/// @brief Получить целое в диапазоне Id; при неподходящем типе или переполнении вернуть 0.
inline Id num(const J& j)
{
    if (j.is_int64())
    {
        return j.as_int64();
    }
    if (j.is_uint64() && j.as_uint64() <= INT64_MAX)
    {
        return static_cast<Id>(j.as_uint64());
    }
    return 0;
}

/// @brief Прочитать целочисленное поле объекта по правилам num().
inline Id n(const J& j, std::string_view k)
{
    return num(get(j, k));
}

/// @brief Прочитать логическое значение либо ненулевое целое.
inline bool truth(const J& j)
{
    return j.is_bool() ? j.as_bool() : num(j) != 0;
}

/// @brief Прочитать логическое поле объекта по правилам truth().
inline bool b(const J& j, std::string_view k)
{
    return truth(get(j, k));
}

/// @brief Проверить, что значение отличается от JSON null; пустой объект тоже существует.
inline bool exists(const J& j)
{
    return !j.is_null();
}

/// @brief Получить массив либо неизменяемый пустой массив для иного типа.
inline const A& arr(const J& j)
{
    static const A empty;
    return j.is_array() ? j.as_array() : empty;
}

/// @brief Сформировать кнопку Telegram с данными обратного вызова.
inline J button(std::string_view title, std::string_view callback)
{
    return O{{"text", title},
             {"callback_data", callback}};
}

/// @brief Сформировать кнопку Telegram с URL.
inline J link(std::string_view title, std::string_view url)
{
    return O{{"text", title},
             {"url", url}};
}

/// @brief Поместить одну кнопку в отдельную строку клавиатуры.
inline A row(J x)
{
    return A{std::move(x)};
}

/// @brief Ожидаемый отказ по прикладным правилам, пригодный для сообщения пользователю.
struct RuleError : std::runtime_error
{
    using std::runtime_error::runtime_error;
};
} // namespace jk
