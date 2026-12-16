#include "nwnx.hpp"

#include "Api.hpp"

#include "API/CNWSModule.hpp"
#include "API/JsonEngineStructure.hpp"
#include "API/CVirtualMachine.hpp"

#include <deque>
#include <map>
#include <unordered_map>
#include <memory>
#include <optional>

using namespace NWNXLib;
using namespace NWNXLib::API;

namespace Core { extern bool g_CoreShuttingDown; }

namespace {

std::unique_ptr<PostgresNWN::Session> s_session;
std::unique_ptr<PostgresNWN::AsyncRunner> s_async;

// Events before the module has loaded have no handlers yet: the latest is kept and signalled once it has.
struct PendingEvent { std::string event, key, value; };
bool s_moduleLoaded = false;
std::optional<PendingEvent> s_pending;
// Notifications and async results before then are kept in order, all of them, and delivered after it.
std::deque<std::function<void()>> s_held;

// The async result being delivered, for GetAsyncResult().
struct AsyncResult { uint64_t id = 0; std::string function; json value; std::string error; };
std::optional<AsyncResult> s_current;
std::map<std::string, PostgresNWN::FunctionStats> s_asyncStats;
std::unordered_map<uint64_t, std::string> s_asyncScripts; // id -> callback script, for calls not yet delivered

void WhenLoaded(std::function<void()>&& work)
{
    if (s_moduleLoaded && Utils::GetModule())
        work();
    else
        s_held.push_back(std::move(work));
}

void SignalNow(const std::string& event, const std::vector<std::pair<std::string, std::string>>& data)
{
    for (const auto& [key, value] : data)
        MessageBus::Broadcast("NWNX_EVENT_PUSH_EVENT_DATA", {key, value});
    MessageBus::Broadcast("NWNX_EVENT_SIGNAL_EVENT", {event, Utils::ObjectIDToString(Utils::GetModule()->m_idSelf)});
}

void DeliverAsync(uint64_t id, const std::string& function, const std::string& script, PostgresNWN::CallResult&& result)
{
    auto& st = s_asyncStats[function];
    st.calls++;
    st.totalMicros += result.micros;
    st.maxMicros = std::max<uint64_t>(st.maxMicros, result.micros);
    auto parsed = PostgresNWN::ParseResult(nullptr, function, std::move(result));
    if (!parsed.error.empty())
        st.errors++;

    s_current = AsyncResult{ id, function, std::move(parsed.value), std::move(parsed.error) };
    SignalNow("NWNX_ON_POSTGRESNWN_ASYNC_RESULT",
              { {"ID", std::to_string(id)}, {"FUNCTION", function}, {"ERROR", String::FromUTF8(s_current->error)} });
    if (!script.empty())
    {
        CExoString name(script.c_str());
        Globals::VirtualMachine()->RunScript(&name, Utils::GetModule()->m_idSelf, true);
    }
    s_current.reset();
}

// Once a frame: what the sync connection received since. Costs a non-blocking read only while a channel is listened to.
void PollNotifications()
{
    if (Core::g_CoreShuttingDown || !s_session)
        return;
    std::vector<PostgresNWN::Notification> notes;
    s_session->Poll(notes);
    for (auto& n : notes)
    {
        WhenLoaded([n = std::move(n)]() {
            SignalNow("NWNX_ON_POSTGRESNWN_NOTIFY",
                      { {"CHANNEL", n.channel}, {"PAYLOAD", String::FromUTF8(n.payload)}, {"PID", std::to_string(n.pid)} });
        });
    }
    Tasks::QueueOnMainThread(PollNotifications);
}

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
    std::string why;
    s_session = PostgresNWN::StartSession(
        [](const std::string& key) { return Config::Get<std::string>(key); },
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
        },
        why);
    if (!s_session)
    {
        LOG_NOTICE("Not connecting: %s; every call fails with 'offline'", why);
        return;
    }
    Tasks::QueueOnMainThread(PollNotifications);

    s_async = PostgresNWN::StartAsync(
        [](const std::string& key) { return Config::Get<std::string>(key); },
        [](int level, const std::string& message) {
            Tasks::QueueOnMainThread([level, message]() {
                if (level == 0) LOG_ERROR("async: %s", message);
                else if (level == 1) LOG_WARNING("async: %s", message);
                else LOG_NOTICE("async: %s", message);
            });
        },
        [](uint64_t id, const std::string& function, PostgresNWN::CallResult&& result) {
            Tasks::QueueOnMainThread([id, function, result = std::move(result)]() mutable {
                if (Core::g_CoreShuttingDown)
                    return;
                WhenLoaded([id, function, result = std::move(result)]() mutable {
                    std::string script;
                    if (auto it = s_asyncScripts.find(id); it != s_asyncScripts.end())
                    {
                        script = std::move(it->second);
                        s_asyncScripts.erase(it);
                    }
                    DeliverAsync(id, function, script, std::move(result));
                });
            });
        },
        why);
    if (!s_async)
        LOG_NOTICE("No async connection: %s; CallAsync fails with 'offline'", why);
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
                auto held = std::move(s_held);
                s_held.clear();
                for (auto& work : held)
                    work();
            });
        }
        else if (message[0] == "ON_DESTROY_SERVER")
        {
            if (s_async)
            {
                if (s_async->Stop())
                    s_async.reset();
                else
                    (void)s_async.release(); // a call still runs on it; it ends with the process
            }
            if (s_session)
            {
                s_session->Stop();
                s_session.reset();
            }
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

    auto result = PostgresNWN::CallJson(s_session.get(), function, argsJson.m_shared->m_json);
    if (!result.error.empty())
    {
        LOG_DEBUG("%s failed: %s", function, result.error);
        return Failure(result.error);
    }
    return JsonEngineStructure(std::move(result.value), CExoString(""));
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
    for (const auto& [name, st] : s_asyncStats)
    {
        out[name + " (async)"] = { {"calls", st.calls}, {"errors", st.errors},
                                   {"total_ms", st.totalMicros / 1000.0}, {"max_ms", st.maxMicros / 1000.0} };
    }
    return JsonEngineStructure(std::move(out), CExoString(""));
}

