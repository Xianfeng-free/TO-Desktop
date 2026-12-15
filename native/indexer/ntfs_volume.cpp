#include "ntfs_volume.h"

#include "device_notify.h"
#include "mft_parser.h"

#include <winioctl.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <vector>

namespace atrium::index {

namespace {

constexpr DWORD kEnumBufferBytes = 256u * 1024u;

struct ScopedHandle {
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit ScopedHandle(HANDLE h) : handle(h) {}
    ~ScopedHandle()
    {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr)
            CloseHandle(handle);
    }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    bool Valid() const { return handle != INVALID_HANDLE_VALUE && handle != nullptr; }
};

struct ScopedBackgroundIo {
    bool active = false;
    explicit ScopedBackgroundIo(bool enable)
    {
        if (enable)
            active = SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != FALSE;
    }
    ~ScopedBackgroundIo()
    {
        if (active)
            SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    }
    ScopedBackgroundIo(const ScopedBackgroundIo&) = delete;
    ScopedBackgroundIo& operator=(const ScopedBackgroundIo&) = delete;
};

struct ScopedSuppressErrorDialogs {
    DWORD previous = 0;
    bool restored = false;
    ScopedSuppressErrorDialogs() : restored(SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &previous) != FALSE) {}
    ~ScopedSuppressErrorDialogs()
    {
        if (restored)
            SetThreadErrorMode(previous, nullptr);
    }
    ScopedSuppressErrorDialogs(const ScopedSuppressErrorDialogs&) = delete;
    ScopedSuppressErrorDialogs& operator=(const ScopedSuppressErrorDialogs&) = delete;
};

bool IsStopSignaled(HANDLE stopEvent) { return stopEvent != nullptr && WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT; }

bool ParseUsnRecordV2(const uint8_t* data, size_t recordLen, ParsedUsnRecord& out)
{
    if (recordLen < offsetof(USN_RECORD_V2, FileName))
        return false;
    USN_RECORD_V2 rec{};
    std::memcpy(&rec, data, offsetof(USN_RECORD_V2, FileName));
    if (rec.FileNameLength == 0 || (rec.FileNameLength & 1u) != 0)
        return false;
    if (rec.FileNameOffset < offsetof(USN_RECORD_V2, FileName))
        return false;
    if (static_cast<size_t>(rec.FileNameOffset) + rec.FileNameLength > recordLen)
        return false;

    out.frn = rec.FileReferenceNumber;
    out.parentFrn = rec.ParentFileReferenceNumber;
    out.usn = rec.Usn;
    out.timeStamp = rec.TimeStamp.QuadPart > 0 ? static_cast<uint64_t>(rec.TimeStamp.QuadPart) : 0ULL;
    out.reason = rec.Reason;
    out.fileAttributes = rec.FileAttributes;
    out.fileName = std::wstring_view(reinterpret_cast<const wchar_t*>(data + rec.FileNameOffset), rec.FileNameLength / sizeof(wchar_t));
    return true;
}

bool ParseUsnRecordV3(const uint8_t* data, size_t recordLen, ParsedUsnRecord& out)
{
    if (recordLen < offsetof(USN_RECORD_V3, FileName))
        return false;
    USN_RECORD_V3 rec{};
    std::memcpy(&rec, data, offsetof(USN_RECORD_V3, FileName));
    if (rec.FileNameLength == 0 || (rec.FileNameLength & 1u) != 0)
        return false;
    if (rec.FileNameOffset < offsetof(USN_RECORD_V3, FileName))
        return false;
    if (static_cast<size_t>(rec.FileNameOffset) + rec.FileNameLength > recordLen)
        return false;

    std::memcpy(&out.frn, rec.FileReferenceNumber.Identifier, sizeof(uint64_t));
    std::memcpy(&out.parentFrn, rec.ParentFileReferenceNumber.Identifier, sizeof(uint64_t));
    out.usn = rec.Usn;
    out.timeStamp = rec.TimeStamp.QuadPart > 0 ? static_cast<uint64_t>(rec.TimeStamp.QuadPart) : 0ULL;
    out.reason = rec.Reason;
    out.fileAttributes = rec.FileAttributes;
    out.fileName = std::wstring_view(reinterpret_cast<const wchar_t*>(data + rec.FileNameOffset), rec.FileNameLength / sizeof(wchar_t));
    return true;
}

