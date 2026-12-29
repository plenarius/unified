// Class spells by rule: characters with levels in one class get a spell on another of their classes' lists at a
// spell level of its own (Undead Slayer: Searing Light and Sunbeam for the cleric or paladin levels).
//
// On the server such a spell is prepared as a domain spell of that level, which the engine already saves, readies,
// casts and works the save DC out for; these hooks make it accept them. The client lists class spells from its own
// 2das, so GetClassSpellCells says which cells one player's client needs changed (sent by ResPush's PatchRules):
// - a class with domains: the spell goes in a domain of the character's that has none at that level, so the class's
//   own spell stays too, as for a real domain;
// - no such domain, or a class without domains: the class's column in spells.2da.

#include "nwnx.hpp"

#include "API/CNWClass.hpp"
#include "API/CNWDomain.hpp"
#include "API/CNWLevelStats.hpp"
#include "API/CNWRules.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CNWSCreatureStats.hpp"
#include "API/CNWSCreatureStats_ClassInfo.hpp"
#include "API/CNWSMessage.hpp"
#include "API/CNWSPlayer.hpp"
#include "API/CNWSPlayerLastUpdateObject.hpp"
#include "API/CNWSStats_Spell.hpp"
#include "API/CNWSpell.hpp"
#include "API/CNWSpellArray.hpp"
#include "API/CTwoDimArrays.hpp"
#include "API/C2DA.hpp"

#include "External/json/json.hpp"

#include <vector>

using namespace NWNXLib;
using namespace NWNXLib::API;

