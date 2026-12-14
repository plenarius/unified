#pragma once

// Stand-in for NWNXLib's nwnx.hpp, so the harness builds the SQL targets without nwserver.
// Settings come from NWNX_SQL_<KEY> environment variables; logs go to stderr.

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>

struct ArgumentStack {};
#define NWNX_EXPORT

namespace NWNXLib {

namespace Config {
template <typename T> std::optional<T> Get(const std::string& key)
{
    const char* v = std::getenv(("NWNX_SQL_" + key).c_str());
    if (!v)
        return std::nullopt;
    if constexpr (std::is_same_v<T, std::string>)
        return std::string(v);
    else
        return static_cast<T>(std::stoll(v));
}
template <typename T> T Get(const std::string& key, const T& def) { return Get<T>(key).value_or(def); }
inline std::string Get(const std::string& key, const char* def) { return Get<std::string>(key).value_or(def); }
}

namespace ShimLog {
template <typename T> auto Arg(const T& v)
{
    if constexpr (std::is_same_v<std::decay_t<T>, std::string>)
        return v.c_str();
    else
        return v;
}
template <typename... A> void Write(const char* level, const char* fmt, const A&... a)
{
    if (level[0] == 'D' && !std::getenv("SHIM_DEBUG"))
        return;
    std::fprintf(stderr, "  [%s] ", level);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat"
#pragma GCC diagnostic ignored "-Wformat-security"
    std::fprintf(stderr, fmt, Arg(a)...);
#pragma GCC diagnostic pop
    std::fputc('\n', stderr);
}
}

}

#define LOG_DEBUG(...)   NWNXLib::ShimLog::Write("D", __VA_ARGS__)
#define LOG_INFO(...)    NWNXLib::ShimLog::Write("I", __VA_ARGS__)
#define LOG_NOTICE(...)  NWNXLib::ShimLog::Write("N", __VA_ARGS__)
#define LOG_WARNING(...) NWNXLib::ShimLog::Write("W", __VA_ARGS__)
#define LOG_ERROR(...)   NWNXLib::ShimLog::Write("E", __VA_ARGS__)
#define ASSERT_OR_THROW(c) do { if (!(c)) throw std::runtime_error("assert: " #c); } while (0)
#define ASSERT_FAIL_MSG(m) throw std::runtime_error(m)