bool CallEnumUsnData(HANDLE volumeHandle, uint64_t startFrn, int64_t highUsn, bool& useV1, std::vector<uint8_t>& buffer, DWORD& bytesReturned, DWORD& errorOut)
{
    bytesReturned = 0;
    errorOut = ERROR_SUCCESS;
    if (useV1) {
        MFT_ENUM_DATA_V1 med{};
        med.StartFileReferenceNumber = startFrn;
        med.LowUsn = 0;
        med.HighUsn = highUsn;
        med.MinMajorVersion = 2;
        med.MaxMajorVersion = 3;
        if (DeviceIoControl(volumeHandle, FSCTL_ENUM_USN_DATA, &med, sizeof(med), buffer.data(), static_cast<DWORD>(buffer.size()), &bytesReturned, nullptr))
            return true;
        errorOut = GetLastError();
        if (errorOut != ERROR_INVALID_PARAMETER)
            return false;
        useV1 = false;
    }

    MFT_ENUM_DATA_V0 med0{};
    med0.StartFileReferenceNumber = startFrn;
    med0.LowUsn = 0;
    med0.HighUsn = highUsn;
    if (DeviceIoControl(volumeHandle, FSCTL_ENUM_USN_DATA, &med0, sizeof(med0), buffer.data(), static_cast<DWORD>(buffer.size()), &bytesReturned, nullptr))
        return true;
    errorOut = GetLastError();
    return false;
}

void IngestEnumChunk(const uint8_t* buffer, DWORD bytesReturned, VolumeStore& storeOut)
{
    size_t offset = sizeof(USN);
    while (offset < bytesReturned) {
        ParsedUsnRecord rec{};
        uint32_t recLen = 0;
        if (!ParseUsnRecord(buffer + offset, bytesReturned - offset, rec, recLen))
            break;
        if (!rec.IsMetafile() && !rec.fileName.empty()) {
            const uint8_t flags = FlagsFromWin32Attributes(rec.fileAttributes, false);
            storeOut.Upsert(rec.frn, rec.parentFrn, rec.fileName, flags, 0, rec.timeStamp);
        }
        offset += recLen;
    }
}

bool EnumerateNtfsVolumeUsnFallback(HANDLE volumeHandle, wchar_t driveLetter, uint64_t rootFrn, uint32_t volumeSerial, int64_t highUsn, HANDLE stopEvent,
                                    VolumeStore& storeOut, bool& cancelledOut, DWORD& errorOut)
{
    cancelledOut = false;
    errorOut = ERROR_SUCCESS;

    std::wstring root = L"X:";
    root[0] = driveLetter;
    storeOut.Reset(root, rootFrn, volumeSerial);
    storeOut.Reserve(131072);
    storeOut.BeginBulkBuild(131072);

    std::vector<uint8_t> buffer(kEnumBufferBytes);
    uint64_t startFrn = 0;
    bool useV1 = true;

    for (;;) {
        if (IsStopSignaled(stopEvent)) {
            cancelledOut = true;
            errorOut = ERROR_CANCELLED;
            return false;
        }
        DWORD bytesReturned = 0;
        DWORD err = ERROR_SUCCESS;
        if (!CallEnumUsnData(volumeHandle, startFrn, highUsn, useV1, buffer, bytesReturned, err)) {
            if (err == ERROR_HANDLE_EOF)
                break;
            errorOut = err;
            return false;
        }
        if (bytesReturned <= sizeof(USN))
            break;

        IngestEnumChunk(buffer.data(), bytesReturned, storeOut);

        uint64_t nextStartFrn = 0;
        std::memcpy(&nextStartFrn, buffer.data(), sizeof(nextStartFrn));
        if (nextStartFrn == startFrn)
            break;
        startFrn = nextStartFrn;
    }

    storeOut.FinishBulkBuild();
    return true;
}

