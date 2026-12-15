#include "volume_store.h"

#include "pinyin_table.h"

#include <windows.h>

#include <algorithm>
#include <array>

namespace atrium::index {

namespace {

constexpr size_t kMaxParentDepth = 128;
constexpr size_t kAsciiStackLimit = 512;

constexpr std::array<std::string_view, 12> kBuildIntermediateExtsUtf8 = {
    "pdb", "obj", "tlog", "ilk", "pch", "idb", "iobj", "ipdb", "lastbuildstate", "recipe", "tmp", "log",
};

constexpr std::array<std::wstring_view, 12> kBuildIntermediateExts = {
    L"pdb", L"obj", L"tlog", L"ilk", L"pch", L"idb", L"iobj", L"ipdb", L"lastbuildstate", L"recipe", L"tmp", L"log",
};

struct PathPartUtf8 {
    std::string_view text;
    bool isAscii = false;
};

} // namespace

uint8_t ComputeExtensionLength(std::wstring_view name, bool isFolder)
{
    if (isFolder || name.size() < 2)
        return 0;
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring_view::npos || dot == 0 || dot + 1 >= name.size())
        return 0;
    const size_t len = name.size() - dot - 1;
    return len <= 255 ? static_cast<uint8_t>(len) : 0;
}

uint8_t ComputeExtensionLengthUtf8(std::string_view foldedName, bool isFolder)
{
    if (isFolder || foldedName.size() < 2)
        return 0;
    const size_t dot = foldedName.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= foldedName.size())
        return 0;
    const size_t len = foldedName.size() - dot - 1;
    return len <= 255 ? static_cast<uint8_t>(len) : 0;
}

bool IsBuildIntermediateExtension(std::wstring_view ext)
{
    if (ext.empty() || ext.size() > 14)
        return false;
    return std::ranges::any_of(kBuildIntermediateExts, [ext](std::wstring_view candidate) { return EqualsFolded(ext, candidate); });
}

bool IsBuildIntermediateExtensionUtf8(std::string_view foldedExt)
{
    if (foldedExt.empty() || foldedExt.size() > 14)
        return false;
    return std::ranges::any_of(kBuildIntermediateExtsUtf8, [foldedExt](std::string_view candidate) { return foldedExt == candidate; });
}

