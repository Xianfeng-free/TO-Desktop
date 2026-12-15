#include "frecency_store.h"

#include "index_cache.h"
#include "index_protocol.h"
#include "string_pool.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace atrium::index {

namespace {

constexpr uint64_t kFrecChecksumSeed = 0x517cc1b727220a95ULL;
constexpr size_t kMaxFrecPathUtf8Bytes = kMaxPathChars * 3u;

#pragma pack(push, 1)
struct DiskFrecencyHeader {
    uint32_t magic = kFrecencyMagic;
    uint32_t version = kFrecencyVersion;
    uint32_t entryCount = 0;
    uint32_t reserved = 0;
    uint64_t payloadChecksum = 0;
    uint64_t headerChecksum = 0;
};
#pragma pack(pop)

struct ScopedFileHandle {
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit ScopedFileHandle(HANDLE h) : handle(h) {}
    ~ScopedFileHandle()
    {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr)
            CloseHandle(handle);
    }
    ScopedFileHandle(const ScopedFileHandle&) = delete;
    ScopedFileHandle& operator=(const ScopedFileHandle&) = delete;
    bool Valid() const { return handle != INVALID_HANDLE_VALUE && handle != nullptr; }
};

uint64_t CurrentUtcFileTimeNow()
{
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

uint64_t MixFrec64(uint64_t x)
{
    x ^= x >> 30u;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27u;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31u;
    return x;
}

uint64_t HashBytesFrec(uint64_t state, const void* data, size_t bytes)
{
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = state;
    size_t i = 0;
    while (i + 8 <= bytes) {
        uint64_t w = 0;
        std::memcpy(&w, p + i, sizeof(w));
        h = MixFrec64(h ^ w);
        i += 8;
    }
    if (i < bytes) {
        uint64_t tail = 0;
        std::memcpy(&tail, p + i, bytes - i);
        h = MixFrec64(h ^ tail ^ (static_cast<uint64_t>(bytes - i) << 56u));
    }
    return MixFrec64(h ^ bytes);
}

uint64_t ComputeFrecHeaderChecksum(const DiskFrecencyHeader& hdr)
{
    return HashBytesFrec(kFrecChecksumSeed, &hdr, offsetof(DiskFrecencyHeader, headerChecksum));
}

bool WriteAllBytes(HANDLE file, const void* data, size_t bytes, DWORD* errorOut)
{
    const auto* p = static_cast<const uint8_t*>(data);
    size_t offset = 0;
    while (offset < bytes) {
        const auto chunk = static_cast<DWORD>(std::min<size_t>(bytes - offset, 1ULL << 20u));
        DWORD written = 0;
        if (!WriteFile(file, p + offset, chunk, &written, nullptr) || written != chunk) {
            if (errorOut)
                *errorOut = GetLastError();
            return false;
        }
        offset += written;
    }
    return true;
}

bool ReadAllBytes(HANDLE file, void* data, size_t bytes, DWORD* errorOut)
{
    auto* p = static_cast<uint8_t*>(data);
    size_t offset = 0;
    while (offset < bytes) {
        const auto chunk = static_cast<DWORD>(std::min<size_t>(bytes - offset, 1ULL << 20u));
        DWORD read = 0;
        if (!ReadFile(file, p + offset, chunk, &read, nullptr) || read != chunk) {
            if (errorOut)
                *errorOut = read != chunk ? ERROR_HANDLE_EOF : GetLastError();
            return false;
        }
        offset += read;
    }
    return true;
}

std::string_view LeafNameOfFoldedPath(std::string_view foldedPathUtf8)
{
    const size_t slash = foldedPathUtf8.rfind('\\');
    return slash == std::string_view::npos ? foldedPathUtf8 : foldedPathUtf8.substr(slash + 1);
}

} // namespace

std::string NormalizeFrecencyPathUtf8(std::wstring_view rawPath)
{
    if (rawPath.empty() || rawPath.size() > kMaxPathChars)
        return {};
    std::wstring clean(rawPath);
    for (wchar_t& c : clean) {
        if (c == L'/')
            c = L'\\';
    }
    while (!clean.empty() && clean.back() == L'\\')
        clean.pop_back();
    if (clean.empty())
        return {};
    return EncodeUtf8(FoldString(clean));
}

bool IsValidSidFileStem(std::wstring_view sid)
{
    if (sid.size() < 4 || sid.size() > 128)
        return false;
    if (sid[0] != L'S' || sid[1] != L'-')
        return false;
    bool hasDigit = false;
    for (size_t i = 2; i < sid.size(); ++i) {
        const wchar_t c = sid[i];
        if (c >= L'0' && c <= L'9') {
            hasDigit = true;
        } else if (c == L'-') {
            if (i + 1 >= sid.size() || sid[i - 1] == L'-')
                return false;
        } else {
            return false;
        }
    }
    return hasDigit;
}

