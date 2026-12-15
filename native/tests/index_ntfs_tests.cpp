// Unit and elevated read-only integration tests for NtfsVolume USN parsing, raw $MFT parsing, and fuzzing.
#include "mft_parser.h"
#include "ntfs_volume.h"

#include <gtest/gtest.h>
#include <winioctl.h>

#include <algorithm>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace atrium::index;

std::vector<uint8_t> BuildUsnV2Buffer(uint64_t frn, uint64_t parentFrn, int64_t usn, uint32_t reason, uint32_t attrs, std::wstring_view name,
                                      uint64_t timeStamp = 0)
{
    const size_t nameBytes = name.size() * sizeof(wchar_t);
    const size_t headerBytes = offsetof(USN_RECORD_V2, FileName);
    const size_t totalBytes = (headerBytes + nameBytes + 7) & ~static_cast<size_t>(7);
    std::vector<uint8_t> buf(totalBytes, 0);

    USN_RECORD_V2 rec{};
    rec.RecordLength = static_cast<DWORD>(totalBytes);
    rec.MajorVersion = 2;
    rec.MinorVersion = 0;
    rec.FileReferenceNumber = frn;
    rec.ParentFileReferenceNumber = parentFrn;
    rec.Usn = usn;
    rec.TimeStamp.QuadPart = static_cast<LONGLONG>(timeStamp);
    rec.Reason = reason;
    rec.FileAttributes = attrs;
    rec.FileNameLength = static_cast<WORD>(nameBytes);
    rec.FileNameOffset = static_cast<WORD>(headerBytes);
    std::memcpy(buf.data(), &rec, headerBytes);
    std::memcpy(buf.data() + headerBytes, name.data(), nameBytes);
    return buf;
}

std::vector<uint8_t> BuildUsnV3Buffer(uint64_t frn, uint64_t parentFrn, int64_t usn, uint32_t reason, uint32_t attrs, std::wstring_view name,
                                      uint64_t timeStamp = 0)
{
    const size_t nameBytes = name.size() * sizeof(wchar_t);
    const size_t headerBytes = offsetof(USN_RECORD_V3, FileName);
    const size_t totalBytes = (headerBytes + nameBytes + 7) & ~static_cast<size_t>(7);
    std::vector<uint8_t> buf(totalBytes, 0);

    USN_RECORD_V3 rec{};
    rec.RecordLength = static_cast<DWORD>(totalBytes);
    rec.MajorVersion = 3;
    rec.MinorVersion = 0;
    std::memcpy(rec.FileReferenceNumber.Identifier, &frn, sizeof(frn));
    std::memcpy(rec.ParentFileReferenceNumber.Identifier, &parentFrn, sizeof(parentFrn));
    rec.Usn = usn;
    rec.TimeStamp.QuadPart = static_cast<LONGLONG>(timeStamp);
    rec.Reason = reason;
    rec.FileAttributes = attrs;
    rec.FileNameLength = static_cast<WORD>(nameBytes);
    rec.FileNameOffset = static_cast<WORD>(headerBytes);
    std::memcpy(buf.data(), &rec, headerBytes);
    std::memcpy(buf.data() + headerBytes, name.data(), nameBytes);
    return buf;
}

