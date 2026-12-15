#include "query_filters.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

namespace atrium::index {

namespace {

constexpr uint64_t kTicksPerSecond = 10000000ULL;
constexpr uint64_t kTicksPerMinute = 60ULL * kTicksPerSecond;
constexpr uint64_t kTicksPerHour = 60ULL * kTicksPerMinute;
constexpr uint64_t kTicksPerDay = 24ULL * kTicksPerHour;

uint64_t PackFt(const FILETIME& ft) { return (static_cast<uint64_t>(ft.dwHighDateTime) << 32u) | ft.dwLowDateTime; }

FILETIME UnpackFt(uint64_t v)
{
    FILETIME ft{};
    ft.dwLowDateTime = static_cast<DWORD>(v & 0xFFFFFFFFULL);
    ft.dwHighDateTime = static_cast<DWORD>(v >> 32u);
    return ft;
}

bool LocalSystemTimeToUtcFileTime(const SYSTEMTIME& localSt, uint64_t& utcOut)
{
    FILETIME localFt{};
    FILETIME utcFt{};
    if (!SystemTimeToFileTime(&localSt, &localFt) || !LocalFileTimeToFileTime(&localFt, &utcFt))
        return false;
    utcOut = PackFt(utcFt);
    return true;
}

bool UtcFileTimeToLocalSystemTime(uint64_t utcFt, SYSTEMTIME& localStOut)
{
    const FILETIME ft = UnpackFt(utcFt);
    FILETIME localFt{};
    if (!FileTimeToLocalFileTime(&ft, &localFt))
        return false;
    return FileTimeToSystemTime(&localFt, &localStOut) != FALSE;
}

bool ParseByteAmount(std::wstring_view raw, uint64_t& bytesOut)
{
    if (raw.empty())
        return false;
    size_t i = 0;
    uint64_t whole = 0;
    bool hasDigits = false;
    while (i < raw.size() && raw[i] >= L'0' && raw[i] <= L'9') {
        hasDigits = true;
        const auto digit = static_cast<uint64_t>(raw[i] - L'0');
        if (whole > ((std::numeric_limits<uint64_t>::max)() - digit) / 10ULL)
            return false;
        whole = whole * 10ULL + digit;
        ++i;
    }

    double frac = 0.0;
    if (i < raw.size() && raw[i] == L'.') {
        ++i;
        double scale = 0.1;
        while (i < raw.size() && raw[i] >= L'0' && raw[i] <= L'9') {
            hasDigits = true;
            frac += static_cast<double>(raw[i] - L'0') * scale;
            scale *= 0.1;
            ++i;
        }
    }
    if (!hasDigits)
        return false;

    const std::wstring_view unit = raw.substr(i);
    uint64_t mult = 1ULL;
    if (unit.empty() || unit == L"b") {
        mult = 1ULL;
    } else if (unit == L"k" || unit == L"kb" || unit == L"kib") {
        mult = 1024ULL;
    } else if (unit == L"m" || unit == L"mb" || unit == L"mib") {
        mult = 1024ULL * 1024ULL;
    } else if (unit == L"g" || unit == L"gb" || unit == L"gib") {
        mult = 1024ULL * 1024ULL * 1024ULL;
    } else if (unit == L"t" || unit == L"tb" || unit == L"tib") {
        mult = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
    } else {
        return false;
    }

    if (whole > (std::numeric_limits<uint64_t>::max)() / mult)
        return false;
    const uint64_t base = whole * mult;
    const auto extra = static_cast<uint64_t>(std::llround(frac * static_cast<double>(mult)));
    if (extra > (std::numeric_limits<uint64_t>::max)() - base)
        return false;
    bytesOut = base + extra;
    return true;
}

bool TryParseSizePreset(std::wstring_view folded, bool negated, SizeFilter& out)
{
    constexpr uint64_t kKb = 1024ULL;
    constexpr uint64_t kMb = 1024ULL * 1024ULL;
    out = SizeFilter{};
    out.negated = negated;
    if (folded == L"empty") {
        out.hasMin = true;
        out.hasMax = true;
        out.minBytes = 0;
        out.maxBytes = 0;
        return true;
    }
    if (folded == L"tiny") {
        out.hasMin = true;
        out.hasMax = true;
        out.minBytes = 0;
        out.maxBytes = 10ULL * kKb;
        return true;
    }
    if (folded == L"small") {
        out.hasMin = true;
        out.hasMax = true;
        out.minBytes = 10ULL * kKb + 1ULL;
        out.maxBytes = 100ULL * kKb;
        return true;
    }
    if (folded == L"medium") {
        out.hasMin = true;
        out.hasMax = true;
        out.minBytes = 100ULL * kKb + 1ULL;
        out.maxBytes = kMb;
        return true;
    }
    if (folded == L"large") {
        out.hasMin = true;
        out.hasMax = true;
        out.minBytes = kMb + 1ULL;
        out.maxBytes = 16ULL * kMb;
        return true;
    }
    if (folded == L"huge") {
        out.hasMin = true;
        out.hasMax = true;
        out.minBytes = 16ULL * kMb + 1ULL;
        out.maxBytes = 128ULL * kMb;
        return true;
    }
    if (folded == L"gigantic") {
        out.hasMin = true;
        out.minBytes = 128ULL * kMb + 1ULL;
        return true;
    }
    return false;
}

bool ParseUintPrefix(std::wstring_view s, size_t& pos, uint64_t& valOut)
{
    size_t i = pos;
    uint64_t v = 0;
    while (i < s.size() && s[i] >= L'0' && s[i] <= L'9') {
        const auto d = static_cast<uint64_t>(s[i] - L'0');
        if (v > ((std::numeric_limits<uint64_t>::max)() - d) / 10ULL)
            return false;
        v = v * 10ULL + d;
        ++i;
    }
    if (i == pos)
        return false;
    pos = i;
    valOut = v;
    return true;
}

bool ParseDurationTicks(std::wstring_view text, uint64_t& ticksOut)
{
    if (text.starts_with(L"last") || text.starts_with(L"past"))
        text.remove_prefix(4);

    size_t pos = 0;
    uint64_t count = 0;
    if (!ParseUintPrefix(text, pos, count) || count == 0)
        return false;

    const std::wstring_view unit = text.substr(pos);
    uint64_t unitTicks = 0;
    if (unit == L"min" || unit == L"mins" || unit == L"minute" || unit == L"minutes")
        unitTicks = kTicksPerMinute;
    else if (unit == L"h" || unit == L"hr" || unit == L"hrs" || unit == L"hour" || unit == L"hours")
        unitTicks = kTicksPerHour;
    else if (unit == L"d" || unit == L"day" || unit == L"days")
        unitTicks = kTicksPerDay;
    else if (unit == L"w" || unit == L"wk" || unit == L"wks" || unit == L"week" || unit == L"weeks")
        unitTicks = 7ULL * kTicksPerDay;
    else if (unit == L"mo" || unit == L"mon" || unit == L"month" || unit == L"months")
        unitTicks = 30ULL * kTicksPerDay;
    else if (unit == L"y" || unit == L"yr" || unit == L"yrs" || unit == L"year" || unit == L"years")
        unitTicks = 365ULL * kTicksPerDay;
    else
        return false;

    if (count > (std::numeric_limits<uint64_t>::max)() / unitTicks)
        return false;
    ticksOut = count * unitTicks;
    return true;
}

bool ParseIsoDateBounds(std::wstring_view text, uint64_t& startUtcOut, uint64_t& endUtcOut)
{
    size_t pos = 0;
    uint64_t year = 0;
    if (!ParseUintPrefix(text, pos, year) || year < 1601 || year > 9999)
        return false;

    SYSTEMTIME stStart{};
    stStart.wYear = static_cast<WORD>(year);
    stStart.wMonth = 1;
    stStart.wDay = 1;

    SYSTEMTIME stNext{};
    if (pos == text.size()) {
        stNext.wYear = static_cast<WORD>(year + 1);
        stNext.wMonth = 1;
        stNext.wDay = 1;
    } else {
        if (text[pos] != L'-' && text[pos] != L'/')
            return false;
        ++pos;
        uint64_t month = 0;
        if (!ParseUintPrefix(text, pos, month) || month < 1 || month > 12)
            return false;
        stStart.wMonth = static_cast<WORD>(month);

        if (pos == text.size()) {
            stNext.wYear = static_cast<WORD>(month == 12 ? year + 1 : year);
            stNext.wMonth = static_cast<WORD>(month == 12 ? 1 : month + 1);
            stNext.wDay = 1;
        } else {
            if (text[pos] != L'-' && text[pos] != L'/')
                return false;
            ++pos;
            uint64_t day = 0;
            if (!ParseUintPrefix(text, pos, day) || day < 1 || day > 31 || pos != text.size())
                return false;
            stStart.wDay = static_cast<WORD>(day);
            uint64_t startFt = 0;
            if (!LocalSystemTimeToUtcFileTime(stStart, startFt))
                return false;
            startUtcOut = startFt;
            endUtcOut = startFt + kTicksPerDay - 1ULL;
            return true;
        }
    }

    uint64_t startFt = 0;
    uint64_t nextFt = 0;
    if (!LocalSystemTimeToUtcFileTime(stStart, startFt) || !LocalSystemTimeToUtcFileTime(stNext, nextFt) || nextFt == 0)
        return false;
    startUtcOut = startFt;
    endUtcOut = nextFt - 1ULL;
    return true;
}

bool TryParseDateKeyword(std::wstring_view folded, bool negated, DateFilter& out)
{
    out = DateFilter{};
    out.negated = negated;
    if (folded == L"today") {
        out.kind = DateFilterKind::Today;
        return true;
    }
    if (folded == L"yesterday") {
        out.kind = DateFilterKind::Yesterday;
        return true;
    }
    if (folded == L"thisweek" || folded == L"week") {
        out.kind = DateFilterKind::ThisWeek;
        return true;
    }
    if (folded == L"thismonth" || folded == L"month") {
        out.kind = DateFilterKind::ThisMonth;
        return true;
    }
    if (folded == L"thisyear" || folded == L"year") {
        out.kind = DateFilterKind::ThisYear;
        return true;
    }
    return false;
}

ResolvedDateFilter ResolveSingleDateFilter(const DateFilter& f, uint64_t nowFileTime)
{
    ResolvedDateFilter res{};
    res.negated = f.negated;
    if (f.kind == DateFilterKind::AbsoluteRange) {
        res.minFileTime = f.minFileTime;
        res.maxFileTime = f.maxFileTime;
        res.hasMin = f.hasMin;
        res.hasMax = f.hasMax;
        return res;
    }
    if (f.kind == DateFilterKind::WithinDuration) {
        res.hasMin = true;
        res.minFileTime = nowFileTime > f.durationTicks ? (nowFileTime - f.durationTicks) : 0ULL;
        return res;
    }
    if (f.kind == DateFilterKind::OlderThan) {
        res.hasMax = true;
        res.maxFileTime = nowFileTime > f.durationTicks ? (nowFileTime - f.durationTicks) : 0ULL;
        return res;
    }

    SYSTEMTIME localNow{};
    if (!UtcFileTimeToLocalSystemTime(nowFileTime, localNow))
        return res;

    SYSTEMTIME dayStart = localNow;
    dayStart.wHour = 0;
    dayStart.wMinute = 0;
    dayStart.wSecond = 0;
    dayStart.wMilliseconds = 0;
    uint64_t todayStartUtc = 0;
    if (!LocalSystemTimeToUtcFileTime(dayStart, todayStartUtc))
        return res;

    if (f.kind == DateFilterKind::Today) {
        res.hasMin = true;
        res.minFileTime = todayStartUtc;
    } else if (f.kind == DateFilterKind::Yesterday) {
        res.hasMin = true;
        res.hasMax = true;
        res.minFileTime = todayStartUtc > kTicksPerDay ? (todayStartUtc - kTicksPerDay) : 0ULL;
        res.maxFileTime = todayStartUtc > 0 ? (todayStartUtc - 1ULL) : 0ULL;
    } else if (f.kind == DateFilterKind::ThisWeek) {
        const uint64_t daysBack = localNow.wDayOfWeek; // Sunday = 0 .. Saturday = 6
        const uint64_t backTicks = daysBack * kTicksPerDay;
        res.hasMin = true;
        res.minFileTime = todayStartUtc > backTicks ? (todayStartUtc - backTicks) : 0ULL;
    } else if (f.kind == DateFilterKind::ThisMonth) {
        dayStart.wDay = 1;
        uint64_t monthStartUtc = 0;
        if (LocalSystemTimeToUtcFileTime(dayStart, monthStartUtc)) {
            res.hasMin = true;
            res.minFileTime = monthStartUtc;
        }
    } else if (f.kind == DateFilterKind::ThisYear) {
        dayStart.wMonth = 1;
        dayStart.wDay = 1;
        uint64_t yearStartUtc = 0;
        if (LocalSystemTimeToUtcFileTime(dayStart, yearStartUtc)) {
            res.hasMin = true;
            res.minFileTime = yearStartUtc;
        }
    }
    return res;
}

} // namespace

bool ParseSizeFilter(std::wstring_view body, bool negated, SizeFilter& out)
{
    out = SizeFilter{};
    if (body.empty())
        return false;
    const std::wstring folded = FoldString(body);
    const std::wstring_view view(folded);
    if (TryParseSizePreset(view, negated, out))
        return true;

    out.negated = negated;
    if (const size_t dots = view.find(L".."); dots != std::wstring_view::npos) {
        const std::wstring_view lhs = view.substr(0, dots);
        const std::wstring_view rhs = view.substr(dots + 2);
        if (lhs.empty() && rhs.empty())
            return false;
        if (!lhs.empty()) {
            if (!ParseByteAmount(lhs, out.minBytes))
                return false;
            out.hasMin = true;
        }
        if (!rhs.empty()) {
            if (!ParseByteAmount(rhs, out.maxBytes))
                return false;
            out.hasMax = true;
        }
        return true;
    }

    if (view.starts_with(L">=")) {
        uint64_t val = 0;
        if (!ParseByteAmount(view.substr(2), val))
            return false;
        out.hasMin = true;
        out.minBytes = val;
        return true;
    }
    if (view.starts_with(L"<=")) {
        uint64_t val = 0;
        if (!ParseByteAmount(view.substr(2), val))
            return false;
        out.hasMax = true;
        out.maxBytes = val;
        return true;
    }
    if (view.front() == L'>') {
        uint64_t val = 0;
        if (!ParseByteAmount(view.substr(1), val))
            return false;
        out.hasMin = true;
        if (val == (std::numeric_limits<uint64_t>::max)()) {
            out.minBytes = val;
            out.maxBytes = 0;
            out.hasMax = true;
        } else {
            out.minBytes = val + 1ULL;
        }
        return true;
    }
    if (view.front() == L'<') {
        uint64_t val = 0;
        if (!ParseByteAmount(view.substr(1), val))
            return false;
        out.hasMax = true;
        if (val == 0) {
            out.hasMin = true;
            out.minBytes = 1;
            out.maxBytes = 0;
        } else {
            out.maxBytes = val - 1ULL;
        }
        return true;
    }

    const std::wstring_view exactBody = view.front() == L'=' ? view.substr(1) : view;
    uint64_t val = 0;
    if (!ParseByteAmount(exactBody, val))
        return false;
    out.hasMin = true;
    out.hasMax = true;
    out.minBytes = val;
    out.maxBytes = val;
    return true;
}

bool ParseDateFilter(std::wstring_view body, bool negated, DateFilter& out)
{
    out = DateFilter{};
    if (body.empty())
        return false;
    const std::wstring folded = FoldString(body);
    const std::wstring_view view(folded);
    if (TryParseDateKeyword(view, negated, out))
        return true;

    out.negated = negated;
    if (const size_t dots = view.find(L".."); dots != std::wstring_view::npos) {
        const std::wstring_view lhs = view.substr(0, dots);
        const std::wstring_view rhs = view.substr(dots + 2);
        if (lhs.empty() && rhs.empty())
            return false;
        out.kind = DateFilterKind::AbsoluteRange;
        if (!lhs.empty()) {
            uint64_t s = 0;
            uint64_t e = 0;
            if (!ParseIsoDateBounds(lhs, s, e))
                return false;
            out.hasMin = true;
            out.minFileTime = s;
        }
        if (!rhs.empty()) {
            uint64_t s = 0;
            uint64_t e = 0;
            if (!ParseIsoDateBounds(rhs, s, e))
                return false;
            out.hasMax = true;
            out.maxFileTime = e;
        }
        return true;
    }

    bool gt = false;
    bool lt = false;
    bool eq = false;
    std::wstring_view expr = view;
    if (expr.starts_with(L">=")) {
        gt = true;
        eq = true;
        expr.remove_prefix(2);
    } else if (expr.starts_with(L"<=")) {
        lt = true;
        eq = true;
        expr.remove_prefix(2);
    } else if (expr.front() == L'>') {
        gt = true;
        expr.remove_prefix(1);
    } else if (expr.front() == L'<') {
        lt = true;
        expr.remove_prefix(1);
    } else if (expr.front() == L'=') {
        eq = true;
        expr.remove_prefix(1);
    }

    uint64_t durTicks = 0;
    if (ParseDurationTicks(expr, durTicks)) {
        out.durationTicks = durTicks;
        // "dm:7d" or "dm:<7d" means within the last 7 days; "dm:>7d" means older than 7 days.
        out.kind = gt ? DateFilterKind::OlderThan : DateFilterKind::WithinDuration;
        return true;
    }

    uint64_t s = 0;
    uint64_t e = 0;
    if (!ParseIsoDateBounds(expr, s, e))
        return false;
    out.kind = DateFilterKind::AbsoluteRange;
    if (gt) {
        out.hasMin = true;
        out.minFileTime = eq ? s : (e + 1ULL);
    } else if (lt) {
        out.hasMax = true;
        out.maxFileTime = eq ? e : (s > 0 ? s - 1ULL : 0ULL);
    } else {
        out.hasMin = true;
        out.hasMax = true;
        out.minFileTime = s;
        out.maxFileTime = e;
    }
    return true;
}

std::vector<ResolvedDateFilter> ResolveDateFilters(const std::vector<DateFilter>& filters, uint64_t nowFileTime)
{
    std::vector<ResolvedDateFilter> out;
    out.reserve(filters.size());
    for (const DateFilter& f : filters)
        out.push_back(ResolveSingleDateFilter(f, nowFileTime));
    return out;
}

bool MatchesSizeFilters(const VolumeStore& store, uint32_t recordIndex, bool isFolder, const std::vector<SizeFilter>& filters)
{
    return std::ranges::all_of(filters, [&store, recordIndex, isFolder](const SizeFilter& f) {
        if (isFolder || !store.HasSizeAt(recordIndex))
            return f.negated;
        const uint64_t sz = store.SizeAt(recordIndex);
        const bool inRange = (!f.hasMin || sz >= f.minBytes) && (!f.hasMax || sz <= f.maxBytes);
        return inRange != f.negated;
    });
}

bool MatchesDateFilters(uint64_t lastWrite, const std::vector<ResolvedDateFilter>& filters)
{
    return std::ranges::all_of(filters, [lastWrite](const ResolvedDateFilter& f) {
        if (lastWrite == 0)
            return f.negated;
        const bool inRange = (!f.hasMin || lastWrite >= f.minFileTime) && (!f.hasMax || lastWrite <= f.maxFileTime);
        return inRange != f.negated;
    });
}

} // namespace atrium::index
