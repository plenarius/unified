// Unit tests for cp1252 <-> UTF-8: every byte round trips, and U+0080-U+009F (what older NWNX wrote
// for 0x80-0x9F) read back as the same byte.
#include "nwnx.hpp"

#include <cstdio>
#include <string>

using namespace NWNXLib;

static int s_failures;

static std::string Hex(const std::string& s)
{
    std::string out;
    char buf[4];
    for (unsigned char c : s)
    {
        std::snprintf(buf, sizeof(buf), "%02x", c);
        out += buf;
    }
    return out;
}

static void Check(bool ok, const char* what, const std::string& in, const std::string& out)
{
    if (ok)
        return;
    s_failures++;
    std::fprintf(stderr, "%s: %s -> %s\n", what, Hex(in).c_str(), Hex(out).c_str());
}

static std::string Utf8(uint32_t cp)
{
    std::string s;
    if (cp < 0x80)
        s += static_cast<char>(cp);
    else if (cp < 0x800)
    {
        s += static_cast<char>(0xC0 | (cp >> 6));
        s += static_cast<char>(0x80 | (cp & 0x3F));
    }
    else
    {
        s += static_cast<char>(0xE0 | (cp >> 12));
        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return s;
}

int main()
{
    const auto& table = String::CodepageToUnicode(String::cp1252);
    for (uint32_t b = 0x01; b <= 0xFF; b++)
    {
        const std::string byte(1, static_cast<char>(b));
        const std::string utf8 = String::ToUTF8(byte, String::cp1252);
        const uint32_t cp = b < 0x80 ? b : table[b - 0x80];
        Check(utf8 == Utf8(cp), "ToUTF8", byte, utf8);
        const std::string back = String::FromUTF8(utf8, String::cp1252);
        Check(back == byte, "round trip", byte, back);
    }

    for (uint32_t cp = 0x80; cp < 0xA0; cp++)
    {
        const std::string back = String::FromUTF8(Utf8(cp), String::cp1252);
        Check(back == std::string(1, static_cast<char>(cp)), "C1 compat", Utf8(cp), back);
    }

    const std::string mixed = "\xe9 \xdf \x92 \x80 \x85";
    Check(String::ToUTF8(mixed, String::cp1252) == "é ß ’ € …", "ToUTF8 mixed", mixed, String::ToUTF8(mixed, String::cp1252));
    Check(String::FromUTF8("é ß ’ € …", String::cp1252) == mixed, "FromUTF8 mixed", "é ß ’ € …", String::FromUTF8("é ß ’ € …", String::cp1252));

    // Unaffected: cp1251 has no such compatibility mapping, and code points outside cp1252 stay '?'.
    Check(String::FromUTF8("☃", String::cp1252) == "?", "outside cp1252", "☃", String::FromUTF8("☃", String::cp1252));
    Check(String::FromUTF8("\u0092", String::cp1251) == "?", "cp1251 C1", "\u0092", String::FromUTF8("\u0092", String::cp1251));

    std::printf("%s\n", s_failures ? "FAILED" : "ok");
    return s_failures ? 1 : 0;
}
