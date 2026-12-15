#include "shell/lunar.h"

#include "localization.h"
#include "log.h"

#include <windows.h>
#include <icu.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace atrium {

namespace {

const wchar_t* const kLunarMonths[] = {L"正", L"二", L"三", L"四", L"五", L"六", L"七", L"八", L"九", L"十", L"冬", L"腊"};

constexpr int kLunarTableMinYear = 1901;
constexpr int kLunarTableMaxYear = 2100;

// Packed 1901-2100 Chinese lunar calendar table (GB/T 33661-2017 / Purple Mountain Observatory):
// bits 0..3: leap month (0 = none, 1..12); bits 4..16: 13-bit 30-day slot mask; bits 17..22: days from Jan 1 to CNY.
constexpr std::array<uint32_t, 200> kLunarYears = {
    0x627520u, 0x4CEA50u, 0x3964A5u, 0x5C64B0u, 0x44A9B0u, 0x315564u, 0x5656A0u, 0x40B590u, 0x2B7522u, 0x507520u, 0x3BB256u, 0x60B250u, 0x48A4B0u, 0x334AB5u,
    0x582AD0u, 0x4256B0u, 0x2CB692u, 0x52DA90u, 0x3FD927u, 0x64E920u, 0x4CD250u, 0x37A4D5u, 0x5CA560u, 0x462B60u, 0x2F5B54u, 0x566D40u, 0x40EA90u, 0x2DE922u,
    0x50E920u, 0x3AD266u, 0x5E52B0u, 0x48A570u, 0x332B65u, 0x58B5A0u, 0x446D40u, 0x2EEC93u, 0x527490u, 0x3D6937u, 0x62A930u, 0x4C52B0u, 0x34A5B6u, 0x5AAAD0u,
    0x4656A0u, 0x31B554u, 0x56BA40u, 0x40B490u, 0x2BA932u, 0x50A950u, 0x3952D7u, 0x5E5360u, 0x48AAD0u, 0x355AA5u, 0x585B20u, 0x42DA50u, 0x2FD4A3u, 0x54D4A0u,
    0x3CA958u, 0x60A970u, 0x4C5560u, 0x36AB56u, 0x5AAD50u, 0x466D20u, 0x30EA54u, 0x56EA50u, 0x4064A0u, 0x28C973u, 0x4EA9B0u, 0x3B55A7u, 0x5E56A0u, 0x48B690u,
    0x357525u, 0x5AB520u, 0x42B250u, 0x2D64B4u, 0x52A4B0u, 0x3D4AB8u, 0x602AD0u, 0x4A56D0u, 0x36B696u, 0x5CDA90u, 0x46D920u, 0x31D254u, 0x56D250u, 0x41A4DAu,
    0x64A560u, 0x4E2B60u, 0x385B56u, 0x5E6D50u, 0x48EA90u, 0x35E925u, 0x5AE920u, 0x44D260u, 0x2CA563u, 0x50A570u, 0x3D4D68u, 0x6235A0u, 0x4A6D50u, 0x376C95u,
    0x5C7490u, 0x466930u, 0x2F52B4u, 0x5452B0u, 0x3EA5B0u, 0x2B55A2u, 0x4E56A0u, 0x39B557u, 0x60BA40u, 0x4AB490u, 0x33A935u, 0x58A950u, 0x4252D0u, 0x2CAAD4u,
    0x50AB50u, 0x3D5AA9u, 0x625D20u, 0x4CDA50u, 0x37D4A6u, 0x5CD4A0u, 0x46C950u, 0x3152E4u, 0x545560u, 0x3EAB50u, 0x2B5B22u, 0x506D20u, 0x38EA56u, 0x5E7250u,
    0x4864B0u, 0x32C975u, 0x56CAB0u, 0x4255A0u, 0x2CAD63u, 0x52B690u, 0x3D752Bu, 0x62B520u, 0x4CB250u, 0x37A4B6u, 0x5AA4B0u, 0x444AB0u, 0x2E55B5u, 0x545AD0u,
    0x3EB6A0u, 0x2BB522u, 0x50D920u, 0x3BD257u, 0x5ED250u, 0x48A550u, 0x334AD5u, 0x584B60u, 0x405B50u, 0x2CDAA3u, 0x52EC90u, 0x3FE928u, 0x62E920u, 0x4CD260u,
    0x36A566u, 0x5AA570u, 0x444D60u, 0x2E6D54u, 0x547550u, 0x407490u, 0x28E933u, 0x4E6930u, 0x3952B7u, 0x5E52B0u, 0x46A5B0u, 0x3355A5u, 0x5856A0u, 0x42B650u,
    0x2D74A4u, 0x52B4A0u, 0x3DA958u, 0x62A950u, 0x4A52D0u, 0x34AAD6u, 0x5AAB50u, 0x465AA0u, 0x2EBA54u, 0x54DA50u, 0x40D4A0u, 0x2BC953u, 0x4EC960u, 0x3994E7u,
    0x5E5560u, 0x48AB50u, 0x335B25u, 0x586D20u, 0x42EA50u, 0x2EE4A4u, 0x5068B0u, 0x3AC978u, 0x604AB0u, 0x4A55B0u, 0x34AD66u, 0x5AB6A0u, 0x467520u, 0x317254u,
    0x54B450u, 0x3EA8B0u, 0x2949B2u, 0x4E4AB0u,
};

int SerialDay(int y, int m, int d)
{
    y -= m <= 2 ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2u) / 5u + static_cast<unsigned>(d) - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<int>(doe) - 719468;
}

