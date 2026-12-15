#include "index_cache.h"

#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <limits>
#include <vector>

namespace atrium::index {

namespace {

constexpr uint64_t kChecksumSeed = 0x9e3779b97f4a7c15ULL;
constexpr uint64_t kMaxCachedRecords = 50000000ULL;
constexpr uint64_t kMaxCachedPoolBytes = 2000000000ULL;
constexpr uint32_t kMaxRootPathChars = 32768u;

#pragma pack(push, 1)
struct DiskCacheHeaderV3 {
    uint32_t magic = kCacheMagic;
    uint32_t version = kCacheVersion;
    uint32_t volumeSerial = 0;
    uint32_t rootPathChars = 0;
    uint64_t rootFrn = 0;
    uint64_t journalId = 0;
    int64_t nextUsn = 0;
    uint64_t recordCount = 0;
    uint64_t poolBytes = 0;
    uint64_t mtimeCount = 0;
    uint64_t size32Count = 0;
    uint64_t largeSizeCount = 0;
    uint64_t denseMetaCount = 0;
    uint64_t sparseMetaCount = 0;
    uint64_t payloadChecksum = 0;
    uint64_t headerChecksum = 0;
};

struct DiskLargeSize {
    uint64_t frn = 0;
    uint64_t size = 0;
};

struct DiskSparseMetadata {
    uint64_t frn = 0;
    uint64_t size = 0;
    uint64_t lastWrite = 0;
};
#pragma pack(pop)

static_assert(sizeof(FileRecord) == 12);
static_assert(sizeof(FileMetadata) == 16);
static_assert(sizeof(DiskLargeSize) == 16);
static_assert(sizeof(DiskSparseMetadata) == 24);

struct ScopedFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit ScopedFile(HANDLE h) : handle(h) {}
    ~ScopedFile()
    {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr)
            CloseHandle(handle);
    }
    ScopedFile(const ScopedFile&) = delete;
    ScopedFile& operator=(const ScopedFile&) = delete;
    bool Valid() const { return handle != INVALID_HANDLE_VALUE && handle != nullptr; }
};

uint64_t Mix64(uint64_t x)
{
    x ^= x >> 30u;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27u;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31u;
    return x;
}

uint64_t ChecksumUpdate(uint64_t state, const void* data, size_t bytes)
{
    const auto* p = static_cast<const uint8_t*>(data);
    size_t i = 0;
    uint64_t h0 = state;
    uint64_t h1 = state ^ kChecksumSeed;
    while (i + 16 <= bytes) {
        uint64_t w0 = 0;
        uint64_t w1 = 0;
        std::memcpy(&w0, p + i, sizeof(w0));
        std::memcpy(&w1, p + i + 8, sizeof(w1));
        h0 = (h0 ^ w0) * 0x9e3779b185ebca87ULL;
        h0 = (h0 << 27u) | (h0 >> 37u);
        h1 = (h1 ^ w1) * 0xc2b2ae3d27d4eb4fULL;
        h1 = (h1 << 31u) | (h1 >> 33u);
        i += 16;
    }
    uint64_t acc = Mix64(h0 ^ h1);
    while (i + 8 <= bytes) {
        uint64_t w = 0;
        std::memcpy(&w, p + i, sizeof(w));
        acc = Mix64(acc ^ w);
        i += 8;
    }
    if (i < bytes) {
        uint64_t tail = 0;
        std::memcpy(&tail, p + i, bytes - i);
        acc = Mix64(acc ^ tail ^ (static_cast<uint64_t>(bytes - i) << 56u));
    }
    return Mix64(acc ^ bytes);
}

uint64_t ComputeHeaderChecksum(const DiskCacheHeaderV3& hdr) { return ChecksumUpdate(kChecksumSeed, &hdr, offsetof(DiskCacheHeaderV3, headerChecksum)); }

bool WriteAll(HANDLE file, const void* data, size_t bytes, DWORD* errorOut)
{
    constexpr size_t kChunk = 16ULL << 20u;
    const auto* p = static_cast<const uint8_t*>(data);
    size_t offset = 0;
    while (offset < bytes) {
        const auto toWrite = static_cast<DWORD>(std::min(bytes - offset, kChunk));
        DWORD written = 0;
        if (!WriteFile(file, p + offset, toWrite, &written, nullptr) || written != toWrite) {
            if (errorOut)
                *errorOut = GetLastError();
            return false;
        }
        offset += written;
    }
    return true;
}