uint8_t FlagsFromWin32Attributes(uint32_t win32Attributes, bool hasMetadata)
{
    uint8_t flags = 0;
    if ((win32Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        flags |= kFlagFolder;
    if ((win32Attributes & FILE_ATTRIBUTE_HIDDEN) != 0)
        flags |= kFlagHidden;
    if ((win32Attributes & FILE_ATTRIBUTE_SYSTEM) != 0)
        flags |= kFlagSystem;
    if (hasMetadata)
        flags |= kFlagHasMetadata;
    return flags;
}

std::wstring NormalizeVolumeRoot(std::wstring_view rootPath)
{
    std::wstring out(rootPath);
    while (!out.empty() && (out.back() == L'\\' || out.back() == L'/'))
        out.pop_back();
    return out;
}

VolumeStore::EncodedName VolumeStore::EncodeAndAppendName(std::wstring_view name, uint8_t baseFlags)
{
    if (name.size() > 16383)
        name = name.substr(0, 16383);

    const bool isFolder = (baseFlags & kFlagFolder) != 0;
    uint8_t flags = static_cast<uint8_t>(baseFlags & static_cast<uint8_t>(~(kFlagBuildExt | kFlagHasCjk | kFlagAscii | kFlagFoldedSame)));

    // Fast stack-only ASCII path (~97% of Windows filenames): zero heap allocs, zero Win32 calls.
    if (name.size() <= kAsciiStackLimit) {
        bool ascii = true;
        bool same = true;
        std::array<char, kAsciiStackLimit> foldedBuf{};
        std::array<char, kAsciiStackLimit> origBuf{};
        for (size_t i = 0; i < name.size(); ++i) {
            const wchar_t c = name[i];
            if (static_cast<uint16_t>(c) >= 128u) {
                ascii = false;
                break;
            }
            const auto b = static_cast<char>(c);
            origBuf[i] = b;
            if (b >= 'A' && b <= 'Z') {
                foldedBuf[i] = static_cast<char>(b + 32);
                same = false;
            } else {
                foldedBuf[i] = b;
            }
        }
        if (ascii) {
            const std::string_view foldedView(foldedBuf.data(), name.size());
            const std::string_view origView(origBuf.data(), name.size());
            const uint8_t extLen = ComputeExtensionLengthUtf8(foldedView, isFolder);
            flags |= kFlagAscii;
            if (same)
                flags |= kFlagFoldedSame;
            if (!isFolder && extLen > 0 && extLen < foldedView.size() && IsBuildIntermediateExtensionUtf8(foldedView.substr(foldedView.size() - extLen)))
                flags |= kFlagBuildExt;

            EncodedName enc{};
            enc.finalFlags = flags;
            if (pool_.TryAppendFoldedAndOrig(foldedView, origView, true, same, enc.offset)) {
                enc.foldedLen = static_cast<uint16_t>(foldedView.size());
                enc.extLen = extLen;
            }
            return enc;
        }
    }

    // General UTF-16 -> UTF-8 path (CJK / Unicode / rare >512-char names).
    const std::string origUtf8 = EncodeUtf8(name);
    const std::wstring foldedWide = FoldString(name);
    const std::string foldedUtf8 = EncodeUtf8(foldedWide);
    const bool isAscii = IsAsciiUtf8(origUtf8) && IsAsciiUtf8(foldedUtf8) && origUtf8.size() == foldedUtf8.size();
    const bool same = (foldedUtf8 == origUtf8);

    std::string_view foldedView(foldedUtf8);
    std::string_view origView(origUtf8);
    if (foldedView.size() > 65535u)
        foldedView = foldedView.substr(0, 65535u);
    if (origView.size() > 65535u)
        origView = origView.substr(0, 65535u);

    const uint8_t extLen = ComputeExtensionLengthUtf8(foldedView, isFolder);
    if (isAscii)
        flags |= kFlagAscii;
    if (same)
        flags |= kFlagFoldedSame;
    if (!isFolder && extLen > 0 && extLen < foldedView.size() && IsBuildIntermediateExtensionUtf8(foldedView.substr(foldedView.size() - extLen)))
        flags |= kFlagBuildExt;
    if (HasCjkIdeograph(name))
        flags |= kFlagHasCjk;

    EncodedName enc{};
    enc.finalFlags = flags;
    if (pool_.TryAppendFoldedAndOrig(foldedView, origView, isAscii, same, enc.offset)) {
        enc.foldedLen = static_cast<uint16_t>(foldedView.size());
        enc.extLen = extLen;
    }
    return enc;
}

void VolumeStore::CompactPool()
{
    ByteStringPool fresh;
    size_t liveBytes = 0;
    for (const FileRecord& rec : records_)
        liveBytes += pool_.EntryBytes(rec.nameOffset, rec.nameLen, (rec.flags & kFlagAscii) != 0, (rec.flags & kFlagFoldedSame) != 0);
    fresh.ReserveBytes(liveBytes);
    const auto& raw = pool_.RawBytes();
    for (FileRecord& rec : records_) {
        const size_t entryBytes = pool_.EntryBytes(rec.nameOffset, rec.nameLen, (rec.flags & kFlagAscii) != 0, (rec.flags & kFlagFoldedSame) != 0);
        uint32_t newOffset = 0;
        if (entryBytes > 0 && static_cast<size_t>(rec.nameOffset) + entryBytes <= raw.size() &&
            fresh.TryAppendRaw(raw.data() + rec.nameOffset, entryBytes, newOffset)) {
            rec.nameOffset = newOffset;
        } else {
            rec.nameOffset = 0;
            rec.nameLen = 0;
            rec.extLen = 0;
        }
    }
    pool_ = std::move(fresh);
}

bool VolumeStore::CompactPoolIfNeeded()
{
    const uint64_t total = pool_.TotalBytes();
    if (total == 0 || pool_.WastedBytes() <= total / 3)
        return false;
    CompactPool();
    return true;
}

bool VolumeStore::BuildDirectoryPathByIndexInto(uint32_t dirIndex, std::wstring& out) const
{
    out.clear();
    if (dirIndex == kRootParentIndex) {
        out = rootPath_;
        return true;
    }

    std::array<PathPartUtf8, kMaxParentDepth> parts{};
    size_t depth = 0;
    uint32_t cur = dirIndex;
    size_t estimatedChars = rootPath_.size();

    while (cur != kRootParentIndex) {
        if (depth >= kMaxParentDepth || cur >= records_.size())
            return false;
        const FileRecord& rec = records_[cur];
        if (rec.parentIndex == cur)
            return false;
        const std::string_view orig = OrigNameOf(rec);
        const bool isAscii = (rec.flags & kFlagAscii) != 0;
        parts[depth++] = PathPartUtf8{orig, isAscii};
        estimatedChars += 1 + orig.size();
        cur = rec.parentIndex;
    }

    out.reserve(estimatedChars);
    out.assign(rootPath_);
    for (size_t i = depth; i > 0; --i) {
        out.push_back(L'\\');
        AppendUtf8AsWide(parts[i - 1].text, parts[i - 1].isAscii, out);
    }
    return true;
}

bool VolumeStore::BuildFoldedDirectoryPathUtf8ByIndexInto(uint32_t dirIndex, std::string& out) const
{
    out.clear();
    if (dirIndex == kRootParentIndex) {
        out = foldedRootPathUtf8_;
        return true;
    }

    std::array<std::string_view, kMaxParentDepth> parts{};
    size_t depth = 0;
    uint32_t cur = dirIndex;
    size_t totalBytes = foldedRootPathUtf8_.size();

    while (cur != kRootParentIndex) {
        if (depth >= kMaxParentDepth || cur >= records_.size())
            return false;
        const FileRecord& rec = records_[cur];
        if (rec.parentIndex == cur)
            return false;
        const std::string_view folded = FoldedNameOf(rec);
        parts[depth++] = folded;
        totalBytes += 1 + folded.size();
        cur = rec.parentIndex;
    }

    out.reserve(totalBytes);
    out.assign(foldedRootPathUtf8_);
    for (size_t i = depth; i > 0; --i) {
        out.push_back('\\');
        out.append(parts[i - 1]);
    }
    return true;
}

bool VolumeStore::BuildDirectoryPathInto(uint64_t dirFrn, std::wstring& out) const
{
    if (dirFrn == rootFrn_) {
        out = rootPath_;
        return true;
    }
    return BuildDirectoryPathByIndexInto(FindIndex(dirFrn), out);
}

bool VolumeStore::BuildPathInto(const FileRecord& rec, std::wstring& out) const
{
    if (!BuildDirectoryPathByIndexInto(rec.parentIndex, out))
        return false;
    out.push_back(L'\\');
    AppendUtf8AsWide(OrigNameOf(rec), (rec.flags & kFlagAscii) != 0, out);
    return true;
}

std::wstring VolumeStore::BuildPathForRecord(const FileRecord& rec) const
{
    std::wstring path;
    if (!BuildPathInto(rec, path))
        return {};
    return path;
}

std::wstring VolumeStore::BuildPath(uint64_t frn) const
{
    if (frn == rootFrn_) {
        if (rootPath_.size() == 2 && rootPath_[1] == L':')
            return rootPath_ + L"\\";
        return rootPath_;
    }
    const FileRecord* rec = Find(frn);
    if (!rec)
        return {};
    return BuildPathForRecord(*rec);
}

size_t VolumeStore::MemoryBytes() const
{
    const size_t sparseBytes = sparseMetadata_ ? (sparseMetadata_->size() * (sizeof(uint64_t) + sizeof(FileMetadata) + 32)) : 0;
    const size_t largeBytes = largeSizes_ ? (largeSizes_->size() * (sizeof(uint64_t) * 2 + 32)) : 0;
    const size_t unresolvedBytes = unresolvedParents_.size() * (sizeof(uint32_t) + sizeof(uint64_t) + 24);
    const size_t childIdxBytes =
        prevSibling_.capacity() * sizeof(uint32_t) + nextSibling_.capacity() * sizeof(uint32_t) + firstChild_.size() * (sizeof(uint32_t) * 2 + 24);
    return records_.capacity() * sizeof(FileRecord) + frns_.capacity() * sizeof(uint64_t) + mtimeMinutes_.capacity() * sizeof(uint32_t) +
           size32_.capacity() * sizeof(uint32_t) + denseMetadata_.capacity() * sizeof(FileMetadata) + sparseBytes + largeBytes + unresolvedBytes +
           childIdxBytes + buckets_.capacity() * sizeof(uint32_t) + pool_.MemoryBytes();
}

void VolumeStore::Clear()
{
    records_.clear();
    frns_.clear();
    mtimeMinutes_.clear();
    size32_.clear();
    largeSizes_.reset();
    denseMetadata_.clear();
    sparseMetadata_.reset();
    buckets_.clear();
    tombstones_ = 0;
    pool_.Clear();
    bulkParentFrns_.clear();
    bulkBuilding_ = false;
    unresolvedParents_.clear();
    pendingRenames_.clear();
    ResetChildIndex();
    journalId_ = 0;
    nextUsn_ = 0;
}

void VolumeStore::Reserve(size_t expectedRecords, bool expectDenseMetadata, bool expectCompactSizes)
{
    if (expectedRecords == 0)
        return;
    records_.reserve(expectedRecords);
    frns_.reserve(expectedRecords);
    mtimeMinutes_.reserve(expectedRecords);
    if (expectDenseMetadata)
        denseMetadata_.reserve(expectedRecords);
    if (expectCompactSizes)
        size32_.reserve(expectedRecords);
    EnsureBucketCapacity(expectedRecords);
    pool_.ReserveBytes(expectedRecords * 24u);
}

void VolumeStore::ShrinkToFit()
{
    records_.shrink_to_fit();
    frns_.shrink_to_fit();
    mtimeMinutes_.shrink_to_fit();
    size32_.shrink_to_fit();
    denseMetadata_.shrink_to_fit();
    prevSibling_.shrink_to_fit();
    nextSibling_.shrink_to_fit();
    pool_.ShrinkToFit();
}

void VolumeStore::BeginBulkBuild(size_t expectedRecords)
{
    ResetChildIndex();
    bulkBuilding_ = true;
    bulkParentFrns_.clear();
    if (expectedRecords > 0)
        bulkParentFrns_.reserve(expectedRecords);
    if (!records_.empty()) {
        bulkParentFrns_.resize(records_.size(), 0ULL);
        for (size_t i = 0; i < records_.size(); ++i)
            bulkParentFrns_[i] = ParentFrnOf(records_[i]);
    }
}

void VolumeStore::FinishBulkBuild()
{
    if (!bulkBuilding_)
        return;
    bulkBuilding_ = false;
    unresolvedParents_.clear();
    const size_t n = std::min(records_.size(), bulkParentFrns_.size());
    for (size_t i = 0; i < n; ++i) {
        const uint64_t pFrn = bulkParentFrns_[i];
        if (pFrn == rootFrn_) {
            records_[i].parentIndex = kRootParentIndex;
        } else {
            const uint32_t pIdx = FindIndex(pFrn);
            records_[i].parentIndex = pIdx;
            if (pIdx == kInvalidRecordIndex && pFrn != 0)
                unresolvedParents_[static_cast<uint32_t>(i)] = pFrn;
        }
    }
    std::vector<uint64_t>().swap(bulkParentFrns_);
}

void VolumeStore::AdoptBulkData(BulkVolumeData&& data)
{
    Clear();
    rootPath_ = NormalizeVolumeRoot(data.rootPath);
    foldedRootPathUtf8_ = EncodeUtf8(FoldString(rootPath_));
    rootFrn_ = data.rootFrn;
    volumeSerial_ = data.volumeSerial;
    journalId_ = data.journalId;
    nextUsn_ = data.nextUsn;

    records_ = std::move(data.records);
    frns_ = std::move(data.frns);
    mtimeMinutes_ = std::move(data.mtimeMinutes);
    if (mtimeMinutes_.size() < records_.size())
        mtimeMinutes_.resize(records_.size(), 0u);
    size32_ = std::move(data.size32);
    largeSizes_ = std::move(data.largeSizes);
    denseMetadata_ = std::move(data.denseMetadata);
    sparseMetadata_ = std::move(data.sparseMetadata);
    pool_.AdoptBulkData(std::move(data.poolBytes));

    if (!records_.empty())
        EnsureBucketCapacity(records_.size());
}

} // namespace atrium::index
