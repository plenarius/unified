#include "nwnx.hpp"

#include "Session.hpp"

#include "API/CNWSModule.hpp"
#include "API/JsonEngineStructure.hpp"

#include <memory>
#include <optional>

using namespace NWNXLib;
using namespace NWNXLib::API;

namespace {

std::unique_ptr<PostgresNWN::Session> s_session;

// Events before the module has loaded have no handlers yet: the latest is kept and signalled once it has.
struct PendingEvent { std::string event, key, value; };
bool s_moduleLoaded = false;
std::optional<PendingEvent> s_pending;

void Signal(const std::string& event, const std::string& key, const std::string& value)
{
    auto* module = Utils::GetModule();
    if (!s_moduleLoaded || !module)
    {
        s_pending = PendingEvent{event, key, value};
        return;
    }
    MessageBus::Broadcast("NWNX_EVENT_PUSH_EVENT_DATA", {key, value});
    MessageBus::Broadcast("NWNX_EVENT_SIGNAL_EVENT", {event, Utils::ObjectIDToString(module->m_idSelf)});
}

void Init()
{
    if (!Config::Get<std::string>("CONNINFO") && !Config::Get<std::string>("HOST"))
    {
        LOG_NOTICE("Neither NWNX_POSTGRESNWN_HOST nor NWNX_POSTGRESNWN_CONNINFO is set: not connecting, every call fails with 'offline'");
        return;
    }

    PostgresNWN::Settings settings;
    settings.params = PgConnect::BuildParams([](const std::string& key) { return Config::Get<std::string>(key); });
    settings.schema = Config::Get<std::string>("SCHEMA", "api");
    settings.timeoutMs = std::max(Config::Get<int>("TIMEOUT_MS", 1500), 1);
    settings.lockTimeoutMs = std::max(Config::Get<int>("LOCK_TIMEOUT_MS", 500), 1);
    settings.reconnectMaxMs = std::max(Config::Get<int>("RECONNECT_MAX_MS", 10000), 250);
    settings.deadlineSlackMs = std::max(
        Config::Get<int>("DEADLINE_SLACK_MS", PostgresNWN::DefaultDeadlineSlackMs(settings.timeoutMs)), 0);
    PostgresNWN::ApplySessionOptions(settings, Config::Get<std::string>("APPLICATION_NAME", "nwserver"));

    if (!PostgresNWN::Session::ValidName(settings.schema))
    {
        LOG_ERROR("NWNX_POSTGRESNWN_SCHEMA '%s' is not a plain lower-case name; every call fails with 'offline'",
                  settings.schema);
        return;
    }

    s_session = std::make_unique<PostgresNWN::Session>(
        std::move(settings),
        [](std::function<void()>&& work) { Tasks::QueueOnMainThread(std::move(work)); },
        [](bool online, const std::string& reason, int64_t downtimeMs) {
            // A reconnect is handed over between scripts, so RESTORED fires as IsOnline() turns TRUE. A loss is found
            // inside Call(): LOST waits until the calling script is done, so its handlers don't run nested in it.
            if (online)
                Signal("NWNX_ON_POSTGRESNWN_CONNECTION_RESTORED", "DOWNTIME_MS", std::to_string(downtimeMs));
            else
                Tasks::QueueOnMainThread([reason = String::FromUTF8(reason)]() {
                    Signal("NWNX_ON_POSTGRESNWN_CONNECTION_LOST", "REASON", reason);
                });
        },
        [](int level, const std::string& message) {
            switch (level)
            {
                case 0: LOG_ERROR("%s", message); break;
                case 1: LOG_WARNING("%s", message); break;
                default: LOG_NOTICE("%s", message); break;
            }
        });
    s_session->Start();
}

const auto s_init = (Init(), 0);

auto s_signals = MessageBus::Subscribe("NWNX_CORE_SIGNAL",
    [](const std::vector<std::string>& message)
    {
        if (message[0] == "ON_MODULE_LOAD_FINISH")
        {
            // Queued: runs once the load, OnModuleLoad included, is done and handlers are subscribed.
            Tasks::QueueOnMainThread([]() {
                s_moduleLoaded = true;
                if (auto pending = std::move(s_pending))
                {
                    s_pending.reset();
                    Signal(pending->event, pending->key, pending->value);
                }
            });
        }
        else if (message[0] == "ON_DESTROY_SERVER" && s_session)
        {
            s_session->Stop();
            s_session.reset();
        }
    });

JsonEngineStructure Failure(const std::string& utf8Error)
{
    return JsonEngineStructure(json(), CExoString(String::FromUTF8(utf8Error).c_str()));
}

}

NWNX_EXPORT ArgumentStack Call(ArgumentStack&& args)
{
    const auto function = args.extract<std::string>();
    const auto argsJson = args.extract<JsonEngineStructure>();

    if (!s_session)
        return Failure("offline");

    // NWScript json already holds UTF-8, so it goes to Postgres as it is. A string that isn't valid UTF-8 can't be.
    std::string text;
    try
    {
        text = argsJson.m_shared->m_json.dump();
    }
    catch (const json::exception& e)
    {
        s_session->RecordRefused(function);
        return Failure(std::string("bad argument: ") + e.what());
    }
    auto result = s_session->Call(function, text);

    if (result.outcome != PostgresNWN::Outcome::Ok)
    {
        LOG_DEBUG("%s failed after %lld us: %s", function, (long long)result.micros, result.error);
        return Failure(result.error);
    }
    if (result.json.empty())
        return JsonEngineStructure(json(), CExoString(""));

    auto parsed = json::parse(result.json, nullptr, false);
    if (parsed.is_discarded())
    {
        s_session->RecordBadResult(function);
        return Failure("bad result: not json");
    }
    return JsonEngineStructure(std::move(parsed), CExoString(""));
}

NWNX_EXPORT ArgumentStack IsOnline(ArgumentStack&&)
{
    return s_session && s_session->IsOnline() ? 1 : 0;
}

NWNX_EXPORT ArgumentStack GetStats(ArgumentStack&&)
{
    json out = json::object();
    if (s_session)
    {
        for (const auto& [name, st] : s_session->Stats())
        {
            out[name] = { {"calls", st.calls}, {"errors", st.errors},
                          {"total_ms", st.totalMicros / 1000.0}, {"max_ms", st.maxMicros / 1000.0} };
        }
    }
    return JsonEngineStructure(std::move(out), CExoString(""));
}