TEST(NtfsVolumeTest, ParsesUsnV2AndV3RecordsAndRejectsCorruptInputs)
{
    constexpr uint64_t kSampleTsV2 = 133800001200000000ULL;
    constexpr uint64_t kSampleTsV3 = 133800002400000000ULL;
    const std::vector<uint8_t> v2 =
        BuildUsnV2Buffer(0x0001000000001234ULL, 0x0005000000000005ULL, 4096, USN_REASON_FILE_CREATE, FILE_ATTRIBUTE_ARCHIVE, L"kernel32.dll", kSampleTsV2);
    ParsedUsnRecord parsed{};
    uint32_t len = 0;
    ASSERT_TRUE(ParseUsnRecord(v2.data(), v2.size(), parsed, len));
    EXPECT_EQ(len, v2.size());
    EXPECT_EQ(parsed.frn, 0x0001000000001234ULL);
    EXPECT_EQ(parsed.parentFrn, 0x0005000000000005ULL);
    EXPECT_EQ(parsed.usn, 4096);
    EXPECT_EQ(parsed.timeStamp, kSampleTsV2);
    EXPECT_EQ(parsed.reason, USN_REASON_FILE_CREATE);
    EXPECT_EQ(parsed.fileName, L"kernel32.dll");
    EXPECT_FALSE(parsed.IsMetafile());

    const std::vector<uint8_t> v3 =
        BuildUsnV3Buffer(0x0002000000000008ULL, 0x0005000000000005ULL, 8192, USN_REASON_RENAME_NEW_NAME, FILE_ATTRIBUTE_DIRECTORY, L"文档", kSampleTsV3);
    ASSERT_TRUE(ParseUsnRecord(v3.data(), v3.size(), parsed, len));
    EXPECT_EQ(len, v3.size());
    EXPECT_EQ(parsed.frn, 0x0002000000000008ULL);
    EXPECT_EQ(parsed.timeStamp, kSampleTsV3);
    EXPECT_EQ(parsed.fileName, L"文档");
    EXPECT_TRUE(parsed.IsMetafile()); // MFT index 8 < 16

    // Truncated buffer rejected.
    EXPECT_FALSE(ParseUsnRecord(v2.data(), v2.size() - 4, parsed, len));
    EXPECT_FALSE(ParseUsnRecord(v2.data(), 4, parsed, len));

    // Out-of-bounds FileNameOffset / FileNameLength rejected.
    std::vector<uint8_t> badName = v2;
    USN_RECORD_V2 corrupt{};
    std::memcpy(&corrupt, badName.data(), offsetof(USN_RECORD_V2, FileName));
    corrupt.FileNameLength = 4096;
    std::memcpy(badName.data(), &corrupt, offsetof(USN_RECORD_V2, FileName));
    EXPECT_FALSE(ParseUsnRecord(badName.data(), badName.size(), parsed, len));
}

TEST(NtfsVolumeTest, DiscoversFixedVolumesAndQueriesSystemRootFrn)
{
    const std::vector<VolumeInfo> vols = EnumerateFixedVolumes();
    ASSERT_FALSE(vols.empty());
    const auto it = std::ranges::find_if(vols, [](const VolumeInfo& v) { return FoldChar(v.driveLetter) == L'c'; });
    ASSERT_NE(it, vols.end());
    EXPECT_TRUE(it->isFixed);
    EXPECT_TRUE(it->isNtfs);
    EXPECT_NE(it->serialNumber, 0u);

    uint64_t rootFrn = 0;
    DWORD err = 0;
    ASSERT_TRUE(QueryVolumeRootFrn(L'C', rootFrn, &err)) << "err=" << err;
    EXPECT_EQ(rootFrn & 0x0000FFFFFFFFFFFFULL, 5ULL);
}

TEST(NtfsVolumeTest, VolumeEligibilityPolicyHandlesFixedRemovableUsbAndExcludesNetwork)
{
    const VolumeEligibilityPolicy defaultOn{true};
    const VolumeEligibilityPolicy optOut{false};

    // Internal fixed drives are always eligible regardless of removable flag.
    EXPECT_TRUE(IsVolumeEligible(DRIVE_FIXED, false, L"NTFS", defaultOn));
    EXPECT_TRUE(IsVolumeEligible(DRIVE_FIXED, false, L"ReFS", defaultOn));
    EXPECT_TRUE(IsVolumeEligible(DRIVE_FIXED, false, L"exFAT", defaultOn));
    EXPECT_TRUE(IsVolumeEligible(DRIVE_FIXED, false, L"FAT32", defaultOn));
    EXPECT_TRUE(IsVolumeEligible(DRIVE_FIXED, false, L"NTFS", optOut));

    // Removable USB sticks and USB-bus fixed disks: default ON for NTFS/exFAT only, OFF when opted out.
    EXPECT_TRUE(IsVolumeEligible(DRIVE_REMOVABLE, true, L"NTFS", defaultOn));
    EXPECT_TRUE(IsVolumeEligible(DRIVE_REMOVABLE, true, L"exFAT", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_REMOVABLE, true, L"FAT32", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_REMOVABLE, true, L"NTFS", optOut));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_REMOVABLE, true, L"exFAT", optOut));

    EXPECT_TRUE(IsVolumeEligible(DRIVE_FIXED, true, L"NTFS", defaultOn));
    EXPECT_TRUE(IsVolumeEligible(DRIVE_FIXED, true, L"exFAT", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_FIXED, true, L"FAT32", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_FIXED, true, L"NTFS", optOut));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_FIXED, true, L"exFAT", optOut));

    // Network shares and optical/RAM/unknown drives ALWAYS stay out.
    EXPECT_FALSE(IsVolumeEligible(DRIVE_REMOTE, false, L"NTFS", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_REMOTE, false, L"SMB", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_REMOTE, true, L"exFAT", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_CDROM, false, L"UDF", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_RAMDISK, false, L"NTFS", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_NO_ROOT_DIR, false, L"NTFS", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_UNKNOWN, false, L"NTFS", defaultOn));
    EXPECT_FALSE(IsVolumeEligible(DRIVE_FIXED, false, L"", defaultOn));
}