void SortHitsAfterLazyStat(std::vector<SearchHit>& hits, bool sortNewestFirst)
{
    std::ranges::sort(hits, [sortNewestFirst](const SearchHit& a, const SearchHit& b) {
        if (sortNewestFirst && a.lastWrite != b.lastWrite)
            return a.lastWrite > b.lastWrite;
        if (a.score != b.score)
            return a.score > b.score;
        if (a.lastWrite != b.lastWrite)
            return a.lastWrite > b.lastWrite;
        if (a.path.size() != b.path.size())
            return a.path.size() < b.path.size();
        return CompareStringOrdinal(a.path.data(), static_cast<int>(a.path.size()), b.path.data(), static_cast<int>(b.path.size()), TRUE) == CSTR_LESS_THAN;
    });
}

void RecordTopScore(std::vector<int32_t>& topScores, size_t targetResults, int32_t score)
{
    if (targetResults == 0)
        return;
    if (topScores.size() < targetResults) {
        topScores.push_back(score);
        std::ranges::push_heap(topScores, std::greater<>{});
    } else if (score > topScores.front()) {
        std::ranges::pop_heap(topScores, std::greater<>{});
        topScores.back() = score;
        std::ranges::push_heap(topScores, std::greater<>{});
    }
}

bool IsAsciiDriveLetter(wchar_t driveLetter) { return (driveLetter >= L'A' && driveLetter <= L'Z') || (driveLetter >= L'a' && driveLetter <= L'z'); }

} // namespace

bool IsVolumeEligible(UINT driveType, bool isUsbBus, std::wstring_view fileSystem, const VolumeEligibilityPolicy& policy)
{
    if (fileSystem.empty())
        return false;
    if (driveType == DRIVE_REMOTE || driveType == DRIVE_CDROM || driveType == DRIVE_RAMDISK || driveType == DRIVE_UNKNOWN || driveType == DRIVE_NO_ROOT_DIR)
        return false;

    const bool isRemovableOrUsb = (driveType == DRIVE_REMOVABLE) || (driveType == DRIVE_FIXED && isUsbBus);
    if (isRemovableOrUsb) {
        if (!policy.indexRemovable)
            return false;
        return EqualsFolded(fileSystem, L"ntfs") || EqualsFolded(fileSystem, L"exfat");
    }
    return driveType == DRIVE_FIXED;
}

bool IsDriveOnUsbBus(wchar_t driveLetter)
{
    const std::wstring devicePath = VolumeDevicePath(driveLetter);
    const ScopedHandle volume(CreateFileW(devicePath.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!volume.Valid())
        return false;

    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    STORAGE_DESCRIPTOR_HEADER header{};
    DWORD bytes = 0;
    if (!DeviceIoControl(volume.handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &header, sizeof(header), &bytes, nullptr) ||
        bytes < sizeof(header) || header.Size < sizeof(STORAGE_DEVICE_DESCRIPTOR) || header.Size > 65536u) {
        return false;
    }

    std::vector<uint8_t> buffer(header.Size);
    if (!DeviceIoControl(volume.handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), buffer.data(), static_cast<DWORD>(buffer.size()), &bytes,
                         nullptr) ||
        bytes < offsetof(STORAGE_DEVICE_DESCRIPTOR, RawDeviceProperties)) {
        return false;
    }
    const auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buffer.data());
    return desc->BusType == BusTypeUsb;
}

