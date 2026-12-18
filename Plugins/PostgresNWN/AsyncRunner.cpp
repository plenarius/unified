#include "AsyncRunner.hpp"

namespace PostgresNWN {

AsyncRunner::AsyncRunner(Settings settings, Session::Logger log, Done done, size_t maxQueued)
    : m_log(std::move(log)), m_done(std::move(done)), m_maxQueued(maxQueued)
{
    // The session's reconnects are handed over on this runner's thread, the one its calls run on.
    m_session = std::make_unique<Session>(std::move(settings),
        [this](std::function<void()>&& work) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_stopping)
                    return;
                m_queue.push_front(std::move(work));
            }
            m_cv.notify_all();
        },
        [this](bool online, const std::string& reason, int64_t) {
            if (!online)
                m_log(1, "Async connection lost: " + reason);
        },
        m_log);
}

AsyncRunner::~AsyncRunner()
{
    if (!Stop(60000))
        m_thread.detach(); // unreachable in practice: a call ends by its statement timeout and deadline
}

void AsyncRunner::Start()
{
    m_thread = std::thread([this] { Loop(); });
    m_session->Start();
}

bool AsyncRunner::Stop(int waitMs)
{
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_stopping = true;
        m_queue.clear();
        m_cv.notify_all();
        if (m_thread.joinable() && !m_cv.wait_for(lock, std::chrono::milliseconds(waitMs), [this] { return m_finished; }))
            return false;
    }
    if (m_thread.joinable())
        m_thread.join();
    if (m_session)
        m_session->Stop();
    return true;
}

size_t AsyncRunner::Queued()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_calls;
}

uint64_t AsyncRunner::Submit(const std::string& function, std::string argsJson, std::string& why)
{
    return Submit(Request{ function, std::move(argsJson), {}, false }, why);
}

uint64_t AsyncRunner::Submit(Request request, std::string& why)
{
    if (!Session::ValidName(request.function))
    {
        why = "bad function name";
        return 0;
    }
    if (!IsOnline())
    {
        why = "offline";
        return 0;
    }
    const uint64_t id = m_nextId++;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_calls >= m_maxQueued)
        {
            why = "queue full";
            return 0;
        }
        m_calls++;
        m_queue.push_back([this, id, request = std::move(request)]() {
            auto result = m_session->Call(request);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_calls--;
            }
            m_done(id, request.function, std::move(result));
        });
    }
    m_cv.notify_all();
    return id;
}

void AsyncRunner::Loop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;)
    {
        m_cv.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
        if (m_stopping)
        {
            m_finished = true;
            m_cv.notify_all();
            return;
        }
        auto work = std::move(m_queue.front());
        m_queue.pop_front();
        lock.unlock();
        work();
        lock.lock();
    }
}

}