NWNX_EXPORT ArgumentStack CallAsync(ArgumentStack&& args)
{
    const auto function = args.extract<std::string>();
    const auto argsJson = args.extract<JsonEngineStructure>();
    const auto script = args.extract<std::string>();

    std::string error;
    auto text = PostgresNWN::DumpArgs(argsJson.m_shared->m_json, error);
    uint64_t id = 0;
    if (error.empty())
    {
        if (!s_async)
            error = "offline";
        else
            id = s_async->Submit(function, std::move(text), error);
    }
    if (id && !script.empty())
        s_asyncScripts[id] = script;
    if (!id)
    {
        auto& st = s_asyncStats[PostgresNWN::Session::ValidName(function) ? function : std::string("(bad name)")];
        st.calls++;
        st.errors++;
        LOG_DEBUG("%s (async) refused: %s", function, error);
        return Failure(error);
    }
    return JsonEngineStructure(json(id), CExoString(""));
}

NWNX_EXPORT ArgumentStack GetAsyncResult(ArgumentStack&&)
{
    if (!s_current)
        return Failure("no async result is being delivered");
    if (!s_current->error.empty())
        return Failure(s_current->error);
    return JsonEngineStructure(s_current->value, CExoString(""));
}

NWNX_EXPORT ArgumentStack GetAsyncId(ArgumentStack&&)
{
    return s_current ? static_cast<int32_t>(s_current->id) : 0;
}

NWNX_EXPORT ArgumentStack IsAsyncOnline(ArgumentStack&&)
{
    return s_async && s_async->IsOnline() ? 1 : 0;
}

NWNX_EXPORT ArgumentStack Listen(ArgumentStack&& args)
{
    const auto channel = args.extract<std::string>();
    return String::FromUTF8(s_session ? s_session->Listen(channel) : "offline");
}

NWNX_EXPORT ArgumentStack Unlisten(ArgumentStack&& args)
{
    const auto channel = args.extract<std::string>();
    return String::FromUTF8(s_session ? s_session->Unlisten(channel) : "");
}

// LoadObject's error, kept here so the script side leaves nothing on the module.
static std::string s_loadError;

NWNX_EXPORT ArgumentStack SetLoadError(ArgumentStack&& args)
{
    s_loadError = args.extract<std::string>();
    return {};
}

NWNX_EXPORT ArgumentStack GetLoadError(ArgumentStack&&)
{
    return s_loadError;
}
