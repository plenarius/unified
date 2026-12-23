#include "nwnx.hpp"

#include "API/CNWSCreature.hpp"

#include <cmath>

// A WASD move puts the creature where the client says it starts, however far that is; after an
// area change a stale start from the old area can land it in this area's transition.

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

static float s_fMaxDistanceSq;

void LimitDriveStartCorrection() __attribute__((constructor));
void LimitDriveStartCorrection()
{
    const float fMax = Config::Get<float>("DRIVE_START_MAX_DISTANCE", 0.0f);
    if (fMax <= 0.0f)
        return;

    s_fMaxDistanceSq = fMax * fMax;
    LOG_INFO("WASD moves start from the server's position when the client's is over %.1f m away.", fMax);

    // The start is a pointer here as CallOriginal would pass a Vector reference by value.
    static Hooks::Hook s_AddDriveActionHook = Hooks::HookFunction(&CNWSCreature::AddDriveAction,
        +[](CNWSCreature *pThis, uint16_t nGroupId, const Vector *pPathStart, int32_t nBearing,
            int32_t nClientPathNumber, int32_t nDriveFlags, int32_t nNumWayPoints) -> BOOL
        {
            const float dx = pPathStart->x - pThis->m_vPosition.x;
            const float dy = pPathStart->y - pThis->m_vPosition.y;
            if (dx * dx + dy * dy > s_fMaxDistanceSq)
            {
                LOG_INFO("Ignored WASD start (%.2f, %.2f) of %x, %.1f m from (%.2f, %.2f).",
                         pPathStart->x, pPathStart->y, pThis->m_idSelf, std::sqrt(dx * dx + dy * dy),
                         pThis->m_vPosition.x, pThis->m_vPosition.y);
                const Vector vStart = pThis->m_vPosition;
                return s_AddDriveActionHook->CallOriginal<BOOL>(pThis, nGroupId, &vStart, nBearing,
                                                                nClientPathNumber, nDriveFlags, nNumWayPoints);
            }
            return s_AddDriveActionHook->CallOriginal<BOOL>(pThis, nGroupId, pPathStart, nBearing,
                                                            nClientPathNumber, nDriveFlags, nNumWayPoints);
        }, Hooks::Order::Early);
}

}
