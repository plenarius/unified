#pragma once

// What the NWScript functions do, without NWNX: building the session from settings, and a call from json to json.
// The plugin wraps these; the harness tests them directly.

#include "AsyncRunner.hpp"

#include "External/json/json.hpp"

#include <memory>
#include <string>

namespace PostgresNWN {

// Builds and starts a session from NWNX_POSTGRESNWN_* settings (looked up by their short name). Returns null, with
// why, when neither HOST nor CONNINFO is set or SCHEMA is invalid: nothing is started then, no thread, no connection.
std::unique_ptr<Session> StartSession(const PgConnect::Lookup& lookup, Session::Post post, Session::StateChange onChange,
                                      Session::Logger log, std::string& why);

struct JsonResult
{
    nlohmann::json value;  // null on failure, or when the function returned SQL NULL
    std::string error;     // UTF-8; empty on success
    std::vector<std::string> objects; // rows: the bytea cells, which the rows hold as indexes into this
};

// A null session is offline. Failures are counted in the session's stats. objects go as the function's second
// argument (bytea[]); with rows, the result is a json array of the rows (see RowsToJson).
JsonResult CallJson(Session* session, const std::string& function, const nlohmann::json& args,
                    std::vector<std::string> objects = {}, bool rows = false);

// Rows as a json array of objects, column name to value: bool, integer and floating point columns as json booleans
// and numbers, json and jsonb as json, bytea as its index in objects (from 0), SQL NULL as null, the rest as text.
nlohmann::json RowsToJson(CallResult& result, std::vector<std::string>& objects);

// The async connection, from the same settings plus ASYNC (default on), ASYNC_TIMEOUT_MS (default 30000) and
// ASYNC_QUEUE_MAX (default 10000). Null, with why, when off or not configured.
std::unique_ptr<AsyncRunner> StartAsync(const PgConnect::Lookup& lookup, Session::Logger log, AsyncRunner::Done done,
                                        std::string& why);

// The pieces of CallJson, for async calls: args as text ("" and error set when it can't be sent), and a result as
// json (a bad result is counted in session's stats when there is one).
std::string DumpArgs(const nlohmann::json& args, std::string& error);
JsonResult ParseResult(Session* session, const std::string& function, CallResult&& result);

}
