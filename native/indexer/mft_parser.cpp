#include "mft_parser.h"

#include <winioctl.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace atrium::index {

namespace {

constexpr uint16_t kMftFlagInUse = 0x0001u;
constexpr uint16_t kMftFlagDirectory = 0x0002u;
constexpr uint64_t kMftIndexMask = 0x0000FFFFFFFFFFFFULL;
constexpr size_t kMinMftHeaderBytes = 42;
constexpr size_t kMinAttrHeaderBytes = 16;
constexpr size_t kMinResidentAttrBytes = 24;
constexpr size_t kMinNonResidentAttrBytes = 64;
constexpr size_t kMinStdInfoBytes = 36;
constexpr size_t kMinFileNameBytes = 0x42;
constexpr size_t kMinAttrListEntryBytes = 26;
constexpr uint32_t kMaxAttributesPerRecord = 256;
constexpr uint32_t kMaxRunsPerAttribute = 65536;
constexpr uint32_t kMaxAttrListEntries = 65536;
constexpr uint64_t kMaxMftRecords = 100000000ULL;
constexpr size_t kMaxPendingExtensionGroups = 500000;
constexpr size_t kMaxAttrListBytes = 16u * 1024u * 1024u;
constexpr size_t kSequentialReadChunkBytes = 2u * 1024u * 1024u;
constexpr size_t kMaxToleratedCorruptRecords = 1000;

uint16_t ReadLe16(const uint8_t* p)
{
    uint16_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint32_t ReadLe32(const uint8_t* p)
{
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint64_t ReadLe64(const uint8_t* p)
{
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

int64_t ReadLeS64(const uint8_t* p)
{
    int64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

void WriteLe16(uint8_t* p, uint16_t v) { std::memcpy(p, &v, sizeof(v)); }

bool IsPowerOfTwo(uint32_t v) { return v != 0 && (v & (v - 1u)) == 0; }

bool IsStopSignaled(HANDLE stopEvent) { return stopEvent != nullptr && WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT; }

bool IsMetafileIndex(uint64_t mftIndex) { return mftIndex < 16ULL; }

bool IsSkippedParentIndex(uint64_t parentFrn)
{
    const uint64_t idx = parentFrn & kMftIndexMask;
    return idx < 16ULL && idx != 5ULL;
}

bool DecodeUnsignedLe(const uint8_t* p, uint8_t len, uint64_t& out)
{
    if (len == 0 || len > 8)
        return false;
    uint64_t v = 0;
    for (uint8_t i = 0; i < len; ++i)
        v |= static_cast<uint64_t>(p[i]) << (static_cast<unsigned>(i) * 8u);
    out = v;
    return true;
}

bool DecodeSignedLe(const uint8_t* p, uint8_t len, int64_t& out)
{
    if (len == 0 || len > 8)
        return false;
    uint64_t v = 0;
    for (uint8_t i = 0; i < len; ++i)
        v |= static_cast<uint64_t>(p[i]) << (static_cast<unsigned>(i) * 8u);
    if (len < 8 && (p[len - 1] & 0x80u) != 0)
        v |= (~0ULL) << (static_cast<unsigned>(len) * 8u);
    out = static_cast<int64_t>(v);
    return true;
}

void ParseStandardInfoAttr(const uint8_t* val, size_t valLen, ParsedMftRecord& out)
{
    if (valLen < kMinStdInfoBytes)
        return;
    out.stdLastWrite = ReadLe64(val + 0x08);
    out.stdFileAttributes = ReadLe32(val + 0x20);
    out.hasStdInfo = true;
}

void ParseFileNameAttr(const uint8_t* val, size_t valLen, ParsedMftRecord& out)
{
    if (valLen < kMinFileNameBytes)
        return;
    const uint8_t nameLen = val[0x40];
    const uint8_t nameSpace = val[0x41];
    if (nameLen == 0 || nameSpace == kNtfsNamespaceDos)
        return;
    const size_t nameBytes = static_cast<size_t>(nameLen) * sizeof(wchar_t);
    if (kMinFileNameBytes + nameBytes > valLen)
        return;

    MftFileNameEntry entry{};
    entry.parentFrn = ReadLe64(val + 0x00);
    entry.lastWrite = ReadLe64(val + 0x10);
    entry.realSize = ReadLe64(val + 0x30);
    entry.fileAttributes = ReadLe32(val + 0x38);
    entry.nameSpace = nameSpace;
    entry.nameLen = nameLen;
    std::memcpy(entry.nameBuf.data(), val + kMinFileNameBytes, nameBytes);
    out.fileNames.push_back(entry);
}

void ParseDataAttr(const uint8_t* attr, size_t attrLen, bool nonResident, uint8_t nameLen, bool parseDataRuns, uint64_t maxClusters, ParsedMftRecord& out)
{
    if (nameLen != 0)
        return;
    if (!nonResident) {
        if (attrLen < kMinResidentAttrBytes)
            return;
        const uint32_t valLen = ReadLe32(attr + 0x10);
        const uint16_t valOff = ReadLe16(attr + 0x14);
        if (valOff < kMinResidentAttrBytes || static_cast<size_t>(valOff) + valLen > attrLen)
            return;
        out.dataSize = valLen;
        out.hasDataSize = true;
        return;
    }

    if (attrLen < kMinNonResidentAttrBytes)
        return;
    const int64_t lowestVcn = ReadLeS64(attr + 0x10);
    if (lowestVcn == 0) {
        out.dataSize = ReadLe64(attr + 0x30);
        out.hasDataSize = true;
    }
    if (!parseDataRuns || lowestVcn < 0)
        return;
    const uint16_t runOff = ReadLe16(attr + 0x20);
    if (runOff < kMinNonResidentAttrBytes || runOff > attrLen)
        return;

    MftDataRunChunk chunk;
    chunk.lowestVcn = lowestVcn;
    if (DecodeNtfsDataRuns(attr + runOff, attrLen - runOff, static_cast<uint64_t>(lowestVcn), maxClusters, chunk.runs) && !chunk.runs.empty())
        out.unnamedDataChunks.push_back(std::move(chunk));
}

bool ParseAttrListAttr(const uint8_t* attr, size_t attrLen, bool nonResident, bool parseAttrList, uint64_t maxClusters, ParsedMftRecord& out)
{
    out.hasAttrList = true;
    if (!parseAttrList)
        return true;
    if (!nonResident) {
        if (attrLen < kMinResidentAttrBytes)
            return false;
        const uint32_t valLen = ReadLe32(attr + 0x10);
        const uint16_t valOff = ReadLe16(attr + 0x14);
        if (valOff < kMinResidentAttrBytes || static_cast<size_t>(valOff) + valLen > attrLen)
            return false;
        out.attrListResident = true;
        out.residentAttrListBytes.assign(attr + valOff, attr + valOff + valLen);
        return true;
    }

    if (attrLen < kMinNonResidentAttrBytes)
        return false;
    const int64_t lowestVcn = ReadLeS64(attr + 0x10);
    const uint16_t runOff = ReadLe16(attr + 0x20);
    if (lowestVcn != 0 || runOff < kMinNonResidentAttrBytes || runOff > attrLen)
        return false;
    out.attrListResident = false;
    out.nonResidentAttrListSize = ReadLe64(attr + 0x30);
    if (!DecodeNtfsDataRuns(attr + runOff, attrLen - runOff, 0, maxClusters, out.nonResidentAttrListRuns)) {
        out.nonResidentAttrListRuns.clear();
        out.nonResidentAttrListSize = 0;
        return false;
    }
    return true;
}

struct NtfsGeometry {
    uint32_t bytesPerSector = 0;
    uint32_t bytesPerCluster = 0;
    uint32_t bytesPerFileRecord = 0;
    uint64_t totalClusters = 0;
    uint64_t mftStartLcn = 0;
    uint64_t mftValidDataLength = 0;
    uint64_t totalMftRecords = 0;
};

bool QueryNtfsGeometry(HANDLE volumeHandle, NtfsGeometry& geomOut, DWORD& errOut)
{
    NTFS_VOLUME_DATA_BUFFER data{};
    DWORD bytes = 0;
    if (!DeviceIoControl(volumeHandle, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &data, sizeof(data), &bytes, nullptr)) {
        errOut = GetLastError();
        return false;
    }

    if (!IsPowerOfTwo(data.BytesPerSector) || data.BytesPerSector < 512 || data.BytesPerSector > 65536)
        return false;
    if (!IsPowerOfTwo(data.BytesPerCluster) || data.BytesPerCluster < data.BytesPerSector || data.BytesPerCluster > (2u * 1024u * 1024u))
        return false;
    if (data.BytesPerFileRecordSegment < 512 || data.BytesPerFileRecordSegment > 65536 || (data.BytesPerFileRecordSegment % 512u) != 0)
        return false;
    if (data.BytesPerCluster < data.BytesPerFileRecordSegment || (data.BytesPerCluster % data.BytesPerFileRecordSegment) != 0)
        return false;
    if (data.TotalClusters.QuadPart <= 0 || data.MftStartLcn.QuadPart < 0 || data.MftValidDataLength.QuadPart < data.BytesPerFileRecordSegment)
        return false;
    if (data.MftStartLcn.QuadPart >= data.TotalClusters.QuadPart)
        return false;

    const uint64_t totalRecs = static_cast<uint64_t>(data.MftValidDataLength.QuadPart) / data.BytesPerFileRecordSegment;
    if (totalRecs < 16 || totalRecs > kMaxMftRecords)
        return false;

    geomOut.bytesPerSector = data.BytesPerSector;
    geomOut.bytesPerCluster = data.BytesPerCluster;
    geomOut.bytesPerFileRecord = data.BytesPerFileRecordSegment;
    geomOut.totalClusters = static_cast<uint64_t>(data.TotalClusters.QuadPart);
    geomOut.mftStartLcn = static_cast<uint64_t>(data.MftStartLcn.QuadPart);
    geomOut.mftValidDataLength = static_cast<uint64_t>(data.MftValidDataLength.QuadPart);
    geomOut.totalMftRecords = totalRecs;
    return true;
}

bool ReadVolumeAligned(HANDLE volumeHandle, uint64_t byteOffset, size_t byteLen, uint32_t bytesPerSector, std::vector<uint8_t>& scratchBuf, uint8_t* destOut,
                       DWORD& errOut)
{
    if (byteLen == 0)
        return true;
    const uint64_t alignedStart = (byteOffset / bytesPerSector) * bytesPerSector;
    const size_t leadIn = static_cast<size_t>(byteOffset - alignedStart);
    const size_t rawNeeded = leadIn + byteLen;
    const size_t alignedLen = ((rawNeeded + bytesPerSector - 1u) / bytesPerSector) * bytesPerSector;

    if (scratchBuf.size() < alignedLen)
        scratchBuf.resize(alignedLen);

    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(alignedStart);
    if (!SetFilePointerEx(volumeHandle, pos, nullptr, FILE_BEGIN)) {
        errOut = GetLastError();
        return false;
    }

    size_t totalRead = 0;
    while (totalRead < alignedLen) {
        const DWORD toRead = static_cast<DWORD>(std::min<size_t>(alignedLen - totalRead, 16u * 1024u * 1024u));
        DWORD got = 0;
        if (!ReadFile(volumeHandle, scratchBuf.data() + totalRead, toRead, &got, nullptr) || got == 0) {
            errOut = got == 0 ? ERROR_HANDLE_EOF : GetLastError();
            return false;
        }
        totalRead += got;
    }

    std::memcpy(destOut, scratchBuf.data() + leadIn, byteLen);
    return true;
}

bool MapMftRecordToDiskOffset(const std::vector<MftExtent>& extents, uint64_t recordNumber, const NtfsGeometry& geom, uint64_t& diskOffsetOut)
{
    const uint64_t byteInMft = recordNumber * geom.bytesPerFileRecord;
    const uint64_t targetVcn = byteInMft / geom.bytesPerCluster;
    const uint64_t inClusterByte = byteInMft % geom.bytesPerCluster;

    for (const MftExtent& ext : extents) {
        if (targetVcn >= ext.vcn && targetVcn < ext.vcn + ext.clusterCount) {
            if (ext.lcn < 0)
                return false;
            const uint64_t lcn = static_cast<uint64_t>(ext.lcn) + (targetVcn - ext.vcn);
            diskOffsetOut = lcn * geom.bytesPerCluster + inClusterByte;
            return true;
        }
    }
    return false;
}

std::vector<MftExtent> FlattenChunks(const std::vector<MftDataRunChunk>& chunks)
{
    std::vector<MftExtent> flat;
    for (const MftDataRunChunk& c : chunks)
        flat.insert(flat.end(), c.runs.begin(), c.runs.end());
    return flat;
}

bool LoadRecord0AttrListBytes(HANDLE volumeHandle, const NtfsGeometry& geom, const ParsedMftRecord& rec0, std::vector<uint8_t>& scratch,
                              std::vector<uint8_t>& attrListOut, DWORD& errOut)
{
    attrListOut.clear();
    if (rec0.attrListResident) {
        attrListOut = rec0.residentAttrListBytes;
        return true;
    }
    if (rec0.nonResidentAttrListRuns.empty() || rec0.nonResidentAttrListSize == 0 || rec0.nonResidentAttrListSize > kMaxAttrListBytes)
        return false;

    attrListOut.resize(static_cast<size_t>(rec0.nonResidentAttrListSize));
    size_t written = 0;
    for (const MftExtent& ext : rec0.nonResidentAttrListRuns) {
        if (written >= attrListOut.size())
            break;
        const size_t extBytes = static_cast<size_t>(std::min<uint64_t>(ext.clusterCount * geom.bytesPerCluster, attrListOut.size() - written));
        if (ext.lcn < 0) {
            std::memset(attrListOut.data() + written, 0, extBytes);
        } else {
            const uint64_t diskOff = static_cast<uint64_t>(ext.lcn) * geom.bytesPerCluster;
            if (!ReadVolumeAligned(volumeHandle, diskOff, extBytes, geom.bytesPerSector, scratch, attrListOut.data() + written, errOut))
                return false;
        }
        written += extBytes;
    }
    return true;
}

bool AppendMftExtensionDataChunks(HANDLE volumeHandle, const NtfsGeometry& geom, const std::vector<uint8_t>& attrListBytes, std::vector<uint8_t>& scratch,
                                  std::vector<MftDataRunChunk>& allChunks, DWORD& errOut)
{
    std::vector<MftAttrListEntry> entries;
    if (attrListBytes.empty() || !ParseNtfsAttributeList(attrListBytes.data(), attrListBytes.size(), entries))
        return false;
    std::ranges::sort(entries, [](const MftAttrListEntry& a, const MftAttrListEntry& b) { return a.startingVcn < b.startingVcn; });

    std::unordered_set<uint64_t> seenExtRecs;
    seenExtRecs.insert(0);
    std::vector<uint64_t> pendingExtRecs;
    for (const MftAttrListEntry& e : entries) {
        if (e.attrType != kAttrData || e.nameLength != 0)
            continue;
        const uint64_t extRecNum = e.mftReference & kMftIndexMask;
        if (seenExtRecs.insert(extRecNum).second)
            pendingExtRecs.push_back(extRecNum);
    }

    std::vector<uint8_t> extRecBuf(geom.bytesPerFileRecord);
    while (!pendingExtRecs.empty()) {
        const std::vector<MftExtent> flatExtents = FlattenChunks(allChunks);
        std::vector<uint64_t> nextPending;
        bool madeProgress = false;

        for (const uint64_t extRecNum : pendingExtRecs) {
            uint64_t extDiskOff = 0;
            if (!MapMftRecordToDiskOffset(flatExtents, extRecNum, geom, extDiskOff)) {
                nextPending.push_back(extRecNum);
                continue;
            }
            if (!ReadVolumeAligned(volumeHandle, extDiskOff, geom.bytesPerFileRecord, geom.bytesPerSector, scratch, extRecBuf.data(), errOut))
                return false;
            ParsedMftRecord extParsed;
            if (!ParseMftRecord(extRecBuf.data(), extRecBuf.size(), extRecNum, true, false, geom.totalClusters, extParsed))
                return false;
            for (MftDataRunChunk& chunk : extParsed.unnamedDataChunks)
                allChunks.push_back(std::move(chunk));
            madeProgress = true;
        }

        if (!nextPending.empty() && !madeProgress)
            return false;
        pendingExtRecs = std::move(nextPending);
    }
    return true;
}

bool CollectMftExtents(HANDLE volumeHandle, const NtfsGeometry& geom, std::vector<MftExtent>& extentsOut, DWORD& errOut)
{
    extentsOut.clear();
    std::vector<uint8_t> scratch;
    std::vector<uint8_t> rec0Bytes(geom.bytesPerFileRecord);
    const uint64_t rec0DiskOff = geom.mftStartLcn * geom.bytesPerCluster;
    if (!ReadVolumeAligned(volumeHandle, rec0DiskOff, geom.bytesPerFileRecord, geom.bytesPerSector, scratch, rec0Bytes.data(), errOut))
        return false;

    ParsedMftRecord rec0;
    if (!ParseMftRecord(rec0Bytes.data(), rec0Bytes.size(), 0, true, true, geom.totalClusters, rec0) || !rec0.inUse)
        return false;

    std::vector<MftDataRunChunk> allChunks = std::move(rec0.unnamedDataChunks);
    if (rec0.hasAttrList) {
        std::vector<uint8_t> attrListBytes;
        if (!LoadRecord0AttrListBytes(volumeHandle, geom, rec0, scratch, attrListBytes, errOut))
            return false;
        if (!AppendMftExtensionDataChunks(volumeHandle, geom, attrListBytes, scratch, allChunks, errOut))
            return false;
    }

    if (allChunks.empty())
        return false;

    std::ranges::sort(allChunks, [](const MftDataRunChunk& a, const MftDataRunChunk& b) { return a.lowestVcn < b.lowestVcn; });
    extentsOut = FlattenChunks(allChunks);
    return !extentsOut.empty();
}

struct PendingMftGroup {
    uint64_t frn = 0;
    uint64_t stdLastWrite = 0;
    uint64_t dataSize = 0;
    uint32_t stdFileAttributes = 0;
    bool hasBaseRecord = false;
    bool isDirectory = false;
    bool hasStdInfo = false;
    bool hasDataSize = false;
    std::vector<MftFileNameEntry> fileNames;
};

void EmitMftLinks(uint64_t frn, bool isDirectory, bool hasStdInfo, uint32_t stdFileAttributes, uint64_t stdLastWrite, bool hasDataSize, uint64_t dataSize,
                  const std::vector<MftFileNameEntry>& fileNames, VolumeStore& storeOut)
{
    if (fileNames.empty())
        return;

    const size_t n = fileNames.size();
    for (size_t i = 0; i < n; ++i) {
        const MftFileNameEntry& fn = fileNames[i];
        if (fn.nameLen == 0 || IsSkippedParentIndex(fn.parentFrn))
            continue;

        // Deduplicate identical (parentFrn, name) entries within the same MFT record.
        bool duplicate = false;
        for (size_t prev = 0; prev < i; ++prev) {
            if (fileNames[prev].parentFrn == fn.parentFrn && fileNames[prev].Name() == fn.Name()) {
                duplicate = true;
                break;
            }
        }
        if (duplicate)
            continue;

        uint32_t winAttrs = hasStdInfo ? stdFileAttributes : fn.fileAttributes;
        if (isDirectory)
            winAttrs |= FILE_ATTRIBUTE_DIRECTORY;
        else
            winAttrs &= ~static_cast<uint32_t>(FILE_ATTRIBUTE_DIRECTORY);

        const uint8_t flags = FlagsFromWin32Attributes(winAttrs, true);
        const uint64_t mtime = (hasStdInfo && stdLastWrite != 0) ? stdLastWrite : fn.lastWrite;
        const uint64_t size = isDirectory ? 0ULL : (hasDataSize ? dataSize : fn.realSize);
        storeOut.AppendMftLink(frn, fn.parentFrn, fn.Name(), flags, size, mtime);
    }
}

void MergeIntoPendingGroup(PendingMftGroup& group, const ParsedMftRecord& parsed, bool isBase)
{
    if (isBase) {
        group.frn = parsed.frn;
        group.hasBaseRecord = true;
        group.isDirectory = parsed.isDirectory;
    }
    if (parsed.hasStdInfo) {
        group.stdLastWrite = parsed.stdLastWrite;
        group.stdFileAttributes = parsed.stdFileAttributes;
        group.hasStdInfo = true;
    }
    if (parsed.hasDataSize) {
        group.dataSize = parsed.dataSize;
        group.hasDataSize = true;
    }
    for (const MftFileNameEntry& fn : parsed.fileNames)
        group.fileNames.push_back(fn);
}

bool ProcessSingleMftRecord(HANDLE volumeHandle, const NtfsGeometry& geom, uint64_t recNum, uint64_t diskOffset, uint8_t* recPtr,
                            std::vector<uint8_t>& retryScratch, std::vector<uint8_t>& retryRecBuf, ParsedMftRecord& parsed,
                            std::unordered_map<uint64_t, PendingMftGroup>& pendingGroups, VolumeStore& storeOut, size_t& corruptCount)
{
    const uint32_t sig = ReadLe32(recPtr);
    if (sig != kNtfsFileSignature)
        return true;
    // Offset 0x16 is inside the first 510 bytes (never touched by USA fixups); skip unused/deleted MFT slots directly.
    if ((ReadLe16(recPtr + 0x16) & kMftFlagInUse) == 0)
        return true;

    if (!ParseMftRecord(recPtr, geom.bytesPerFileRecord, recNum, false, false, geom.totalClusters, parsed)) {
        // Retry once via an aligned single-record read in case NTFS updated this slot mid-chunk.
        DWORD retryErr = ERROR_SUCCESS;
        retryRecBuf.resize(geom.bytesPerFileRecord);
        if (!ReadVolumeAligned(volumeHandle, diskOffset, geom.bytesPerFileRecord, geom.bytesPerSector, retryScratch, retryRecBuf.data(), retryErr) ||
            !ParseMftRecord(retryRecBuf.data(), retryRecBuf.size(), recNum, false, false, geom.totalClusters, parsed)) {
            ++corruptCount;
            return corruptCount <= kMaxToleratedCorruptRecords;
        }
    }

    if (!parsed.inUse)
        return true;

    if (parsed.baseFrn != 0) {
        const uint64_t baseIdx = parsed.baseFrn & kMftIndexMask;
        if (IsMetafileIndex(baseIdx))
            return true;
        if (pendingGroups.size() >= kMaxPendingExtensionGroups && !pendingGroups.contains(parsed.baseFrn))
            return false;
        MergeIntoPendingGroup(pendingGroups[parsed.baseFrn], parsed, false);
        return true;
    }

    if (parsed.hasAttrList) {
        if (pendingGroups.size() >= kMaxPendingExtensionGroups && !pendingGroups.contains(parsed.frn))
            return false;
        MergeIntoPendingGroup(pendingGroups[parsed.frn], parsed, true);
        return true;
    }

    EmitMftLinks(parsed.frn, parsed.isDirectory, parsed.hasStdInfo, parsed.stdFileAttributes, parsed.stdLastWrite, parsed.hasDataSize, parsed.dataSize,
                 parsed.fileNames, storeOut);
    return true;
}

struct MftScanContext {
    HANDLE volumeHandle = INVALID_HANDLE_VALUE;
    NtfsGeometry geom{};
    uint64_t recordsPerCluster = 0;
    uint64_t maxChunkClusters = 0;
    std::vector<uint8_t> readBuf;
    std::vector<uint8_t> retryScratch;
    std::vector<uint8_t> retryRecBuf;
    ParsedMftRecord parsed;
    std::unordered_map<uint64_t, PendingMftGroup> pendingGroups;
    size_t corruptCount = 0;
};

bool ReadChunkExact(HANDLE volumeHandle, uint64_t diskOffset, size_t chunkBytes, std::vector<uint8_t>& readBuf, DWORD& win32ErrorOut)
{
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(diskOffset);
    if (!SetFilePointerEx(volumeHandle, pos, nullptr, FILE_BEGIN)) {
        win32ErrorOut = GetLastError();
        return false;
    }
    size_t gotTotal = 0;
    while (gotTotal < chunkBytes) {
        DWORD got = 0;
        if (!ReadFile(volumeHandle, readBuf.data() + gotTotal, static_cast<DWORD>(chunkBytes - gotTotal), &got, nullptr) || got == 0) {
            win32ErrorOut = got == 0 ? ERROR_HANDLE_EOF : GetLastError();
            return false;
        }
        gotTotal += got;
    }
    return true;
}

bool ScanMftExtent(MftScanContext& ctx, const MftExtent& ext, HANDLE stopEvent, VolumeStore& storeOut, bool& cancelledOut, DWORD& win32ErrorOut)
{
    uint64_t clustersDone = 0;
    while (clustersDone < ext.clusterCount) {
        if (IsStopSignaled(stopEvent)) {
            cancelledOut = true;
            win32ErrorOut = ERROR_CANCELLED;
            return false;
        }
        const uint64_t chunkStartRec = (ext.vcn + clustersDone) * ctx.recordsPerCluster;
        if (chunkStartRec >= ctx.geom.totalMftRecords)
            break;

        const uint64_t remainingRecords = ctx.geom.totalMftRecords - chunkStartRec;
        const uint64_t neededClusters = (remainingRecords + ctx.recordsPerCluster - 1ULL) / ctx.recordsPerCluster;
        const uint64_t chunkClusters = std::min({ext.clusterCount - clustersDone, ctx.maxChunkClusters, neededClusters});
        const size_t chunkBytes = static_cast<size_t>(chunkClusters * ctx.geom.bytesPerCluster);
        const uint64_t diskOffset = (static_cast<uint64_t>(ext.lcn) + clustersDone) * ctx.geom.bytesPerCluster;

        if (!ReadChunkExact(ctx.volumeHandle, diskOffset, chunkBytes, ctx.readBuf, win32ErrorOut))
            return false;

        const uint64_t chunkRecords = std::min<uint64_t>(chunkClusters * ctx.recordsPerCluster, ctx.geom.totalMftRecords - chunkStartRec);
        for (uint64_t r = 0; r < chunkRecords; ++r) {
            const uint64_t recNum = chunkStartRec + r;
            if (IsMetafileIndex(recNum))
                continue;
            uint8_t* recPtr = ctx.readBuf.data() + static_cast<size_t>(r * ctx.geom.bytesPerFileRecord);
            const uint64_t recDiskOff = diskOffset + r * ctx.geom.bytesPerFileRecord;
            if (!ProcessSingleMftRecord(ctx.volumeHandle, ctx.geom, recNum, recDiskOff, recPtr, ctx.retryScratch, ctx.retryRecBuf, ctx.parsed,
                                        ctx.pendingGroups, storeOut, ctx.corruptCount)) {
                win32ErrorOut = ERROR_INVALID_DATA;
                return false;
            }
        }
        clustersDone += chunkClusters;
    }
    return true;
}

} // namespace

void ParsedMftRecord::Reset()
{
    frn = 0;
    baseFrn = 0;
    stdLastWrite = 0;
    dataSize = 0;
    stdFileAttributes = 0;
    inUse = false;
    isDirectory = false;
    hasStdInfo = false;
    hasDataSize = false;
    hasAttrList = false;
    attrListResident = false;
    nonResidentAttrListSize = 0;
    fileNames.clear();
    unnamedDataChunks.clear();
    residentAttrListBytes.clear();
    nonResidentAttrListRuns.clear();
}

bool ApplyMftUsaFixups(uint8_t* recordBytes, size_t recordSize)
{
    if (!recordBytes || recordSize < kNtfsUsaSectorBytes || (recordSize % kNtfsUsaSectorBytes) != 0)
        return false;
    if (ReadLe32(recordBytes) != kNtfsFileSignature)
        return false;

    const uint16_t usaOffset = ReadLe16(recordBytes + 0x04);
    const uint16_t usaCount = ReadLe16(recordBytes + 0x06);
    if (usaOffset < kMinMftHeaderBytes || (usaOffset & 1u) != 0 || usaCount < 1)
        return false;
    const size_t usaBytes = static_cast<size_t>(usaCount) * sizeof(uint16_t);
    if (static_cast<size_t>(usaOffset) + usaBytes > recordSize)
        return false;

    const size_t sectorCount = static_cast<size_t>(usaCount) - 1u;
    if (sectorCount == 0 || sectorCount * kNtfsUsaSectorBytes != recordSize)
        return false;

    const uint16_t expectedUsn = ReadLe16(recordBytes + usaOffset);
    // Validate every sector's trailing USN before mutating any byte.
    for (size_t s = 1; s <= sectorCount; ++s) {
        const size_t sectorTail = s * kNtfsUsaSectorBytes - sizeof(uint16_t);
        if (ReadLe16(recordBytes + sectorTail) != expectedUsn)
            return false;
    }
    for (size_t s = 1; s <= sectorCount; ++s) {
        const size_t sectorTail = s * kNtfsUsaSectorBytes - sizeof(uint16_t);
        const uint16_t replacement = ReadLe16(recordBytes + usaOffset + s * sizeof(uint16_t));
        WriteLe16(recordBytes + sectorTail, replacement);
    }
    return true;
}

bool DecodeNtfsDataRuns(const uint8_t* runData, size_t runBytes, uint64_t startVcn, uint64_t maxClusters, std::vector<MftExtent>& extentsOut)
{
    extentsOut.clear();
    if (!runData || runBytes == 0)
        return false;

    std::vector<MftExtent> extents;
    size_t pos = 0;
    uint64_t curVcn = startVcn;
    int64_t curLcn = 0;
    uint32_t runCount = 0;

    while (pos < runBytes) {
        const uint8_t header = runData[pos++];
        if (header == 0) {
            extentsOut = std::move(extents);
            return true;
        }
        if (++runCount > kMaxRunsPerAttribute)
            return false;

        const uint8_t lenSize = header & 0x0Fu;
        const uint8_t offSize = static_cast<uint8_t>((header >> 4u) & 0x0Fu);
        if (lenSize == 0 || lenSize > 8 || offSize > 8)
            return false;
        if (static_cast<size_t>(lenSize) + offSize > runBytes - pos)
            return false;

        uint64_t clusterCount = 0;
        if (!DecodeUnsignedLe(runData + pos, lenSize, clusterCount) || clusterCount == 0)
            return false;
        pos += lenSize;

        if (clusterCount > (std::numeric_limits<uint64_t>::max)() - curVcn)
            return false;

        if (offSize == 0) {
            extents.push_back(MftExtent{curVcn, -1, clusterCount});
            curVcn += clusterCount;
            continue;
        }

        int64_t lcnDelta = 0;
        if (!DecodeSignedLe(runData + pos, offSize, lcnDelta))
            return false;
        pos += offSize;

        if ((lcnDelta > 0 && curLcn > (std::numeric_limits<int64_t>::max)() - lcnDelta) ||
            (lcnDelta < 0 && curLcn < (std::numeric_limits<int64_t>::min)() - lcnDelta)) {
            return false;
        }
        curLcn += lcnDelta;
        if (curLcn < 0)
            return false;

        const auto uLcn = static_cast<uint64_t>(curLcn);
        if (maxClusters > 0 && (uLcn >= maxClusters || clusterCount > maxClusters - uLcn))
            return false;

        extents.push_back(MftExtent{curVcn, curLcn, clusterCount});
        curVcn += clusterCount;
    }

    // Reached end of buffer without encountering terminating 0x00 run header -> truncated run list.
    return false;
}

bool ParseNtfsAttributeList(const uint8_t* data, size_t size, std::vector<MftAttrListEntry>& entriesOut)
{
    entriesOut.clear();
    if (!data || size == 0)
        return false;

    size_t pos = 0;
    uint32_t count = 0;
    while (pos < size) {
        if (size - pos < kMinAttrListEntryBytes || ++count > kMaxAttrListEntries)
            return false;
        const uint32_t attrType = ReadLe32(data + pos + 0x00);
        const uint16_t recLen = ReadLe16(data + pos + 0x04);
        const uint8_t nameLen = data[pos + 0x06];
        const uint8_t nameOff = data[pos + 0x07];
        if (recLen < kMinAttrListEntryBytes || recLen > size - pos)
            return false;
        if (nameLen > 0) {
            const size_t nameBytes = static_cast<size_t>(nameLen) * sizeof(wchar_t);
            if (nameOff < kMinAttrListEntryBytes || static_cast<size_t>(nameOff) + nameBytes > recLen)
                return false;
        }

        MftAttrListEntry entry{};
        entry.attrType = attrType;
        entry.startingVcn = ReadLe64(data + pos + 0x08);
        entry.mftReference = ReadLe64(data + pos + 0x10);
        entry.attrId = ReadLe16(data + pos + 0x18);
        entry.nameLength = nameLen;
        entriesOut.push_back(entry);
        pos += recLen;
    }
    return true;
}

bool ParseMftRecord(uint8_t* recordBytes, size_t recordSize, uint64_t recordNumber, bool parseDataRuns, bool parseAttrList, uint64_t maxClusters,
                    ParsedMftRecord& out)
{
    out.Reset();
    if (!ApplyMftUsaFixups(recordBytes, recordSize))
        return false;

    const uint16_t seqNum = ReadLe16(recordBytes + 0x10);
    const uint16_t firstAttrOff = ReadLe16(recordBytes + 0x14);
    const uint16_t flags = ReadLe16(recordBytes + 0x16);
    const uint32_t usedSize = ReadLe32(recordBytes + 0x18);
    const uint64_t baseFrn = ReadLe64(recordBytes + 0x20);

    out.frn = (static_cast<uint64_t>(seqNum) << 48u) | (recordNumber & kMftIndexMask);
    out.baseFrn = baseFrn;
    out.inUse = (flags & kMftFlagInUse) != 0;
    out.isDirectory = (flags & kMftFlagDirectory) != 0;
    if (!out.inUse)
        return true;

    if (firstAttrOff < kMinMftHeaderBytes || firstAttrOff + sizeof(uint32_t) > recordSize)
        return false;
    const size_t attrLimit = (usedSize >= firstAttrOff && usedSize <= recordSize) ? usedSize : recordSize;

    size_t pos = firstAttrOff;
    uint32_t attrCount = 0;
    while (pos + sizeof(uint32_t) <= attrLimit) {
        const uint32_t attrType = ReadLe32(recordBytes + pos);
        if (attrType == kAttrEndMarker)
            break;
        if (attrLimit - pos < kMinAttrHeaderBytes || ++attrCount > kMaxAttributesPerRecord)
            return false;

        const uint32_t attrLen = ReadLe32(recordBytes + pos + 0x04);
        if (attrLen < kMinAttrHeaderBytes || attrLen > attrLimit - pos)
            return false;

        const bool nonResident = recordBytes[pos + 0x08] != 0;
        const uint8_t nameLen = recordBytes[pos + 0x09];
        const uint8_t* attr = recordBytes + pos;

        if (attrType == kAttrStandardInfo && !nonResident && attrLen >= kMinResidentAttrBytes) {
            const uint32_t valLen = ReadLe32(attr + 0x10);
            const uint16_t valOff = ReadLe16(attr + 0x14);
            if (valOff >= kMinResidentAttrBytes && static_cast<size_t>(valOff) + valLen <= attrLen)
                ParseStandardInfoAttr(attr + valOff, valLen, out);
        } else if (attrType == kAttrFileName && !nonResident && attrLen >= kMinResidentAttrBytes) {
            const uint32_t valLen = ReadLe32(attr + 0x10);
            const uint16_t valOff = ReadLe16(attr + 0x14);
            if (valOff >= kMinResidentAttrBytes && static_cast<size_t>(valOff) + valLen <= attrLen)
                ParseFileNameAttr(attr + valOff, valLen, out);
        } else if (attrType == kAttrData) {
            ParseDataAttr(attr, attrLen, nonResident, nameLen, parseDataRuns, maxClusters, out);
        } else if (attrType == kAttrAttributeList) {
            if (!ParseAttrListAttr(attr, attrLen, nonResident, parseAttrList, maxClusters, out))
                return false;
        }

        pos += attrLen;
    }

    return true;
}

bool EnumerateNtfsVolumeRawMft(HANDLE volumeHandle, wchar_t driveLetter, uint64_t rootFrn, uint32_t volumeSerial, HANDLE stopEvent, VolumeStore& storeOut,
                               bool& cancelledOut, DWORD& win32ErrorOut)
{
    cancelledOut = false;
    win32ErrorOut = ERROR_SUCCESS;

    NtfsGeometry geom{};
    if (!QueryNtfsGeometry(volumeHandle, geom, win32ErrorOut))
        return false;

    // Whole records to a cluster, or the reads below cannot be laid out (512-byte clusters under 1 KiB
    // records): FSCTL_ENUM_USN_DATA reads such a volume instead.
    if (geom.bytesPerFileRecord == 0 || geom.bytesPerCluster < geom.bytesPerFileRecord || geom.bytesPerCluster % geom.bytesPerFileRecord != 0) {
        win32ErrorOut = ERROR_NOT_SUPPORTED;
        return false;
    }

    std::vector<MftExtent> mftExtents;
    if (!CollectMftExtents(volumeHandle, geom, mftExtents, win32ErrorOut))
        return false;

    std::wstring root = L"X:";
    root[0] = driveLetter;
    storeOut.Reset(root, rootFrn, volumeSerial);
    const size_t initialReserve = static_cast<size_t>(std::min<uint64_t>(geom.totalMftRecords, 4000000ULL));
    storeOut.Reserve(initialReserve, false, true);
    storeOut.BeginBulkBuild(initialReserve);

    MftScanContext ctx;
    ctx.volumeHandle = volumeHandle;
    ctx.geom = geom;
    ctx.recordsPerCluster = geom.bytesPerCluster / geom.bytesPerFileRecord;
    ctx.maxChunkClusters = std::max<uint64_t>(1ULL, kSequentialReadChunkBytes / geom.bytesPerCluster);
    ctx.readBuf.resize(static_cast<size_t>(ctx.maxChunkClusters * geom.bytesPerCluster));

    for (const MftExtent& ext : mftExtents) {
        if (IsStopSignaled(stopEvent)) {
            cancelledOut = true;
            win32ErrorOut = ERROR_CANCELLED;
            return false;
        }
        if (ext.vcn * ctx.recordsPerCluster >= geom.totalMftRecords)
            break;
        if (ext.lcn < 0)
            continue;
        if (!ScanMftExtent(ctx, ext, stopEvent, storeOut, cancelledOut, win32ErrorOut))
            return false;
    }

    for (const auto& [baseFrn, group] : ctx.pendingGroups) {
        if (!group.hasBaseRecord)
            continue;
        EmitMftLinks(group.frn, group.isDirectory, group.hasStdInfo, group.stdFileAttributes, group.stdLastWrite, group.hasDataSize, group.dataSize,
                     group.fileNames, storeOut);
    }

    storeOut.FinishBulkBuild();

    if (storeOut.Empty() && geom.totalMftRecords > 64) {
        win32ErrorOut = ERROR_INVALID_DATA;
        return false;
    }

    return true;
}

} // namespace atrium::index
