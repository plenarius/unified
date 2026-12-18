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
#include <optional>
#include <string>
#include <set>
#include <thread>
#include <vector>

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

// The objects as one bytea[] in Postgres's binary array format, so no escaping is needed.
std::string EncodeByteaArray(const std::vector<std::string>& objects);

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

// A call to a stored function. With objects, a second argument of type bytea[] holds them. With rows, the call is
// SELECT * FROM the function, so a set-returning function gives every row it returns.
struct Request
{
    std::string function;
    std::string args;                 // json text, sent as jsonb
    std::vector<std::string> objects; // raw bytes
    bool rows = false;
};

struct Column
{
    std::string name;
    uint32_t type = 0; // the type's OID
};

constexpr uint32_t ByteaOid = 17;

struct CallResult
{
    Outcome outcome = Outcome::Ok;
    std::string json;  // the result as text ("" for SQL NULL); not used for rows
    std::string error; // "offline", "timeout", "indeterminate: ...", "<SQLSTATE>: <message>", ...
    int64_t micros = 0;
    bool isRows = false;
    // Rows only: the columns, and each row's cells as text (bytea as its raw bytes), nullopt for SQL NULL.
    std::vector<Column> columns;
    std::vector<std::vector<std::optional<std::string>>> rows;
};

struct Notification
{
    std::string channel;
    std::string payload; // UTF-8
    int pid = 0;         // the notifying backend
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

    // Any thread.
    bool IsOnline() const { return m_online.load(std::memory_order_relaxed); }
    CallResult Call(const std::string& function, const std::string& argsJson);
    CallResult Call(const Request& request);

    // LISTEN on a channel (a name as ValidName takes). The channel is kept while offline and listened to again on every
    // new connection. Returns "" when listening now, "offline" when it will be once connected, else why it failed.
    std::string Listen(const std::string& channel);
    std::string Unlisten(const std::string& channel); // "" or why; the channel is dropped either way
    // Reads what the server sent without waiting and appends the notifications. Does nothing unless a channel is
    // listened to. A connection found dead here goes offline as in Call().
    void Poll(std::vector<Notification>& out);
    const std::map<std::string, FunctionStats>& Stats() const { return m_stats; }
    // For failures found outside Call(): a call refused before it was sent, or a result the caller can't use.
    void RecordRefused(const std::string& function);
    void RecordBadResult(const std::string& function);

    static bool ValidName(const std::string& name);

private:
    CallResult Run(const Request& request);
    // Sends sql and waits for its result within the deadline. On a lost connection it goes offline and returns false
    // with why; otherwise *res holds the result (the caller clears it). lengths and formats as PQsendQueryParams takes.
    bool Execute(const std::string& sql, int nParams, const char* const* values, PGresult** res, std::string& lostWhy,
                 const int* lengths = nullptr, const int* formats = nullptr);
    std::string RunListen(const std::string& verb, const std::string& channel);
    FunctionStats& StatsFor(const std::string& function);
    void GoOffline(const std::string& reason);
    void Adopt(PGconn* conn, const std::set<std::string>& listened);
    void ReconnectLoop();
    PGconn* TryConnect(const std::set<std::string>& channels, std::string& error);

    Settings m_settings;
    Post m_post;
    StateChange m_onChange;
    Logger m_log;

    // Main thread only.
    PGconn* m_conn = nullptr;
    std::atomic<bool> m_online{false};
    std::set<std::string> m_channels;
    std::chrono::steady_clock::time_point m_offlineSince;
    bool m_everOnline = false;
    std::map<std::string, FunctionStats> m_stats;

    // Shared with the reconnect thread.
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_wantConnection = false;
    bool m_stopping = false;
    std::set<std::string> m_channelsShared; // m_channels, for the reconnect thread
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    std::thread m_thread;
};

}