namespace {

struct Rule
{
    uint8_t nNeedsClass, nClass, nLevel;
    uint32_t nSpell;
};
std::vector<Rule> s_rules;

constexpr uint8_t NO_LEVEL = 0xFF;
constexpr uint32_t NO_SPELL = 0xFFFFFFFF;

enum class Place { Native, Domain, Column };

const Rule* Find(CNWSCreatureStats* pStats, uint8_t nMultiClass, uint32_t nSpell)
{
    if (s_rules.empty() || !pStats || nMultiClass >= pStats->m_nNumMultiClasses)
        return nullptr;
    const auto nClass = pStats->m_ClassInfo[nMultiClass].m_nClass;
    for (const auto& rule : s_rules)
    {
        if (rule.nSpell != nSpell || rule.nClass != nClass)
            continue;
        for (int i = 0; i < pStats->m_nNumMultiClasses; i++)
            if (pStats->m_ClassInfo[i].m_nClass == rule.nNeedsClass && pStats->m_ClassInfo[i].m_nLevel)
                return &rule;
    }
    return nullptr;
}

bool HasDomains(uint8_t nClass)
{
    return Globals::Rules()->m_lstClasses[nClass].m_bHasDomains;
}

// Where the player's client lists the rule's spell; nDomain: the domains.2da row, for Place::Domain.
Place Where(const CNWSCreatureStats_ClassInfo& info, const Rule& rule, uint8_t* nDomain = nullptr)
{
    auto* pSpell = Globals::Rules()->m_pSpellArray->GetSpell(rule.nSpell);
    if (pSpell && pSpell->GetSpellLevel(info.m_nClass) == rule.nLevel)
        return Place::Native;
    if (!HasDomains(info.m_nClass))
        return Place::Column;
    int nFree = -1;
    for (const auto n : info.m_nDomain)
    {
        auto* pDomain = Globals::Rules()->GetDomain(n);
        if (!pDomain || !pDomain->m_bValidDomain)
            continue;
        if (pDomain->m_lstSpells[rule.nLevel] == rule.nSpell)
            return Place::Native;
        if (nFree < 0 && pDomain->m_lstSpells[rule.nLevel] == NO_SPELL)
            nFree = n;
    }
    if (nFree < 0)
        return Place::Column;
    if (nDomain)
        *nDomain = (uint8_t)nFree;
    return Place::Domain;
}

// The rule the spell is listed by in its class's column on the client, which names it with no domain level.
const Rule* InColumn(CNWSCreatureStats* pStats, uint8_t nMultiClass, uint32_t nSpell)
{
    auto* pRule = Find(pStats, nMultiClass, nSpell);
    return pRule && Where(pStats->m_ClassInfo[nMultiClass], *pRule) == Place::Column ? pRule : nullptr;
}

Hooks::Hook s_confirm, s_setSlot, s_usesLeft, s_cast, s_readyCount, s_isDomain, s_compute, s_store, s_levelUp, s_levelDown;
bool s_forClient = false;

int32_t ConfirmDomainSpell(CNWSCreatureStats* pThis, uint8_t nMultiClass, uint8_t nLevel, uint32_t nSpell)
{
    if (auto* pRule = Find(pThis, nMultiClass, nSpell); pRule && pRule->nLevel == nLevel)
        return true;
    return s_confirm->CallOriginal<int32_t>(pThis, nMultiClass, nLevel, nSpell);
}

int32_t SetMemorizedSpellSlot(CNWSCreatureStats* pThis, uint8_t nMultiClass, uint8_t nSlot, uint32_t nSpell,
                              uint8_t nDomainLevel, uint8_t nMeta, int32_t bFromClient)
{
    auto* pRule = Find(pThis, nMultiClass, nSpell);
    auto Original = [&] {
        return s_setSlot->CallOriginal<int32_t>(pThis, nMultiClass, nSlot, nSpell, nDomainLevel, nMeta, bFromClient);
    };
    if (!pRule)
        return Original();
    auto& info = pThis->m_ClassInfo[nMultiClass];
    const auto place = Where(info, *pRule);
    if (place == Place::Native)
        return Original();
    if (!nDomainLevel && bFromClient && place == Place::Column)
        nDomainLevel = pRule->nLevel;
    if (!nDomainLevel && place == Place::Column)
        return false; // the client no longer lists it at its usual level, and couldn't cast it
    if (nDomainLevel != pRule->nLevel)
        return Original();

    // As the engine does for a domain spell, but for any class.
    auto* pSpell = Globals::Rules()->m_pSpellArray->GetSpell(nSpell);
    if (!pSpell || (nMeta && (!(pSpell->m_nAllowedMetamagic & nMeta) || !pThis->GetMetamagicPrerequisitesMet(nMeta))))
        return false;
    const uint8_t nLevel = nDomainLevel + (nMeta ? Globals::Rules()->GetMetaMagicLevelCost(nMeta) : 0);
    if (nLevel > 9 || (bFromClient && !pThis->GetSpellMinAbilityMet(nMultiClass, nLevel)))
        return false;
    info.SetMemorizedSpellSlot(nLevel, nSlot, nSpell, true, nMeta);
    return true;
}

uint8_t GetSpellUsesLeft(CNWSCreatureStats* pThis, uint32_t nSpell, uint8_t nMultiClass, uint8_t nDomainLevel,
                         uint8_t nMeta)
{
    const auto n = s_usesLeft->CallOriginal<uint8_t>(pThis, nSpell, nMultiClass, nDomainLevel, nMeta);
    if (n || nDomainLevel)
        return n;
    auto* pRule = InColumn(pThis, nMultiClass, nSpell);
    return pRule ? s_usesLeft->CallOriginal<uint8_t>(pThis, nSpell, nMultiClass, pRule->nLevel, nMeta) : n;
}

int32_t AddCastSpellActions(CNWSCreature* pThis, uint32_t nSpell, int32_t nMultiClass, int32_t nDomainLevel,
    int32_t nMeta, int32_t bSpontaneous, Vector vTarget, ObjectID oidTarget, int32_t bAreaTarget, int32_t bAddToFront,
    int32_t bFake, uint8_t nPath, int32_t bInstant, int32_t bAllowPolymorphed, int32_t nFeat, uint8_t nCasterLevel)
{
    if (!nDomainLevel && !bSpontaneous && !bFake && nMultiClass >= 0 && nMultiClass < 8)
    {
        auto* pRule = InColumn(pThis->m_pStats, nMultiClass, nSpell);
        if (pRule && s_usesLeft->CallOriginal<uint8_t>(pThis->m_pStats, nSpell, (uint8_t)nMultiClass, pRule->nLevel,
                                                       (uint8_t)nMeta))
            nDomainLevel = pRule->nLevel;
    }
    return s_cast->CallOriginal<int32_t>(pThis, nSpell, nMultiClass, nDomainLevel, nMeta, bSpontaneous, vTarget,
        oidTarget, bAreaTarget, bAddToFront, bFake, nPath, bInstant, bAllowPolymorphed, nFeat, nCasterLevel);
}

// GetHasSpell, DecrementRemainingSpellUses and the AI look the ready copies up here. The engine finds a domain spell
// only through the domains, so count these ones over all the slots.
uint8_t GetMemorizedSpellReadyCount(CNWSCreatureStats_ClassInfo* pThis, uint32_t nSpell, uint8_t* pLevel,
                                    uint8_t* pSlot, uint8_t nMeta)
{
    bool bRule = false;
    for (const auto& rule : s_rules)
        bRule |= rule.nSpell == nSpell && rule.nClass == pThis->m_nClass;
    if (bRule)
    {
        uint8_t nCount = 0, nMinLevel = NO_LEVEL, nMinSlot = NO_LEVEL;
        bool bDomain = false;
        for (uint8_t nLevel = 0; nLevel < 10; nLevel++)
        {
            const auto& slots = pThis->m_pMemorizedSpellList[nLevel];
            for (int i = 0; i < slots.num; i++)
            {
                const auto* p = slots.element[i];
                if (!p || p->m_nSpellId != nSpell || !p->m_bReadied || (nMeta != 0xFF && p->m_nMetaType != nMeta))
                    continue;
                bDomain |= p->m_bDomainSpell != 0;
                nCount++;
                if (nMinLevel == NO_LEVEL)
                {
                    nMinLevel = nLevel;
                    nMinSlot = (uint8_t)i;
                }
            }
        }
        if (bDomain)
        {
            *pLevel = nMinLevel;
            *pSlot = nMinSlot;
            return nCount;
        }
    }
    return s_readyCount->CallOriginal<uint8_t>(pThis, nSpell, pLevel, pSlot, nMeta);
}

// The client looks a domain spell up in its domains, so one it has in the class's column goes to it as a plain one.
int32_t GetIsDomainSpell(CNWSCreatureStats* pThis, uint8_t nMultiClass, uint8_t nLevel, uint8_t nSlot)
{
    const auto b = s_isDomain->CallOriginal<int32_t>(pThis, nMultiClass, nLevel, nSlot);
    if (b && s_forClient && !s_rules.empty() && nMultiClass < pThis->m_nNumMultiClasses &&
        InColumn(pThis, nMultiClass, pThis->GetMemorizedSpellInSlot(nMultiClass, nLevel, nSlot)))
        return false;
    return b;
}

// Empties the slots holding a rule's spell that the character has no more right to, or that the client can't cast now
// that the spell has moved in its class's column.
void Tidy(CNWSCreatureStats* pStats)
{
    for (uint8_t m = 0; m < pStats->m_nNumMultiClasses; m++)
    {
        auto& info = pStats->m_ClassInfo[m];
        for (const auto& rule : s_rules)
        {
            if (rule.nClass != info.m_nClass)
                continue;
            const bool bDomainOk = pStats->ConfirmDomainSpell(m, rule.nLevel, rule.nSpell);
            const bool bPlainOk = !InColumn(pStats, m, rule.nSpell);
            for (uint8_t nLevel = rule.nLevel; nLevel < 10; nLevel++)
                for (int i = 0; i < info.m_pMemorizedSpellList[nLevel].num; i++)
                {
                    const auto* p = info.m_pMemorizedSpellList[nLevel].element[i];
                    if (p && p->m_nSpellId == rule.nSpell && !(p->m_bDomainSpell ? bDomainOk : bPlainOk))
                        info.ClearMemorizedSpellSlot(nLevel, (uint8_t)i);
                }
        }
    }
}

void HookOnce()
{
    if (s_confirm)
        return;
    s_confirm = Hooks::HookFunction(&CNWSCreatureStats::ConfirmDomainSpell, &ConfirmDomainSpell, Hooks::Order::Late);
    s_setSlot = Hooks::HookFunction(&CNWSCreatureStats::SetMemorizedSpellSlot, &SetMemorizedSpellSlot,
                                    Hooks::Order::Late);
    s_usesLeft = Hooks::HookFunction(&CNWSCreatureStats::GetSpellUsesLeft, &GetSpellUsesLeft, Hooks::Order::Late);
    s_cast = Hooks::HookFunction(&CNWSCreature::AddCastSpellActions, &AddCastSpellActions, Hooks::Order::Late);
    s_readyCount = Hooks::HookFunction(
        (uint8_t(CNWSCreatureStats_ClassInfo::*)(uint32_t, uint8_t*, uint8_t*, uint8_t))
            &CNWSCreatureStats_ClassInfo::GetMemorizedSpellReadyCount, &GetMemorizedSpellReadyCount, Hooks::Order::Late);
    s_isDomain = Hooks::HookFunction(&CNWSCreatureStats::GetIsDomainSpell, &GetIsDomainSpell, Hooks::Order::Late);
    s_compute = Hooks::HookFunction(&CNWSMessage::ComputeLastUpdate_GuiMemorizedSpells,
        +[](CNWSMessage* pThis, CNWSCreature* pCreature, CNWSPlayerLastUpdateObject* pLast) -> int32_t
        {
            s_forClient = true;
            const auto r = s_compute->CallOriginal<int32_t>(pThis, pCreature, pLast);
            s_forClient = false;
            return r;
        }, Hooks::Order::Late);
    s_store = Hooks::HookFunction(&CNWSMessage::StoreValuesInLastPlayerUpdateObject,
        +[](CNWSMessage* pThis, CNWSPlayer* pPlayer, CNWSPlayerLastUpdateObject* pLast,
            CLastUpdateObject* pLastCreature, uint16_t nUpdates) -> void
        {
            s_forClient = true;
            s_store->CallOriginal<void>(pThis, pPlayer, pLast, pLastCreature, nUpdates);
            s_forClient = false;
        }, Hooks::Order::Late);
    s_levelUp = Hooks::HookFunction(&CNWSCreatureStats::LevelUp,
        +[](CNWSCreatureStats* pThis, CNWLevelStats* pLevel, uint8_t nDomain1, uint8_t nDomain2, uint8_t nSchool,
            int32_t bAddStatsToList) -> void
        {
            s_levelUp->CallOriginal<void>(pThis, pLevel, nDomain1, nDomain2, nSchool, bAddStatsToList);
            Tidy(pThis);
        }, Hooks::Order::Late);
    s_levelDown = Hooks::HookFunction(&CNWSCreatureStats::LevelDown,
        +[](CNWSCreatureStats* pThis, CNWLevelStats* pLevel) -> void
        {
            s_levelDown->CallOriginal<void>(pThis, pLevel);
            Tidy(pThis);
        }, Hooks::Order::Late);
}

}

