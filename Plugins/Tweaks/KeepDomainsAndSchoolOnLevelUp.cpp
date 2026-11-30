#include "nwnx.hpp"

#include "API/CNWSCreatureStats.hpp"
#include "API/CNWLevelStats.hpp"

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

void KeepDomainsAndSchoolOnLevelUp() __attribute__((constructor));
void KeepDomainsAndSchoolOnLevelUp()
{
    if (!Config::Get<bool>("KEEP_DOMAINS_AND_SCHOOL_ON_LEVELUP", false))
        return;

    LOG_INFO("Domains and school sent with a level-up are ignored after the first level of the class.");

    // LevelUp() writes the client's domains and school on every level of the class, unchecked.
    static Hooks::Hook s_ValidateLevelUpHook = Hooks::HookFunction(&CNWSCreatureStats::ValidateLevelUp,
        +[](CNWSCreatureStats *pThis, CNWLevelStats *pLevelStats, uint8_t nDomain1, uint8_t nDomain2, uint8_t nSchool) -> uint32_t
        {
            for (uint8_t i = 0; i < pThis->m_nNumMultiClasses; i++)
            {
                auto &classInfo = pThis->m_ClassInfo[i];
                if (classInfo.m_nClass == pLevelStats->m_nClass)
                {
                    nDomain1 = classInfo.m_nDomain[0];
                    nDomain2 = classInfo.m_nDomain[1];
                    nSchool = classInfo.m_nSchool;
                    break;
                }
            }
            return s_ValidateLevelUpHook->CallOriginal<uint32_t>(pThis, pLevelStats, nDomain1, nDomain2, nSchool);
        }, Hooks::Order::Early);
}

}