void WriteU16Le(uint8_t* p, uint16_t v) { std::memcpy(p, &v, sizeof(v)); }
void WriteU32Le(uint8_t* p, uint32_t v) { std::memcpy(p, &v, sizeof(v)); }
void WriteU64Le(uint8_t* p, uint64_t v) { std::memcpy(p, &v, sizeof(v)); }

void AppendResidentAttr(std::vector<uint8_t>& rec, size_t& pos, uint32_t type, const std::vector<uint8_t>& payload, std::wstring_view attrName = {})
{
    const size_t nameBytes = attrName.size() * sizeof(wchar_t);
    const size_t valOff = (24 + nameBytes + 7) & ~static_cast<size_t>(7);
    const size_t attrLen = (valOff + payload.size() + 7) & ~static_cast<size_t>(7);
    ASSERT_LE(pos + attrLen + 4, rec.size());
    uint8_t* a = rec.data() + pos;
    WriteU32Le(a + 0x00, type);
    WriteU32Le(a + 0x04, static_cast<uint32_t>(attrLen));
    a[0x08] = 0; // resident
    a[0x09] = static_cast<uint8_t>(attrName.size());
    WriteU16Le(a + 0x0A, 24);
    WriteU32Le(a + 0x10, static_cast<uint32_t>(payload.size()));
    WriteU16Le(a + 0x14, static_cast<uint16_t>(valOff));
    if (nameBytes > 0)
        std::memcpy(a + 24, attrName.data(), nameBytes);
    if (!payload.empty())
        std::memcpy(a + valOff, payload.data(), payload.size());
    pos += attrLen;
}

void AppendNonResidentDataAttr(std::vector<uint8_t>& rec, size_t& pos, int64_t lowestVcn, int64_t highestVcn, uint64_t dataSize,
                               const std::vector<uint8_t>& runs, std::wstring_view attrName = {})
{
    const size_t nameBytes = attrName.size() * sizeof(wchar_t);
    const size_t runOff = (64 + nameBytes + 7) & ~static_cast<size_t>(7);
    const size_t attrLen = (runOff + runs.size() + 7) & ~static_cast<size_t>(7);
    ASSERT_LE(pos + attrLen + 4, rec.size());
    uint8_t* a = rec.data() + pos;
    WriteU32Le(a + 0x00, kAttrData);
    WriteU32Le(a + 0x04, static_cast<uint32_t>(attrLen));
    a[0x08] = 1; // non-resident
    a[0x09] = static_cast<uint8_t>(attrName.size());
    WriteU16Le(a + 0x0A, 64);
    WriteU64Le(a + 0x10, static_cast<uint64_t>(lowestVcn));
    WriteU64Le(a + 0x18, static_cast<uint64_t>(highestVcn));
    WriteU16Le(a + 0x20, static_cast<uint16_t>(runOff));
    WriteU64Le(a + 0x30, dataSize);
    if (nameBytes > 0)
        std::memcpy(a + 64, attrName.data(), nameBytes);
    if (!runs.empty())
        std::memcpy(a + runOff, runs.data(), runs.size());
    pos += attrLen;
}

std::vector<uint8_t> BuildStdInfoPayload(uint64_t lastWrite, uint32_t attrs)
{
    std::vector<uint8_t> buf(48, 0);
    WriteU64Le(buf.data() + 0x08, lastWrite);
    WriteU32Le(buf.data() + 0x20, attrs);
    return buf;
}

std::vector<uint8_t> BuildFileNamePayload(uint64_t parentFrn, uint64_t lastWrite, uint64_t realSize, uint32_t attrs, uint8_t ns, std::wstring_view name)
{
    std::vector<uint8_t> buf(0x42 + name.size() * sizeof(wchar_t), 0);
    WriteU64Le(buf.data() + 0x00, parentFrn);
    WriteU64Le(buf.data() + 0x10, lastWrite);
    WriteU64Le(buf.data() + 0x30, realSize);
    WriteU32Le(buf.data() + 0x38, attrs);
    buf[0x40] = static_cast<uint8_t>(name.size());
    buf[0x41] = ns;
    std::memcpy(buf.data() + 0x42, name.data(), name.size() * sizeof(wchar_t));
    return buf;
}