bool ReadAll(HANDLE file, void* data, size_t bytes, DWORD* errorOut)
{
    constexpr size_t kChunk = 16ULL << 20u;
    auto* p = static_cast<uint8_t*>(data);
    size_t offset = 0;
    while (offset < bytes) {
        const auto toRead = static_cast<DWORD>(std::min(bytes - offset, kChunk));
        DWORD read = 0;
        if (!ReadFile(file, p + offset, toRead, &read, nullptr) || read != toRead) {
            if (errorOut)
                *errorOut = read != toRead ? ERROR_HANDLE_EOF : GetLastError();
            return false;
        }
        offset += read;
    }
    return true;
}

bool SafeMulAdd(uint64_t count, uint64_t elemSize, uint64_t& totalInOut)
{
    if (elemSize != 0 && count > (std::numeric_limits<uint64_t>::max)() / elemSize)
        return false;
    const uint64_t prod = count * elemSize;
    if (prod > (std::numeric_limits<uint64_t>::max)() - totalInOut)
        return false;
    totalInOut += prod;
    return true;
}

bool ValidateHeaderAndSize(const DiskCacheHeaderV3& hdr, uint32_t expectedSerial, uint64_t fileSize)
{
    if (hdr.magic != kCacheMagic || hdr.version != kCacheVersion)
        return false;
    if (hdr.headerChecksum != ComputeHeaderChecksum(hdr))
        return false;
    if (expectedSerial != 0 && hdr.volumeSerial != expectedSerial)
        return false;
    if (hdr.rootPathChars == 0 || hdr.rootPathChars > kMaxRootPathChars)
        return false;
    if (hdr.recordCount > kMaxCachedRecords || hdr.poolBytes > kMaxCachedPoolBytes)
        return false;
    if (hdr.mtimeCount != 0 && hdr.mtimeCount != hdr.recordCount)
        return false;
    if (hdr.size32Count != 0 && hdr.size32Count != hdr.recordCount)
        return false;
    if (hdr.denseMetaCount != 0 && hdr.denseMetaCount != hdr.recordCount)
        return false;
    if (hdr.largeSizeCount > hdr.recordCount || hdr.sparseMetaCount > hdr.recordCount)
        return false;

    uint64_t expectedBytes = sizeof(DiskCacheHeaderV3);
    if (!SafeMulAdd(hdr.rootPathChars, sizeof(wchar_t), expectedBytes))
        return false;
    if (!SafeMulAdd(hdr.recordCount, sizeof(FileRecord), expectedBytes))
        return false;
    if (!SafeMulAdd(hdr.recordCount, sizeof(uint64_t), expectedBytes))
        return false;
    if (!SafeMulAdd(hdr.mtimeCount, sizeof(uint32_t), expectedBytes))
        return false;
    if (!SafeMulAdd(hdr.size32Count, sizeof(uint32_t), expectedBytes))
        return false;
    if (!SafeMulAdd(hdr.largeSizeCount, sizeof(DiskLargeSize), expectedBytes))
        return false;
    if (!SafeMulAdd(hdr.denseMetaCount, sizeof(FileMetadata), expectedBytes))
        return false;
    if (!SafeMulAdd(hdr.sparseMetaCount, sizeof(DiskSparseMetadata), expectedBytes))
        return false;
    if (!SafeMulAdd(hdr.poolBytes, 1u, expectedBytes))
        return false;
    return expectedBytes == fileSize;
}

bool ValidateLoadedRecords(const std::vector<FileRecord>& records, const std::vector<uint8_t>& poolBytes)
{
    const size_t recCount = records.size();
    const size_t poolSize = poolBytes.size();
    for (const FileRecord& rec : records) {
        if (rec.parentIndex != kRootParentIndex && rec.parentIndex != kInvalidRecordIndex && rec.parentIndex >= recCount)
            return false;
        if (rec.extLen > rec.nameLen)
            return false;
        if (rec.nameLen == 0)
            continue;
        const uint64_t foldedEnd = static_cast<uint64_t>(rec.nameOffset) + rec.nameLen;
        if (foldedEnd > poolSize)
            return false;
        if ((rec.flags & kFlagFoldedSame) != 0)
            continue;
        if ((rec.flags & kFlagAscii) != 0) {
            if (foldedEnd + rec.nameLen > poolSize)
                return false;
        } else {
            if (foldedEnd + sizeof(uint16_t) > poolSize)
                return false;
            uint16_t origLen = 0;
            std::memcpy(&origLen, poolBytes.data() + foldedEnd, sizeof(origLen));
            if (foldedEnd + sizeof(uint16_t) + origLen > poolSize)
                return false;
        }
    }
    return true;
}

