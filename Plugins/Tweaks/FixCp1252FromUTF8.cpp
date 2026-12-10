#include "nwnx.hpp"

#include "API/CNWRules.hpp"

#include <dlfcn.h>

namespace Tweaks {

using namespace NWNXLib;
using namespace NWNXLib::API;

// Encoding::Locale in the engine.
static constexpr int32_t EngineLocaleCp1252 = 3;

static int32_t (*s_GetDefaultLocale)();
static void (*s_SetCustomEncoding)(uint16_t*);
static uint16_t s_Cp1252[256];

// Without an encoding.2da the engine converts UTF-8 to cp1252 as Latin-1, so ’ “ ” € and the rest of
// 0x80-0x9F become '?'. Its custom encoding path handles every byte both ways, so give it the cp1252 table.
static void ClearCustomEncodingHook();
static Hooks::Hook s_ClearCustomEncodingHook;

void FixCp1252FromUTF8() __attribute__((constructor));
void FixCp1252FromUTF8()
{
    if (!Config::Get<bool>("FIX_CP1252_FROM_UTF8", false))
        return;

    auto clear = dlsym(RTLD_DEFAULT, "_ZN8Encoding19ClearCustomEncodingEv");
    s_SetCustomEncoding = reinterpret_cast<decltype(s_SetCustomEncoding)>(dlsym(RTLD_DEFAULT, "_ZN8Encoding17SetCustomEncodingEPt"));
    s_GetDefaultLocale = reinterpret_cast<decltype(s_GetDefaultLocale)>(dlsym(RTLD_DEFAULT, "_ZN8Encoding16GetDefaultLocaleEv"));
    if (!clear || !s_SetCustomEncoding || !s_GetDefaultLocale)
    {
        LOG_ERROR("FIX_CP1252_FROM_UTF8: engine Encoding functions not found, not enabled.");
        return;
    }

    LOG_INFO("UTF-8 is converted to the full cp1252 codepage when the module has no encoding.2da.");

    for (uint32_t i = 0; i < 0x80; i++)
        s_Cp1252[i] = static_cast<uint16_t>(i);
    const auto& high = String::CodepageToUnicode(String::cp1252);
    for (uint32_t i = 0; i < 0x80; i++)
        s_Cp1252[0x80 + i] = high[i];

    s_ClearCustomEncodingHook = Hooks::HookFunction(clear, &ClearCustomEncodingHook);

    // CNWRules loads encoding.2da when it is constructed; if that already happened, load it again through the hook.
    if (auto* rules = Globals::Rules())
        rules->LoadEncodingInfo();
}

// CNWRules::LoadEncodingInfo clears before it sets a table from encoding.2da, so a real encoding.2da still wins.
static void ClearCustomEncodingHook()
{
    s_ClearCustomEncodingHook->CallOriginal<void>();
    if (s_GetDefaultLocale() == EngineLocaleCp1252)
        s_SetCustomEncoding(s_Cp1252);
}

}