void FinalizeMftRecord(std::vector<uint8_t>& rec, size_t endPos, uint16_t seqNum, uint16_t flags, uint64_t baseFrn, uint16_t usn)
{
    ASSERT_EQ(rec.size(), 1024u);
    ASSERT_LE(endPos + 4, rec.size());
    WriteU32Le(rec.data() + endPos, kAttrEndMarker);
    const size_t usedSize = (endPos + 4 + 7) & ~static_cast<size_t>(7);

    WriteU32Le(rec.data() + 0x00, kNtfsFileSignature);
    WriteU16Le(rec.data() + 0x04, 48); // USA offset
    WriteU16Le(rec.data() + 0x06, 3);  // 1 USN + 2 sectors (512 * 2 = 1024)
    WriteU16Le(rec.data() + 0x10, seqNum);
    WriteU16Le(rec.data() + 0x14, 56); // first attribute offset
    WriteU16Le(rec.data() + 0x16, flags);
    WriteU32Le(rec.data() + 0x18, static_cast<uint32_t>(usedSize));
    WriteU32Le(rec.data() + 0x1C, 1024u);
    WriteU64Le(rec.data() + 0x20, baseFrn);

    // Save real sector-tail words into USA array and write USN sentinel at sector ends.
    const auto tail0 = static_cast<uint16_t>(rec[510] | (static_cast<uint16_t>(rec[511]) << 8u));
    const auto tail1 = static_cast<uint16_t>(rec[1022] | (static_cast<uint16_t>(rec[1023]) << 8u));
    WriteU16Le(rec.data() + 48, usn);
    WriteU16Le(rec.data() + 50, tail0);
    WriteU16Le(rec.data() + 52, tail1);
    WriteU16Le(rec.data() + 510, usn);
    WriteU16Le(rec.data() + 1022, usn);
}

