#include "nwnx.hpp"

#include "API/CNWSCreature.hpp"
#include "API/CNWSCombatRound.hpp"
#include "API/CNWSCombatAttackData.hpp"
#include "API/CNWSVirtualMachineCommands.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>


namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

static constexpr uint16_t SPECIAL_ATTACK_WHIRLWIND = 867;
static constexpr uint16_t SPECIAL_ATTACK_IMPROVED_WHIRLWIND = 868;
static constexpr int32_t MAX_ATTACKS = 50; // CNWSCombatRound::m_pcLastAttack
// The engine gives its one swing per target 500-2000 ms: damage lands at half of it, and a hit
// target reacts for all of it, so longer swings would stagger targets longer than the engine does.
static constexpr int32_t FIRST_SWING_MS = 500;
static constexpr int32_t LAST_SWING_MS = 2000;

struct Whirlwind
{
    CNWSCreature *pCreature;
    BOOL bImproved;
    std::vector<OBJECT_ID> targets;
    // The round's counters as the engine's own loop leaves them.
    int32_t nOffHand, nBonus, nAdditional;
};
static Whirlwind *s_pWhirlwind = nullptr;

static void SwapAttacks(CNWSCombatAttackData *a, CNWSCombatAttackData *b)
{
    if (a == b)
        return;
    alignas(CNWSCombatAttackData) uint8_t tmp[sizeof(CNWSCombatAttackData)];
    std::memcpy(tmp, (void*)a, sizeof(tmp));
    std::memcpy((void*)a, (void*)b, sizeof(tmp));
    std::memcpy((void*)b, tmp, sizeof(tmp));
}

template <typename T>
static void SwapLists(CExoArrayList<T> &a, CExoArrayList<T> &b)
{
    std::swap(a.element, b.element);
    std::swap(a.num, b.num);
    std::swap(a.array_size, b.array_size);
}

// Each target gets the attacker's own round: the attacks are resolved one target at a time in
// attack slots 0..n-1 with the round's counters as in a normal round, so main hand, extra, haste
// and off-hand attacks keep the engine's weapons and attack bonus progression.
static void ResolveFullRounds(Whirlwind &ww)
{
    auto *pCreature = ww.pCreature;
    auto *pRound = pCreature->m_pcCombatRound;
    const int32_t nTargets = (int32_t)ww.targets.size();

    ww.nOffHand = pRound->m_nOffHandAttacks;
    ww.nBonus = pRound->m_nBonusEffectAttacks;
    ww.nAdditional = pRound->m_nAdditionalAttacks;

    // Queued special attacks (knockdown...) stay queued for the next round; the whirlwind's own
    // ones, which the engine would have used up, are dropped.
    CExoArrayList<uint16_t> lstSpecials, lstSpecialIDs;
    SwapLists(lstSpecials, pRound->m_nSpecialAttacks);
    SwapLists(lstSpecialIDs, pRound->m_nSpecialAttackIDs);

    pRound->m_nAdditionalAttacks = 0;
    pRound->InitializeNumberOfAttacks();
    const int32_t nOnHand = pRound->m_nOnHandAttacks;
    const int32_t nAdditional = pRound->m_nAdditionalAttacks;
    const int32_t nOffHandRound = pRound->m_nOffHandAttacks;
    const int32_t nPerTarget = std::clamp<int32_t>(pRound->GetTotalAttacks(), 1, MAX_ATTACKS);
    const int32_t nStoredTargets = std::min(nTargets, MAX_ATTACKS / nPerTarget);
    const int32_t nWindow = std::max(1, (LAST_SWING_MS - FIRST_SWING_MS) / nPerTarget);

    // Last target first: target 0 is kept in slots 0..n-1, which the others use to resolve in.
    for (int32_t k = nTargets - 1; k >= 0; k--)
    {
        pRound->m_nOffHandAttacksTaken = 0;
        pRound->m_nExtraAttacksTaken = 0;
        for (int32_t j = 0; j < nPerTarget; j++)
        {
            // An attack or special that one attack adds is not part of this round.
            pRound->m_nOnHandAttacks = nOnHand;
            pRound->m_nAdditionalAttacks = nAdditional;
            pRound->m_nOffHandAttacks = nOffHandRound;
            pRound->m_nSpecialAttacks.num = 0;
            pRound->m_nSpecialAttackIDs.num = 0;

            pRound->SetCurrentAttack((uint8_t)j);
            const int32_t nSwing = FIRST_SWING_MS + j * nWindow + std::rand() % nWindow;
            pCreature->ResolveAttack(ww.targets[k], 1, nSwing);

            auto *pAttack = pRound->GetAttack(j);
            if (k == 0)
                continue;
            if (k < nStoredTargets)
                SwapAttacks(pAttack, pRound->GetAttack(k * nPerTarget + j));
            else
                pAttack->ClearAttackData();
        }
    }

    // The whirlwind message to the clients lists the stored attacks.
    const int32_t nStored = nStoredTargets * nPerTarget;
    const uint16_t nType = ww.bImproved ? SPECIAL_ATTACK_IMPROVED_WHIRLWIND : SPECIAL_ATTACK_WHIRLWIND;
    for (int32_t i = 0; i < nStored; i++)
        pRound->GetAttack(i)->m_nAttackType = nType;

    SwapLists(lstSpecials, pRound->m_nSpecialAttacks);
    SwapLists(lstSpecialIDs, pRound->m_nSpecialAttackIDs);
    for (int32_t i = 0; i < nTargets && pRound->m_nSpecialAttacks.num > 0; i++)
    {
        auto nSpecial = pRound->m_nSpecialAttacks[0];
        if (nSpecial != SPECIAL_ATTACK_WHIRLWIND && nSpecial != SPECIAL_ATTACK_IMPROVED_WHIRLWIND)
            break;
        pRound->RemoveSpecialAttack(0);
    }

    pRound->m_nOnHandAttacks = 0;
    pRound->m_nOffHandAttacks = 0;
    pRound->m_nBonusEffectAttacks = 0;
    pRound->m_nAdditionalAttacks = nStored;
    pRound->m_nOffHandAttacksTaken = 0;
    pRound->m_nExtraAttacksTaken = 0;
    // The engine's loop leaves the last target as the one to go on attacking.
    pCreature->m_oidAttackTarget = ww.targets.back();
    // The whirlwind drops a cleave still pending from a kill before it, so drop its target too: the engine would open
    // the next round on it, even if dead. Without it the engine replaces a dead target itself.
    pRound->m_oidNewAttackTarget = Constants::OBJECT_INVALID;
}

