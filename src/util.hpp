#pragma once
// Общие операции и блокировка экземпляра. 27.11.2026. Мизикин Владислав.
#include "json.hpp"
#include <filesystem>
#include <vector>
namespace jk
{
inline constexpr Id DAY = 86400;
Id now();
std::string date_text(Id ts);
std::string document_date(std::string_view value, Id time);
std::string trim(std::string s);
Id integer(std::string_view s, Id min, Id max);
std::vector<std::string> split(std::string_view s, char delim = ' ');
std::string random_hex(std::size_t bytes);
std::string digest(std::string_view value);
std::string read_text(const std::filesystem::path& p);
std::size_t utf8_length(std::string_view s);
class InstanceLock
{
    struct Impl;
    Impl* impl_{};

  public:
    explicit InstanceLock(const std::filesystem::path& p);
    ~InstanceLock();
    InstanceLock(const InstanceLock&) = delete;
    InstanceLock& operator=(const InstanceLock&) = delete;
};
} // namespace jk
