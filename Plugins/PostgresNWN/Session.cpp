#include "Session.hpp"

#include <algorithm>
#include <cerrno>
#include <poll.h>

namespace PostgresNWN {

using Clock = std::chrono::steady_clock;

void ApplySessionOptions(Settings& settings, const std::string& applicationName)
{
    auto& p = settings.params;
    p.Set("client_encoding", "UTF8");
    p.Set("application_name", applicationName);
    p.Set("options", "-c statement_timeout=" + std::to_string(settings.timeoutMs) +
                     " -c lock_timeout=" + std::to_string(settings.lockTimeoutMs) +
                     " -c idle_in_transaction_session_timeout=5000");
}

Session::Session(Settings settings, Post post, StateChange onChange, Logger log)
    : m_settings(std::move(settings)), m_post(std::move(post)), m_onChange(std::move(onChange)), m_log(std::move(log))
{
    if (m_settings.deadlineSlackMs < 0)
        m_settings.deadlineSlackMs = DefaultDeadlineSlackMs(m_settings.timeoutMs);
    m_offlineSince = Clock::now();
}

Session::~Session()
{
    Stop();
}

bool Session::ValidName(const std::string& name)
{
    if (name.empty() || name.size() > 63)
        return false;
    for (size_t i = 0; i < name.size(); i++)
    {
        const char c = name[i];
        const bool ok = (c >= 'a' && c <= 'z') || c == '_' || (i > 0 && c >= '0' && c <= '9');
        if (!ok)
            return false;
    }
    return true;
}

PGconn* Session::TryConnect(const std::set<std::string>& channels, std::string& error)
{
    PGconn* conn = m_settings.params.Connect(error);
    for (auto it = channels.begin(); conn && it != channels.end(); ++it)
    {
        PGresult* res = PQexec(conn, ("LISTEN " + *it).c_str());
        if (PQresultStatus(res) != PGRES_COMMAND_OK)
        {
            error = "LISTEN " + *it + ": " + PgConnect::ErrorText(res, conn);
            PQclear(res);
            PQfinish(conn);
            return nullptr;
        }
        PQclear(res);
    }
    if (conn && PQsetnonblocking(conn, 1) != 0)
    {
        error = PgConnect::ErrorText(nullptr, conn);
        PQfinish(conn);
        return nullptr;
    }
    return conn;
}

void Session::Start()
{
    m_log(2, "Connecting: " + m_settings.params.described);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_wantConnection = true;
    }
    m_thread = std::thread([this] { ReconnectLoop(); });
}

void Session::Stop()
{
    *m_alive = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    PQfinish(m_conn);
    m_conn = nullptr;
    m_online = false;
}

void Session::ReconnectLoop()
{
    int backoffMs = 250;
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;)
    {
        m_cv.wait(lock, [this] { return m_wantConnection || m_stopping; });
        if (m_stopping)
            return;

        const auto channels = m_channelsShared;
        lock.unlock();
        std::string error;
        PGconn* conn = TryConnect(channels, error);
        lock.lock();

        if (m_stopping)
        {
            PQfinish(conn);
            return;
        }
        if (conn)
        {
            m_wantConnection = false;
            backoffMs = 250;
            auto alive = m_alive;
            m_post([this, alive, conn, channels]() {
                if (*alive)
                    Adopt(conn, channels);
                else
                    PQfinish(conn);
            });
            continue;
        }

        auto alive = m_alive;
        m_post([this, alive, error, backoffMs]() {
            if (*alive)
                m_log(1, "Reconnect failed, next try in " + std::to_string(backoffMs) + " ms: " + error);
        });
        m_cv.wait_for(lock, std::chrono::milliseconds(backoffMs), [this] { return m_stopping; });
        backoffMs = std::min(backoffMs * 2, std::max(m_settings.reconnectMaxMs, 250));
    }
}

void Session::Adopt(PGconn* conn, const std::set<std::string>& listened)
{
    PQfinish(m_conn);
    m_conn = conn;
    m_online = true;
    const auto downtime = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - m_offlineSince).count();
    if (m_everOnline)
        m_log(2, "Connected again after " + std::to_string(downtime) + " ms");
    else
        m_log(2, "Connected: " + m_settings.params.described);
    m_everOnline = true;
    m_onChange(true, "", downtime);

    // Channels changed while the thread connected. A loss here is signalled after RESTORED, as any other.
    for (const auto& channel : m_channels)
        if (m_conn && !listened.count(channel))
            RunListen("LISTEN", channel);
    for (const auto& channel : listened)
        if (m_conn && !m_channels.count(channel))
            RunListen("UNLISTEN", channel);
}