void WhirlwindFullRound() __attribute__((constructor));
void WhirlwindFullRound()
{
    if (!Config::Get<bool>("WHIRLWIND_FULL_ROUND", false))
        return;

    LOG_INFO("Whirlwind Attack gives every target the attacker's full round of attacks.");

    static Hooks::Hook s_ExecuteCommandDoWhirlwindAttackHook = Hooks::HookFunction(
            &CNWSVirtualMachineCommands::ExecuteCommandDoWhirlwindAttack,
            +[](CNWSVirtualMachineCommands *thisPtr, int32_t nCommandId, int32_t nParameters) -> int32_t
            {
                auto *pPrevious = s_pWhirlwind;
                Whirlwind ww{Utils::AsNWSCreature(Utils::GetGameObject(thisPtr->m_oidObjectRunScript)), false, {}, 0, 0, 0};
                s_pWhirlwind = ww.pCreature ? &ww : nullptr;
                auto retVal = s_ExecuteCommandDoWhirlwindAttackHook->CallOriginal<int32_t>(thisPtr, nCommandId, nParameters);
                s_pWhirlwind = pPrevious;
                return retVal;
            }, Hooks::Order::Late);

    static Hooks::Hook s_AddWhirlwindAttackHook = Hooks::HookFunction(&CNWSCombatRound::AddWhirlwindAttack,
            +[](CNWSCombatRound *thisPtr, OBJECT_ID oidTarget, BOOL bImproved) -> void
            {
                if (s_pWhirlwind && thisPtr->m_pBaseCreature == s_pWhirlwind->pCreature)
                {
                    s_pWhirlwind->bImproved = bImproved;
                    s_pWhirlwind->targets.push_back(oidTarget);
                }
                s_AddWhirlwindAttackHook->CallOriginal<void>(thisPtr, oidTarget, bImproved);
            }, Hooks::Order::Late);

    // The engine resolves its one attack per target right after adding it: ResolveFullRounds does it instead.
    static Hooks::Hook s_ExternalResolveAttackHook = Hooks::HookFunction(&CNWSCreature::ExternalResolveAttack,
            +[](CNWSCreature *thisPtr, OBJECT_ID oidTarget, int32_t nAttackTime) -> void
            {
                if (s_pWhirlwind && thisPtr == s_pWhirlwind->pCreature)
                    return;
                s_ExternalResolveAttackHook->CallOriginal<void>(thisPtr, oidTarget, nAttackTime);
            }, Hooks::Order::Late);

    // The engine's whirlwind attacks never sneak or death attack: it checks the attack type, which
    // these rounds only get once resolved, so their sneak and death attacks are stopped here instead.
    static Hooks::Hook s_ResolveSneakAttackHook = Hooks::HookFunction(&CNWSCreature::ResolveSneakAttack,
            +[](CNWSCreature *thisPtr, CNWSCreature *pTarget) -> void
            {
                if (s_pWhirlwind && thisPtr == s_pWhirlwind->pCreature)
                    return;
                s_ResolveSneakAttackHook->CallOriginal<void>(thisPtr, pTarget);
            }, Hooks::Order::Late);

    static Hooks::Hook s_ResolveDeathAttackHook = Hooks::HookFunction(&CNWSCreature::ResolveDeathAttack,
            +[](CNWSCreature *thisPtr, CNWSCreature *pTarget) -> void
            {
                if (s_pWhirlwind && thisPtr == s_pWhirlwind->pCreature)
                    return;
                s_ResolveDeathAttackHook->CallOriginal<void>(thisPtr, pTarget);
            }, Hooks::Order::Late);

    // Nor do they cleave or circle kick: the engine checks the type here too. A cleave names an enemy, often one this
    // whirlwind is killing, as the next round's target, and leaves the whirlwind's specials queued for that round.
    static Hooks::Hook s_ResolvePostMeleeDamageHook = Hooks::HookFunction(&CNWSCreature::ResolvePostMeleeDamage,
            +[](CNWSCreature *thisPtr, CNWSObject *pTarget) -> void
            {
                if (!s_pWhirlwind || thisPtr != s_pWhirlwind->pCreature)
                    return s_ResolvePostMeleeDamageHook->CallOriginal<void>(thisPtr, pTarget);

                auto *pAttack = thisPtr->m_pcCombatRound->GetAttack(thisPtr->m_pcCombatRound->m_nCurrentAttack);
                const auto nType = pAttack->m_nAttackType;
                pAttack->m_nAttackType = s_pWhirlwind->bImproved ? SPECIAL_ATTACK_IMPROVED_WHIRLWIND : SPECIAL_ATTACK_WHIRLWIND;
                s_ResolvePostMeleeDamageHook->CallOriginal<void>(thisPtr, pTarget);
                pAttack->m_nAttackType = nType;
            }, Hooks::Order::Late);

    // Sent once the targets are found, before the round is paused for the 3.1 s animation.
    static Hooks::Hook s_BroadcastWhirlwindAttackHook = Hooks::HookFunction(&CNWSCreature::BroadcastWhirlwindAttack,
            +[](CNWSCreature *thisPtr, BOOL bAttackMessage) -> void
            {
                auto *pWhirlwind = s_pWhirlwind;
                if (!bAttackMessage || !pWhirlwind || thisPtr != pWhirlwind->pCreature || pWhirlwind->targets.empty())
                    return s_BroadcastWhirlwindAttackHook->CallOriginal<void>(thisPtr, bAttackMessage);

                const auto nTargets = (int32_t)pWhirlwind->targets.size();
                ResolveFullRounds(*pWhirlwind);
                s_BroadcastWhirlwindAttackHook->CallOriginal<void>(thisPtr, bAttackMessage);

                // The rest of the whirlwind expects the round as the engine's loop leaves it.
                auto *pRound = thisPtr->m_pcCombatRound;
                pRound->m_nOffHandAttacks = pWhirlwind->nOffHand;
                pRound->m_nBonusEffectAttacks = pWhirlwind->nBonus;
                pRound->m_nAdditionalAttacks = pWhirlwind->nAdditional;
                pRound->m_nCurrentAttack = (uint8_t)std::min(nTargets, MAX_ATTACKS - 1);
                pWhirlwind->targets.clear();
            }, Hooks::Order::Late);
}

}