NWNX_EXPORT ArgumentStack AddClassSpell(ArgumentStack&& args)
{
    const auto nNeedsClass = args.extract<int32_t>();
      ASSERT_OR_THROW(nNeedsClass >= 0 && nNeedsClass < 255);
    const auto nClass = args.extract<int32_t>();
      ASSERT_OR_THROW(nClass >= 0 && nClass < Globals::Rules()->m_nNumClasses);
    const auto nSpell = args.extract<int32_t>();
      ASSERT_OR_THROW(nSpell >= 0);
    const auto nLevel = args.extract<int32_t>();
      ASSERT_OR_THROW(nLevel >= 1 && nLevel <= 9);
    for (const auto& rule : s_rules)
        if (rule.nNeedsClass == nNeedsClass && rule.nClass == nClass && rule.nSpell == (uint32_t)nSpell)
            return {};
    HookOnce();
    s_rules.push_back({(uint8_t)nNeedsClass, (uint8_t)nClass, (uint8_t)nLevel, (uint32_t)nSpell});
    return {};
}

// {"spells": [[row, column, value], ...], "domains": [...]}: the cells the client of oCreature's player needs changed.
NWNX_EXPORT ArgumentStack GetClassSpellCells(ArgumentStack&& args)
{
    auto json = nlohmann::json::object();
    if (auto* pCreature = Utils::PopCreature(args))
    {
        auto* pStats = pCreature->m_pStats;
        for (uint8_t m = 0; m < pStats->m_nNumMultiClasses; m++)
        {
            const auto& info = pStats->m_ClassInfo[m];
            for (const auto& r : s_rules)
            {
                const auto* pRule = Find(pStats, m, r.nSpell);
                if (pRule != &r)
                    continue;
                uint8_t nDomain = 0;
                switch (Where(info, r, &nDomain))
                {
                    case Place::Native:
                        break;
                    case Place::Domain:
                        json["domains"].push_back({nDomain, "Level_" + std::to_string(r.nLevel),
                                                   std::to_string(r.nSpell)});
                        break;
                    case Place::Column:
                        CExoString sColumn;
                        auto* pClasses = Globals::Rules()->m_p2DArrays->GetCached2DA("classes", true);
                        if (pClasses && pClasses->Load2DArray() &&
                            pClasses->GetCExoStringEntry((int32_t)info.m_nClass, CExoString("SpellTableColumn"), &sColumn))
                            json["spells"].push_back({r.nSpell, sColumn.CStr(), std::to_string(r.nLevel)});
                        break;
                }
            }
        }
    }
    return json.dump();
}
