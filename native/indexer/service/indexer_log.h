// Size-capped UTF-8 file logger for AtriumIndexer.exe (indexer.log beside the index, DefaultCacheDirectory).
#pragma once

#include <string>
#include <string_view>

namespace atrium::index {

void InitIndexerLog(std::wstring_view logDir, bool mirrorToConsole);
void WriteIndexerLog(std::wstring_view message);
void CloseIndexerLog();

} // namespace atrium::index