void Session::GoOffline(const std::string& reason)
{
    // No PQcancel: on a dead network it would block too. Closing the socket ends our side.
    PQfinish(m_conn);
    m_conn = nullptr;
    m_online = false;
    m_offlineSince = Clock::now();
    m_log(0, "Connection lost: " + reason);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_wantConnection = true;
    }
    m_cv.notify_all();
    m_onChange(false, reason, 0);
}

// Waits for the socket until the deadline: >0 ready (revents in *revents), 0 deadline passed, <0 error.
static int WaitSocket(PGconn* conn, short events, Clock::time_point deadline, short* revents)
{
    for (;;)
    {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0)
            return 0;
        pollfd pfd = { PQsocket(conn), events, 0 };
        const int r = poll(&pfd, 1, static_cast<int>(left));
        if (r < 0 && errno == EINTR)
            continue;
        if (r > 0)
            *revents = pfd.revents;
        return r;
    }
}

CallResult Session::Call(const std::string& function, const std::string& argsJson)
{
    const auto start = Clock::now();
    CallResult result = Run(function, argsJson);
    result.micros = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();

    auto& stats = StatsFor(function);
    stats.calls++;
    if (result.outcome != Outcome::Ok)
        stats.errors++;
    stats.totalMicros += result.micros;
    stats.maxMicros = std::max<uint64_t>(stats.maxMicros, result.micros);
    return result;
}

FunctionStats& Session::StatsFor(const std::string& function)
{
    return m_stats[ValidName(function) ? function : std::string("(bad name)")];
}

void Session::RecordRefused(const std::string& function)
{
    auto& stats = StatsFor(function);
    stats.calls++;
    stats.errors++;
}

void Session::RecordBadResult(const std::string& function)
{
    StatsFor(function).errors++; // the call itself was counted by Call()
}

CallResult Session::Run(const std::string& function, const std::string& argsJson)
{
    CallResult out;
    if (!ValidName(function))
        return { Outcome::BadName, "", "bad function name", 0 };
    if (m_conn == nullptr)
        return { Outcome::Offline, "", "offline", 0 };
    // A server that already said goodbye (restart, idle kill) got nothing from us: that is offline, not unknown.
    if (!PgConnect::IsAlive(m_conn))
    {
        GoOffline(PgConnect::ErrorText(nullptr, m_conn));
        return { Outcome::Offline, "", "offline", 0 };
    }

    const std::string sql = "SELECT " + m_settings.schema + "." + function + "($1::jsonb)::text";
    const char* values[1] = { argsJson.c_str() };
    PGresult* res = nullptr;
    std::string why;
    if (!Execute(sql, 1, values, &res, why))
        return CallResult{ Outcome::Indeterminate, "", "indeterminate: " + why, 0 };

    switch (PgConnect::Classify(res, m_conn))
    {
        case PgConnect::ErrorClass::None:
            out.outcome = Outcome::Ok;
            if (PQntuples(res) == 1 && PQnfields(res) == 1 && !PQgetisnull(res, 0, 0))
                out.json.assign(PQgetvalue(res, 0, 0), PQgetlength(res, 0, 0));
            break;
        case PgConnect::ErrorClass::Timeout:
            out.outcome = Outcome::Timeout;
            out.error = "timeout";
            break;
        case PgConnect::ErrorClass::Server:
            out.outcome = Outcome::Server;
            out.error = PgConnect::SqlState(res) + ": " + PgConnect::ErrorText(res, m_conn);
            break;
        case PgConnect::ErrorClass::ConnectionLost:
        {
            const std::string reason = PgConnect::ErrorText(res, m_conn);
            PQclear(res);
            GoOffline(reason);
            return CallResult{ Outcome::Indeterminate, "", "indeterminate: " + reason, 0 };
        }
    }
    PQclear(res);
    if (PQstatus(m_conn) != CONNECTION_OK)
        GoOffline(PgConnect::ErrorText(nullptr, m_conn));
    return out;
}