uint64_t ComputePayloadChecksumV3(const std::wstring& rootPath, const std::vector<FileRecord>& records, const std::vector<uint64_t>& frns,
                                  const std::vector<uint32_t>& mtimeMinutes, bool includeMtime, const std::vector<uint32_t>& size32,
                                  const std::vector<DiskLargeSize>& largeSizes, const std::vector<FileMetadata>& denseMetadata,
                                  const std::vector<DiskSparseMetadata>& sparseMetadata, const std::vector<uint8_t>& poolBytes)
{
    uint64_t hash = ChecksumUpdate(kChecksumSeed, rootPath.data(), rootPath.size() * sizeof(wchar_t));
    if (!records.empty())
        hash = ChecksumUpdate(hash, records.data(), records.size() * sizeof(FileRecord));
    if (!frns.empty())
        hash = ChecksumUpdate(hash, frns.data(), frns.size() * sizeof(uint64_t));
    if (includeMtime && !mtimeMinutes.empty())
        hash = ChecksumUpdate(hash, mtimeMinutes.data(), mtimeMinutes.size() * sizeof(uint32_t));
    if (!size32.empty())
        hash = ChecksumUpdate(hash, size32.data(), size32.size() * sizeof(uint32_t));
    if (!largeSizes.empty())
        hash = ChecksumUpdate(hash, largeSizes.data(), largeSizes.size() * sizeof(DiskLargeSize));
    if (!denseMetadata.empty())
        hash = ChecksumUpdate(hash, denseMetadata.data(), denseMetadata.size() * sizeof(FileMetadata));
    if (!sparseMetadata.empty())
        hash = ChecksumUpdate(hash, sparseMetadata.data(), sparseMetadata.size() * sizeof(DiskSparseMetadata));
    if (!poolBytes.empty())
        hash = ChecksumUpdate(hash, poolBytes.data(), poolBytes.size());
    return hash;
}

} // namespace

// LocalSystem's own local app data: only SYSTEM and administrators may write or read it there. Not
// %ProgramData%, where any user may make the folder first (and point it elsewhere) and read the
// index, every user's file names.
std::wstring DefaultCacheDirectory()
{
    PWSTR system = nullptr;
    std::wstring base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_System, 0, nullptr, &system)) && system != nullptr) {
        base = system;
        CoTaskMemFree(system);
    }
    if (base.empty())
        base = L"C:\\Windows\\System32";
    return base + L"\\config\\systemprofile\\AppData\\Local\\Atrium\\Index";
}

std::wstring CacheFilePath(std::wstring_view cacheDir, uint32_t volumeSerial)
{
    wchar_t name[24]{};
    swprintf_s(name, L"%08X.idx", volumeSerial);
    std::wstring out(cacheDir);
    while (!out.empty() && (out.back() == L'\\' || out.back() == L'/'))
        out.pop_back();
    out.push_back(L'\\');
    out.append(name);
    return out;
}

bool EnsureDirectoryTree(std::wstring_view dirPath)
{
    if (dirPath.empty())
        return false;
    std::wstring path(dirPath);
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/'))
        path.pop_back();
    if (CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS)
        return true;

    size_t pos = 0;
    if (path.size() >= 2 && path[1] == L':')
        pos = 3;
    while (pos < path.size()) {
        const size_t slash = path.find_first_of(L"\\/", pos);
        const std::wstring prefix = (slash == std::wstring::npos) ? path : path.substr(0, slash);
        if (!prefix.empty() && !CreateDirectoryW(prefix.c_str(), nullptr)) {
            const DWORD err = GetLastError();
            if (err != ERROR_ALREADY_EXISTS)
                return false;
        }
        if (slash == std::wstring::npos)
            break;
        pos = slash + 1;
    }
    return true;
}

