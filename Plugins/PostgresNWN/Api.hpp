#pragma once

// What the NWScript functions do, without NWNX: building the session from settings, and a call from json to json.
// The plugin wraps these; the harness tests them directly.

#include "Session.hpp"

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
};

// A null session is offline. Failures are counted in the session's stats.
JsonResult CallJson(Session* session, const std::string& function, const nlohmann::json& args);

}
