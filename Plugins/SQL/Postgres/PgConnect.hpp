#pragma once

// Postgres connection code shared by NWNX_SQL and NWNX_PostgresNWN. Plain libpq: no NWNX config or
// logging here, so each plugin keeps its own prefix and a test can link it without nwserver.

#include <libpq-fe.h>

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace PgConnect {

// Looks up a setting by its short name ("HOST", "PASSWORD", ...); empty when unset.
using Lookup = std::function<std::optional<std::string>(const std::string& key)>;

struct Params
{
    std::vector<std::pair<std::string, std::string>> values;
    std::string described; // for the log: every keyword but the password

    void Set(const std::string& key, const std::string& value);
    PGconn* Connect(std::string& error) const; // blocking, bounded by connect_timeout
};

// Reads CONNINFO (a libpq connection string or URI), or HOST, PORT, USERNAME, PASSWORD, DATABASE and SSL_MODE,
// and adds a connect timeout (CONNECT_TIMEOUT seconds, default connectTimeoutS) and TCP keepalives. Values go to
// libpq as they are, so spaces and quotes are fine. Keywords set later with Params::Set override the settings.
Params BuildParams(const Lookup& lookup, int connectTimeoutS = 2);

// True while the server hasn't closed the connection. Runs no query and never waits.
bool IsAlive(PGconn* conn);

enum class ErrorClass
{
    None,           // the result is a success
    Server,         // the statement failed; the connection is fine
    Timeout,        // statement or lock timeout: nothing was done, the connection is fine
    ConnectionLost, // the outcome is unknown and the connection is unusable
};

// The primary message of res, else the connection's message; never empty.
std::string ErrorText(const PGresult* res, PGconn* conn);
std::string SqlState(const PGresult* res); // "" when there is none
ErrorClass Classify(const PGresult* res, PGconn* conn);

}