bool SaveVolumeCache(const VolumeStore& store, std::wstring_view filePath, DWORD* errorOut)
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    if (filePath.empty() || store.RootPath().empty() || store.RootPath().size() > kMaxRootPathChars) {
        if (errorOut)
            *errorOut = ERROR_INVALID_PARAMETER;
        return false;
    }

    const std::wstring targetPath(filePath);
    const size_t slash = targetPath.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        EnsureDirectoryTree(std::wstring_view(targetPath).substr(0, slash));

    const auto& records = store.Records();
    const auto& frns = store.Frns();
    const auto& mtimeMinutes = store.MtimeMinutes();
    const auto& size32 = store.Size32();
    const auto& denseMeta = store.DenseMetadata();
    const auto& poolBytes = store.Pool().RawBytes();

    const bool hasAnyMtime = std::ranges::any_of(mtimeMinutes, [](uint32_t m) { return m != 0; });

    std::vector<DiskLargeSize> largeSizes;
    if (const auto* ls = store.LargeSizes(); ls != nullptr && !ls->empty()) {
        largeSizes.reserve(ls->size());
        for (const auto& [frn, sz] : *ls)
            largeSizes.push_back(DiskLargeSize{frn, sz});
    }

    std::vector<DiskSparseMetadata> sparseMeta;
    if (const auto* sm = store.SparseMetadata(); sm != nullptr && !sm->empty()) {
        sparseMeta.reserve(sm->size());
        for (const auto& [frn, meta] : *sm)
            sparseMeta.push_back(DiskSparseMetadata{frn, meta.size, meta.lastWrite});
    }

    DiskCacheHeaderV3 hdr{};
    hdr.volumeSerial = store.VolumeSerial();
    hdr.rootPathChars = static_cast<uint32_t>(store.RootPath().size());
    hdr.rootFrn = store.RootFrn();
    hdr.journalId = store.JournalId();
    hdr.nextUsn = store.NextUsn();
    hdr.recordCount = records.size();
    hdr.poolBytes = poolBytes.size();
    hdr.mtimeCount = hasAnyMtime ? mtimeMinutes.size() : 0ULL;
    hdr.size32Count = size32.size();
    hdr.largeSizeCount = largeSizes.size();
    hdr.denseMetaCount = denseMeta.size();
    hdr.sparseMetaCount = sparseMeta.size();
    hdr.payloadChecksum =
        ComputePayloadChecksumV3(store.RootPath(), records, frns, mtimeMinutes, hasAnyMtime, size32, largeSizes, denseMeta, sparseMeta, poolBytes);
    hdr.headerChecksum = ComputeHeaderChecksum(hdr);

    const std::wstring tmpPath = targetPath + L".tmp." + std::to_wstring(GetCurrentProcessId());
    bool wroteOk = false;
    {
        const ScopedFile file(CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file.Valid()) {
            if (errorOut)
                *errorOut = GetLastError();
            return false;
        }

        wroteOk = WriteAll(file.handle, &hdr, sizeof(hdr), errorOut) &&
                  WriteAll(file.handle, store.RootPath().data(), store.RootPath().size() * sizeof(wchar_t), errorOut) &&
                  (records.empty() || WriteAll(file.handle, records.data(), records.size() * sizeof(FileRecord), errorOut)) &&
                  (frns.empty() || WriteAll(file.handle, frns.data(), frns.size() * sizeof(uint64_t), errorOut)) &&
                  (!hasAnyMtime || mtimeMinutes.empty() || WriteAll(file.handle, mtimeMinutes.data(), mtimeMinutes.size() * sizeof(uint32_t), errorOut)) &&
                  (size32.empty() || WriteAll(file.handle, size32.data(), size32.size() * sizeof(uint32_t), errorOut)) &&
                  (largeSizes.empty() || WriteAll(file.handle, largeSizes.data(), largeSizes.size() * sizeof(DiskLargeSize), errorOut)) &&
                  (denseMeta.empty() || WriteAll(file.handle, denseMeta.data(), denseMeta.size() * sizeof(FileMetadata), errorOut)) &&
                  (sparseMeta.empty() || WriteAll(file.handle, sparseMeta.data(), sparseMeta.size() * sizeof(DiskSparseMetadata), errorOut)) &&
                  (poolBytes.empty() || WriteAll(file.handle, poolBytes.data(), poolBytes.size(), errorOut));
        if (wroteOk && !FlushFileBuffers(file.handle)) {
            wroteOk = false;
            if (errorOut)
                *errorOut = GetLastError();
        }
    }
    if (!wroteOk) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (errorOut)
            *errorOut = GetLastError();
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    return true;
}

