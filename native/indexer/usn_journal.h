// Live NTFS USN journal reader, startup replay, and record-application helpers.
#pragma once

#include "ntfs_volume.h"
#include "volume_store.h"

#include <windows.h>

#include <cstdint>
#include <vector>

namespace atrium::index {

enum class UsnReadStatus {
    Ok,             // One or more USN records returned and nextUsn advanced
    CaughtUp,       // No new records available (or wait timeout elapsed)
    JournalInvalid, // Journal ID changed, deleted, wrapped (ERROR_JOURNAL_ENTRY_DELETED), or inactive
    Cancelled,      // stopEvent signaled
    Error,          // Other Win32 I/O error
};

struct UsnBatchResult {
    UsnReadStatus status = UsnReadStatus::Error;
    int64_t nextUsn = 0;
    DWORD win32Error = ERROR_SUCCESS;
    std::vector<uint8_t> backingBuffer;
    std::vector<ParsedUsnRecord> records;
};

// Applies a single parsed USN record (create/delete/rename/hard-link/modify/close) to store.
// When probeDiskOnHardLinkChange is true (live volume), verifies on-disk existence on HARD_LINK_CHANGE|CLOSE
// to distinguish unlinking one hard link from closing a newly added hard link.
// Returns true if the store was mutated.
bool ApplyUsnRecord(VolumeStore& store, const ParsedUsnRecord& rec, bool probeDiskOnHardLinkChange = false);

// Reads a single batch of USN records via overlapped FSCTL_READ_USN_JOURNAL.
UsnReadStatus ReadUsnJournalBatch(HANDLE overlappedVolumeHandle, OVERLAPPED& ov, HANDLE stopEvent, uint64_t journalId, int64_t startUsn, bool waitForChanges,
                                  DWORD waitTimeoutMs, UsnBatchResult& out);

// Validates that journalId and nextUsnInOut are still live on the volume and replays all events up to present.
UsnReadStatus ReplayUsnJournalToPresent(HANDLE overlappedVolumeHandle, OVERLAPPED& ov, HANDLE stopEvent, VolumeStore& store, uint64_t journalId,
                                        int64_t& nextUsnInOut, DWORD* errorOut = nullptr);

} // namespace atrium::index
