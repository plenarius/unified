#pragma once

// One Postgres connection used from the main thread with a hard deadline per call, and a thread that only
// reconnects. Plain libpq and std, so the test harness runs the same code without nwserver.

#include "PgConnect.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace PostgresNWN {

struct Settings
{
    PgConnect::Params params;
    std::string schema = "api";
    int timeoutMs = 1500;
    int lockTimeoutMs = 500;
    int reconnectMaxMs = 10000;
    // How long after timeoutMs the plugin gives up waiting for Postgres's own timeout error: it covers the network round
    // trip and a pooler's queue. Below 0: DefaultDeadlineSlackMs(timeoutMs).
    int deadlineSlackMs = -1;
};

inline int DefaultDeadlineSlackMs(int timeoutMs) { return 1000 + timeoutMs / 2; }

// Adds the session settings (encoding, timeouts, application name) to the connection keywords.
void ApplySessionOptions(Settings& settings, const std::string& applicationName);

enum class Outcome
{
    Ok,
    Offline,       // not connected; nothing was sent
    BadName,       // function name refused; nothing was sent
    Timeout,       // statement or lock timeout; nothing was committed
    Indeterminate, // the connection was lost during the call; it may or may not have committed
    Server,        // the function raised an error; nothing was committed
};

struct CallResult
{
    Outcome outcome = Outcome::Ok;
    std::string json;  // the result as text ("" for SQL NULL)
    std::string error; // "offline", "timeout", "indeterminate: ...", "<SQLSTATE>: <message>", ...
    int64_t micros = 0;
};

struct FunctionStats
{
    uint64_t calls = 0;
    uint64_t errors = 0;
    uint64_t totalMicros = 0;
    uint64_t maxMicros = 0;
};

class Session
{
public:
    using Post = std::function<void(std::function<void()>&&)>;           // runs work on the main thread
    using StateChange = std::function<void(bool online, const std::string& reason, int64_t downtimeMs)>;
    using Logger = std::function<void(int level, const std::string& message)>; // 0 error, 1 warning, 2 notice

    Session(Settings settings, Post post, StateChange onChange, Logger log);
    ~Session();

    // Main thread. Starts offline; the thread makes every connection, the first included, so nothing here can block.
    void Start();
    void Stop();

    bool IsOnline() const { return m_conn != nullptr; }
    CallResult Call(const std::string& function, const std::string& argsJson);
    const std::map<std::string, FunctionStats>& Stats() const { return m_stats; }
    // For failures found outside Call(): a call refused before it was sent, or a result the caller can't use.
    void RecordRefused(const std::string& function);
    void RecordBadResult(const std::string& function);

    static bool ValidName(const std::string& name);

private:
    CallResult Run(const std::string& function, const std::string& argsJson);
    FunctionStats& StatsFor(const std::string& function);
    void GoOffline(const std::string& reason);
    void Adopt(PGconn* conn);
    void ReconnectLoop();
    PGconn* TryConnect(std::string& error);

    Settings m_settings;
    Post m_post;
    StateChange m_onChange;
    Logger m_log;

    // Main thread only.
    PGconn* m_conn = nullptr;
    std::chrono::steady_clock::time_point m_offlineSince;
    bool m_everOnline = false;
    std::map<std::string, FunctionStats> m_stats;

    // Shared with the reconnect thread.
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_wantConnection = false;
    bool m_stopping = false;
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    std::thread m_thread;
};

}