TEST(MftParserTest, ParsesFixupsHardLinksDataSizeRunsAndAttributeList)
{
    constexpr uint64_t kStdMtime = 133800001234567890ULL;
    constexpr uint64_t kParentWinSxS = (1ULL << 48u) | 100ULL;
    constexpr uint64_t kParentDrivers = (2ULL << 48u) | 200ULL;
    constexpr uint64_t kParentPosix = (3ULL << 48u) | 300ULL;

    std::vector<uint8_t> rec(1024, 0);
    size_t pos = 56;
    AppendResidentAttr(rec, pos, kAttrStandardInfo, BuildStdInfoPayload(kStdMtime, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_ARCHIVE));
    AppendResidentAttr(rec, pos, kAttrFileName, BuildFileNamePayload(kParentWinSxS, 100, 123, 0, kNtfsNamespaceDos, L"ACPI~1.SYS"));
    AppendResidentAttr(rec, pos, kAttrFileName, BuildFileNamePayload(kParentWinSxS, 100, 123, 0, kNtfsNamespaceWin32, L"acpi.sys"));
    AppendResidentAttr(rec, pos, kAttrFileName, BuildFileNamePayload(kParentDrivers, 100, 123, 0, kNtfsNamespaceWin32AndDos, L"acpi.sys"));
    // Place a long POSIX name that crosses byte 510 (sector 0 fixup boundary!) to verify USA restoration.
    const std::wstring longPosix(80, L'P');
    AppendResidentAttr(rec, pos, kAttrFileName, BuildFileNamePayload(kParentPosix, 100, 123, 0, kNtfsNamespacePosix, longPosix));
    // Named ADS $DATA must be ignored for primary size; unnamed non-resident $DATA (LowestVcn=0) provides real size + runs.
    AppendResidentAttr(rec, pos, kAttrData, {1, 2, 3, 4, 5}, L"Zone.Identifier");
    // Data runs: run1 len=0x10 (16), lcnDelta=+0x20 (32); run2 len=0x08 (8), lcnDelta=-0x10 (-16 -> lcn=16); sparse len=0x04; end 0x00.
    const std::vector<uint8_t> runs = {0x11, 0x10, 0x20, 0x11, 0x08, 0xF0, 0x01, 0x04, 0x00};
    AppendNonResidentDataAttr(rec, pos, 0, 27, 9876543210ULL, runs);
    FinalizeMftRecord(rec, pos, 7, 0x0001u, 0, 0xBEEFu);

    ParsedMftRecord parsed;
    ASSERT_TRUE(ParseMftRecord(rec.data(), rec.size(), 4242, true, true, 100000, parsed));
    EXPECT_TRUE(parsed.inUse);
    EXPECT_FALSE(parsed.isDirectory);
    EXPECT_EQ(parsed.frn, (7ULL << 48u) | 4242ULL);
    EXPECT_TRUE(parsed.hasStdInfo);
    EXPECT_EQ(parsed.stdLastWrite, kStdMtime);
    EXPECT_NE(parsed.stdFileAttributes & FILE_ATTRIBUTE_HIDDEN, 0u);
    EXPECT_TRUE(parsed.hasDataSize);
    EXPECT_EQ(parsed.dataSize, 9876543210ULL);

    // DOS-only 8.3 name skipped; all 3 Win32 / Win32&DOS / POSIX hard links preserved, including restored sector-boundary bytes.
    ASSERT_EQ(parsed.fileNames.size(), 3u);
    EXPECT_EQ(parsed.fileNames[0].parentFrn, kParentWinSxS);
    EXPECT_EQ(parsed.fileNames[0].Name(), L"acpi.sys");
    EXPECT_EQ(parsed.fileNames[1].parentFrn, kParentDrivers);
    EXPECT_EQ(parsed.fileNames[1].Name(), L"acpi.sys");
    EXPECT_EQ(parsed.fileNames[2].parentFrn, kParentPosix);
    EXPECT_EQ(parsed.fileNames[2].Name(), longPosix);

    ASSERT_EQ(parsed.unnamedDataChunks.size(), 1u);
    ASSERT_EQ(parsed.unnamedDataChunks[0].runs.size(), 3u);
    EXPECT_EQ(parsed.unnamedDataChunks[0].runs[0].vcn, 0u);
    EXPECT_EQ(parsed.unnamedDataChunks[0].runs[0].lcn, 32);
    EXPECT_EQ(parsed.unnamedDataChunks[0].runs[0].clusterCount, 16u);
    EXPECT_EQ(parsed.unnamedDataChunks[0].runs[1].vcn, 16u);
    EXPECT_EQ(parsed.unnamedDataChunks[0].runs[1].lcn, 16);
    EXPECT_EQ(parsed.unnamedDataChunks[0].runs[1].clusterCount, 8u);
    EXPECT_EQ(parsed.unnamedDataChunks[0].runs[2].lcn, -1);
    EXPECT_EQ(parsed.unnamedDataChunks[0].runs[2].clusterCount, 4u);

    // Valid $ATTRIBUTE_LIST payload with 2 entries.
    std::vector<uint8_t> attrList(64, 0);
    WriteU32Le(attrList.data() + 0x00, kAttrData);
    WriteU16Le(attrList.data() + 0x04, 32);
    WriteU64Le(attrList.data() + 0x08, 0);
    WriteU64Le(attrList.data() + 0x10, (1ULL << 48u) | 0ULL);
    WriteU32Le(attrList.data() + 32 + 0x00, kAttrData);
    WriteU16Le(attrList.data() + 32 + 0x04, 32);
    WriteU64Le(attrList.data() + 32 + 0x08, 100);
    WriteU64Le(attrList.data() + 32 + 0x10, (1ULL << 48u) | 500ULL);
    std::vector<MftAttrListEntry> entries;
    ASSERT_TRUE(ParseNtfsAttributeList(attrList.data(), attrList.size(), entries));
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[1].startingVcn, 100u);
    EXPECT_EQ(entries[1].mftReference, (1ULL << 48u) | 500ULL);
}