int32_t ComputeFrecencyBonus(uint32_t openCount, uint64_t lastOpenedFileTime, uint64_t nowFileTime)
{
    if (openCount == 0)
        return 0;
    double ageDays = 0.0;
    if (nowFileTime != 0 && lastOpenedFileTime != 0 && lastOpenedFileTime < nowFileTime) {
        const double diffSeconds = static_cast<double>(nowFileTime - lastOpenedFileTime) / 10000000.0;
        ageDays = diffSeconds / 86400.0;
    }
    const double freq = std::log2(1.0 + static_cast<double>(std::min<uint32_t>(openCount, 1000u)));
    const double raw = (6000.0 + 3000.0 * freq) / (1.0 + ageDays / 14.0);
    return std::clamp<int32_t>(static_cast<int32_t>(raw), 0, kMaxFrecencyBonus);
}

uint64_t FrecencySnapshot::HashLeafUtf8(std::string_view leaf, uint64_t seed)
{
    uint64_t h = seed;
    for (const char c : leaf) {
        h ^= static_cast<uint8_t>(c);
        h *= 0x100000001b3ULL;
    }
    return MixFrec64(h ^ leaf.size());
}

FrecencySnapshot::FrecencySnapshot(std::unordered_map<std::string, FrecencyEntry> entries) : entries_(std::move(entries))
{
    for (const auto& [pathUtf8, entry] : entries_) {
        if (entry.openCount == 0)
            continue;
        const std::string_view leaf = LeafNameOfFoldedPath(pathUtf8);
        if (leaf.empty())
            continue;
        const uint64_t h1 = HashLeafUtf8(leaf, 0xcbf29ce484222325ULL);
        const uint64_t h2 = HashLeafUtf8(leaf, 0x9e3779b97f4a7c15ULL);
        const auto b1 = static_cast<uint32_t>(h1 & 2047u);
        const auto b2 = static_cast<uint32_t>(h2 & 2047u);
        leafBloom_[b1 >> 6u] |= (1ULL << (b1 & 63u));
        leafBloom_[b2 >> 6u] |= (1ULL << (b2 & 63u));
    }
}

bool FrecencySnapshot::MightMatchLeaf(std::string_view foldedLeafUtf8) const
{
    if (entries_.empty() || foldedLeafUtf8.empty())
        return false;
    const uint64_t h1 = HashLeafUtf8(foldedLeafUtf8, 0xcbf29ce484222325ULL);
    const auto b1 = static_cast<uint32_t>(h1 & 2047u);
    if ((leafBloom_[b1 >> 6u] & (1ULL << (b1 & 63u))) == 0)
        return false;
    const uint64_t h2 = HashLeafUtf8(foldedLeafUtf8, 0x9e3779b97f4a7c15ULL);
    const auto b2 = static_cast<uint32_t>(h2 & 2047u);
    return (leafBloom_[b2 >> 6u] & (1ULL << (b2 & 63u))) != 0;
}

int32_t FrecencySnapshot::BonusForFoldedPath(std::string_view foldedPathUtf8, uint64_t nowFileTime) const
{
    if (entries_.empty() || foldedPathUtf8.empty())
        return 0;
    const auto it = entries_.find(std::string(foldedPathUtf8));
    if (it == entries_.end())
        return 0;
    return ComputeFrecencyBonus(it->second.openCount, it->second.lastOpened, nowFileTime);
}

FrecencyTable::FrecencyTable(size_t maxEntries) : maxEntries_(std::max<size_t>(1u, maxEntries)) {}

void FrecencyTable::EvictLowestScoring(uint64_t nowFileTime)
{
    if (entries_.empty())
        return;
    auto victim = entries_.begin();
    int32_t victimBonus = ComputeFrecencyBonus(victim->second.openCount, victim->second.lastOpened, nowFileTime);
    for (auto it = std::next(entries_.begin()); it != entries_.end(); ++it) {
        const int32_t bonus = ComputeFrecencyBonus(it->second.openCount, it->second.lastOpened, nowFileTime);
        if (bonus < victimBonus || (bonus == victimBonus && it->second.lastOpened < victim->second.lastOpened) ||
            (bonus == victimBonus && it->second.lastOpened == victim->second.lastOpened && it->first < victim->first)) {
            victim = it;
            victimBonus = bonus;
        }
    }
    entries_.erase(victim);
}

