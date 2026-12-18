#include "shell/organize/organize_dispatch.h"

#include "log.h"

namespace to {
namespace organize {

void LogSehDrop(unsigned exceptionCode, UINT msg, WPARAM wp, LPARAM lp)
{
    Log(L"fence mouse: seh 0x%08x msg 0x%04x wp 0x%llx lp 0x%llx", exceptionCode, unsigned(msg), (unsigned long long)wp,
        (unsigned long long)lp);
}

} // namespace organize
} // namespace to
