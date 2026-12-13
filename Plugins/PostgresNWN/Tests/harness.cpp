// Standalone tests for NWNX_PostgresNWN's session and the shared connection code (no nwserver).
// Needs a Postgres loaded with schema.sql. Settings come from the environment:
//   PGNWN_HOST, PGNWN_PORT, PGNWN_DB    where Postgres is (default localhost, 5432, postgres)
//   PGNWN_ADMIN                         a superuser connection string (terminates backends, holds locks)
//   PGNWN_SCHEMA                        schema.sql, loaded first if set (CI; run.sh loads it at Postgres's init)
// Modes:
//   ping               exit 0 once Postgres takes connections
//   ci                 every check that needs only Postgres (the fork's CI runs this)
//   outage <seconds>   calls every 50 ms while the caller restarts Postgres; checks LOST, offline and RESTORED
#include "Api.hpp"

#include <dirent.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace PostgresNWN;
using Clock = std::chrono::steady_clock;

static int s_failures = 0;
#define CHECK(cond, ...) do { if (cond) { std::printf("ok   " __VA_ARGS__); std::printf("\n"); } \
    else { s_failures++; std::printf("FAIL " __VA_ARGS__); std::printf("   (%s:%d %s)\n", __FILE__, __LINE__, #cond); } } while (0)

static std::string Env(const char* name, const char* def)
{
    const char* v = std::getenv(name);
    return v && *v ? v : def;
}

static int ThreadCount()
{
    int n = 0;
    if (DIR* d = opendir("/proc/self/task"))
    {
        while (dirent* e = readdir(d))
            if (e->d_name[0] != '.') n++;
        closedir(d);
    }
    return n;
}

static double MsSince(Clock::time_point t)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

// The game's main thread: work the session posts runs when Pump() is called.
struct MainThread
{
    std::mutex mutex;
    std::deque<std::function<void()>> queue;
    void Post(std::function<void()>&& f) { std::lock_guard<std::mutex> l(mutex); queue.push_back(std::move(f)); }
    void Pump()
    {
        std::deque<std::function<void()>> q;
        { std::lock_guard<std::mutex> l(mutex); q.swap(queue); }
        for (auto& f : q) f();
    }
};

// A TCP proxy that can stop forwarding, so the client sees a network that hangs without closing.
struct Proxy
{
    int listenFd = -1;
    int port = 0;
    std::atomic<bool> frozen{false};
    std::atomic<int> delayMs{0}; // each packet is held this long, each way: a slow network or a pooler's queue
    std::atomic<bool> stop{false};
    std::thread thread;
    std::string targetHost;
    int targetPort;

    Proxy(const std::string& host, int tport) : targetHost(host), targetPort(tport)
    {
        listenFd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = 0;
        bind(listenFd, (sockaddr*)&a, sizeof(a));
        listen(listenFd, 8);
        socklen_t len = sizeof(a);
        getsockname(listenFd, (sockaddr*)&a, &len);
        port = ntohs(a.sin_port);
        thread = std::thread([this] { Run(); });
    }
    ~Proxy() { stop = true; thread.join(); close(listenFd); }

    int Dial()
    {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(targetHost.c_str(), std::to_string(targetPort).c_str(), &hints, &res) != 0 || !res)
            return -1;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        const int rc = connect(fd, res->ai_addr, res->ai_addrlen);
        freeaddrinfo(res);
        if (rc != 0) { close(fd); return -1; }
        return fd;
    }

    struct Held { Clock::time_point due; int to; std::string data; };

    void Run()
    {
        std::vector<std::pair<int, int>> pairs;
        std::deque<Held> held;
        char buf[65536];
        while (!stop)
        {
            std::vector<pollfd> fds{ { listenFd, POLLIN, 0 } };
            if (!frozen)
                for (auto& p : pairs) { fds.push_back({ p.first, POLLIN, 0 }); fds.push_back({ p.second, POLLIN, 0 }); }
            poll(fds.data(), fds.size(), held.empty() ? 20 : 2);
            if (fds[0].revents & POLLIN)
            {
                int c = accept(listenFd, nullptr, nullptr);
                int s = Dial();
                if (s >= 0) pairs.emplace_back(c, s); else close(c);
            }
            if (frozen)
                continue;
            for (size_t i = 1; i < fds.size(); i++)
            {
                if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
                    continue;
                auto& p = pairs[(i - 1) / 2];
                const bool fromClient = (i - 1) % 2 == 0;
                const int from = fromClient ? p.first : p.second, to = fromClient ? p.second : p.first;
                if (from < 0)
                    continue;
                ssize_t n = read(from, buf, sizeof(buf));
                if (n > 0)
                {
                    held.push_back({ Clock::now() + std::chrono::milliseconds(delayMs.load()), to, std::string(buf, n) });
                    continue;
                }
                const int a = p.first, b = p.second;
                std::deque<Held> keepHeld;
                for (auto& h : held) if (h.to != a && h.to != b) keepHeld.push_back(std::move(h));
                held.swap(keepHeld);
                close(a); close(b); p.first = p.second = -1;
            }
            // Packets leave in order once due (all are held equally long).
            while (!held.empty() && held.front().due <= Clock::now())
            {
                auto& h = held.front();
                if (write(h.to, h.data.data(), h.data.size()) != (ssize_t)h.data.size())
                    std::printf("     [proxy] short write\n");
                held.pop_front();
            }
            std::vector<std::pair<int, int>> keep;
            for (auto& p : pairs) if (p.first >= 0) keep.push_back(p);
            pairs.swap(keep);
        }
        for (auto& p : pairs) { close(p.first); close(p.second); }
    }
};

struct Harness
{
    MainThread main;
    int lost = 0, restored = 0;
    std::string lastReason;
    std::unique_ptr<Session> session;

    Settings MakeSettings(const std::string& host, const std::string& port, const std::string& app, int timeoutMs = 1500)
    {
        Settings s;
        const std::string db = Env("PGNWN_DB", "postgres");
        s.params = PgConnect::BuildParams([&](const std::string& key) -> std::optional<std::string> {
            if (key == "HOST") return host;
            if (key == "PORT") return port;
            if (key == "USERNAME") return std::string("game_server");
            if (key == "PASSWORD") return std::string("pa ss'w\"rd x");
            if (key == "DATABASE") return db;
            return std::nullopt;
        });
        s.timeoutMs = timeoutMs;
        s.reconnectMaxMs = 1000;
        ApplySessionOptions(s, app);
        return s;
    }

    // Starts the session and waits for its first connection, which the reconnect thread makes. Returns how long
    // Start() itself took; the counters start from zero after the first connection.
    double Open(Settings s)
    {
        session = std::make_unique<Session>(std::move(s),
            [this](std::function<void()>&& f) { main.Post(std::move(f)); },
            [this](bool online, const std::string& reason, int64_t) { if (online) restored++; else { lost++; lastReason = reason; } },
            [](int level, const std::string& m) { std::printf("     [log %d] %s\n", level, m.c_str()); });
        const auto t = Clock::now();
        session->Start();
        const double startMs = MsSince(t);
        startedOffline = !session->IsOnline();
        WaitOnline(5000);
        firstRestored = restored;
        lost = restored = 0;
        return startMs;
    }
    bool startedOffline = false;
    int firstRestored = 0;

    bool WaitOnline(int ms)
    {
        const auto t = Clock::now();
        while (MsSince(t) < ms)
        {
            main.Pump();
            if (session->IsOnline()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }
};

static PGconn* Admin()
{
    PGconn* c = PQconnectdb(Env("PGNWN_ADMIN", "host=localhost user=postgres").c_str());
    if (PQstatus(c) != CONNECTION_OK)
    {
        std::printf("FAIL admin connection: %s\n", PQerrorMessage(c));
        std::exit(2);
    }
    return c;
}

static std::string AdminValue(PGconn* c, const std::string& sql)
{
    PGresult* r = PQexec(c, sql.c_str());
    std::string v = (PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) ? PQgetvalue(r, 0, 0) : "";
    if (PQresultStatus(r) != PGRES_TUPLES_OK && PQresultStatus(r) != PGRES_COMMAND_OK)
        std::printf("     admin: %s", PQresultErrorMessage(r));
    PQclear(r);
    return v;
}

static int RunCi()
{
    const std::string host = Env("PGNWN_HOST", "localhost"), port = Env("PGNWN_PORT", "5432");
    PGconn* admin = Admin();

    // CI's service container has no init scripts: load the schema here.
    if (const char* schema = std::getenv("PGNWN_SCHEMA"))
    {
        FILE* f = std::fopen(schema, "rb");
        std::string sql;
        char chunk[4096];
        size_t n;
        while (f && (n = std::fread(chunk, 1, sizeof(chunk), f)) > 0)
            sql.append(chunk, n);
        if (f) std::fclose(f);
        PGresult* r = PQexec(admin, sql.c_str());
        const bool ok = PQresultStatus(r) == PGRES_COMMAND_OK || PQresultStatus(r) == PGRES_TUPLES_OK;
        if (!ok) std::printf("FAIL loading %s: %s\n", schema, PQresultErrorMessage(r));
        PQclear(r);
        if (!ok) return 1;
    }

    // Shared code: unset USERNAME/PASSWORD fall back to libpq's defaults instead of crashing.
    {
        setenv("PGUSER", "game_server", 1);
        setenv("PGPASSWORD", "pa ss'w\"rd x", 1);
        auto p = PgConnect::BuildParams([&](const std::string& key) -> std::optional<std::string> {
            if (key == "HOST") return host;
            if (key == "PORT") return port;
            if (key == "DATABASE") return Env("PGNWN_DB", "postgres");
            return std::nullopt;
        });
        std::string error;
        PGconn* c = p.Connect(error);
        CHECK(c != nullptr, "unset USERNAME/PASSWORD connect through libpq defaults %s", error.c_str());
        CHECK(p.described.find("password") == std::string::npos, "the description holds no password: %s", p.described.c_str());
        CHECK(PgConnect::IsAlive(c), "IsAlive on a fresh connection");
        if (c)
        {
            AdminValue(admin, "SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE usename = 'game_server'");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            CHECK(!PgConnect::IsAlive(c), "IsAlive sees a terminated backend without a query");
            PQfinish(c);
        }
        unsetenv("PGUSER");
        unsetenv("PGPASSWORD");
    }

    Harness h;
    const double startMs = h.Open(h.MakeSettings(host, port, "pgnwn-harness"));
    CHECK(h.startedOffline && startMs < 50, "Start() doesn't connect on the calling thread (%.1f ms)", startMs);
    CHECK(h.session->IsOnline(), "connects with a password holding spaces and quotes");
    CHECK(h.firstRestored == 1, "the first connection is signalled as RESTORED (%d)", h.firstRestored);
    if (!h.session->IsOnline())
        return 1;

    // é ß ’ as UTF-8, the way NWScript json holds them.
    const std::string text = "\xc3\xa9 \xc3\x9f \xe2\x80\x99";
    const std::string args = "{\"s\":\"" + text + "\"}";
    auto r = h.session->Call("echo", args);
    CHECK(r.outcome == Outcome::Ok && r.json == "{\"s\": \"" + text + "\"}", "echo round trip: %s", r.json.c_str());
    r = h.session->Call("utf8_hex", args);
    CHECK(r.json == "\"c3a920c39f20e28099\"", "Postgres holds UTF-8 c3a9 20 c39f 20 e28099: %s", r.json.c_str());

    r = h.session->Call("fail", "{\"why\":\"no gold\"}");
    CHECK(r.outcome == Outcome::Server && r.error == "P0001: refus\xc3\xa9: no gold", "server error with SQLSTATE: %s", r.error.c_str());
    CHECK(h.session->IsOnline(), "a server error keeps the connection");

    r = h.session->Call("no_such_function", "{}");
    CHECK(r.outcome == Outcome::Server && r.error.compare(0, 5, "42883") == 0, "unknown function is 42883: %s", r.error.c_str());

    r = h.session->Call("not_granted", "{}");
    CHECK(r.outcome == Outcome::Server && r.error.compare(0, 5, "42501") == 0, "a function without a grant is 42501: %s", r.error.c_str());

    r = h.session->Call("Echo; drop", "{}");
    CHECK(r.outcome == Outcome::BadName && r.error == "bad function name", "bad name refused: %s", r.error.c_str());

    r = h.session->Call("null_result", "{}");
    CHECK(r.outcome == Outcome::Ok && r.json.empty(), "SQL NULL comes back empty");

    auto t = Clock::now();
    r = h.session->Call("sleep_ms", "{\"ms\":5000}");
    double ms = MsSince(t);
    CHECK(r.outcome == Outcome::Timeout && r.error == "timeout", "statement timeout: %s after %.0f ms", r.error.c_str(), ms);
    CHECK(ms >= 1400 && ms < 3000, "statement timeout took %.0f ms (1500 set)", ms);
    CHECK(h.session->IsOnline(), "a statement timeout keeps the connection");

    AdminValue(admin, "BEGIN");
    AdminValue(admin, "SELECT pg_advisory_xact_lock(4242)::text");
    t = Clock::now();
    r = h.session->Call("lock_wait", "{\"key\":4242}");
    ms = MsSince(t);
    AdminValue(admin, "COMMIT");
    CHECK(r.outcome == Outcome::Timeout, "lock timeout: %s after %.0f ms", r.error.c_str(), ms);
    CHECK(ms >= 450 && ms < 3000, "lock timeout took %.0f ms (500 set)", ms);
    r = h.session->Call("lock_wait", "{\"key\":4242}");
    CHECK(r.outcome == Outcome::Ok, "the lock is free again: %s", r.error.c_str());

    // Speed: a trivial call, and a loose bank's worth of json (about 435 KB).
    t = Clock::now();
    for (int i = 0; i < 200; i++)
        h.session->Call("echo", "{\"i\":1}");
    std::printf("info trivial call: %.3f ms average over 200\n", MsSince(t) / 200);
    std::string big = "{\"rows\":[";
    for (int i = 0; i < 256; i++)
        big += std::string(i ? "," : "") + "{\"id\":" + std::to_string(i) + ",\"uti\":\"" + std::string(1680, 'x') + "\"}";
    big += "]}";
    t = Clock::now();
    r = h.session->Call("echo", big);
    ms = MsSince(t);
    CHECK(r.outcome == Outcome::Ok && r.json.size() > 400000, "%zu bytes of json there and back in %.1f ms", big.size(), ms);

    // The backend is killed during a call: the outcome is unknown, the session goes offline and comes back.
    std::thread killer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        PGconn* a = Admin();
        AdminValue(a, "SELECT pg_terminate_backend(pid)::text FROM pg_stat_activity WHERE application_name = 'pgnwn-harness'");
        PQfinish(a);
    });
    r = h.session->Call("sleep_ms", "{\"ms\":1000}");
    killer.join();
    CHECK(r.outcome == Outcome::Indeterminate && r.error.compare(0, 14, "indeterminate:") == 0, "terminated backend: %s", r.error.c_str());
    CHECK(h.lost == 1, "LOST signalled once (%d)", h.lost);
    t = Clock::now();
    r = h.session->Call("echo", "{}");
    ms = MsSince(t);
    CHECK(r.outcome == Outcome::Offline && r.error == "offline" && ms < 50, "offline call fails at once (%.3f ms)", ms);
    CHECK(h.WaitOnline(3000), "reconnected");
    CHECK(h.restored == 1, "RESTORED signalled once (%d)", h.restored);
    r = h.session->Call("echo", "{\"again\":true}");
    CHECK(r.outcome == Outcome::Ok, "calls work again");

    const auto& st = h.session->Stats();
    CHECK(st.count("echo") && st.at("echo").calls == 204 && st.at("echo").errors == 1, "stats count calls and errors");
    h.session->Stop();

    // A network that hangs: the call ends at the deadline, not when TCP gives up.
    {
        Proxy proxy(host, std::stoi(port));
        Harness hp;
        hp.Open(hp.MakeSettings("127.0.0.1", std::to_string(proxy.port), "pgnwn-harness-proxy"));
        CHECK(hp.session->IsOnline(), "connects through the proxy");
        r = hp.session->Call("echo", "{}");
        CHECK(r.outcome == Outcome::Ok, "a call through the proxy");

        // A slow network or pooler: 400 ms each way. Postgres's own timeout still arrives within the default slack,
        // so it reads as a timeout and the connection stays.
        proxy.delayMs = 400;
        t = Clock::now();
        r = hp.session->Call("sleep_ms", "{\"ms\":5000}");
        ms = MsSince(t);
        CHECK(r.outcome == Outcome::Timeout && r.error == "timeout", "400 ms each way: statement timeout is 'timeout' (%s, %.0f ms)", r.error.c_str(), ms);
        CHECK(ms >= 2200, "...after the round trip: %.0f ms", ms);
        CHECK(hp.lost == 0 && hp.session->IsOnline(), "...and the connection is kept (LOST %d)", hp.lost);
        r = hp.session->Call("echo", "{\"slow\":1}");
        CHECK(r.outcome == Outcome::Ok, "a normal call over the slow network: %s", r.error.c_str());
        proxy.delayMs = 0;
        proxy.frozen = true;
        t = Clock::now();
        r = hp.session->Call("echo", big);
        ms = MsSince(t);
        CHECK(r.outcome == Outcome::Indeterminate, "hung network: %s", r.error.c_str());
        const int deadline = 1500 + DefaultDeadlineSlackMs(1500);
        CHECK(ms >= deadline - 20 && ms < deadline + 1500, "bounded by the deadline: %.0f ms (%d)", ms, deadline);
        CHECK(hp.lost == 1 && !hp.session->IsOnline(), "offline after the deadline");
        proxy.frozen = false;
        CHECK(hp.WaitOnline(5000), "back online when the network is");
        hp.session->Stop();
    }

    // Opt-in: with neither HOST nor CONNINFO set, nothing starts and calls are offline.
    {
        const int before = ThreadCount();
        std::string why;
        bool posted = false;
        auto none = StartSession([](const std::string&) { return std::optional<std::string>(); },
            [&](std::function<void()>&&) { posted = true; }, [](bool, const std::string&, int64_t) {},
            [](int, const std::string&) {}, why);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        CHECK(none == nullptr && !why.empty(), "unconfigured: no session (%s)", why.c_str());
        CHECK(ThreadCount() == before && !posted, "unconfigured: no thread started (%d before, %d after)", before, ThreadCount());
        t = Clock::now();
        auto jr = CallJson(none.get(), "echo", nlohmann::json::object());
        ms = MsSince(t);
        CHECK(jr.error == "offline" && jr.value.is_null() && ms < 50, "unconfigured: calls are offline at once (%.3f ms)", ms);

        // The same path configured does start one thread: the check above can see one.
        MainThread m;
        auto some = StartSession([&](const std::string& key) -> std::optional<std::string> {
                if (key == "HOST") return host;
                if (key == "PORT") return port;
                if (key == "USERNAME") return std::string("game_server");
                if (key == "PASSWORD") return std::string("pa ss'w\"rd x");
                if (key == "DATABASE") return Env("PGNWN_DB", "postgres");
                return std::nullopt;
            },
            [&](std::function<void()>&& f) { m.Post(std::move(f)); }, [](bool, const std::string&, int64_t) {},
            [](int, const std::string&) {}, why);
        CHECK(some != nullptr && ThreadCount() == before + 1, "configured: one reconnect thread (%d)", ThreadCount() - before);

        // An argument holding invalid UTF-8 is refused before sending, and counted.
        for (int i = 0; i < 300 && some && !some->IsOnline(); i++)
        {
            m.Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(some && some->IsOnline(), "configured: online");
        if (some)
        {
            nlohmann::json bad = { {"s", std::string("caf\xe9")} }; // cp1252 é, not UTF-8
            jr = CallJson(some.get(), "echo", bad);
            CHECK(jr.value.is_null() && jr.error.compare(0, 14, "bad argument: ") == 0, "invalid UTF-8: %s", jr.error.c_str());
            CHECK(some->Stats().count("echo") && some->Stats().at("echo").calls == 1 && some->Stats().at("echo").errors == 1,
                  "...counted as a call and an error");
            jr = CallJson(some.get(), "echo", nlohmann::json{ {"s", "caf\xc3\xa9"} });
            CHECK(jr.error.empty() && jr.value["s"] == "caf\xc3\xa9", "valid UTF-8 through CallJson");
            CHECK(some->Stats().at("echo").calls == 2 && some->Stats().at("echo").errors == 1, "...counted as a call only");
            some->Stop();
        }
    }

    PQfinish(admin);
    std::printf("%s: %d failure(s)\n", s_failures ? "FAILED" : "PASSED", s_failures);
    return s_failures ? 1 : 0;
}

static int RunOutage(int seconds)
{
    Harness h;
    h.Open(h.MakeSettings(Env("PGNWN_HOST", "localhost"), Env("PGNWN_PORT", "5432"), "pgnwn-harness-outage", 1500));
    CHECK(h.session->IsOnline(), "online at the start");
    double slowestOffline = 0;
    int offlineCalls = 0, okCalls = 0, otherCalls = 0;
    const auto t = Clock::now();
    std::printf("ready\n");
    std::fflush(stdout);
    while (MsSince(t) < seconds * 1000.0)
    {
        h.main.Pump();
        const auto c = Clock::now();
        auto r = h.session->Call("echo", "{}");
        const double ms = MsSince(c);
        if (r.outcome == Outcome::Offline) { offlineCalls++; slowestOffline = std::max(slowestOffline, ms); }
        else if (r.outcome == Outcome::Ok) okCalls++;
        else { otherCalls++; std::printf("     %s after %.0f ms\n", r.error.c_str(), ms); }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK(h.lost == 1, "LOST once (%d): %s", h.lost, h.lastReason.c_str());
    CHECK(h.restored == 1, "RESTORED once (%d)", h.restored);
    CHECK(offlineCalls > 0 && slowestOffline < 50, "%d offline calls, slowest %.3f ms", offlineCalls, slowestOffline);
    CHECK(h.session->IsOnline() && otherCalls <= 1, "online at the end; %d ok, %d lost mid-call", okCalls, otherCalls);
    std::printf("%s: %d failure(s)\n", s_failures ? "FAILED" : "PASSED", s_failures);
    return s_failures ? 1 : 0;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "ci";
    if (mode == "ping")
    {
        PGconn* c = PQconnectdb(Env("PGNWN_ADMIN", "host=localhost user=postgres").c_str());
        const bool ok = PQstatus(c) == CONNECTION_OK;
        PQfinish(c);
        return ok ? 0 : 1;
    }
    if (mode == "ci")
        return RunCi();
    if (mode == "outage")
        return RunOutage(argc > 2 ? std::atoi(argv[2]) : 15);
    std::fprintf(stderr, "usage: %s ping | ci | outage <seconds>\n", argv[0]);
    return 2;
}
