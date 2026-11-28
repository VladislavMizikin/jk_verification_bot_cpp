/**
 * @file util.hpp
 * @brief Общие операции времени, ввода, криптографии и блокировки.
 *
 * Время хранится в секундах Unix, отображается по Москве (UTC+3).
 * Утилиты не содержат состояния допуска и не зависят от Telegram API.
 *
 * @author Мизикин Владислав
 * @date 27.11.2026
 */

#pragma once

#include "json.hpp"
#include <filesystem>
#include <vector>

namespace jk
{
/// @brief Число секунд в сутках для сроков и интервалов.
inline constexpr Id DAY = 86400;

/// @brief Текущее системное время в секундах Unix (UTC).
Id now();

/// @brief Отформатировать отметку Unix по Москве; для нуля вернуть прочерк.
std::string date_text(Id ts);

/**
 * @brief Проверить дату ЕГРН по московскому календарю.
 * @param value Дата в формате ГГГГ-ММ-ДД.
 * @param time Момент проверки в секундах Unix.
 * @return Исходная проверенная дата.
 * @throws RuleError При будущем значении, неверной дате или давности более трёх календарных месяцев.
 */
std::string document_date(std::string_view value, Id time);

/// @brief Удалить по краям ASCII-пробелы, табуляцию и переводы строк.
std::string trim(std::string s);

/**
 * @brief Разобрать целое полностью, проверив включительные границы min и max.
 * @throws RuleError При лишних символах, переполнении или выходе за диапазон.
 */
Id integer(std::string_view s, Id min, Id max);

/// @brief Разделить строку по символу delim, пропуская пустые элементы.
std::vector<std::string> split(std::string_view s, char delim = ' ');

/**
 * @brief Получить случайные bytes байт через OpenSSL и представить в нижнем шестнадцатеричном регистре.
 * @throws std::runtime_error При размере более 64 байт или отказе генератора.
 */
std::string random_hex(std::size_t bytes);

/// @brief Вычислить SHA-256 в шестнадцатеричном виде; используется для секретов приглашений.
std::string digest(std::string_view value);

/// @brief Прочитать файл в двоичном режиме, удалив начальную метку UTF-8 BOM.
std::string read_text(const std::filesystem::path& p);

/// @brief Подсчитать начальные байты символов UTF-8; корректность кодировки не проверяет.
std::size_t utf8_length(std::string_view s);

/**
 * @brief Эксклюзивная блокировка файла на время жизни объекта.
 * Предотвращает одновременное обслуживание одного каталога данных несколькими процессами.
 */
class InstanceLock
{
    struct Impl;
    Impl* impl_{};

public:
    /**
     * @brief Захватить блокировку ОС без ожидания.
     * @param p Путь к файлу блокировки; родительский каталог создаётся при необходимости.
     * @throws std::runtime_error Если блокировку получить не удалось.
     */
    explicit InstanceLock(const std::filesystem::path& p);

    /// @brief Освободить дескриптор ОС; сам файл блокировки не удаляется.
    ~InstanceLock();

    InstanceLock(const InstanceLock&) = delete;

    InstanceLock& operator=(const InstanceLock&) = delete;
};
} // namespace jk