void FrecencyTable::RebuildSnapshot()
{
    if (entries_.empty())
        cachedSnapshot_.reset();
    else
        cachedSnapshot_ = std::make_shared<const FrecencySnapshot>(entries_);
}

void FrecencyTable::NoteOpened(std::wstring_view rawPath, uint64_t nowFileTime)
{
    const std::string key = NormalizeFrecencyPathUtf8(rawPath);
    if (key.empty() || key.size() > kMaxFrecPathUtf8Bytes)
        return;
    const uint64_t now = nowFileTime != 0 ? nowFileTime : CurrentUtcFileTimeNow();

    const auto it = entries_.find(key);
    if (it != entries_.end()) {
        if (it->second.openCount < (std::numeric_limits<uint32_t>::max)())
            ++it->second.openCount;
        it->second.lastOpened = std::max(now, it->second.lastOpened);
    } else {
        while (entries_.size() >= maxEntries_)
            EvictLowestScoring(now);
        entries_.emplace(key, FrecencyEntry{1u, now});
    }
    RebuildSnapshot();
}

std::shared_ptr<const FrecencySnapshot> FrecencyTable::Snapshot() const { return cachedSnapshot_; }

bool FrecencyTable::SaveToFile(std::wstring_view filePath, DWORD* errorOut) const
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    if (filePath.empty()) {
        if (errorOut)
            *errorOut = ERROR_INVALID_PARAMETER;
        return false;
    }

    const std::wstring targetPath(filePath);
    const size_t slash = targetPath.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        EnsureDirectoryTree(std::wstring_view(targetPath).substr(0, slash));

    std::vector<uint8_t> payload;
    payload.reserve(entries_.size() * 64u);
    auto appendPod = [&payload](const auto& val) {
        const size_t prev = payload.size();
        payload.resize(prev + sizeof(val));
        std::memcpy(payload.data() + prev, &val, sizeof(val));
    };
    for (const auto& [pathUtf8, entry] : entries_) {
        if (pathUtf8.empty() || pathUtf8.size() > kMaxFrecPathUtf8Bytes)
            continue;
        appendPod(entry.openCount);
        appendPod(entry.lastOpened);
        const auto pathLen = static_cast<uint32_t>(pathUtf8.size());
        appendPod(pathLen);
        const size_t prev = payload.size();
        payload.resize(prev + pathLen);
        std::memcpy(payload.data() + prev, pathUtf8.data(), pathLen);
    }

    DiskFrecencyHeader hdr{};
    hdr.entryCount = static_cast<uint32_t>(entries_.size());
    hdr.payloadChecksum = HashBytesFrec(kFrecChecksumSeed, payload.data(), payload.size());
    hdr.headerChecksum = ComputeFrecHeaderChecksum(hdr);

    const std::wstring tmpPath = targetPath + L".tmp." + std::to_wstring(GetCurrentProcessId());
    bool wroteOk = false;
    {
        const ScopedFileHandle file(CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file.Valid()) {
            if (errorOut)
                *errorOut = GetLastError();
            return false;
        }
        wroteOk = WriteAllBytes(file.handle, &hdr, sizeof(hdr), errorOut) &&
                  (payload.empty() || WriteAllBytes(file.handle, payload.data(), payload.size(), errorOut)) && FlushFileBuffers(file.handle) != FALSE;
        if (!wroteOk && errorOut && *errorOut == ERROR_SUCCESS)
            *errorOut = GetLastError();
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

bool FrecencyTable::LoadFromFile(std::wstring_view filePath, DWORD* errorOut)
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    if (filePath.empty()) {
        if (errorOut)
            *errorOut = ERROR_INVALID_PARAMETER;
        return false;
    }

    const std::wstring path(filePath);
    const ScopedFileHandle file(
        CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file.Valid()) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }

    LARGE_INTEGER sizeLi{};
    if (!GetFileSizeEx(file.handle, &sizeLi) || sizeLi.QuadPart < static_cast<LONGLONG>(sizeof(DiskFrecencyHeader)) ||
        sizeLi.QuadPart > static_cast<LONGLONG>(32ULL << 20u)) {
        if (errorOut)
            *errorOut = ERROR_INVALID_DATA;
        return false;
    }

    DiskFrecencyHeader hdr{};
    if (!ReadAllBytes(file.handle, &hdr, sizeof(hdr), errorOut))
        return false;
    if (hdr.magic != kFrecencyMagic || hdr.version != kFrecencyVersion || hdr.reserved != 0 || hdr.entryCount > kMaxFrecencyEntries * 4u ||
        hdr.headerChecksum != ComputeFrecHeaderChecksum(hdr)) {
        if (errorOut)
            *errorOut = ERROR_INVALID_DATA;
        return false;
    }

    const size_t payloadBytes = static_cast<size_t>(sizeLi.QuadPart) - sizeof(DiskFrecencyHeader);
    std::vector<uint8_t> payload(payloadBytes);
    if (payloadBytes > 0 && !ReadAllBytes(file.handle, payload.data(), payloadBytes, errorOut))
        return false;
    if (HashBytesFrec(kFrecChecksumSeed, payload.data(), payload.size()) != hdr.payloadChecksum) {
        if (errorOut)
            *errorOut = ERROR_CRC;
        return false;
    }

    std::unordered_map<std::string, FrecencyEntry> loaded;
    loaded.reserve(std::min<size_t>(hdr.entryCount, maxEntries_));
    size_t pos = 0;
    for (uint32_t i = 0; i < hdr.entryCount; ++i) {
        if (pos + sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint32_t) > payload.size()) {
            if (errorOut)
                *errorOut = ERROR_INVALID_DATA;
            return false;
        }
        uint32_t count = 0;
        uint64_t lastOpened = 0;
        uint32_t pathLen = 0;
        std::memcpy(&count, payload.data() + pos, sizeof(count));
        pos += sizeof(count);
        std::memcpy(&lastOpened, payload.data() + pos, sizeof(lastOpened));
        pos += sizeof(lastOpened);
        std::memcpy(&pathLen, payload.data() + pos, sizeof(pathLen));
        pos += sizeof(pathLen);
        if (pathLen == 0 || pathLen > kMaxFrecPathUtf8Bytes || pos + pathLen > payload.size()) {
            if (errorOut)
                *errorOut = ERROR_INVALID_DATA;
            return false;
        }
        std::string key(reinterpret_cast<const char*>(payload.data() + pos), pathLen);
        pos += pathLen;
        if (count > 0)
            loaded[std::move(key)] = FrecencyEntry{count, lastOpened};
    }
    if (pos != payload.size()) {
        if (errorOut)
            *errorOut = ERROR_INVALID_DATA;
        return false;
    }

    entries_ = std::move(loaded);
    const uint64_t now = CurrentUtcFileTimeNow();
    while (entries_.size() > maxEntries_)
        EvictLowestScoring(now);
    RebuildSnapshot();
    return true;
}

