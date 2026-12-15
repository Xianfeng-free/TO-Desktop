#include "usn_journal.h"

#include <winioctl.h>

#include <cstring>

namespace atrium::index {

namespace {

constexpr DWORD kReadBufferBytes = 64u * 1024u;
constexpr DWORD kTrackedReasonMask = USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_OLD_NAME | USN_REASON_RENAME_NEW_NAME |
                                     USN_REASON_HARD_LINK_CHANGE | USN_REASON_CLOSE | USN_REASON_BASIC_INFO_CHANGE | USN_REASON_DATA_OVERWRITE |
                                     USN_REASON_DATA_EXTEND | USN_REASON_DATA_TRUNCATION;

bool IsJournalResetError(DWORD err)
{
    return err == ERROR_JOURNAL_ENTRY_DELETED || err == ERROR_JOURNAL_DELETE_IN_PROGRESS || err == ERROR_JOURNAL_NOT_ACTIVE || err == ERROR_INVALID_PARAMETER;
}

void ResetOverlapped(OVERLAPPED& ov)
{
    HANDLE ev = ov.hEvent;
    ov = {};
    ov.hEvent = ev;
    if (ev != nullptr)
        ResetEvent(ev);
}

bool WaitOverlappedIoctl(HANDLE volumeHandle, OVERLAPPED& ov, HANDLE stopEvent, DWORD waitTimeoutMs, DWORD& bytesOut, UsnReadStatus& statusOut, DWORD& errOut)
{
    HANDLE handles[2] = {ov.hEvent, stopEvent};
    const DWORD count = stopEvent != nullptr ? 2u : 1u;
    const DWORD wait = WaitForMultipleObjects(count, handles, FALSE, waitTimeoutMs);
    if (wait == WAIT_OBJECT_0) {
        if (GetOverlappedResult(volumeHandle, &ov, &bytesOut, FALSE))
            return true;
        errOut = GetLastError();
        statusOut = IsJournalResetError(errOut) ? UsnReadStatus::JournalInvalid : UsnReadStatus::Error;
        return false;
    }

    CancelIoEx(volumeHandle, &ov);
    DWORD cancelBytes = 0;
    const BOOL completed = GetOverlappedResult(volumeHandle, &ov, &cancelBytes, TRUE);
    if (wait == WAIT_TIMEOUT) {
        if (completed) {
            bytesOut = cancelBytes;
            return true;
        }
        statusOut = UsnReadStatus::CaughtUp;
        errOut = ERROR_SUCCESS;
        return false;
    }
    statusOut = UsnReadStatus::Cancelled;
    errOut = ERROR_OPERATION_ABORTED;
    return false;
}

void ParseUsnBatchBuffer(const std::vector<uint8_t>& buffer, DWORD bytesReturned, UsnBatchResult& out)
{
    out.records.clear();
    if (bytesReturned < sizeof(USN))
        return;
    std::memcpy(&out.nextUsn, buffer.data(), sizeof(out.nextUsn));
    size_t offset = sizeof(USN);
    while (offset < bytesReturned) {
        ParsedUsnRecord rec{};
        uint32_t recLen = 0;
        if (!ParseUsnRecord(buffer.data() + offset, bytesReturned - offset, rec, recLen))
            break;
        out.records.push_back(rec);
        offset += recLen;
    }
}

bool ApplyHardLinkChange(VolumeStore& store, const ParsedUsnRecord& rec, bool probeDiskOnHardLinkChange)
{
    if (rec.fileName.empty())
        return false;
    const uint32_t existingIdx = store.FindLinkIndex(rec.frn, rec.parentFrn, rec.fileName);
    if (existingIdx == kInvalidRecordIndex) {
        const uint8_t flags = FlagsFromWin32Attributes(rec.fileAttributes, false);
        store.AddLink(rec.frn, rec.parentFrn, rec.fileName, flags, 0, rec.timeStamp);
        store.InvalidateMetadataAndTouchMtime(rec.frn, rec.timeStamp);
        return true;
    }
    if (probeDiskOnHardLinkChange && (rec.reason & USN_REASON_CLOSE) != 0) {
        std::wstring linkPath;
        if (store.BuildPathInto(store.Records()[existingIdx], linkPath)) {
            const DWORD attrs = GetFileAttributesW(linkPath.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                const DWORD err = GetLastError();
                if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                    return store.RemoveLink(rec.frn, rec.parentFrn, rec.fileName);
            }
        }
    }
    store.InvalidateMetadataAndTouchMtime(rec.frn, rec.timeStamp);
    return true;
}

} // namespace

bool ApplyUsnRecord(VolumeStore& store, const ParsedUsnRecord& rec, bool probeDiskOnHardLinkChange)
{
    if (rec.IsMetafile())
        return false;

    if ((rec.reason & USN_REASON_FILE_DELETE) != 0) {
        store.ClearPendingRename(rec.frn);
        return store.RemoveLink(rec.frn, rec.parentFrn, rec.fileName);
    }

    if ((rec.reason & USN_REASON_RENAME_OLD_NAME) != 0 && (rec.reason & USN_REASON_RENAME_NEW_NAME) == 0) {
        store.RecordPendingRename(rec.frn, rec.parentFrn, rec.fileName);
        return false;
    }

    if ((rec.reason & USN_REASON_RENAME_NEW_NAME) != 0) {
        if (rec.fileName.empty())
            return false;
        const uint8_t flags = FlagsFromWin32Attributes(rec.fileAttributes, false);
        uint64_t oldParent = 0;
        std::wstring oldName;
        if (store.ConsumePendingRename(rec.frn, oldParent, oldName))
            return store.RenameLink(rec.frn, oldParent, oldName, rec.parentFrn, rec.fileName, flags, rec.timeStamp);
        return store.RenameLink(rec.frn, 0, {}, rec.parentFrn, rec.fileName, flags, rec.timeStamp);
    }

    if ((rec.reason & USN_REASON_HARD_LINK_CHANGE) != 0 && (rec.reason & USN_REASON_FILE_CREATE) == 0)
        return ApplyHardLinkChange(store, rec, probeDiskOnHardLinkChange);

    if ((rec.reason & USN_REASON_FILE_CREATE) != 0) {
        if (rec.fileName.empty())
            return false;
        const uint8_t flags = FlagsFromWin32Attributes(rec.fileAttributes, false);
        store.AddLink(rec.frn, rec.parentFrn, rec.fileName, flags, 0, rec.timeStamp);
        store.InvalidateMetadataAndTouchMtime(rec.frn, rec.timeStamp);
        return true;
    }

    constexpr uint32_t kModifyReasons =
        USN_REASON_CLOSE | USN_REASON_BASIC_INFO_CHANGE | USN_REASON_DATA_OVERWRITE | USN_REASON_DATA_EXTEND | USN_REASON_DATA_TRUNCATION;
    if ((rec.reason & kModifyReasons) != 0) {
        if (rec.fileName.empty())
            return false;
        const uint8_t flags = FlagsFromWin32Attributes(rec.fileAttributes, false);
        if (store.CountLinks(rec.frn) <= 1) {
            store.Upsert(rec.frn, rec.parentFrn, rec.fileName, flags, 0, rec.timeStamp);
            return true;
        }
        store.AddLink(rec.frn, rec.parentFrn, rec.fileName, flags, 0, rec.timeStamp);
        store.InvalidateMetadataAndTouchMtime(rec.frn, rec.timeStamp);
        return true;
    }
    return false;
}

UsnReadStatus ReadUsnJournalBatch(HANDLE overlappedVolumeHandle, OVERLAPPED& ov, HANDLE stopEvent, uint64_t journalId, int64_t startUsn, bool waitForChanges,
                                  DWORD waitTimeoutMs, UsnBatchResult& out)
{
    out.records.clear();
    out.nextUsn = startUsn;
    out.win32Error = ERROR_SUCCESS;
    if (overlappedVolumeHandle == INVALID_HANDLE_VALUE || overlappedVolumeHandle == nullptr || ov.hEvent == nullptr) {
        out.win32Error = ERROR_INVALID_PARAMETER;
        out.status = UsnReadStatus::Error;
        return out.status;
    }
    if (stopEvent != nullptr && WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT) {
        out.win32Error = ERROR_OPERATION_ABORTED;
        out.status = UsnReadStatus::Cancelled;
        return out.status;
    }

    if (out.backingBuffer.size() < kReadBufferBytes)
        out.backingBuffer.resize(kReadBufferBytes);

    READ_USN_JOURNAL_DATA_V1 req{};
    req.StartUsn = startUsn;
    req.ReasonMask = kTrackedReasonMask;
    req.ReturnOnlyOnClose = 0;
    req.Timeout = 0;
    req.BytesToWaitFor = waitForChanges ? 1u : 0u;
    req.UsnJournalID = journalId;
    req.MinMajorVersion = 2;
    req.MaxMajorVersion = 3;

    ResetOverlapped(ov);
    DWORD bytesReturned = 0;
    if (!DeviceIoControl(overlappedVolumeHandle, FSCTL_READ_USN_JOURNAL, &req, sizeof(req), out.backingBuffer.data(),
                         static_cast<DWORD>(out.backingBuffer.size()), nullptr, &ov)) {
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
            out.win32Error = err;
            out.status = IsJournalResetError(err) ? UsnReadStatus::JournalInvalid : UsnReadStatus::Error;
            return out.status;
        }
        if (!WaitOverlappedIoctl(overlappedVolumeHandle, ov, stopEvent, waitTimeoutMs, bytesReturned, out.status, out.win32Error))
            return out.status;
    } else if (!GetOverlappedResult(overlappedVolumeHandle, &ov, &bytesReturned, FALSE)) {
        const DWORD err = GetLastError();
        out.win32Error = err;
        out.status = IsJournalResetError(err) ? UsnReadStatus::JournalInvalid : UsnReadStatus::Error;
        return out.status;
    }