TEST(MftParserTest, RejectsCorruptFixupsOverlongAttributesTruncatedRunsAndFuzzInputs)
{
    ParsedMftRecord parsed;

    // 1. Bad USA fixup (torn write on sector 1) rejected safely.
    {
        std::vector<uint8_t> rec(1024, 0);
        size_t pos = 56;
        AppendResidentAttr(rec, pos, kAttrStandardInfo, BuildStdInfoPayload(123, 0));
        FinalizeMftRecord(rec, pos, 1, 0x0001u, 0, 0x1234u);
        rec[1022] ^= 0xFFu;
        EXPECT_FALSE(ParseMftRecord(rec.data(), rec.size(), 100, true, true, 10000, parsed));
    }

    // 2. Out-of-bounds USA offset/count rejected safely.
    {
        std::vector<uint8_t> rec(1024, 0);
        WriteU32Le(rec.data(), kNtfsFileSignature);
        WriteU16Le(rec.data() + 0x04, 1020);
        WriteU16Le(rec.data() + 0x06, 50);
        EXPECT_FALSE(ApplyMftUsaFixups(rec.data(), rec.size()));
    }

    // 2b. Truncated / mismatched USA sector count vs recordSize rejected safely.
    {
        std::vector<uint8_t> rec(1024, 0);
        size_t pos = 56;
        AppendResidentAttr(rec, pos, kAttrStandardInfo, BuildStdInfoPayload(123, 0));
        FinalizeMftRecord(rec, pos, 1, 0x0001u, 0, 0x1234u);

        // Record is 1024 bytes (2 sectors), but usaCount = 2 declares only 1 sector (512 != 1024).
        std::vector<uint8_t> truncatedUsa = rec;
        WriteU16Le(truncatedUsa.data() + 0x06, 2);
        EXPECT_FALSE(ApplyMftUsaFixups(truncatedUsa.data(), truncatedUsa.size()));
        EXPECT_FALSE(ParseMftRecord(truncatedUsa.data(), truncatedUsa.size(), 100, true, true, 10000, parsed));

        // Zero sectors (usaCount = 1) rejected.
        std::vector<uint8_t> zeroSectorUsa = rec;
        WriteU16Le(zeroSectorUsa.data() + 0x06, 1);
        EXPECT_FALSE(ApplyMftUsaFixups(zeroSectorUsa.data(), zeroSectorUsa.size()));

        // Over-large sector count (usaCount = 4 -> 3 sectors = 1536 != 1024) rejected.
        std::vector<uint8_t> overUsa = rec;
        WriteU16Le(overUsa.data() + 0x06, 4);
        EXPECT_FALSE(ApplyMftUsaFixups(overUsa.data(), overUsa.size()));

        // Exact 512-byte 1-sector record (usaCount = 2 -> 512 == 512) succeeds.
        std::vector<uint8_t> rec512(512, 0);
        WriteU32Le(rec512.data() + 0x00, kNtfsFileSignature);
        WriteU16Le(rec512.data() + 0x04, 48);
        WriteU16Le(rec512.data() + 0x06, 2);
        WriteU16Le(rec512.data() + 48, 0x7777u);
        WriteU16Le(rec512.data() + 50, 0xABCDu);
        WriteU16Le(rec512.data() + 510, 0x7777u);
        EXPECT_TRUE(ApplyMftUsaFixups(rec512.data(), rec512.size()));
        EXPECT_EQ(rec512[510], 0xCDu);
        EXPECT_EQ(rec512[511], 0xABu);
    }

    // 3. Zero-length and overlong attribute records rejected without hanging or reading OOB.
    {
        std::vector<uint8_t> rec(1024, 0);
        WriteU32Le(rec.data() + 56, kAttrStandardInfo);
        WriteU32Le(rec.data() + 60, 0); // zero attrLen!
        FinalizeMftRecord(rec, 80, 1, 0x0001u, 0, 0x4242u);
        EXPECT_FALSE(ParseMftRecord(rec.data(), rec.size(), 101, true, true, 10000, parsed));

        std::vector<uint8_t> rec2(1024, 0);
        WriteU32Le(rec2.data() + 56, kAttrFileName);
        WriteU32Le(rec2.data() + 60, 0x7FFFFFFFu); // overlong attrLen!
        FinalizeMftRecord(rec2, 80, 1, 0x0001u, 0, 0x4242u);
        EXPECT_FALSE(ParseMftRecord(rec2.data(), rec2.size(), 102, true, true, 10000, parsed));
    }

    // 4. Truncated, zero-length, negative-LCN, and out-of-volume data runs rejected.
    {
        std::vector<MftExtent> extents;
        const std::vector<uint8_t> truncated = {0x22, 0x10, 0x00}; // needs 4 bytes after header, only 2
        EXPECT_FALSE(DecodeNtfsDataRuns(truncated.data(), truncated.size(), 0, 1000, extents));
        const std::vector<uint8_t> missingEnd = {0x11, 0x05, 0x02}; // no terminating 0x00
        EXPECT_FALSE(DecodeNtfsDataRuns(missingEnd.data(), missingEnd.size(), 0, 1000, extents));
        const std::vector<uint8_t> badLenNibble = {0x10, 0x05, 0x00}; // lenSize == 0
        EXPECT_FALSE(DecodeNtfsDataRuns(badLenNibble.data(), badLenNibble.size(), 0, 1000, extents));
        const std::vector<uint8_t> negativeLcn = {0x11, 0x05, 0xFE, 0x00}; // lcnDelta = -2 -> curLcn = -2 < 0
        EXPECT_FALSE(DecodeNtfsDataRuns(negativeLcn.data(), negativeLcn.size(), 0, 1000, extents));
        const std::vector<uint8_t> pastVolume = {0x12, 0x00, 0x08, 0x05, 0x00}; // count=2048 > maxClusters=1000
        EXPECT_FALSE(DecodeNtfsDataRuns(pastVolume.data(), pastVolume.size(), 0, 1000, extents));

        // Mid-stream failure after a valid first run must return false and leave extents empty.
        extents.push_back(MftExtent{0, 1, 1});
        const std::vector<uint8_t> midStreamFail = {0x11, 0x04, 0x10, 0x22, 0x01};
        EXPECT_FALSE(DecodeNtfsDataRuns(midStreamFail.data(), midStreamFail.size(), 0, 1000, extents));
        EXPECT_TRUE(extents.empty());

        // Non-resident $ATTRIBUTE_LIST with mid-stream failed data run must fail ParseMftRecord and leave runs empty.
        std::vector<uint8_t> badAttrListRec(1024, 0);
        size_t pos = 56;
        AppendNonResidentDataAttr(badAttrListRec, pos, 0, 3, 256, midStreamFail);
        WriteU32Le(badAttrListRec.data() + 56, kAttrAttributeList);
        FinalizeMftRecord(badAttrListRec, pos, 1, 0x0001u, 0, 0x5555u);
        EXPECT_FALSE(ParseMftRecord(badAttrListRec.data(), badAttrListRec.size(), 0, true, true, 1000, parsed));
        EXPECT_TRUE(parsed.nonResidentAttrListRuns.empty());
    }

    // 5. Corrupt $ATTRIBUTE_LIST (zero recLen, truncated, OOB name offset) rejected.
    {
        std::vector<MftAttrListEntry> entries;
        std::vector<uint8_t> badZero(32, 0);
        EXPECT_FALSE(ParseNtfsAttributeList(badZero.data(), badZero.size(), entries));
        std::vector<uint8_t> badName(32, 0);
        WriteU16Le(badName.data() + 0x04, 32);
        badName[0x06] = 10; // 20 bytes of name
        badName[0x07] = 26; // 26 + 20 > 32
        EXPECT_FALSE(ParseNtfsAttributeList(badName.data(), badName.size(), entries));
    }

    // 6. Deterministic PRNG fuzzing on raw MFT records, data runs, and attribute lists must never crash or read OOB.
    std::mt19937 rng(0xA7E10005u);
    std::vector<uint8_t> validTemplate(1024, 0);
    size_t pos = 56;
    AppendResidentAttr(validTemplate, pos, kAttrStandardInfo, BuildStdInfoPayload(133800000000000000ULL, 0));
    AppendResidentAttr(validTemplate, pos, kAttrFileName, BuildFileNamePayload(5, 0, 0, 0, kNtfsNamespaceWin32, L"fuzz.bin"));
    AppendNonResidentDataAttr(validTemplate, pos, 0, 3, 4096, {0x11, 0x04, 0x10, 0x00});
    FinalizeMftRecord(validTemplate, pos, 1, 0x0001u, 0, 0x0055u);

    for (int iter = 0; iter < 2000; ++iter) {
        std::vector<uint8_t> buf(1024);
        if ((iter & 1) == 0) {
            buf = validTemplate;
            const int flips = 1 + static_cast<int>(rng() % 16u);
            for (int f = 0; f < flips; ++f)
                buf[rng() % buf.size()] = static_cast<uint8_t>(rng() & 0xFFu);
            // Half the mutated copies keep valid signature + matching USA so the fuzzer reaches attribute parsing.
            if ((iter & 2) == 0) {
                WriteU32Le(buf.data(), kNtfsFileSignature);
                const auto usn = static_cast<uint16_t>(rng() & 0xFFFFu);
                WriteU16Le(buf.data() + 0x04, 48);
                WriteU16Le(buf.data() + 0x06, 3);
                WriteU16Le(buf.data() + 48, usn);
                WriteU16Le(buf.data() + 510, usn);
                WriteU16Le(buf.data() + 1022, usn);
            }
        } else {
            for (uint8_t& b : buf)
                b = static_cast<uint8_t>(rng() & 0xFFu);
        }
        (void)ParseMftRecord(buf.data(), buf.size(), static_cast<uint64_t>(iter) + 16ULL, true, true, 1000000, parsed);
    }

    std::vector<MftExtent> fuzzExtents;
    std::vector<MftAttrListEntry> fuzzEntries;
    for (int iter = 0; iter < 1000; ++iter) {
        const size_t len = rng() % 256u;
        std::vector<uint8_t> buf(len);
        for (uint8_t& b : buf)
            b = static_cast<uint8_t>(rng() & 0xFFu);
        (void)DecodeNtfsDataRuns(buf.data(), buf.size(), 0, 100000, fuzzExtents);
        (void)ParseNtfsAttributeList(buf.data(), buf.size(), fuzzEntries);
    }
}