int YearCnySerial(int ly)
{
    const uint32_t entry = kLunarYears[size_t(ly - kLunarTableMinYear)];
    return SerialDay(ly, 1, 1) + static_cast<int>((entry >> 17) & 0x3Fu);
}

int YearTotalDays(int ly)
{
    const uint32_t entry = kLunarYears[size_t(ly - kLunarTableMinYear)];
    const int leapMonth = static_cast<int>(entry & 0xFu);
    const uint32_t mask = (entry >> 4) & 0x1FFFu;
    const int slots = leapMonth > 0 ? 13 : 12;
    int total = 0;
    for (int s = 0; s < slots; ++s)
        total += ((mask & (1u << s)) != 0) ? 30 : 29;
    return total;
}

bool TableLunar(int y, int m, int d, int& lm, int& ld, bool& leap, int& cycleYear)
{
    const int day = SerialDay(y, m, d);
    const int minDay = YearCnySerial(kLunarTableMinYear);
    const int maxDay = YearCnySerial(kLunarTableMaxYear) + YearTotalDays(kLunarTableMaxYear) - 1;
    if (day < minDay || day > maxDay)
        return false;
    int ly = std::clamp(y, kLunarTableMinYear, kLunarTableMaxYear);
    if (day < YearCnySerial(ly))
        --ly;
    int off = day - YearCnySerial(ly);
    const uint32_t entry = kLunarYears[size_t(ly - kLunarTableMinYear)];
    const int leapMonth = static_cast<int>(entry & 0xFu);
    const uint32_t mask = (entry >> 4) & 0x1FFFu;
    const int slots = leapMonth > 0 ? 13 : 12;
    for (int s = 0; s < slots; ++s) {
        const int len = ((mask & (1u << s)) != 0) ? 30 : 29;
        if (off < len) {
            ld = off + 1;
            leap = leapMonth > 0 && s == leapMonth;
            lm = (leapMonth > 0 && s >= leapMonth) ? s : s + 1;
            cycleYear = ((ly - 1984) % 60 + 60) % 60 + 1;
            return true;
        }
        off -= len;
    }
    return false;
}

std::wstring LunarDay(int d)
{
    static constexpr const wchar_t* kDigits[] = {L"一", L"二", L"三", L"四", L"五", L"六", L"七", L"八", L"九", L"十"};
    if (d == 10)
        return L"初十";
    if (d == 20)
        return L"二十";
    if (d == 30)
        return L"三十";
    const wchar_t* tens = d < 10 ? L"初" : d < 20 ? L"十" : d < 30 ? L"廿" : L"三";
    return std::wstring(tens) + kDigits[(d - 1) % 10];
}

std::wstring LunarMonth(int m, bool leap) { return std::wstring(leap ? L"闰" : L"") + kLunarMonths[std::clamp(m, 1, 12) - 1] + L"月"; }

} // namespace

int DaysIn(int y, int m)
{
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return m == 2 && leap ? 29 : kDays[m - 1];
}

int Weekday(int y, int m, int d)
{
    static constexpr int kOffsets[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3)
        y -= 1;
    int sunday0 = (y + y / 4 - y / 100 + y / 400 + kOffsets[m - 1] + d) % 7; // 0 Sunday
    return (sunday0 + 6) % 7;
}

ChineseCalendar::ChineseCalendar()
{
    static constexpr UChar kChinaZone[] = u"GMT+8";
    UErrorCode e = U_ZERO_ERROR;
    gregorian_ = static_cast<void*>(ucal_open(kChinaZone, 5, "en_US@calendar=gregorian", UCAL_GREGORIAN, &e));
    if (U_FAILURE(e))
        gregorian_ = nullptr;
    e = U_ZERO_ERROR;
    chinese_ = static_cast<void*>(ucal_open(kChinaZone, 5, "zh_CN@calendar=chinese", UCAL_DEFAULT, &e));
    if (U_FAILURE(e))
        chinese_ = nullptr;
    if (!gregorian_ || !chinese_)
        Log(L"calendar: ICU fallback unavailable (using built-in 1901-2100 lunar table)");
}

