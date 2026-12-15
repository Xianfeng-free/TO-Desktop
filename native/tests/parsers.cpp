// Pure parser and calendar unit tests (no network, disk profile, or UI).
#include "localization.h"
#include "shell/jump_list.h"
#include "shell/lunar.h"
#include "shell/start_layout.h"
#include "shell/task_rules.h"
#include "shell/weather.h"

#include <gtest/gtest.h>

#include <cstring>
#include <limits>
#include <vector>

namespace {

TEST(ParsersTest, Weather)
{
    using namespace atrium;
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    EXPECT_TRUE(IsValidWeatherCoords(32, 118)) << "coords";
    EXPECT_FALSE(IsValidWeatherCoords(nan, 0)) << "coords";
    EXPECT_FALSE(IsValidWeatherCoords(0, inf)) << "coords";
    EXPECT_FALSE(IsValidWeatherCoords(90.1, 0)) << "coords";
    EXPECT_FALSE(IsValidWeatherCoords(0, -180.1)) << "coords";

    Weather src{.ok = true, .city = L"NJ", .temp = 21.5f, .hi = 25, .lo = 15, .code = 2, .day = true, .lat = 32, .lon = 118, .placed = true}, dst, bad;
    src.hours.push_back({L"Now", 2, true, 21.5f, 0});
    src.days.push_back({L"Today", 2, 15, 25});
    EXPECT_TRUE(WeatherFromJsonString(WeatherToJsonString(src), dst)) << "round-trip";
    EXPECT_TRUE(dst.ok) << "round-trip";
    EXPECT_TRUE(dst.placed) << "round-trip";
    EXPECT_EQ(dst.city, L"NJ") << "round-trip";
    EXPECT_FALSE(WeatherFromJsonString(L"{", bad)) << "bad json";
    EXPECT_TRUE(WeatherFromJsonString(L"{\"lat\":91,\"lon\":0,\"hours\":[{}],\"days\":[{}]}", bad)) << "bad json";

    double lat = 0, lon = 0;
    std::wstring c;
    EXPECT_TRUE(ParseWeatherLocationJson(R"({"status":"success","city":"NJ","lat":32,"lon":118})", 0, lat, lon, c)) << "ip-api";
    EXPECT_EQ(c, L"NJ") << "ip-api";
    EXPECT_FALSE(bad.placed) << "ip-api";
    EXPECT_TRUE(ParseWeatherLocationJson(R"({"success":true,"city":"TY","latitude":35,"longitude":139})", 1, lat, lon, c)) << "ipwho";
    EXPECT_EQ(c, L"TY") << "ipwho";
    EXPECT_FALSE(ParseWeatherLocationJson(R"({"city":"X","latitude":95,"longitude":0})", 2, lat, lon, c)) << "bad loc";
    EXPECT_FALSE(ParseWeatherLocationJson("{", 0, lat, lon, c)) << "bad loc";

    const std::string ok =
        R"({"current":{"time":"2026-11-20T10:00"},"hourly":{"time":["2026-11-20T10:00"],"temperature_2m":[18],"weather_code":[1],"is_day":[1]},)"
        R"("daily":{"time":["2026-11-20"],"weather_code":[1],"temperature_2m_max":[22],"temperature_2m_min":[10]}})";
    const std::string badArr = R"({"current":{"time":"2026-11-20T10:00"},"hourly":{"time":["2026-11-20T10:00"],"temperature_2m":null,"weather_code":[1],)"
                               R"("is_day":[1]},"daily":{"time":["2026-11-20"],"weather_code":[1],"temperature_2m_max":[20],"temperature_2m_min":[10]}})";
    EXPECT_TRUE(ParseWeatherForecastJson(ok, 32, 118, L"NJ", true, dst)) << "valid forecast";
    EXPECT_TRUE(dst.ok) << "valid forecast";
    EXPECT_EQ(dst.hours.size(), 1u) << "valid forecast";

    const std::string sunEvents = R"({"current":{"time":"2026-11-20T06:00"},"hourly":{"time":["2026-11-20T06:00","2026-11-20T07:00","2026-11-20T08:00"],)"
                                  R"("temperature_2m":[10,11,12],"weather_code":[1,1,1],"is_day":[0,1,0]},)"
                                  R"("daily":{"time":["2026-11-20"],"weather_code":[1],"temperature_2m_max":[22],"temperature_2m_min":[10],)"
                                  R"("sunrise":["2026-11-20T06:30"],"sunset":["2026-11-20T07:30"]}})";
    EXPECT_TRUE(ParseWeatherForecastJson(sunEvents, 32, 118, L"NJ", true, dst)) << "sunrise and sunset keep distinct event types in chronological order";
    ASSERT_EQ(dst.hours.size(), 5u) << "sunrise and sunset keep distinct event types in chronological order";
    EXPECT_EQ(dst.hours[1].event, 1) << "sunrise and sunset keep distinct event types in chronological order";
    EXPECT_EQ(dst.hours[1].label, L"6:30") << "sunrise and sunset keep distinct event types in chronological order";
    EXPECT_EQ(dst.hours[3].event, 2) << "sunrise and sunset keep distinct event types in chronological order";
    EXPECT_EQ(dst.hours[3].label, L"7:30") << "sunrise and sunset keep distinct event types in chronological order";
    EXPECT_FALSE(ParseWeatherForecastJson(badArr, 32, 118, L"NJ", true, bad)) << "bad forecast";
    EXPECT_FALSE(ParseWeatherForecastJson("{", 32, 118, L"NJ", true, bad)) << "bad forecast";
}

TEST(ParsersTest, Lunar)
{
    EXPECT_EQ(atrium::DaysIn(2000, 2), 29) << "DaysIn";
    EXPECT_EQ(atrium::DaysIn(2024, 2), 29) << "DaysIn";
    EXPECT_EQ(atrium::DaysIn(1900, 2), 28) << "DaysIn";
    EXPECT_EQ(atrium::DaysIn(2100, 2), 28) << "DaysIn";
    EXPECT_EQ(atrium::Weekday(2000, 1, 1), 5) << "Weekday";
    EXPECT_EQ(atrium::Weekday(2024, 2, 29), 3) << "Weekday";

    struct LanguageGuard {
        std::wstring prev = atrium::LanguageTag();
        LanguageGuard() { atrium::SetLanguage(L"zh-Hans"); }
        LanguageGuard(const LanguageGuard&) = delete;
        LanguageGuard& operator=(const LanguageGuard&) = delete;
        LanguageGuard(LanguageGuard&&) = delete;
        LanguageGuard& operator=(LanguageGuard&&) = delete;
        ~LanguageGuard() { atrium::SetLanguage(prev.empty() ? L"auto" : prev); }
    } langGuard;

    atrium::ChineseCalendar cal;
    ASSERT_TRUE(cal.Available());
    int lm = 0, ld = 0, cy = 0;
    bool leap = false, fest = false, nonFest = false;
    EXPECT_TRUE(cal.Lunar(2024, 2, 10, lm, ld, leap, cy)) << "Lunar CNY";
    EXPECT_EQ(lm, 1) << "Lunar CNY";
    EXPECT_EQ(ld, 1) << "Lunar CNY";
    EXPECT_FALSE(leap) << "Lunar CNY";
    EXPECT_FALSE(cal.Line(2024, 2, 10).empty()) << "Line/MonthDay";
    EXPECT_FALSE(cal.MonthDay(2024, 2, 10).empty()) << "Line/MonthDay";
    cal.DayLabel(2024, 2, 11, &nonFest);
    EXPECT_FALSE(nonFest) << "DayLabel";
    EXPECT_FALSE(cal.DayLabel(2024, 2, 10, &fest).empty()) << "DayLabel";
    EXPECT_TRUE(fest) << "DayLabel";

    // #398: 2027 CNY is 2027-02-06 (2027-02-06 23:56 UTC+8); 2027-02-07 is 初二, not 正月/春节.
    EXPECT_TRUE(cal.Lunar(2027, 2, 5, lm, ld, leap, cy));
    EXPECT_EQ(lm, 12);
    EXPECT_EQ(ld, 29);
    EXPECT_FALSE(leap);
    EXPECT_EQ(cy, 43);
    EXPECT_EQ(cal.DayLabel(2027, 2, 5, &fest), L"除夕");
    EXPECT_TRUE(fest);
    EXPECT_EQ(cal.Line(2027, 2, 5), L"农历丙午年 腊月廿九");

    EXPECT_TRUE(cal.Lunar(2027, 2, 6, lm, ld, leap, cy));
    EXPECT_EQ(lm, 1);
    EXPECT_EQ(ld, 1);
    EXPECT_FALSE(leap);
    EXPECT_EQ(cy, 44);
    EXPECT_EQ(cal.DayLabel(2027, 2, 6, &fest), L"春节");
    EXPECT_TRUE(fest);
    EXPECT_EQ(cal.Line(2027, 2, 6), L"农历丁未年 正月初一");

    EXPECT_TRUE(cal.Lunar(2027, 2, 7, lm, ld, leap, cy));
    EXPECT_EQ(lm, 1);
    EXPECT_EQ(ld, 2);
    EXPECT_FALSE(leap);
    EXPECT_EQ(cy, 44);
    EXPECT_EQ(cal.DayLabel(2027, 2, 7, &fest), L"初二");
    EXPECT_FALSE(fest);
    EXPECT_EQ(cal.Line(2027, 2, 7), L"农历丁未年 正月初二");

    EXPECT_TRUE(cal.Lunar(2027, 2, 20, lm, ld, leap, cy));
    EXPECT_EQ(lm, 1);
    EXPECT_EQ(ld, 15);
    EXPECT_FALSE(leap);
    EXPECT_EQ(cal.DayLabel(2027, 2, 20, &fest), L"元宵节");
    EXPECT_TRUE(fest);

    EXPECT_TRUE(cal.Lunar(2027, 3, 7, lm, ld, leap, cy));
    EXPECT_EQ(lm, 1);
    EXPECT_EQ(ld, 30);
    EXPECT_FALSE(leap);
    EXPECT_EQ(cal.DayLabel(2027, 3, 7, &fest), L"三十");
    EXPECT_FALSE(fest);

    EXPECT_TRUE(cal.Lunar(2027, 3, 8, lm, ld, leap, cy));
    EXPECT_EQ(lm, 2);
    EXPECT_EQ(ld, 1);
    EXPECT_FALSE(leap);
    EXPECT_EQ(cal.DayLabel(2027, 3, 8, &fest), L"二月");
    EXPECT_FALSE(fest);

    EXPECT_TRUE(cal.Lunar(2025, 7, 25, lm, ld, leap, cy));
    EXPECT_EQ(lm, 6);
    EXPECT_EQ(ld, 1);
    EXPECT_TRUE(leap);
    EXPECT_EQ(cal.DayLabel(2025, 7, 25, &fest), L"闰六月");

    EXPECT_TRUE(cal.Lunar(2026, 2, 17, lm, ld, leap, cy));
    EXPECT_EQ(lm, 1);
    EXPECT_EQ(ld, 1);
    EXPECT_FALSE(leap);
    EXPECT_EQ(cy, 43);

    EXPECT_TRUE(cal.Lunar(2033, 12, 22, lm, ld, leap, cy));
    EXPECT_EQ(lm, 11);
    EXPECT_EQ(ld, 1);
    EXPECT_TRUE(leap);
    EXPECT_EQ(cy, 50);
    EXPECT_EQ(cal.DayLabel(2033, 12, 22, &fest), L"闰冬月");

    EXPECT_FALSE(cal.Lunar(2027, 2, 29, lm, ld, leap, cy));
}

TEST(ParsersTest, JumpList)
{
    std::vector<BYTE> dest(174, 0), lnk(86, 0);
    const short chars = 4, huge = 5000;
    std::memcpy(dest.data() + 160, &chars, 2);
    std::memcpy(dest.data() + 162, L"abcd", 8);
    const auto destEntries = atrium::ParseDestList(dest);
    ASSERT_EQ(destEntries.size(), 1u) << "valid DestList";
    EXPECT_EQ(destEntries[0].path, L"abcd") << "valid DestList";
    std::memcpy(dest.data() + 160, &huge, 2);
    EXPECT_TRUE(atrium::ParseDestList({0, 1}).empty()) << "bad DestList";
    EXPECT_TRUE(atrium::ParseDestList(dest).empty()) << "bad DestList";

    const uint32_t hdr = 0x4C, flags = 0x84;
    const uint16_t cnt = 4, badCnt = 999;
    std::memcpy(lnk.data(), &hdr, 4);
    std::memcpy(lnk.data() + 20, &flags, 4);
    std::memcpy(lnk.data() + 0x4C, &cnt, 2);
    std::memcpy(lnk.data() + 0x4E, L"Test", 8);
    atrium::LinkStrings ls;
    EXPECT_TRUE(atrium::ParseLinkStrings(lnk.data(), lnk.size(), ls)) << "valid LinkStrings";
    EXPECT_EQ(ls.name, L"Test") << "valid LinkStrings";
    std::memcpy(lnk.data() + 0x4C, &badCnt, 2);
    EXPECT_FALSE(atrium::ParseLinkStrings(lnk.data(), 10, ls)) << "bad LinkStrings";
    EXPECT_FALSE(atrium::ParseLinkStrings(lnk.data(), lnk.size(), ls)) << "bad LinkStrings";

    EXPECT_TRUE(atrium::IsRemotePath(L"\\\\?\\UNC\\s\\a\\f")) << "IsRemotePath";
    EXPECT_TRUE(atrium::IsRemotePath(L"\\\\s\\a")) << "IsRemotePath";
    EXPECT_FALSE(atrium::IsRemotePath(L"C:\\W")) << "IsRemotePath";
    EXPECT_FALSE(atrium::IsRemotePath(L"\\\\?\\C:\\t")) << "IsRemotePath";
}

TEST(ParsersTest, StartLayout)
{
    atrium::StartLayout l{.size = 99, .icon = -2};
    l.tiles = {{L"", L"e", {}}, {L"a", L"A", {{L"s", L"S", {}}}}, {L"a", L"D", {}}, {L"folder:1", L"E", {}}};
    l.tiles.push_back({L"folder:2", L"W", {{L"folder:3", L"N", {}}, {L"a", L"D", {}}, {L"b", L"B", {}}}});
    l.hidden = {L"", L"c", L"c"};
    l.Clamp();
    EXPECT_EQ(l.size, 3) << "Clamp";
    EXPECT_EQ(l.icon, 0) << "Clamp";
    ASSERT_EQ(l.tiles.size(), 2u) << "Clamp";
    EXPECT_TRUE(l.tiles[0].apps.empty()) << "Clamp";
    EXPECT_EQ(l.tiles[1].apps.size(), 1u) << "Clamp";
    EXPECT_EQ(l.hidden.size(), 1u) << "Clamp";
    EXPECT_EQ(l.NewFolderId(), L"folder:3") << "StartLayout";
    EXPECT_EQ(atrium::NameInitials(L"OneDrive"), L"od") << "StartLayout";
    EXPECT_EQ(atrium::IndexLetter(L" 9"), L'#') << "StartLayout";

    const auto g = atrium::ParseStartLayoutXml(
        L"\xFEFF<?xml version=\"1.0\"?><LayoutModificationTemplate xmlns:start=\"http://schemas.microsoft.com/Start/2014/StartLayout\">"
        L"<StartLayout><start:Group Name=\"\"><start:DesktopApplicationTile Row=\"2\" Column=\"0\" DesktopApplicationLinkPath=\"%APPDATA%\\A &amp; B.lnk\"/>"
        L"<start:Folder Name=\"Tools &quot;X&quot;\" Row=\"0\" Column=\"2\"><start:Tile Row=\"0\" Column=\"1\" AppUserModelID=\"Pkg2!App\"/>"
        L"<start:DesktopApplicationTile Row=\"0\" Column=\"0\" DesktopApplicationID=\"::{645FF040-5081-101B-9F08-00AA002F954E}\"/></start:Folder>"
        L"<start:Tile Row=\"0\" Column=\"0\" AppUserModelID=\"Pkg1!App\"/></start:Group><start:Group Name=\"生产力&#x20;&amp; 办公\">"
        L"<start:SecondaryTile AppUserModelID=\"Sec!Tile\"/><start:DesktopApplicationTile Row=\"0\" Column=\"0\" "
        L"DesktopApplicationID=\"{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\\notepad.exe\"/><start:Tile Row=\"0\" Column=\"2\" AppUserModelID=\"Pkg3!App\"/>"
        L"</start:Group></StartLayout></LayoutModificationTemplate>");
    ASSERT_EQ(g.size(), 4u) << "xml";
    ASSERT_EQ(g[0].items.size(), 1u) << "xml";
    ASSERT_EQ(g[1].items.size(), 2u) << "xml";
    ASSERT_EQ(g[2].items.size(), 1u) << "xml";
    ASSERT_EQ(g[3].items.size(), 2u) << "xml";
    EXPECT_FALSE(g[0].folder) << "xml";
    EXPECT_EQ(g[0].items[0].value, L"Pkg1!App") << "xml";
    EXPECT_FALSE(g[2].folder) << "xml";
    EXPECT_EQ(g[2].items[0].value, L"%APPDATA%\\A & B.lnk") << "xml";
    EXPECT_TRUE(g[1].folder) << "xml";
    EXPECT_EQ(g[1].name, L"Tools \"X\"") << "xml";
    EXPECT_EQ(g[1].items[0].kind, atrium::StartPinItem::Kind::DesktopAppId) << "xml";
    EXPECT_EQ(g[1].items[1].value, L"Pkg2!App") << "xml";
    EXPECT_FALSE(g[3].folder) << "xml";
    EXPECT_EQ(g[3].name, L"生产力 & 办公") << "xml";
    EXPECT_EQ(g[3].items[1].value, L"Pkg3!App") << "xml";
    EXPECT_TRUE(atrium::ParseStartLayoutXml(L"<start:Group Name=\"Bad\"><start:Tile AppUserModelID=\"x").empty()) << "xml";

    std::vector<atrium::StartTile> ft = {
        {L"a", L"A", {}}, {L"folder:1", L"F1", {{L"b", L"B", {}}, {L"c", L"C", {}}}}, {L"folder:2", L"F2", {{L"d", L"D", {}}}}};
    EXPECT_FALSE(atrium::RemoveStartFolder(ft, L"folder:9")) << "folder ops";
    EXPECT_TRUE(atrium::RemoveStartFolder(ft, L"folder:1")) << "folder ops";
    ASSERT_EQ(ft.size(), 2u) << "folder ops";
    EXPECT_FALSE(atrium::UngroupStartFolder(ft, L"folder:9")) << "folder ops";
    EXPECT_TRUE(atrium::UngroupStartFolder(ft, L"folder:2")) << "folder ops";
    ASSERT_EQ(ft.size(), 2u) << "folder ops";
    EXPECT_EQ(ft[1].id, L"d") << "folder ops";

    std::vector<atrium::StartTile> at = {{L"a", L"A", {}}, {L"folder:1", L"F1", {{L"b", L"B", {}}}}};
    EXPECT_FALSE(atrium::ApplyTileAlias(at, L"missing", L"X")) << "ApplyTileAlias top";
    EXPECT_TRUE(atrium::ApplyTileAlias(at, L"a", L"A2")) << "ApplyTileAlias top";
    EXPECT_EQ(at[0].alias, L"A2") << "ApplyTileAlias top";
    EXPECT_TRUE(atrium::ApplyTileAlias(at, L"b", L"B2")) << "ApplyTileAlias folder/clear";
    EXPECT_EQ(at[1].apps[0].alias, L"B2") << "ApplyTileAlias folder/clear";
    EXPECT_TRUE(atrium::ApplyTileAlias(at, L"a", L"")) << "ApplyTileAlias folder/clear";
    EXPECT_TRUE(at[0].alias.empty()) << "ApplyTileAlias folder/clear";

    atrium::StartLayout src{.size = 1, .icon = 2, .custom = true, .tiles = at}, dst, legacy;
    const std::wstring j = atrium::SerializeStartLayoutJson(src);
    EXPECT_NE(j.find(L"\"alias\":\"B2\""), std::wstring::npos) << "StartLayout alias round-trip";
    EXPECT_TRUE(atrium::ParseStartLayoutJson(j, dst)) << "StartLayout alias round-trip";
    ASSERT_EQ(dst.tiles.size(), 2u) << "StartLayout alias round-trip";
    EXPECT_TRUE(dst.tiles[0].alias.empty()) << "StartLayout alias round-trip";
    ASSERT_EQ(dst.tiles[1].apps.size(), 1u) << "StartLayout alias round-trip";
    EXPECT_EQ(dst.tiles[1].apps[0].alias, L"B2") << "StartLayout alias round-trip";

    EXPECT_TRUE(atrium::ParseStartLayoutJson(L"{\"version\":2,\"size\":\"medium\",\"tiles\":[{\"id\":\"a\",\"name\":\"A\"}]}", legacy)) << "StartLayout legacy";
    ASSERT_EQ(legacy.tiles.size(), 1u) << "StartLayout legacy";
    EXPECT_TRUE(legacy.tiles[0].alias.empty()) << "StartLayout legacy";
}

TEST(ParsersTest, TitleBadges)
{
    using atrium::ParseTitleBadge;
    EXPECT_EQ(ParseTitleBadge(L"(3) Inbox", true, L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", L""), 3) << "web app title badge";
    EXPECT_EQ(ParseTitleBadge(L"(99+) Discord", false, L"C:\\Users\\x\\AppData\\Local\\Discord\\Discord.exe", L""), 100) << "99+ discord";
    EXPECT_EQ(ParseTitleBadge(L"(12) Slack", false, L"slack.exe", L""), 12) << "slack badge";
    EXPECT_EQ(ParseTitleBadge(L"(5) Mail", false, L"olk.exe", L""), 5) << "new outlook badge";
    EXPECT_EQ(ParseTitleBadge(L"(2) Chat", false, L"", L"MSTeams_8wekyb3d8bbwe!MSTeams"), 2) << "ms teams aumid badge";
    EXPECT_EQ(ParseTitleBadge(L"(2026) Report", true, L"chrome.exe", L""), 0) << "reject 4-digit year";
    EXPECT_EQ(ParseTitleBadge(L"file (2).pdf", true, L"chrome.exe", L""), 0) << "reject non-leading count";
    EXPECT_EQ(ParseTitleBadge(L"(0) x", true, L"chrome.exe", L""), 0) << "reject zero count";
    EXPECT_EQ(ParseTitleBadge(L"(3) Inbox", false, L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", L""), 0) << "reject plain browser window";
}

} // namespace