FrecencyManager::FrecencyManager(std::wstring cacheDir, size_t maxEntriesPerUser)
    : cacheDir_(std::move(cacheDir)),
      maxEntriesPerUser_(std::max<size_t>(1u, maxEntriesPerUser))
{
}

std::wstring FrecencyManager::FilePathForSid(std::wstring_view clientSid) const
{
    if (cacheDir_.empty() || !IsValidSidFileStem(clientSid))
        return {};
    std::wstring path = cacheDir_;
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/'))
        path.pop_back();
    path += L"\\frecency\\";
    path.append(clientSid);
    path += L".frec";
    return path;
}

FrecencyTable& FrecencyManager::LoadOrCreateLocked(const std::wstring& sid)
{
    auto it = bySid_.find(sid);
    if (it != bySid_.end())
        return it->second;

    FrecencyTable table(maxEntriesPerUser_);
    const std::wstring path = FilePathForSid(sid);
    if (!path.empty())
        table.LoadFromFile(path);
    return bySid_.emplace(sid, std::move(table)).first->second;
}

void FrecencyManager::NoteOpened(std::wstring_view clientSid, std::wstring_view path, uint64_t nowFileTime)
{
    if (!IsValidSidFileStem(clientSid) || path.empty())
        return;
    const std::wstring sidKey(clientSid);
    std::unique_lock lock(mutex_);
    FrecencyTable& table = LoadOrCreateLocked(sidKey);
    table.NoteOpened(path, nowFileTime);
    const std::wstring filePath = FilePathForSid(sidKey);
    if (!filePath.empty())
        table.SaveToFile(filePath);
}

std::shared_ptr<const FrecencySnapshot> FrecencyManager::SnapshotForSid(std::wstring_view clientSid)
{
    if (!IsValidSidFileStem(clientSid))
        return nullptr;
    const std::wstring sidKey(clientSid);
    {
        std::shared_lock lock(mutex_);
        const auto it = bySid_.find(sidKey);
        if (it != bySid_.end())
            return it->second.Snapshot();
    }
    std::unique_lock lock(mutex_);
    FrecencyTable& table = LoadOrCreateLocked(sidKey);
    return table.Snapshot();
}

} // namespace atrium::index
