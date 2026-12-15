// NTFS volume discovery, MFT enumeration (FSCTL_ENUM_USN_DATA), USN record parsing, and lazy stat.
#pragma once

#include "query.h"
#include "volume_store.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace atrium::index {

struct VolumeInfo {
    wchar_t driveLetter = 0;
    std::wstring rootPath;   // e.g. L"C:\\"
    std::wstring fileSystem; // e.g. L"NTFS", L"ReFS", L"exFAT", L"FAT32"
    uint32_t serialNumber = 0;
    bool isNtfs = false;
    bool isFixed = false;
    bool isRemovable = false;
};

struct VolumeEligibilityPolicy {
    bool indexRemovable = true; // default ON for NTFS/exFAT USB disks; network shares always excluded
};

struct UsnJournalInfo {
    uint64_t journalId = 0;
    int64_t firstUsn = 0;
    int64_t nextUsn = 0;
    int64_t lowestValidUsn = 0;
    int64_t maxUsn = 0;
};

struct ParsedUsnRecord {
    uint64_t frn = 0;
    uint64_t parentFrn = 0;
    int64_t usn = 0;
    uint64_t timeStamp = 0;
    uint32_t reason = 0;
    uint32_t fileAttributes = 0;
    std::wstring_view fileName;

    bool IsMetafile() const { return (frn & 0x0000FFFFFFFFFFFFULL) < 16ULL; }
};

struct NtfsEnumOptions {
    bool allowCreateJournal = false;
    bool backgroundIoPriority = false;
    bool preferRawMft = true;
    HANDLE stopEvent = nullptr;
    std::function<void(bool queryRemove, bool failed)> onDeviceEvent;
};

struct NtfsEnumResult {
    bool ok = false;
    bool cancelled = false;
    bool usedRawMft = false;
    DWORD win32Error = ERROR_SUCCESS;
    UsnJournalInfo journal{};
    uint64_t rootFrn = 0;
    uint32_t volumeSerial = 0;
};

bool IsVolumeEligible(UINT driveType, bool isUsbBus, std::wstring_view fileSystem, const VolumeEligibilityPolicy& policy = {});
bool IsDriveOnUsbBus(wchar_t driveLetter);
bool ProbeVolumeByDriveLetter(wchar_t driveLetter, const VolumeEligibilityPolicy& policy, VolumeInfo& out);
std::vector<VolumeInfo> EnumerateIndexableVolumes(const VolumeEligibilityPolicy& policy = {});
std::vector<VolumeInfo> EnumerateFixedVolumes();
bool IsProcessElevated();
std::wstring VolumeDevicePath(wchar_t driveLetter);
bool QueryVolumeSerial(wchar_t driveLetter, uint32_t& serialOut, DWORD* errorOut = nullptr);
bool QueryVolumeRootFrn(wchar_t driveLetter, uint64_t& rootFrnOut, DWORD* errorOut = nullptr);
HANDLE OpenNtfsVolumeRead(wchar_t driveLetter, bool overlapped, DWORD* errorOut = nullptr);
bool QueryUsnJournal(HANDLE volumeHandle, UsnJournalInfo& infoOut, DWORD* errorOut = nullptr);
bool QueryUsnJournal(HANDLE volumeHandle, OVERLAPPED& ov, HANDLE stopEvent, UsnJournalInfo& infoOut, DWORD* errorOut = nullptr);
bool CreateUsnJournal(wchar_t driveLetter, uint64_t maxSizeBytes = 32ULL << 20, uint64_t allocDeltaBytes = 4ULL << 20, DWORD* errorOut = nullptr);

// Bounds-checked parser for USN_RECORD_V2 and USN_RECORD_V3 records in a raw kernel buffer.
bool ParseUsnRecord(const uint8_t* data, size_t remainingBytes, ParsedUsnRecord& out, uint32_t& recordLengthOut);

// Enumerates all records on an NTFS volume into storeOut via raw $MFT parsing, falling back to FSCTL_ENUM_USN_DATA.
NtfsEnumResult EnumerateNtfsVolume(wchar_t driveLetter, VolumeStore& storeOut, const NtfsEnumOptions& options = {});

// Lazily fetches file size and last-write FILETIME via GetFileAttributesExW for top hits lacking metadata,
// and re-sorts hits to incorporate the newly acquired recency bonus.
// When targetResults > 0, stops statting once remaining hits cannot enter the top targetResults.
// Returns the number of hits freshly statted on disk.
size_t PopulateLazyMetadata(std::vector<SearchHit>& hits, size_t maxToStat = 200, uint64_t nowFileTime = 0, size_t targetResults = 0,
                            bool sortNewestFirst = false);

// Writes back lazily statted timestamps into each corresponding VolumeStore's compact mtime array.
void WriteBackLazyMtimes(const std::vector<SearchHit>& hits, const std::vector<VolumeStore*>& stores);

} // namespace atrium::index
