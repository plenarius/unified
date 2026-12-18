#pragma once

// Calls on a second connection and a thread of their own, so a long read never holds up the game or the sync calls,
// nor other plugins' async work. Plain libpq and std, like Session.

#include "Session.hpp"

#include <deque>

namespace PostgresNWN {

class AsyncRunner
{
public:
    // Runs on the runner's thread with each call's result; the caller hands it to the main thread.
    using Done = std::function<void(uint64_t id, const std::string& function, CallResult&& result)>;

    AsyncRunner(Settings settings, Session::Logger log, Done done, size_t maxQueued = 10000);
    ~AsyncRunner();

    void Start();
    // Drops calls not yet run (their Done never comes) and waits up to waitMs for the one running. False if it still
    // runs: the runner must then be leaked, not destroyed (the server is going down anyway).
    bool Stop(int waitMs = 2000);

    // Main thread. Queues the call and returns its id (from 1); returns 0 with why when it is refused at once:
    // "offline", "bad function name" or "queue full". Nothing waits.
    uint64_t Submit(const std::string& function, std::string argsJson, std::string& why);
    uint64_t Submit(Request request, std::string& why);
    bool IsOnline() const { return m_session && m_session->IsOnline(); }
    size_t Queued();

private:
    void Loop();

    Session::Logger m_log;
    Done m_done;
    size_t m_maxQueued;
    uint64_t m_nextId = 1;
    size_t m_calls = 0; // calls queued and not done

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<std::function<void()>> m_queue;
    bool m_stopping = false;
    bool m_finished = false;
    std::thread m_thread;
    std::unique_ptr<Session> m_session; // used on m_thread only, IsOnline() aside
};

}
