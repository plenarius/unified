#include "PgConnect.hpp"

#include <poll.h>

namespace PgConnect {

void Params::Set(const std::string& key, const std::string& value)
{
    for (auto& kv : values)
    {
        if (kv.first == key)
        {
            kv.second = value;
            return;
        }
    }
    values.emplace_back(key, value);
}

PGconn* Params::Connect(std::string& error) const
{
    std::vector<const char*> keys, vals;
    for (const auto& kv : values)
    {
        keys.push_back(kv.first.c_str());
        vals.push_back(kv.second.c_str());
    }
    keys.push_back(nullptr);
    vals.push_back(nullptr);

    // expand_dbname: a "dbname" holding a connection string or URI (CONNINFO) is expanded in place.
    PGconn* conn = PQconnectdbParams(keys.data(), vals.data(), 1);
    if (conn == nullptr)
    {
        error = "out of memory";
        return nullptr;
    }
    if (PQstatus(conn) != CONNECTION_OK)
    {
        error = ErrorText(nullptr, conn);
        PQfinish(conn);
        return nullptr;
    }
    return conn;
}

Params BuildParams(const Lookup& lookup, int connectTimeoutS)
{
    Params p;
    // CONNECT_TIMEOUT 0 waits as long as the OS does (libpq's own default).
    const std::string timeout = lookup("CONNECT_TIMEOUT").value_or(std::to_string(connectTimeoutS));
    p.Set("connect_timeout", timeout);
    // A dead peer is noticed within about 25 s between queries (keepalives) and 10 s mid-query (unacknowledged data).
    p.Set("keepalives", "1");
    p.Set("keepalives_idle", "10");
    p.Set("keepalives_interval", "5");
    p.Set("keepalives_count", "3");
    p.Set("tcp_user_timeout", "10000");

    if (auto conninfo = lookup("CONNINFO"))
    {
        // Expanded by libpq; may hold a password, so it is not described.
        p.Set("dbname", *conninfo);
        p.described = "CONNINFO";
    }
    else
    {
        p.Set("host", lookup("HOST").value_or("localhost"));
        p.Set("port", lookup("PORT").value_or("5432"));
        p.Set("sslmode", lookup("SSL_MODE").value_or("disable"));
        // Unset user, password or database fall back to libpq's defaults (the OS user, .pgpass, the user's database).
        if (auto v = lookup("USERNAME")) p.Set("user", *v);
        if (auto v = lookup("DATABASE")) p.Set("dbname", *v);
        for (const auto& kv : p.values)
        {
            if (kv.first == "host" || kv.first == "port" || kv.first == "user" || kv.first == "dbname" || kv.first == "sslmode")
                p.described += (p.described.empty() ? "" : " ") + kv.first + "=" + kv.second;
        }
        if (auto v = lookup("PASSWORD")) p.Set("password", *v);
    }
    return p;
}

bool IsAlive(PGconn* conn)
{
    // Between queries the socket is only readable when the server sent something on its own: a notice, or its
    // goodbye when it closes the connection. PQconsumeInput() fails once it reaches the close.
    bool alive = conn != nullptr && PQstatus(conn) == CONNECTION_OK;
    while (alive)
    {
        pollfd pfd = { PQsocket(conn), POLLIN, 0 };
        if (poll(&pfd, 1, 0) <= 0)
            break;
        alive = PQconsumeInput(conn) != 0 && PQstatus(conn) == CONNECTION_OK;
    }
    return alive;
}

// The first line: libpq adds detail lines ("CONTEXT: ...", "This probably means ...") that don't fit a log line.
static std::string Trimmed(const char* s)
{
    std::string out = s ? s : "";
    out = out.substr(0, out.find('\n'));
    while (!out.empty() && (out.back() == '\n' || out.back() == ' '))
        out.pop_back();
    return out;
}

std::string ErrorText(const PGresult* res, PGconn* conn)
{
    std::string text = res ? Trimmed(PQresultErrorField(res, PG_DIAG_MESSAGE_PRIMARY)) : "";
    if (text.empty() && res)
        text = Trimmed(PQresultErrorMessage(res));
    if (text.empty() && conn)
        text = Trimmed(PQerrorMessage(conn));
    return text.empty() ? "unknown error" : text;
}

std::string SqlState(const PGresult* res)
{
    const char* state = res ? PQresultErrorField(res, PG_DIAG_SQLSTATE) : nullptr;
    return state ? state : "";
}

ErrorClass Classify(const PGresult* res, PGconn* conn)
{
    const auto status = res ? PQresultStatus(res) : PGRES_FATAL_ERROR;
    if (status == PGRES_TUPLES_OK || status == PGRES_COMMAND_OK || status == PGRES_EMPTY_QUERY)
        return ErrorClass::None;

    const std::string state = SqlState(res);
    if (conn == nullptr || PQstatus(conn) != CONNECTION_OK || state.empty() || state.compare(0, 2, "08") == 0 ||
        state == "57P01" || state == "57P02" || state == "57P03")
        return ErrorClass::ConnectionLost;
    if (state == "57014" || state == "55P03")
        return ErrorClass::Timeout;
    return ErrorClass::Server;
}

}