bool ProbeVolumeByDriveLetter(wchar_t driveLetter, const VolumeEligibilityPolicy& policy, VolumeInfo& out)
{
    out = {};
    if (!IsAsciiDriveLetter(driveLetter))
        return false;

    const ScopedSuppressErrorDialogs suppressDialogs;
    std::wstring root = L"X:\\";
    root[0] = (driveLetter >= L'a' && driveLetter <= L'z') ? static_cast<wchar_t>(driveLetter - (L'a' - L'A')) : driveLetter;

    const UINT driveType = GetDriveTypeW(root.c_str());
    if (driveType != DRIVE_FIXED && driveType != DRIVE_REMOVABLE)
        return false;

    const bool isUsbBus = (driveType == DRIVE_FIXED) ? IsDriveOnUsbBus(root[0]) : true;
    if ((driveType == DRIVE_REMOVABLE || isUsbBus) && !policy.indexRemovable)
        return false;

    DWORD serial = 0;
    wchar_t fsName[64]{};
    if (!GetVolumeInformationW(root.c_str(), nullptr, 0, &serial, nullptr, nullptr, fsName, static_cast<DWORD>(std::size(fsName))))
        return false;

    if (!IsVolumeEligible(driveType, isUsbBus, fsName, policy))
        return false;

    out.driveLetter = root[0];
    out.rootPath = std::move(root);
    out.fileSystem = fsName;
    out.serialNumber = serial;
    out.isNtfs = EqualsFolded(out.fileSystem, L"ntfs");
    out.isFixed = (driveType == DRIVE_FIXED);
    out.isRemovable = (driveType == DRIVE_REMOVABLE) || isUsbBus;
    return true;
}

std::vector<VolumeInfo> EnumerateIndexableVolumes(const VolumeEligibilityPolicy& policy)
{
    std::vector<VolumeInfo> volumes;
    const ScopedSuppressErrorDialogs suppressDialogs;
    const DWORD needed = GetLogicalDriveStringsW(0, nullptr);
    if (needed == 0)
        return volumes;

    std::wstring buf(static_cast<size_t>(needed) + 1, L'\0');
    const DWORD written = GetLogicalDriveStringsW(needed, buf.data());
    if (written == 0)
        return volumes;

    size_t pos = 0;
    while (pos < written && buf[pos] != L'\0') {
        const wchar_t* root = buf.data() + pos;
        const size_t len = wcslen(root);
        pos += len + 1;
        if (len < 2 || root[1] != L':')
            continue;
        VolumeInfo info;
        if (ProbeVolumeByDriveLetter(root[0], policy, info))
            volumes.push_back(std::move(info));
    }
    return volumes;
}

std::vector<VolumeInfo> EnumerateFixedVolumes()
{
    std::vector<VolumeInfo> volumes;
    const ScopedSuppressErrorDialogs suppressDialogs;
    const DWORD needed = GetLogicalDriveStringsW(0, nullptr);
    if (needed == 0)
        return volumes;

    std::wstring buf(static_cast<size_t>(needed) + 1, L'\0');
    const DWORD written = GetLogicalDriveStringsW(needed, buf.data());
    if (written == 0)
        return volumes;

    size_t pos = 0;
    while (pos < written && buf[pos] != L'\0') {
        const wchar_t* root = buf.data() + pos;
        const size_t len = wcslen(root);
        pos += len + 1;
        if (len < 2 || root[1] != L':')
            continue;
        if (GetDriveTypeW(root) != DRIVE_FIXED)
            continue;

        DWORD serial = 0;
        wchar_t fsName[64]{};
        if (!GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, fsName, static_cast<DWORD>(std::size(fsName))))
            continue;

        VolumeInfo info;
        info.driveLetter = root[0];
        info.rootPath = root;
        info.fileSystem = fsName;
        info.serialNumber = serial;
        info.isNtfs = EqualsFolded(info.fileSystem, L"ntfs");
        info.isFixed = true;
        info.isRemovable = IsDriveOnUsbBus(info.driveLetter);
        volumes.push_back(std::move(info));
    }
    return volumes;
}

