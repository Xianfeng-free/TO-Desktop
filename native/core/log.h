// Append-only log at %LOCALAPPDATA%\TO\logs\core.log, written by a thread of its own.
#pragma once

namespace to {

void Log(const wchar_t* format, ...);
bool FlushLog(unsigned long timeoutMs);
void ShutdownLog();

} // namespace to
