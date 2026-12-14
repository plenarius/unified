#pragma once

// No NWNX dependencies, so the harness in Tests/ can drive it.

#include <optional>
#include <string_view>

namespace SQL {

// A reconnect drops the server's open transaction, and the statements after it would autocommit one by one.
// This refuses them until the script ends its transaction: ROLLBACK succeeds without being sent, COMMIT fails.
class TxGuard
{
public:
    enum class Verdict { Run, SkipRollback, Refuse, RefuseCommit };

    // After every statement: whether the backend says a transaction is open (nullopt: it can't tell).
    void Observe(std::optional<bool> inTransaction) { if (inTransaction) m_inTransaction = *inTransaction; }

    // The connection was found dead. True if a transaction was open on it.
    bool ConnectionLost()
    {
        const bool lost = m_inTransaction;
        m_inTransaction = false;
        m_lost = m_lost || lost;
        return lost;
    }

    Verdict Admit(std::string_view query);

    bool Lost() const { return m_lost; }
    void Clear() { m_lost = false; }

    static bool IsRollback(std::string_view query);
    static bool IsCommit(std::string_view query);

private:
    bool m_inTransaction = false;
    bool m_lost = false;
};

}