bool IsProcessElevated()
{
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken))
        return false;
    const ScopedHandle token(rawToken);
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    if (!GetTokenInformation(token.handle, TokenElevation, &elevation, size, &size))
        return false;
    return elevation.TokenIsElevated != 0;
}

std::wstring VolumeDevicePath(wchar_t driveLetter)
{
    std::wstring path = L"\\\\.\\X:";
    path[4] = driveLetter;
    return path;
}

bool QueryVolumeSerial(wchar_t driveLetter, uint32_t& serialOut, DWORD* errorOut)
{
    std::wstring root = L"X:\\";
    root[0] = driveLetter;
    DWORD serial = 0;
    if (!GetVolumeInformationW(root.c_str(), nullptr, 0, &serial, nullptr, nullptr, nullptr, 0)) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }
    serialOut = serial;
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    return true;
}

bool QueryVolumeRootFrn(wchar_t driveLetter, uint64_t& rootFrnOut, DWORD* errorOut)
{
    std::wstring root = L"X:\\";
    root[0] = driveLetter;
    const ScopedHandle handle(
        CreateFileW(root.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle.Valid()) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle.handle, &info)) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }
    rootFrnOut = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    return true;
}

HANDLE OpenNtfsVolumeRead(wchar_t driveLetter, bool overlapped, DWORD* errorOut)
{
    const std::wstring devicePath = VolumeDevicePath(driveLetter);
    const DWORD flags = overlapped ? FILE_FLAG_OVERLAPPED : FILE_FLAG_SEQUENTIAL_SCAN;
    HANDLE handle =
        CreateFileW(devicePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, flags, nullptr);
    if (handle == INVALID_HANDLE_VALUE && errorOut)
        *errorOut = GetLastError();
    else if (errorOut)
        *errorOut = ERROR_SUCCESS;
    return handle;
}

bool QueryUsnJournal(HANDLE volumeHandle, UsnJournalInfo& infoOut, DWORD* errorOut)
{
    USN_JOURNAL_DATA_V0 data{};
    DWORD bytes = 0;
    if (!DeviceIoControl(volumeHandle, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &data, sizeof(data), &bytes, nullptr)) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }
    infoOut.journalId = data.UsnJournalID;
    infoOut.firstUsn = data.FirstUsn;
    infoOut.nextUsn = data.NextUsn;
    infoOut.lowestValidUsn = data.LowestValidUsn;
    infoOut.maxUsn = data.MaxUsn;
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    return true;
}

bool QueryUsnJournal(HANDLE volumeHandle, OVERLAPPED& ov, HANDLE stopEvent, UsnJournalInfo& infoOut, DWORD* errorOut)
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    if (volumeHandle == INVALID_HANDLE_VALUE || volumeHandle == nullptr || ov.hEvent == nullptr) {
        if (errorOut)
            *errorOut = ERROR_INVALID_PARAMETER;
        return false;
    }
    if (IsStopSignaled(stopEvent)) {
        if (errorOut)
            *errorOut = ERROR_OPERATION_ABORTED;
        return false;
    }

    HANDLE ev = ov.hEvent;
    ov = {};
    ov.hEvent = ev;
    ResetEvent(ev);

    USN_JOURNAL_DATA_V0 data{};
    DWORD bytes = 0;
    if (!DeviceIoControl(volumeHandle, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &data, sizeof(data), nullptr, &ov)) {
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            if (errorOut)
                *errorOut = err;
            return false;
        }
        HANDLE handles[2] = {ev, stopEvent};
        const DWORD count = stopEvent != nullptr ? 2u : 1u;
        const DWORD wait = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
        if (wait != WAIT_OBJECT_0) {
            CancelIoEx(volumeHandle, &ov);
            GetOverlappedResult(volumeHandle, &ov, &bytes, TRUE);
            if (errorOut)
                *errorOut = (wait == WAIT_OBJECT_0 + 1) ? ERROR_OPERATION_ABORTED : GetLastError();
            return false;
        }
        if (!GetOverlappedResult(volumeHandle, &ov, &bytes, FALSE)) {
            if (errorOut)
                *errorOut = GetLastError();
            return false;
        }
    } else if (!GetOverlappedResult(volumeHandle, &ov, &bytes, FALSE)) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }

    if (bytes < sizeof(data)) {
        if (errorOut)
            *errorOut = ERROR_INVALID_DATA;
        return false;
    }

    infoOut.journalId = data.UsnJournalID;
    infoOut.firstUsn = data.FirstUsn;
    infoOut.nextUsn = data.NextUsn;
    infoOut.lowestValidUsn = data.LowestValidUsn;
    infoOut.maxUsn = data.MaxUsn;
    return true;
}

