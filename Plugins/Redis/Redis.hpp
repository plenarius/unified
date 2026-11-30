#pragma once

#include "nwnx.hpp"

#include "API/Functions.hpp"
#include "API/CVirtualMachine.hpp"
#include "API/CExoString.hpp"

#include <chrono>
#include <functional>

namespace cpp_redis
{
class redis_client;
class reply;
}

namespace Redis
{

// We hide all our crap behind this so you can use this plugin header
// without neccessarily pulling in cpp_redis.
struct Internal;

class Redis : public NWNXLib::Plugin
{
public:
    struct Configuration {
        // HOST
        std::string m_host;
        // PORT
        int m_port;
        // USERNAME (Redis 6+ ACL user; empty = default user)
        std::string m_username;
        // PASSWORD (empty = no AUTH)
        std::string m_password;

        // COMMAND_TIMEOUT_MS (default client): longest a command waits for its reply.
        int m_command_timeout_ms = 2000;
        // PUBSUB_QUEUE_MAX: pubsub messages waiting for the main thread; more are dropped.
        int m_pubsub_queue_max = 1000;
        // CONNECT_TIMEOUT_MS and FAILFAST_MS below apply to both clients.

        // CLIENT: false = cpp_redis (default), true = redis-plus-plus.
        // The settings below apply to the redis-plus-plus client only.
        bool m_modern_client = false;
        // DATABASE
        int m_database = 0;
        // RESP (2 or 3)
        int m_resp = 2;
        // TLS, TLS_CACERT, TLS_CACERTDIR, TLS_CERT, TLS_KEY, TLS_SNI, TLS_VERIFY
        bool m_tls = false;
        std::string m_tls_cacert;
        std::string m_tls_cacertdir;
        std::string m_tls_cert;
        std::string m_tls_key;
        std::string m_tls_sni;
        bool m_tls_verify = true;
        // POOL_SIZE
        int m_pool_size = 4;
        // CONNECT_TIMEOUT_MS, SOCKET_TIMEOUT_MS, FAILFAST_MS, POOL_WAIT_TIMEOUT_MS
        int m_connect_timeout_ms = 1000;
        int m_socket_timeout_ms = 2000;
        int m_failfast_ms = 3000;
        int m_pool_wait_timeout_ms = 1000;

        // TODO:
        // Bridge the internal message bus to redis?
        bool m_bridge_message_bus;
        // The prefix to add to all internal messages (= server prefix)
        std::string m_bridge_message_bus_prefix;

        // PUBSUB_SCRIPT
        std::string m_pubsub_script;
        // PUBSUB_CHANNELS
        std::vector<std::string> m_pubsub_channels;
    };

    Redis(NWNXLib::Services::ProxyServiceList* services);
    virtual ~Redis();

    // Retrieve a free connection to do stuff with. This could be a single
    // connection or one from a pool; no guarantees are made!
    //
    // This call is fully threadsafe.
    // Only available with the default cpp_redis client (NWNX_REDIS_CLIENT).
    template <typename Ret>
    Ret WithConnection(std::function<Ret(cpp_redis::redis_client&)>);

    // Executes a raw redis command synchronously and returns the result.
    // Will raise a redis_cpp::redis_error if things go awry.
    // This call is fully threadsafe.
    cpp_redis::reply RawSync(const std::vector<std::string>&);

    // Executes a query asychronously and calls you when the result comes in.
    // Will raise a redis_cpp::redis_error if things go awry.
    void RawAsync(const std::vector<std::string>&,
                  std::function<void(cpp_redis::reply&)>);

    // Some simple helpers below.
    // These will not require you to pull in cpp_redis.
    // HOWEVER, they are rather lacking in error-handling; for all but the
    // simplest use-cases, using cpp_redis is strongly recommended.
    // I'm not happy with these; I might change or remove them in future releases.

    // Execute a query and return the results force-cast as a string.
    // Null values are returned as empty strings.
    // Values not castable to arrays will return a empty array.
    // Broken queries will result in a std::runtime_error.
    std::string Sync(const std::vector<std::string>&);

    // Execute a query and return the results force-cast as a list.
    // Example: "LRANGE key 0 5"
    // Broken queries will result in a std::runtime_error.
    std::vector<std::string> SyncList(const std::vector<std::string>&);

private:
    Internal* m_internal;

    void Reconfigure();
    void ConfigureModernClient();
    void RegisterWithNWScript();
    void HookSCORCO();
    void OnPubsub(std::string channel, std::string message);
    void LogQuery(const std::vector<std::string>&, const cpp_redis::reply&,
                  const uint64_t ns);
    std::unique_ptr<cpp_redis::redis_client> PoolMakeFunc();
    void LogQueryOnMainThread(std::vector<std::string> v, cpp_redis::reply r, uint64_t ns);
    using AuthSender = std::function<void(std::function<void(cpp_redis::reply&)>)>;
    bool Authenticate(const char* what, const AuthSender& send, std::chrono::milliseconds timeout);
    bool ConnectPubsub();
    void PubsubSupervisor();

    static inline NWNXLib::Hooks::Hook m_ClearStackHook;
    static void CleanState(CVirtualMachineStack*);
};

}
