// Everything-style size: and dm: (date modified) filter parsing and fast scan evaluation.
#pragma once

#include "query.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace atrium::index {

struct ResolvedDateFilter {
    uint64_t minFileTime = 0;
    uint64_t maxFileTime = 0xFFFFFFFFFFFFFFFFULL;
    bool hasMin = false;
    bool hasMax = false;
    bool negated = false;
};

// Parses the body after "size:" (e.g. ">10mb", "<=512kb", "1mb..50mb", "empty", "large").
bool ParseSizeFilter(std::wstring_view body, bool negated, SizeFilter& out);

// Parses the body after "dm:" (e.g. "today", "yesterday", "7d", "24h", "thisweek", ">2026-12-01", "2026-12-01..2026-12-08").
bool ParseDateFilter(std::wstring_view body, bool negated, DateFilter& out);

// Resolves relative DateFilters against nowFileTime into flat UTC FILETIME bounds once per query.
std::vector<ResolvedDateFilter> ResolveDateFilters(const std::vector<DateFilter>& filters, uint64_t nowFileTime);

// Hot-loop predicates evaluated per candidate record.
bool MatchesSizeFilters(const VolumeStore& store, uint32_t recordIndex, bool isFolder, const std::vector<SizeFilter>& filters);
bool MatchesDateFilters(uint64_t lastWrite, const std::vector<ResolvedDateFilter>& filters);

} // namespace atrium::index
