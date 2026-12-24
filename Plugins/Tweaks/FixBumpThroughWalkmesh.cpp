#include "nwnx.hpp"

#include "API/CNWSArea.hpp"
#include "API/CNWSCreature.hpp"
#include "API/CPathfindInformation.hpp"

// A walker pushes a friendly creature out of its way, but the engine doesn't test the way to where it lands for
// obstacles, so the push can carry it through a fence. This undoes a push the creature couldn't have walked.

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

static bool CanWalk(CNWSArea *pArea, CPathfindInformation *pPF, const Vector &vFrom, const Vector &vTo)
{
    // The z range and radius of the engine's own walk test (CNWSCreature::WalkUpdateLocationTestDistance).
    OBJECT_ID oidDoor = Constants::OBJECT_INVALID;
    if (!pArea->NoNonWalkPolysDetailed(vFrom.x, vFrom.y, vTo.x, vTo.y, std::min(vFrom.z, vTo.z) - 0.1f,
                                       std::max(vFrom.z, vTo.z) + 0.1f + pPF->m_fHeight, pPF->m_fPersonalSpace,
                                       Constants::OBJECT_INVALID, oidDoor, true))
        return false;

    // Back from where it lands, as ComputeSafeLocationInDirection tests: a line that starts exactly on an edge of the
    // walkmesh can fail in the open. A creature already off the walkmesh may be pushed back onto it.
    return pArea->TestLineWalkable(vTo.x, vTo.y, vFrom.x, vFrom.y) || !pArea->PositionWalkable(vFrom);
}

void FixBumpThroughWalkmesh() __attribute__((constructor));
void FixBumpThroughWalkmesh()
{
    if (!Config::Get<bool>("FIX_BUMP_THROUGH_WALKMESH", false))
        return;

    LOG_INFO("A creature pushed aside by a friend is not pushed through obstacles.");

    // The vectors are pointers here as CallOriginal would pass Vector references by value.
    static Hooks::Hook s_BumpFriendsHook = Hooks::HookFunction(&CNWSCreature::BumpFriends,
        +[](CNWSCreature *pThis, CNWSCreature *pBlocker, const Vector *pStart, const Vector *pEnd) -> BOOL
        {
            const Vector vOld = pBlocker->m_vPosition;
            if (!s_BumpFriendsHook->CallOriginal<BOOL>(pThis, pBlocker, pStart, pEnd))
                return false;

            // A push that succeeded has an area and pathfinding information. SetPosition has no side effects to undo.
            if (CanWalk(pThis->GetArea(), pBlocker->m_pcPathfindInformation, vOld, pBlocker->m_vPosition))
                return true;

            pBlocker->SetPosition(vOld);
            return false;
        }, Hooks::Order::Late);
}

}