bool LoadVolumeCache(std::wstring_view filePath, uint32_t expectedSerial, VolumeStore& storeOut, DWORD* errorOut)
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    const std::wstring path(filePath);
    const ScopedFile file(
        CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.Valid()) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }

    LARGE_INTEGER sizeLi{};
    if (!GetFileSizeEx(file.handle, &sizeLi) || sizeLi.QuadPart < static_cast<LONGLONG>(sizeof(DiskCacheHeaderV3))) {
        if (errorOut)
            *errorOut = ERROR_INVALID_DATA;
        return false;
    }

    DiskCacheHeaderV3 hdr{};
    if (!ReadAll(file.handle, &hdr, sizeof(hdr), errorOut))
        return false;
    if (!ValidateHeaderAndSize(hdr, expectedSerial, static_cast<uint64_t>(sizeLi.QuadPart))) {
        if (errorOut)
            *errorOut = ERROR_INVALID_DATA;
        return false;
    }

    BulkVolumeData bulk;
    bulk.rootPath.resize(hdr.rootPathChars);
    bulk.rootFrn = hdr.rootFrn;
    bulk.volumeSerial = hdr.volumeSerial;
    bulk.journalId = hdr.journalId;
    bulk.nextUsn = hdr.nextUsn;
    bulk.records.resize(static_cast<size_t>(hdr.recordCount));
    bulk.frns.resize(static_cast<size_t>(hdr.recordCount));
    bulk.mtimeMinutes.resize(static_cast<size_t>(hdr.mtimeCount));
    bulk.size32.resize(static_cast<size_t>(hdr.size32Count));
    bulk.denseMetadata.resize(static_cast<size_t>(hdr.denseMetaCount));
    bulk.poolBytes.resize(static_cast<size_t>(hdr.poolBytes));

    std::vector<DiskLargeSize> largeSizes(static_cast<size_t>(hdr.largeSizeCount));
    std::vector<DiskSparseMetadata> sparseMeta(static_cast<size_t>(hdr.sparseMetaCount));

    if (!ReadAll(file.handle, bulk.rootPath.data(), bulk.rootPath.size() * sizeof(wchar_t), errorOut) ||
        (!bulk.records.empty() && !ReadAll(file.handle, bulk.records.data(), bulk.records.size() * sizeof(FileRecord), errorOut)) ||
        (!bulk.frns.empty() && !ReadAll(file.handle, bulk.frns.data(), bulk.frns.size() * sizeof(uint64_t), errorOut)) ||
        (!bulk.mtimeMinutes.empty() && !ReadAll(file.handle, bulk.mtimeMinutes.data(), bulk.mtimeMinutes.size() * sizeof(uint32_t), errorOut)) ||
        (!bulk.size32.empty() && !ReadAll(file.handle, bulk.size32.data(), bulk.size32.size() * sizeof(uint32_t), errorOut)) ||
        (!largeSizes.empty() && !ReadAll(file.handle, largeSizes.data(), largeSizes.size() * sizeof(DiskLargeSize), errorOut)) ||
        (!bulk.denseMetadata.empty() && !ReadAll(file.handle, bulk.denseMetadata.data(), bulk.denseMetadata.size() * sizeof(FileMetadata), errorOut)) ||
        (!sparseMeta.empty() && !ReadAll(file.handle, sparseMeta.data(), sparseMeta.size() * sizeof(DiskSparseMetadata), errorOut)) ||
        (!bulk.poolBytes.empty() && !ReadAll(file.handle, bulk.poolBytes.data(), bulk.poolBytes.size(), errorOut))) {
        return false;
    }

    const bool hasMtime = hdr.mtimeCount > 0;
    const uint64_t actualCrc = ComputePayloadChecksumV3(bulk.rootPath, bulk.records, bulk.frns, bulk.mtimeMinutes, hasMtime, bulk.size32, largeSizes,
                                                        bulk.denseMetadata, sparseMeta, bulk.poolBytes);
    if (actualCrc != hdr.payloadChecksum) {
        if (errorOut)
            *errorOut = ERROR_CRC;
        return false;
    }

    if (!ValidateLoadedRecords(bulk.records, bulk.poolBytes)) {
        if (errorOut)
            *errorOut = ERROR_INVALID_DATA;
        return false;
    }

    if (!largeSizes.empty()) {
        bulk.largeSizes = std::make_unique<std::unordered_map<uint64_t, uint64_t>>();
        bulk.largeSizes->reserve(largeSizes.size());
        for (const DiskLargeSize& ls : largeSizes)
            (*bulk.largeSizes)[ls.frn] = ls.size;
    }
    if (!sparseMeta.empty()) {
        bulk.sparseMetadata = std::make_unique<std::unordered_map<uint64_t, FileMetadata>>();
        bulk.sparseMetadata->reserve(sparseMeta.size());
        for (const DiskSparseMetadata& sm : sparseMeta)
            (*bulk.sparseMetadata)[sm.frn] = FileMetadata{sm.size, sm.lastWrite};
    }

    VolumeStore loaded;
    loaded.AdoptBulkData(std::move(bulk));
    storeOut = std::move(loaded);
    return true;
}

