#pragma once

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>

namespace automix
{
namespace detail
{
inline double clampd(double v, double lo, double hi)
{
    return std::max(lo, std::min(hi, v));
}

inline std::string read_all(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return "";
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}
} // namespace detail
} // namespace automix
