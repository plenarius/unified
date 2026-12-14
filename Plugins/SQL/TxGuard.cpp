#include "TxGuard.hpp"

#include <array>
#include <cctype>
#include <string>

namespace SQL {

namespace {

// The first few keywords, upper-cased, comments and whitespace skipped.
std::array<std::string, 3> LeadingWords(std::string_view q)
{
    std::array<std::string, 3> words;
    size_t i = 0, n = 0;
    while (i < q.size() && n < words.size())
    {
        const char c = q[i];
        if (std::isspace(static_cast<unsigned char>(c)) || c == ';' || c == '(')
            ++i;
        else if (q.compare(i, 2, "--") == 0 || c == '#')
            i = std::min(q.find('\n', i), q.size());
        else if (q.compare(i, 2, "/*") == 0)
        {
            const size_t end = q.find("*/", i + 2);
            i = end == std::string_view::npos ? q.size() : end + 2;
        }
        else if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
        {
            std::string& w = words[n++];
            while (i < q.size() && (std::isalnum(static_cast<unsigned char>(q[i])) || q[i] == '_'))
                w += static_cast<char>(std::toupper(static_cast<unsigned char>(q[i++])));
        }
        else
            break;
    }
    return words;
}

}

bool TxGuard::IsRollback(std::string_view query)
{
    const auto w = LeadingWords(query);
    // ROLLBACK [WORK|TRANSACTION] TO SAVEPOINT and ROLLBACK PREPARED don't end the transaction.
    return (w[0] == "ROLLBACK" || w[0] == "ABORT") && w[1] != "TO" && w[2] != "TO" && w[1] != "PREPARED";
}

bool TxGuard::IsCommit(std::string_view query)
{
    const auto w = LeadingWords(query);
    return (w[0] == "COMMIT" && w[1] != "PREPARED") || (w[0] == "END" && w[1].empty()) ||
           (w[0] == "END" && (w[1] == "WORK" || w[1] == "TRANSACTION"));
}

TxGuard::Verdict TxGuard::Admit(std::string_view query)
{
    if (!m_lost)
        return Verdict::Run;
    if (IsRollback(query))
    {
        m_lost = false;
        return Verdict::SkipRollback;
    }
    if (IsCommit(query))
    {
        m_lost = false;
        return Verdict::RefuseCommit;
    }
    return Verdict::Refuse;
}

}