bool QueryDiskFileIdentity(const wchar_t* path, uint64_t& frnOut, DWORD& linksOut)
{
    HANDLE file = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(file, &info) != FALSE;
    CloseHandle(file);
    if (!ok)
        return false;
    frnOut = (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    linksOut = info.nNumberOfLinks;
    return true;
}

TEST(NtfsVolumeTest, EnumeratesSystemVolumeReadOnlyWhenElevated)
{
    if (!IsProcessElevated())
        GTEST_SKIP() << R"(Requires elevated token to open \\.\C: read-only)";

    VolumeStore store;
    NtfsEnumOptions opts;
    opts.allowCreateJournal = false;
    opts.preferRawMft = true;
    const NtfsEnumResult res = EnumerateNtfsVolume(L'C', store, opts);
    ASSERT_TRUE(res.ok) << "EnumerateNtfsVolume failed with win32Error=" << res.win32Error;
    EXPECT_TRUE(res.usedRawMft);
    EXPECT_GT(store.Size(), 10000u);

    // Every record must carry a real 48-bit MFT record number (bits 48..63 are the legitimate 16-bit NTFS sequence number,
    // which may legitimately exceed 0x7FFF on reused slots).
    for (const uint64_t frn : store.Frns())
        ASSERT_LT(frn & 0x0000FFFFFFFFFFFFULL, 1ULL << 40);

    QueryContext ctx;
    ctx.enforcePrivacy = false;
    const SearchResult hit = ExecuteQuery(store, L"\\Windows\\System32\\ kernel32.dll", ctx);
    ASSERT_FALSE(hit.items.empty());
    const auto k32It = std::ranges::find_if(hit.items, [](const SearchHit& h) { return EqualsFolded(h.path, L"c:\\windows\\system32\\kernel32.dll"); });
    ASSERT_NE(k32It, hit.items.end());
    EXPECT_TRUE(k32It->hasMetadata);
    EXPECT_GT(k32It->size, 0u);
    EXPECT_GT(k32It->lastWrite, 0u);

    uint64_t k32DiskFrn = 0;
    DWORD k32DiskLinks = 0;
    if (QueryDiskFileIdentity(L"C:\\Windows\\System32\\kernel32.dll", k32DiskFrn, k32DiskLinks)) {
        EXPECT_EQ(k32It->frn, k32DiskFrn);
        EXPECT_GE(store.CountLinks(k32DiskFrn), k32DiskLinks);
    }

    // Verify secondary hard links outside flat System32 (e.g. System32\drivers\acpi.sys) carry their real NTFS FRN directly from $MFT.
    if (GetFileAttributesW(L"C:\\Windows\\System32\\drivers\\acpi.sys") != INVALID_FILE_ATTRIBUTES) {
        const SearchResult drvHit = ExecuteQuery(store, L"\\Windows\\System32\\drivers\\ acpi.sys", ctx);
        const auto acpiIt =
            std::ranges::find_if(drvHit.items, [](const SearchHit& h) { return EqualsFolded(h.path, L"c:\\windows\\system32\\drivers\\acpi.sys"); });
        ASSERT_NE(acpiIt, drvHit.items.end());
        uint64_t acpiDiskFrn = 0;
        DWORD acpiDiskLinks = 0;
        if (QueryDiskFileIdentity(L"C:\\Windows\\System32\\drivers\\acpi.sys", acpiDiskFrn, acpiDiskLinks)) {
            EXPECT_EQ(acpiIt->frn, acpiDiskFrn);
            EXPECT_GE(store.CountLinks(acpiDiskFrn), acpiDiskLinks);
        }
    }

    // Verify FSCTL_ENUM_USN_DATA fallback path still succeeds when raw MFT is disabled.
    VolumeStore fallbackStore;
    opts.preferRawMft = false;
    const NtfsEnumResult fbRes = EnumerateNtfsVolume(L'C', fallbackStore, opts);
    ASSERT_TRUE(fbRes.ok) << "USN fallback failed with win32Error=" << fbRes.win32Error;
    EXPECT_FALSE(fbRes.usedRawMft);
    EXPECT_GT(fallbackStore.Size(), 10000u);
}

} // namespace