bool CreateUsnJournal(wchar_t driveLetter, uint64_t maxSizeBytes, uint64_t allocDeltaBytes, DWORD* errorOut)
{
    const std::wstring devicePath = VolumeDevicePath(driveLetter);
    const ScopedHandle handle(CreateFileW(devicePath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                          OPEN_EXISTING, 0, nullptr));
    if (!handle.Valid()) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }
    CREATE_USN_JOURNAL_DATA createData{};
    createData.MaximumSize = maxSizeBytes;
    createData.AllocationDelta = allocDeltaBytes;
    DWORD bytes = 0;
    if (!DeviceIoControl(handle.handle, FSCTL_CREATE_USN_JOURNAL, &createData, sizeof(createData), nullptr, 0, &bytes, nullptr)) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    return true;
}

bool ParseUsnRecord(const uint8_t* data, size_t remainingBytes, ParsedUsnRecord& out, uint32_t& recordLengthOut)
{
    out = {};
    recordLengthOut = 0;
    if (!data || remainingBytes < sizeof(USN_RECORD_COMMON_HEADER))
        return false;

    USN_RECORD_COMMON_HEADER hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.RecordLength < sizeof(USN_RECORD_COMMON_HEADER) || hdr.RecordLength > remainingBytes)
        return false;

    recordLengthOut = hdr.RecordLength;
    if (hdr.MajorVersion == 2)
        return ParseUsnRecordV2(data, hdr.RecordLength, out);
    if (hdr.MajorVersion == 3)
        return ParseUsnRecordV3(data, hdr.RecordLength, out);
    return false;
}

NtfsEnumResult EnumerateNtfsVolume(wchar_t driveLetter, VolumeStore& storeOut, const NtfsEnumOptions& options)
{
    NtfsEnumResult result{};
    const ScopedBackgroundIo bgIo(options.backgroundIoPriority);

    if (!QueryVolumeSerial(driveLetter, result.volumeSerial, &result.win32Error))
        return result;
    if (!QueryVolumeRootFrn(driveLetter, result.rootFrn, &result.win32Error))
        return result;

    // Declare DeviceHandleWatch BEFORE volume so volume closes BEFORE watch unregisters on eject/exit.
    DeviceHandleWatch deviceWatch;
    const ScopedHandle volume(OpenNtfsVolumeRead(driveLetter, false, &result.win32Error));
    if (!volume.Valid())
        return result;
    if (options.stopEvent != nullptr)
        deviceWatch.Start(volume.handle, options.stopEvent, options.onDeviceEvent);

    DWORD journalErr = ERROR_SUCCESS;
    bool hasJournal = QueryUsnJournal(volume.handle, result.journal, &journalErr);
    if (!hasJournal && journalErr == ERROR_JOURNAL_NOT_ACTIVE && options.allowCreateJournal) {
        if (CreateUsnJournal(driveLetter, 32ULL << 20, 4ULL << 20, &journalErr))
            hasJournal = QueryUsnJournal(volume.handle, result.journal, &journalErr);
    }

    bool enumerated = false;
    if (options.preferRawMft) {
        bool cancelled = false;
        DWORD mftErr = ERROR_SUCCESS;
        if (EnumerateNtfsVolumeRawMft(volume.handle, driveLetter, result.rootFrn, result.volumeSerial, options.stopEvent, storeOut, cancelled, mftErr)) {
            result.usedRawMft = true;
            enumerated = true;
        } else if (cancelled) {
            result.cancelled = true;
            result.win32Error = ERROR_CANCELLED;
            return result;
        }
    }

    if (!enumerated) {
        const int64_t highUsn = hasJournal ? result.journal.nextUsn : (std::numeric_limits<int64_t>::max)();
        bool cancelled = false;
        DWORD usnErr = ERROR_SUCCESS;
        if (!EnumerateNtfsVolumeUsnFallback(volume.handle, driveLetter, result.rootFrn, result.volumeSerial, highUsn, options.stopEvent, storeOut, cancelled,
                                            usnErr)) {
            result.cancelled = cancelled;
            result.win32Error = usnErr;
            return result;
        }
    }

    if (hasJournal)
        storeOut.SetJournalState(result.journal.journalId, result.journal.nextUsn);
    storeOut.ShrinkToFit();
    result.ok = true;
    result.win32Error = ERROR_SUCCESS;
    return result;
}