ChineseCalendar::~ChineseCalendar()
{
    if (gregorian_)
        ucal_close(static_cast<UCalendar*>(gregorian_));
    if (chinese_)
        ucal_close(static_cast<UCalendar*>(chinese_));
}

bool ChineseCalendar::Lunar(int y, int m, int d, int& lm, int& ld, bool& leap, int& cycleYear) const
{
    if (m < 1 || m > 12 || d < 1 || d > DaysIn(y, m))
        return false;
    if (TableLunar(y, m, d, lm, ld, leap, cycleYear))
        return true;
    if (!gregorian_ || !chinese_)
        return false;
    auto* g = static_cast<UCalendar*>(gregorian_);
    auto* c = static_cast<UCalendar*>(chinese_);
    UErrorCode e = U_ZERO_ERROR;
    ucal_clear(g);
    ucal_setDateTime(g, y, m - 1, d, 12, 0, 0, &e);
    UDate t = ucal_getMillis(g, &e);
    ucal_setMillis(c, t, &e);
    lm = ucal_get(c, UCAL_MONTH, &e) + 1;
    ld = ucal_get(c, UCAL_DATE, &e);
    leap = ucal_get(c, UCAL_IS_LEAP_MONTH, &e) != 0;
    cycleYear = ucal_get(c, UCAL_YEAR, &e);
    return U_SUCCESS(e);
}

std::wstring ChineseCalendar::Line(int y, int m, int d) const
{
    int lm = 0, ld = 0, cy = 0;
    bool leap = false;
    if (!Lunar(y, m, d, lm, ld, leap, cy))
        return {};
    if (LanguageIsEnglish())
        return L"Lunar " + std::to_wstring(lm) + L"/" + std::to_wstring(ld);
    static constexpr wchar_t kStems[] = L"甲乙丙丁戊己庚辛壬癸";
    static constexpr wchar_t kBranches[] = L"子丑寅卯辰巳午未申酉戌亥";
    std::wstring year;
    if (cy >= 1)
        year = std::wstring(1, kStems[(cy - 1) % 10]) + kBranches[(cy - 1) % 12] + L"年 ";
    return L"农历" + year + LunarMonth(lm, leap) + LunarDay(ld);
}

std::wstring ChineseCalendar::MonthDay(int y, int m, int d) const
{
    int lm = 0, ld = 0, cy = 0;
    bool leap = false;
    if (!Lunar(y, m, d, lm, ld, leap, cy))
        return {};
    return LanguageIsEnglish() ? L"Lunar " + std::to_wstring(lm) + L"/" + std::to_wstring(ld) : LunarMonth(lm, leap) + LunarDay(ld);
}

std::wstring ChineseCalendar::DayLabel(int y, int m, int d, bool* festival) const
{
    auto mark = [&](const wchar_t* name) {
        if (festival)
            *festival = true;
        return std::wstring(LanguageIsEnglish() ? Tr(name) : name);
    };
    if (festival)
        *festival = false;
    if (m == 1 && d == 1)
        return mark(L"元旦");
    if (m == 5 && d == 1)
        return mark(L"劳动节");
    if (m == 10 && d == 1)
        return mark(L"国庆节");
    int lm = 0, ld = 0, cyc = 0;
    bool leap = false;
    if (!Lunar(y, m, d, lm, ld, leap, cyc))
        return {};
    // The lunar festivals, then the day (the month's name on its first day).
    struct F {
        int m, d;
        const wchar_t* name;
    };
    static constexpr F kFestivals[] = {{1, 1, L"春节"},    {1, 15, L"元宵节"}, {5, 5, L"端午节"}, {7, 7, L"七夕"},
                                       {8, 15, L"中秋节"}, {9, 9, L"重阳节"},  {12, 8, L"腊八节"}};
    for (const F& f : kFestivals)
        if (!leap && f.m == lm && f.d == ld)
            return mark(f.name);
    if (lm == 12 && !leap) {
        // New Year's Eve: the day before the first of the first month.
        int ny = y, nm = m, nd = d + 1;
        if (nd > DaysIn(ny, nm))
            nd = 1, nm = nm == 12 ? 1 : nm + 1, ny = nm == 1 ? ny + 1 : ny;
        int lm2 = 0, ld2 = 0, c2 = 0;
        bool leap2 = false;
        if (Lunar(ny, nm, nd, lm2, ld2, leap2, c2) && lm2 == 1 && ld2 == 1)
            return mark(L"除夕");
    }
    if (LanguageIsEnglish())
        return {}; // no lunar day under the Gregorian one; the festivals above still show
    return ld == 1 ? LunarMonth(lm, leap) : LunarDay(ld);
}

} // namespace atrium
