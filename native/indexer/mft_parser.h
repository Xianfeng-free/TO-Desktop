// Read-only NTFS raw $MFT record, fixup, data-run, attribute-list, and volume extent parser.
#pragma once

#include "volume_store.h"

#include <windows.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace atrium::index {

inline constexpr uint32_t kNtfsFileSignature = 0x454C4946u; // "FILE"
inline constexpr uint32_t kNtfsUsaSectorBytes = 512u;

inline constexpr uint32_t kAttrStandardInfo = 0x10u;
inline constexpr uint32_t kAttrAttributeList = 0x20u;
inline constexpr uint32_t kAttrFileName = 0x30u;
inline constexpr uint32_t kAttrData = 0x80u;
inline constexpr uint32_t kAttrEndMarker = 0xFFFFFFFFu;

inline constexpr uint8_t kNtfsNamespacePosix = 0u;
inline constexpr uint8_t kNtfsNamespaceWin32 = 1u;
inline constexpr uint8_t kNtfsNamespaceDos = 2u;
inline constexpr uint8_t kNtfsNamespaceWin32AndDos = 3u;

struct MftExtent {
    uint64_t vcn = 0;
    int64_t lcn = 0; // -1 for sparse run
    uint64_t clusterCount = 0;
};

struct MftFileNameEntry {
    uint64_t parentFrn = 0;
    uint64_t lastWrite = 0;
    uint64_t realSize = 0;
    uint32_t fileAttributes = 0;
    uint8_t nameSpace = 0;
    uint8_t nameLen = 0;
    std::array<wchar_t, 256> nameBuf{};

    std::wstring_view Name() const { return {nameBuf.data(), nameLen}; }
};

struct MftAttrListEntry {
    uint32_t attrType = 0;
    uint64_t startingVcn = 0;
    uint64_t mftReference = 0;
    uint16_t attrId = 0;
    uint8_t nameLength = 0;
};

struct MftDataRunChunk {
    int64_t lowestVcn = 0;
    std::vector<MftExtent> runs;
};

struct ParsedMftRecord {
    uint64_t frn = 0;
    uint64_t baseFrn = 0; // non-zero for extension MFT records
    uint64_t stdLastWrite = 0;
    uint64_t dataSize = 0;
    uint32_t stdFileAttributes = 0;
    bool inUse = false;
    bool isDirectory = false;
    bool hasStdInfo = false;
    bool hasDataSize = false;
    bool hasAttrList = false;
    bool attrListResident = false;
    uint64_t nonResidentAttrListSize = 0;
    std::vector<MftFileNameEntry> fileNames;
    std::vector<MftDataRunChunk> unnamedDataChunks;
    std::vector<uint8_t> residentAttrListBytes;
    std::vector<MftExtent> nonResidentAttrListRuns;

    void Reset();
};

// Validates and applies NTFS Update Sequence Array (USA) fixups in-place on a single MFT record buffer.
// Returns false on bad signature/bounds or torn-write USN mismatch without modifying out of bounds.
bool ApplyMftUsaFixups(uint8_t* recordBytes, size_t recordSize);

// Bounds-checked decoder for NTFS non-resident mapping pairs (data runs).
// If maxClusters > 0, rejects any non-sparse run whose LCN range exceeds [0, maxClusters).
bool DecodeNtfsDataRuns(const uint8_t* runData, size_t runBytes, uint64_t startVcn, uint64_t maxClusters, std::vector<MftExtent>& extentsOut);

// Bounds-checked parser for an NTFS $ATTRIBUTE_LIST payload.
bool ParseNtfsAttributeList(const uint8_t* data, size_t size, std::vector<MftAttrListEntry>& entriesOut);

// Bounds-checked parser for a single raw MFT FILE record (applies USA fixups in-place on recordBytes).
// Never reads out of bounds or crashes on arbitrary/corrupt bytes.
bool ParseMftRecord(uint8_t* recordBytes, size_t recordSize, uint64_t recordNumber, bool parseDataRuns, bool parseAttrList, uint64_t maxClusters,
                    ParsedMftRecord& out);

// Read-only raw $MFT volume enumerator using FSCTL_GET_NTFS_VOLUME_DATA + large sequential \\.\X: extent reads.
// Returns false on any fatal I/O or format error so EnumerateNtfsVolume can fall back to FSCTL_ENUM_USN_DATA.
bool EnumerateNtfsVolumeRawMft(HANDLE volumeHandle, wchar_t driveLetter, uint64_t rootFrn, uint32_t volumeSerial, HANDLE stopEvent, VolumeStore& storeOut,
                               bool& cancelledOut, DWORD& win32ErrorOut);

} // namespace atrium::index