    ParseUsnBatchBuffer(out.backingBuffer, bytesReturned, out);
    if (out.records.empty() && !waitForChanges) {
        out.status = UsnReadStatus::CaughtUp;
        return out.status;
    }
    out.status = UsnReadStatus::Ok;
    return out.status;
}

UsnReadStatus ReplayUsnJournalToPresent(HANDLE overlappedVolumeHandle, OVERLAPPED& ov, HANDLE stopEvent, VolumeStore& store, uint64_t journalId,
                                        int64_t& nextUsnInOut, DWORD* errorOut)
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    UsnJournalInfo live{};
    DWORD err = ERROR_SUCCESS;
    if (!QueryUsnJournal(overlappedVolumeHandle, ov, stopEvent, live, &err)) {
        if (errorOut)
            *errorOut = err;
        if (err == ERROR_OPERATION_ABORTED || (stopEvent != nullptr && WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT))
            return UsnReadStatus::Cancelled;
        return IsJournalResetError(err) ? UsnReadStatus::JournalInvalid : UsnReadStatus::Error;
    }
    if (live.journalId != journalId || nextUsnInOut < live.firstUsn || nextUsnInOut > live.nextUsn) {
        if (errorOut)
            *errorOut = ERROR_JOURNAL_ENTRY_DELETED;
        return UsnReadStatus::JournalInvalid;
    }

    UsnBatchResult batch;
    while (nextUsnInOut < live.nextUsn) {
        const UsnReadStatus st = ReadUsnJournalBatch(overlappedVolumeHandle, ov, stopEvent, journalId, nextUsnInOut, false, 5000, batch);
        if (st == UsnReadStatus::CaughtUp) {
            nextUsnInOut = batch.nextUsn;
            break;
        }
        if (st != UsnReadStatus::Ok) {
            if (errorOut)
                *errorOut = batch.win32Error;
            return st;
        }
        for (const ParsedUsnRecord& rec : batch.records)
            ApplyUsnRecord(store, rec, true);
        if (batch.nextUsn <= nextUsnInOut)
            break;
        nextUsnInOut = batch.nextUsn;
    }

    store.SetJournalState(journalId, nextUsnInOut);
    return UsnReadStatus::CaughtUp;
}

} // namespace atrium::index