bool Session::Execute(const std::string& sql, int nParams, const char* const* values, PGresult** out, std::string& lostWhy)
{
    auto lost = [&](const std::string& why) {
        lostWhy = why.empty() ? PgConnect::ErrorText(nullptr, m_conn) : why;
        GoOffline(lostWhy);
        return false;
    };

    // Postgres's statement_timeout ends a slow call first; the deadline only covers a hung network.
    const auto deadline = Clock::now() + std::chrono::milliseconds(m_settings.timeoutMs + m_settings.deadlineSlackMs);
    const std::string late = "no answer within " + std::to_string(m_settings.timeoutMs + m_settings.deadlineSlackMs) + " ms";

    if (!PQsendQueryParams(m_conn, sql.c_str(), nParams, nullptr, values, nullptr, nullptr, 0))
        return lost("");

    // Big arguments don't fit the socket buffer: keep flushing, and read meanwhile so the server can't stall on us.
    for (;;)
    {
        const int f = PQflush(m_conn);
        if (f == 0)
            break;
        if (f < 0)
            return lost("");
        short revents = 0;
        const int w = WaitSocket(m_conn, POLLIN | POLLOUT, deadline, &revents);
        if (w == 0)
            return lost(late);
        if (w < 0 || ((revents & POLLIN) && !PQconsumeInput(m_conn)))
            return lost("");
    }

    PGresult* res = nullptr;
    for (;;)
    {
        if (!PQconsumeInput(m_conn))
        {
            PQclear(res);
            return lost("");
        }
        bool done = false;
        while (!PQisBusy(m_conn))
        {
            PGresult* next = PQgetResult(m_conn);
            if (next == nullptr)
            {
                done = true;
                break;
            }
            // One statement gives one result; if an error follows a partial one, the error is what counts.
            PQclear(res);
            res = next;
        }
        if (done)
            break;
        short revents = 0;
        const int w = WaitSocket(m_conn, POLLIN, deadline, &revents);
        if (w <= 0)
        {
            PQclear(res);
            return lost(w == 0 ? late : "");
        }
    }
    *out = res;
    return true;
}

std::string Session::RunListen(const std::string& verb, const std::string& channel)
{
    PGresult* res = nullptr;
    std::string why;
    if (!Execute(verb + " " + channel, 0, nullptr, &res, why))
        return "indeterminate: " + why;
    std::string error;
    switch (PgConnect::Classify(res, m_conn))
    {
        case PgConnect::ErrorClass::None: break;
        case PgConnect::ErrorClass::Timeout: error = "timeout"; break;
        case PgConnect::ErrorClass::Server: error = PgConnect::SqlState(res) + ": " + PgConnect::ErrorText(res, m_conn); break;
        case PgConnect::ErrorClass::ConnectionLost:
            error = PgConnect::ErrorText(res, m_conn);
            PQclear(res);
            GoOffline(error);
            return "indeterminate: " + error;
    }
    PQclear(res);
    if (PQstatus(m_conn) != CONNECTION_OK)
        GoOffline(PgConnect::ErrorText(nullptr, m_conn));
    return error;
}

std::string Session::Listen(const std::string& channel)
{
    if (!ValidName(channel))
        return "bad channel name";
    m_channels.insert(channel);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_channelsShared = m_channels;
    }
    if (m_conn == nullptr)
        return "offline";
    // Lost now: the reconnect listens to it, so only a server error means it isn't kept.
    const auto error = RunListen("LISTEN", channel);
    if (!error.empty() && error.compare(0, 14, "indeterminate:") != 0)
    {
        m_channels.erase(channel);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_channelsShared = m_channels;
    }
    return m_conn ? error : "offline";
}

std::string Session::Unlisten(const std::string& channel)
{
    if (!ValidName(channel))
        return "bad channel name";
    m_channels.erase(channel);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_channelsShared = m_channels;
    }
    if (m_conn == nullptr)
        return "";
    const auto error = RunListen("UNLISTEN", channel);
    return error.compare(0, 14, "indeterminate:") == 0 ? "" : error; // a new connection doesn't listen to it
}

void Session::Poll(std::vector<Notification>& out)
{
    if (m_conn == nullptr || m_channels.empty())
        return;
    // Reads everything waiting, up to the server's goodbye; what came before it is still delivered.
    const bool alive = PgConnect::IsAlive(m_conn);
    while (PGnotify* n = PQnotifies(m_conn))
    {
        if (m_channels.count(n->relname))
            out.push_back({ n->relname, n->extra ? n->extra : "", n->be_pid });
        PQfreemem(n);
    }
    if (!alive)
        GoOffline(PgConnect::ErrorText(nullptr, m_conn));
}

}
