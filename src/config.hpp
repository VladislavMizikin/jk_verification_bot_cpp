#pragma once
#include "util.hpp"
namespace jk
{
struct Config
{
    Id group{}, owner{};
    std::string owner_username, policy_url;
    O houses;
    std::filesystem::path data_dir;
    int tick_seconds = 30;
};
Config load_config(const std::filesystem::path& file);
std::string get_token(const std::filesystem::path& file);
} // namespace jk
