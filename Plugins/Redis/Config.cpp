#include "Redis.hpp"
#include "Internal.hpp"

#include <algorithm>
#include <future>
#include <thread>

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>

namespace Redis
{

using namespace NWNXLib;
using namespace NWNXLib::Services;
using namespace std::chrono_literals;

static constexpr auto CONNECT_RETRY_MAX = 8s;

// getaddrinfo can't be cancelled, so it runs on a helper thread that is abandoned on timeout.
static std::string ResolveIPv4(const std::string& host, std::chrono::milliseconds timeout)
{
    in_addr addr;
    if (inet_pton(AF_INET, host.c_str(), &addr) == 1)
        return host;

    auto promise = std::make_shared<std::promise<std::string>>();
    auto future = promise->get_future();
    std::thread([promise, host] {
        addrinfo hints{};
        hints.ai_family = AF_INET; // tacopie only connects over IPv4
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        const int rc = getaddrinfo(host.c_str(), nullptr, &hints, &result);
        if (rc != 0 || !result)
        {
            promise->set_exception(std::make_exception_ptr(
                std::runtime_error(std::string("cannot resolve host: ") + gai_strerror(rc))));
            return;
        }
        char buf[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(result->ai_addr)->sin_addr, buf, sizeof(buf));
        freeaddrinfo(result);
        promise->set_value(buf);
    }).detach();

    if (future.wait_for(timeout) != std::future_status::ready)
        throw std::runtime_error("resolving host timed out");
    return future.get();
}

std::unique_ptr<cpp_redis::redis_client> Redis::PoolMakeFunc()
{
    std::string host;
    int port;
    std::chrono::milliseconds connectTimeout;
    {
        std::lock_guard<std::mutex> lock(m_internal->m_config_mtx);

        ASSERT(!m_internal->m_config.m_host.empty());
        ASSERT(m_internal->m_config.m_port >= 0);

        host = m_internal->m_config.m_host;
        port = m_internal->m_config.m_port;
        connectTimeout = std::chrono::milliseconds(std::max(1, m_internal->m_config.m_connect_timeout_ms));
    }

    // Called under the pool lock, so the failure state needs no lock of its own.
    if (!m_internal->m_last_connect_error.empty() &&
        std::chrono::steady_clock::now() < m_internal->m_next_connect_attempt)
    {
        throw cpp_redis::redis_error(m_internal->m_last_connect_error);
    }

    try
    {
        // Port 0 means host is a unix socket path.
        const auto addr = port == 0 ? host : ResolveIPv4(host, connectTimeout);
        auto p = std::make_unique<cpp_redis::redis_client>();
        p->connect(addr, static_cast<size_t>(port), nullptr, static_cast<uint32_t>(connectTimeout.count()));

        if (!m_internal->m_last_connect_error.empty())
            LOG_INFO("Pool: connection to %s:%d restored", host, port);
        m_internal->m_last_connect_error.clear();
        m_internal->m_connect_retry_delay = 0s;
        return p;
    }
    catch (const std::exception& e)
    {
        // Back off from the end of the attempt: an unreachable server costs a connect timeout per try on the main thread.
        auto& delay = m_internal->m_connect_retry_delay;
        delay = std::min<std::chrono::seconds>(delay == 0s ? 1s : delay * 2, CONNECT_RETRY_MAX);
        m_internal->m_next_connect_attempt = std::chrono::steady_clock::now() + delay;
        m_internal->m_last_connect_error = std::string("redis unavailable: ") + e.what();
        LOG_ERROR("Pool: could not open a connection to %s:%d: %s", host, port, e.what());
        throw cpp_redis::redis_error(m_internal->m_last_connect_error);
    }
}

void Redis::Reconfigure()
{
    using namespace std::placeholders;

    {
        std::lock_guard<std::mutex> lock(m_internal->m_config_mtx);

        // Redis server.
        m_internal->m_config.m_host = *Config::Get<std::string>("HOST");
        m_internal->m_config.m_port = Config::Get<int>("PORT", 6379);

        // Pubsub.
        m_internal->m_config.m_pubsub_script = Config::Get<std::string>("PUBSUB_SCRIPT", "on_pubsub");
        m_internal->m_config.m_pubsub_channels = String::Split(
            Config::Get<std::string>("PUBSUB_CHANNELS", ""), ',');
        m_internal->m_config.m_pubsub_queue_max = Config::Get<int>("PUBSUB_QUEUE_MAX", 1000);

        // Timeouts.
        m_internal->m_config.m_command_timeout_ms = Config::Get<int>("COMMAND_TIMEOUT_MS", 2000);
        m_internal->m_config.m_connect_timeout_ms = Config::Get<int>("CONNECT_TIMEOUT_MS", 1000);
        m_internal->m_config.m_failfast_ms = Config::Get<int>("FAILFAST_MS", 3000);

        LOG_INFO("Reconfiguring for redis at %s:%d",
                                   m_internal->m_config.m_host,
                                   m_internal->m_config.m_port);

        LOG_INFO("PubSub: Using NWScript: %s", m_internal->m_config.m_pubsub_script);

        try
        {
            m_internal->m_connection_pubsub.disconnect();
        }
        catch (cpp_redis::redis_error& e)
        {
            LOG_NOTICE("Error while reconfiguring pubsub client: %s", e.what());
        }

        const auto port = m_internal->m_config.m_port;
        const auto connectTimeout = std::chrono::milliseconds(std::max(1, m_internal->m_config.m_connect_timeout_ms));
        // Port 0 means host is a unix socket path.
        const auto addr = port == 0 ? m_internal->m_config.m_host : ResolveIPv4(m_internal->m_config.m_host, connectTimeout);
        m_internal->m_connection_pubsub.connect(addr, static_cast<size_t>(port), nullptr,
                                                static_cast<uint32_t>(connectTimeout.count()));

        auto bound = std::bind(&Redis::OnPubsub, this, _1, _2);
        for (auto& ch : m_internal->m_config.m_pubsub_channels)
        {
            LOG_INFO("PubSub: Subscribing to %s", ch);
            m_internal->m_connection_pubsub.psubscribe(ch, bound);
        }
        m_internal->m_connection_pubsub.commit();

        LOG_INFO("%s", "Connected!");
    }

    m_internal->m_redis_pool.Clean();
}

}
