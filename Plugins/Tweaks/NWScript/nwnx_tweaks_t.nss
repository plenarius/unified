// NWNX_TWEAKS_FIX_CP1252_FROM_UTF8: every cp1252 byte from 0x20 to 0xFF survives JsonString() -> JsonGetString()
// and ObjectToJson() -> JsonToObject() (an item's name). Without the tweak the engine turns 0x80-0x9F (other than the
// five bytes cp1252 leaves undefined) into '?'; the test checks that too, so it passes with the tweak on or off.
#include "nwnx_util"
#include "nwnx_tests"

const string NWNX_TWEAKS_T = "NWNX_Tweaks";

string Hex(int n)
{
    return GetSubString(IntToHexString(n), 8, 2);
}

// Bytes the engine loses without the tweak: cp1252 0x80-0x9F that map above U+00FF.
int IsLostWithoutTweak(int nByte)
{
    return nByte >= 0x80 && nByte <= 0x9F && nByte != 0x81 && nByte != 0x8D && nByte != 0x8F && nByte != 0x90 && nByte != 0x9D;
}

// The bytes from 0x20 to 0xFF whose single-character round trip by sMode changes them, as hex.
string Changed(string sTable, string sMode, location lLoc)
{
    string sChanged;
    object oItem = CreateObject(OBJECT_TYPE_ITEM, "nw_it_gem001", lLoc);
    int nByte;
    for (nByte = 0x20; nByte <= 0xFF; nByte++)
    {
        string sChar = GetSubString(sTable, nByte, 1);
        string sBack;
        if (sMode == "json")
            sBack = JsonGetString(JsonString(sChar));
        else
        {
            SetName(oItem, "x" + sChar);
            object oCopy = JsonToObject(ObjectToJson(oItem), lLoc);
            sBack = GetSubString(GetName(oCopy), 1, 1);
            DestroyObject(oCopy);
        }
        if (sBack != sChar)
            sChanged += " " + Hex(nByte);
    }
    DestroyObject(oItem);
    return sChanged;
}

string Expected(int bTweak)
{
    if (bTweak)
        return "";
    string sExpected;
    int nByte;
    for (nByte = 0x20; nByte <= 0xFF; nByte++)
    {
        if (IsLostWithoutTweak(nByte))
            sExpected += " " + Hex(nByte);
    }
    return sExpected;
}

void main()
{
    WriteTimestampedLogEntry("NWNX_Tweaks unit test begin..");

    string sEnv = GetStringLowerCase(NWNX_Util_GetEnvironmentVariable("NWNX_TWEAKS_FIX_CP1252_FROM_UTF8"));
    int bTweak = sEnv == "1" || sEnv == "y" || sEnv == "yes" || sEnv == "true";
    string sTable = NWNX_Util_GetAsciiTableString();
    location lLoc = GetStartingLocation();
    string sExpected = Expected(bTweak);

    string sJson = Changed(sTable, "json", lLoc);
    WriteTimestampedLogEntry("FIX_CP1252_FROM_UTF8=" + IntToString(bTweak) + " JsonString changed:" + sJson);
    NWNX_Tests_Report(NWNX_TWEAKS_T, "Cp1252JsonString", sJson == sExpected);

    string sObject = Changed(sTable, "object", lLoc);
    WriteTimestampedLogEntry("FIX_CP1252_FROM_UTF8=" + IntToString(bTweak) + " JsonToObject changed:" + sObject);
    NWNX_Tests_Report(NWNX_TWEAKS_T, "Cp1252JsonToObject", sObject == sExpected);

    // The whole range in one string.
    string sAll = GetSubString(sTable, 0x20, 0xE0);
    int bAll = JsonGetString(JsonString(sAll)) == sAll;
    NWNX_Tests_Report(NWNX_TWEAKS_T, "Cp1252JsonStringAll", bAll == bTweak);

    WriteTimestampedLogEntry("NWNX_Tweaks unit test end.");
}