size_t PruneIncompatibleCacheFiles(std::wstring_view cacheDir)
{
    if (cacheDir.empty())
        return 0;
    std::wstring dir(cacheDir);
    while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/'))
        dir.pop_back();

    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((dir + L"\\*.idx*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE)
        return 0;

    size_t removed = 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            continue;
        const std::wstring_view name(fd.cFileName);
        const std::wstring fullPath = dir + L"\\" + std::wstring(name);
        if (name.find(L".idx.tmp.") != std::wstring_view::npos) {
            if (DeleteFileW(fullPath.c_str()))
                ++removed;
            continue;
        }
        if (!name.ends_with(L".idx"))
            continue;

        bool incompatible = false;
        {
            const ScopedFile file(
                CreateFileW(fullPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (file.Valid()) {
                uint32_t prefix[2]{};
                DWORD read = 0;
                if (ReadFile(file.handle, prefix, sizeof(prefix), &read, nullptr) && read == sizeof(prefix) && prefix[0] == kCacheMagic &&
                    prefix[1] != kCacheVersion) {
                    incompatible = true;
                }
            }
        }
        if (incompatible && DeleteFileW(fullPath.c_str()))
            ++removed;
    } while (FindNextFileW(find, &fd));

    FindClose(find);
    return removed;
}

bool ReplaceBinaryFileAtomically(std::wstring_view sourcePath, std::wstring_view targetPath, DWORD* errorOut)
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    if (sourcePath.empty() || targetPath.empty()) {
        if (errorOut)
            *errorOut = ERROR_INVALID_PARAMETER;
        return false;
    }

    const std::filesystem::path src(sourcePath);
    const std::filesystem::path dst(targetPath);
    std::error_code ec;
    if (std::filesystem::equivalent(src, dst, ec))
        return true;

    const std::filesystem::path parent = dst.parent_path();
    if (!parent.empty())
        std::filesystem::create_directories(parent, ec);

    const std::wstring staged = dst.wstring() + L".new." + std::to_wstring(GetCurrentProcessId());
    if (!CopyFileW(src.c_str(), staged.c_str(), FALSE)) {
        if (errorOut)
            *errorOut = GetLastError();
        DeleteFileW(staged.c_str());
        return false;
    }

    const ScopedFile waitEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    DWORD lastErr = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 25; ++attempt) {
        if (MoveFileExW(staged.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        lastErr = GetLastError();
        if (lastErr != ERROR_SHARING_VIOLATION && lastErr != ERROR_ACCESS_DENIED && lastErr != ERROR_LOCK_VIOLATION)
            break;
        if (waitEvent.Valid())
            WaitForSingleObject(waitEvent.handle, 100);
    }

    DeleteFileW(staged.c_str());
    if (errorOut)
        *errorOut = lastErr;
    return false;
}

} // namespace atrium::index
