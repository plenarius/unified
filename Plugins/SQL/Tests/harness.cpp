// Transaction loss on reconnect: the real SQL targets and TxGuard, against real servers, the connection
// killed from a side connection. Driver below follows SQL::PrepareQuery and SQL::ExecutePreparedQuery.
//   SqlTxHarness mysql|postgres|sqlite      (settings: NWNX_SQL_* as the plugin reads them; see run.sh)

#include "TxGuard.hpp"
#include "Targets/ITarget.hpp"
#if defined(NWNX_SQL_MYSQL_SUPPORT)
#include "Targets/MySQL.hpp"
#endif
#if defined(NWNX_SQL_POSTGRESQL_SUPPORT)
#include "Targets/PostgreSQL.hpp"
#endif
#include "Targets/SQLite.hpp"

#include <chrono>
#include <cstdio>
#include <thread>
#include <functional>
#include <memory>
#include <string>

using namespace SQL;

static int s_failures = 0;
#define CHECK(c) do { if (c) std::printf("    ok   %s\n", #c); \
    else { std::printf("    FAIL %s  (%s:%d)\n", #c, __FILE__, __LINE__); ++s_failures; } } while (0)

// SQL::SQL without the NWNX parts: same reconnect, guard and execute order.
struct Driver
{
    std::unique_ptr<ITarget> target;
    TxGuard tx;
    std::string activeQuery, txError;
    bool prepared = false, clearQueued = false;
    int nextId = 0;

    bool Reconnect(int attempts = 1)
    {
        if (tx.ConnectionLost())
            clearQueued = true; // Tasks::QueueOnMainThread in the plugin
        for (int i = 0; i < attempts; i++)
        {
            try { target->Connect(); break; }
            catch (std::runtime_error& e) { std::printf("    reconnect failed: %s\n", e.what()); }
        }
        return target->IsConnected();
    }
    bool Prepare(const std::string& q)
    {
        activeQuery = q;
        if (!target->IsConnected() && !Reconnect(3))
            return false;
        return prepared = target->PrepareQuery(q);
    }
    int Execute()
    {
        if (!prepared)
            return 0;
        if (!target->IsConnected())
        {
            if (!Reconnect() || !target->PrepareQuery(activeQuery))
                return 0;
        }
        txError.clear();
        const auto verdict = tx.Admit(activeQuery);
        if (verdict == TxGuard::Verdict::SkipRollback)
            return ++nextId;
        if (verdict != TxGuard::Verdict::Run)
        {
            txError = verdict == TxGuard::Verdict::RefuseCommit ? "COMMIT failed: transaction lost" : "Refused: transaction lost";
            return 0;
        }
        const int id = ++nextId;
        auto res = target->ExecuteQuery();
        tx.Observe(target->InTransaction());
        return res ? id : 0;
    }
    // NWNX_SQL_ExecuteQuery
    int Exec(const std::string& q)
    {
        int r = 0;
        if (Prepare(q))
        {
            r = Execute();
            target->DestroyPreparedQuery();
            prepared = false;
        }
        return r;
    }
    int ExecInt(const std::string& q, int value) // one prepared int parameter
    {
        int r = 0;
        if (Prepare(q))
        {
            target->PrepareInt(0, value);
            r = Execute();
            target->DestroyPreparedQuery();
            prepared = false;
        }
        return r;
    }
    std::string LastError() { auto e = target->GetLastError(true); return txError.empty() ? e : txError; }
    bool Lost() const { return tx.Lost(); }
    void EndFrame() { if (clearQueued) { tx.Clear(); clearQueued = false; } }
};

struct Backend
{
    std::string name;
    std::function<std::unique_ptr<ITarget>()> make;
    std::string selfId;                                   // returns this connection's id
    std::function<void(Driver&, const std::string& id)> kill; // from a side connection (or a forced reconnect)
    std::function<std::string(const std::string& sql)> side; // first column of the first row, from a side connection
    std::string ph;                                       // parameter placeholder
    std::string begin = "START TRANSACTION";
    bool real = true;                                     // a real server-side kill
};

static std::string Id(Driver& d, const std::string& q)
{
    if (!d.Prepare(q) || !d.Execute())
        return "";
    // Results aren't kept by the driver; ask the side connection instead where needed. Here: rerun and read.
    auto res = d.target->ExecuteQuery();
    d.target->DestroyPreparedQuery();
    if (!res || res->empty())
        return "";
    return res->front().at(0);
}

static void Run(Backend& b)
{
    const std::string P = b.ph;
    auto drop = [&](Driver& d) { b.kill(d, Id(d, b.selfId)); };
    auto count = [&](int id) { return b.side("SELECT COUNT(*) FROM tx_t WHERE id = " + std::to_string(id)); };
    auto v1 = [&] { return b.side("SELECT v FROM tx_t WHERE id = 1"); };

    b.side("DROP TABLE IF EXISTS tx_t");
    b.side("CREATE TABLE tx_t (id INT PRIMARY KEY, v INT)");
    b.side("INSERT INTO tx_t VALUES (1, 0)");

    Driver d;
    d.target = b.make();
    d.Reconnect(3);

    std::printf("== %s: a normal transaction, prepared statements report it\n", b.name.c_str());
    CHECK(d.Exec(b.begin) != 0);
    CHECK(d.target->InTransaction() == true);
    CHECK(d.ExecInt("UPDATE tx_t SET v = " + P + " WHERE id = 1", 5) != 0);
    CHECK(d.Exec("COMMIT") != 0);
    CHECK(d.target->InTransaction() == false);
    CHECK(v1() == "5");
    d.Exec("UPDATE tx_t SET v = 0 WHERE id = 1");

    std::printf("== %s: 1. a drop mid-transaction makes later statements fail; 2. ROLLBACK clears it\n", b.name.c_str());
    CHECK(d.Exec(b.begin) != 0);
    CHECK(d.ExecInt("UPDATE tx_t SET v = v + " + P + " WHERE id = 1", 100) != 0); // the charge
    drop(d);
    CHECK(d.ExecInt("INSERT INTO tx_t VALUES (2, " + P + ")", 1) == 0);         // the goods
    CHECK(d.Lost());
    CHECK(d.LastError().find("lost") != std::string::npos);
    CHECK(d.Exec("SELECT 1") == 0);
    CHECK(d.Exec("ROLLBACK TO SAVEPOINT nope") == 0);
    CHECK(d.Exec("ROLLBACK") != 0);
    CHECK(!d.Lost());
    CHECK(d.ExecInt("INSERT INTO tx_t VALUES (3, " + P + ")", 1) != 0);
    CHECK(count(2) == "0");
    CHECK(count(3) == "1");
    CHECK(v1() == "0");

    std::printf("== %s: 3. COMMIT after a drop reports failure\n", b.name.c_str());
    CHECK(d.Exec("BEGIN") != 0);
    CHECK(d.ExecInt("UPDATE tx_t SET v = v + " + P + " WHERE id = 1", 100) != 0);
    drop(d);
    CHECK(d.Exec("INSERT INTO tx_t VALUES (4, 1)") == 0);
    CHECK(d.Exec("COMMIT") == 0);
    CHECK(d.LastError().find("COMMIT") != std::string::npos);
    CHECK(!d.Lost());
    d.Exec("ROLLBACK"); // the module's "COMMIT failed, so ROLLBACK" path; SQLite calls it an error, as before
    CHECK(d.Exec("INSERT INTO tx_t VALUES (5, 1)") != 0);
    CHECK(count(4) == "0");
    CHECK(count(5) == "1");
    CHECK(v1() == "0");

    std::printf("== %s: 4. no transaction open: autocommit after a reconnect works\n", b.name.c_str());
    drop(d);
    CHECK(d.Exec("INSERT INTO tx_t VALUES (6, 1)") != 0);
    CHECK(!d.Lost());
    CHECK(count(6) == "1");
    CHECK(d.ExecInt("UPDATE tx_t SET v = " + P + " WHERE id = 6", 7) != 0);
    CHECK(b.side("SELECT v FROM tx_t WHERE id = 6") == "7");

    if (b.real)
    {
        std::printf("== %s: the drop lands between prepare and execute\n", b.name.c_str());
        CHECK(d.Exec(b.begin) != 0);
        CHECK(d.ExecInt("UPDATE tx_t SET v = v + " + P + " WHERE id = 1", 100) != 0);
        const std::string id = Id(d, b.selfId);
        CHECK(d.Prepare("INSERT INTO tx_t VALUES (7, 1)"));
        b.kill(d, id);
        CHECK(d.Execute() == 0);                 // fails on the dead connection
        d.target->DestroyPreparedQuery();
        CHECK(d.Exec("INSERT INTO tx_t VALUES (8, 1)") == 0);
        CHECK(d.Lost());
        CHECK(d.Exec("ROLLBACK") != 0);
        CHECK(count(7) == "0");
        CHECK(count(8) == "0");
        CHECK(v1() == "0");
    }

    std::printf("== %s: a script that never ends the lost transaction is let go at the end of the frame\n", b.name.c_str());
    CHECK(d.Exec(b.begin) != 0);
    CHECK(d.Exec("UPDATE tx_t SET v = v + 100 WHERE id = 1") != 0);
    drop(d);
    CHECK(d.Exec("INSERT INTO tx_t VALUES (9, 1)") == 0);
    d.EndFrame();
    CHECK(!d.Lost());
    CHECK(d.Exec("INSERT INTO tx_t VALUES (10, 1)") != 0);
    CHECK(count(9) == "0");
    CHECK(count(10) == "1");
    CHECK(v1() == "0");

    if (b.name == "mysql")
    {
        std::printf("== %s: autocommit switched off counts as a transaction\n", b.name.c_str());
        CHECK(d.Exec("SET autocommit = 0") != 0);
        CHECK(d.target->InTransaction() == true);
        CHECK(d.Exec("UPDATE tx_t SET v = v + 100 WHERE id = 1") != 0);
        drop(d);
        CHECK(d.Exec("INSERT INTO tx_t VALUES (11, 1)") == 0);
        CHECK(d.Exec("ROLLBACK") != 0);
        CHECK(d.Exec("INSERT INTO tx_t VALUES (12, 1)") != 0);
        CHECK(count(11) == "0");
        CHECK(count(12) == "1");
        CHECK(v1() == "0");
    }
}

static void GuardUnits()
{
    std::printf("== statement words\n");
    CHECK(TxGuard::IsRollback("ROLLBACK"));
    CHECK(TxGuard::IsRollback("  rollback work;"));
    CHECK(TxGuard::IsRollback("/* x */ ROLLBACK AND NO CHAIN"));
    CHECK(TxGuard::IsRollback("-- c\nABORT"));
    CHECK(!TxGuard::IsRollback("ROLLBACK TO SAVEPOINT a"));
    CHECK(!TxGuard::IsRollback("ROLLBACK WORK TO a"));
    CHECK(!TxGuard::IsRollback("ROLLBACK PREPARED 'x'"));
    CHECK(!TxGuard::IsRollback("SELECT 'ROLLBACK'"));
    CHECK(TxGuard::IsCommit("commit"));
    CHECK(TxGuard::IsCommit("COMMIT WORK"));
    CHECK(TxGuard::IsCommit("END"));
    CHECK(TxGuard::IsCommit("END TRANSACTION"));
    CHECK(!TxGuard::IsCommit("COMMIT PREPARED 'x'"));
    CHECK(!TxGuard::IsCommit("UPDATE t SET commit = 1"));
}

int main(int argc, char** argv)
{
    const std::string which = argc > 1 ? argv[1] : "";
    GuardUnits();

#if defined(NWNX_SQL_MYSQL_SUPPORT)
    if (which == "mysql")
    {
        MYSQL side;
        mysql_init(&side);
        if (!mysql_real_connect(&side, std::getenv("NWNX_SQL_HOST"), std::getenv("NWNX_SQL_USERNAME"),
                std::getenv("NWNX_SQL_PASSWORD"), std::getenv("NWNX_SQL_DATABASE"), 0, nullptr, 0))
        {
            std::printf("side connection: %s\n", mysql_error(&side));
            return 2;
        }
        Backend b;
        b.name = "mysql";
        b.make = [] { return std::make_unique<MySQL>(); };
        b.selfId = "SELECT CONNECTION_ID()";
        b.ph = "?";
        b.side = [&](const std::string& sql) -> std::string {
            if (mysql_query(&side, sql.c_str()))
            {
                std::printf("    side: %s: %s\n", sql.c_str(), mysql_error(&side));
                return "<error>";
            }
            MYSQL_RES* r = mysql_store_result(&side);
            std::string out;
            if (r)
            {
                if (MYSQL_ROW row = mysql_fetch_row(r); row && row[0])
                    out = row[0];
                mysql_free_result(r);
            }
            return out;
        };
        b.kill = [&](Driver&, const std::string& id) { CHECK(!id.empty()); b.side("KILL " + id); };
        Run(b);
        mysql_close(&side);
    }
#endif
#if defined(NWNX_SQL_POSTGRESQL_SUPPORT)
    if (which == "postgres")
    {
        const std::string conninfo = std::string("host=") + std::getenv("NWNX_SQL_HOST") + " user=" +
            std::getenv("NWNX_SQL_USERNAME") + " password=" + std::getenv("NWNX_SQL_PASSWORD") + " dbname=" +
            std::getenv("NWNX_SQL_DATABASE");
        PGconn* side = PQconnectdb(conninfo.c_str());
        if (PQstatus(side) != CONNECTION_OK)
        {
            std::printf("side connection: %s\n", PQerrorMessage(side));
            return 2;
        }
        Backend b;
        b.name = "postgres";
        b.make = [] { return std::make_unique<PostgreSQL>(); };
        b.selfId = "SELECT pg_backend_pid()";
        b.ph = "$1";
        b.side = [&](const std::string& sql) -> std::string {
            PGresult* r = PQexec(side, sql.c_str());
            std::string out;
            if (PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0)
                out = PQgetvalue(r, 0, 0);
            else if (PQresultStatus(r) != PGRES_COMMAND_OK && PQresultStatus(r) != PGRES_TUPLES_OK)
                out = "<error>", std::printf("    side: %s: %s\n", sql.c_str(), PQresultErrorMessage(r));
            PQclear(r);
            return out;
        };
        b.kill = [&](Driver&, const std::string& id) {
            CHECK(!id.empty());
            b.side("SELECT pg_terminate_backend(" + id + ")");
            // pg_terminate_backend signals; wait until the backend is gone.
            for (int i = 0; i < 100 && b.side("SELECT COUNT(*) FROM pg_stat_activity WHERE pid = " + id) != "0"; i++)
                ;
            // Let the close reach the client's socket, so the plugin's check sees it (the mid-statement case is its own test).
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        };
        Run(b);
        PQfinish(side);
    }
#endif
    if (which == "sqlite")
    {
        // A file database doesn't drop: the reconnect is forced, as the plugin would on a failed check.
        const std::string path = std::string(std::getenv("SQLTX_USERDIR")) + "/database/" +
            std::getenv("NWNX_SQL_DATABASE") + ".sqlite3nwnxee";
        sqlite3* side = nullptr;
        sqlite3_open(path.c_str(), &side);
        sqlite3_busy_timeout(side, 2000);
        Backend b;
        b.name = "sqlite";
        b.real = false;
        b.begin = "BEGIN";
        b.make = [] { return std::make_unique<SQLite>(); };
        b.selfId = "SELECT 1";
        b.ph = "?";
        b.side = [&](const std::string& sql) -> std::string {
            std::string out;
            char* err = nullptr;
            sqlite3_exec(side, sql.c_str(), [](void* o, int, char** v, char**) {
                if (v[0]) *static_cast<std::string*>(o) = v[0];
                return 1; }, &out, &err);
            if (err && std::string(err) != "query aborted")
                std::printf("    side: %s: %s\n", sql.c_str(), err), out = "<error>";
            sqlite3_free(err);
            return out;
        };
        b.kill = [](Driver& d, const std::string&) { d.Reconnect(); };
        Run(b);
        sqlite3_close(side);
    }

    std::printf("\n%s: %d failure(s)\n", which.c_str(), s_failures);
    return s_failures ? 1 : 0;
}