size_t PopulateLazyMetadata(std::vector<SearchHit>& hits, size_t maxToStat, uint64_t nowFileTime, size_t targetResults, bool sortNewestFirst)
{
    if (nowFileTime == 0) {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        nowFileTime = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    }

    constexpr int32_t kMaxRecencyBonus = 3000;
    constexpr int32_t kKnownMtimeSlack = 10;
    std::vector<int32_t> topScores;
    if (targetResults > 0)
        topScores.reserve(targetResults);

    size_t statted = 0;
    bool updatedAny = false;
    for (SearchHit& hit : hits) {
        if (hit.hasMetadata) {
            RecordTopScore(topScores, targetResults, hit.score);
            continue;
        }
        if (statted >= maxToStat || hit.path.empty())
            continue;
        if (!sortNewestFirst && targetResults > 0 && topScores.size() >= targetResults) {
            const int32_t kthScore = topScores.front();
            // Hits arrive sorted by score descending; if even +3000 cannot beat kthScore, no later hit can either.
            if (hit.score + kMaxRecencyBonus < kthScore)
                break;
            // If this hit already carries a compact mtime from USN or a prior lazy stat, its recency is already priced in.
            if (hit.lastWrite != 0 && hit.score + kKnownMtimeSlack < kthScore)
                continue;
        }

        WIN32_FILE_ATTRIBUTE_DATA attrs{};
        if (GetFileAttributesExW(hit.path.c_str(), GetFileExInfoStandard, &attrs)) {
            const int32_t prevBonus = ComputeRecencyBonus(hit.lastWrite, nowFileTime);
            hit.folder = (attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            hit.size = hit.folder ? 0 : ((static_cast<uint64_t>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow);
            hit.lastWrite = (static_cast<uint64_t>(attrs.ftLastWriteTime.dwHighDateTime) << 32) | attrs.ftLastWriteTime.dwLowDateTime;
            hit.score += ComputeRecencyBonus(hit.lastWrite, nowFileTime) - prevBonus;
            hit.hasMetadata = true;
            updatedAny = true;
        }
        RecordTopScore(topScores, targetResults, hit.score);
        ++statted;
    }

    if (updatedAny)
        SortHitsAfterLazyStat(hits, sortNewestFirst);
    return statted;
}

void WriteBackLazyMtimes(const std::vector<SearchHit>& hits, const std::vector<VolumeStore*>& stores)
{
    for (const SearchHit& hit : hits) {
        if (!hit.hasMetadata || hit.lastWrite == 0 || hit.volumeIndex >= stores.size())
            continue;
        VolumeStore* store = stores[hit.volumeIndex];
        if (store != nullptr)
            store->UpdateCompactMetadata(hit.frn, hit.size, hit.lastWrite);
    }
}

} // namespace atrium::index
