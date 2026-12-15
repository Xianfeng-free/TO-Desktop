#include "shell/wechat_db.h"

#include "log.h"
#include "win32_path.h"

#include <bcrypt.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <unordered_set>

namespace atrium {

namespace {

namespace fs = std::filesystem;

constexpr const char kConfigCipherName[] = "com.Tencent.WCDB.Config.Cipher";
constexpr size_t kConfigCipherLen = sizeof(kConfigCipherName) - 1;
constexpr std::array<uint8_t, 32> kConfigXorMask = {
    0xd2, 0xc7, 0x44, 0x24, 0x58, 0x02, 0x00, 0x00, 0x00, 0x48, 0x89, 0x44, 0x24, 0x50, 0x48, 0x8b,
    0x45, 0x00, 0x48, 0x84, 0x4c, 0x24, 0x48, 0x48, 0x89, 0x44, 0x25, 0x40, 0x48, 0x58, 0x4c, 0x24,
};
constexpr uint8_t kSqliteHeader[16] = {'S', 'Q', 'L', 'i', 't', 'e', ' ', 'f', 'o', 'r', 'm', 'a', 't', ' ', '3', '\0'};
constexpr unsigned int kSqliteDeserializeFreeOnClose = 1;
constexpr unsigned int kSqliteDeserializeReadOnly = 4;
constexpr uint32_t kWalFormatVersion = 3007000;
constexpr uint32_t kWalMagicLittle = 0x377F0682u;
constexpr uint32_t kWalMagicBig = 0x377F0683u;
constexpr ULONGLONG kRetryBackoffMs = 5000;
constexpr ULONGLONG kContactRefreshMs = 15000;
constexpr size_t kSessionLimit = 500;
constexpr size_t kMaxSummaryChars = 180;
constexpr int kMaxAccounts = 8;

template<class Handle, void (*CloseFn)(Handle)> struct ScopedResource {
    Handle h{};
    ScopedResource() = default;
    ~ScopedResource()
    {
        if (h)
            CloseFn(h);
    }
    ScopedResource(const ScopedResource&) = delete;
    ScopedResource& operator=(const ScopedResource&) = delete;
    ScopedResource(ScopedResource&&) = delete;
    ScopedResource& operator=(ScopedResource&&) = delete;
};

inline void CloseAlg(BCRYPT_ALG_HANDLE h) { BCryptCloseAlgorithmProvider(h, 0); }
inline void CloseAesKey(BCRYPT_KEY_HANDLE h) { BCryptDestroyKey(h); }
inline void CloseHash(BCRYPT_HASH_HANDLE h) { BCryptDestroyHash(h); }

using ScopedAlg = ScopedResource<BCRYPT_ALG_HANDLE, CloseAlg>;
using ScopedKey = ScopedResource<BCRYPT_KEY_HANDLE, CloseAesKey>;
using ScopedHash = ScopedResource<BCRYPT_HASH_HANDLE, CloseHash>;

struct ScopedSqlite {
    sqlite3* db = nullptr;
    ScopedSqlite() = default;
    ~ScopedSqlite() { Reset(); }
    void Reset()
    {
        if (db) {
            sqlite3_close_v2(db);
            db = nullptr;
        }
    }
    ScopedSqlite(const ScopedSqlite&) = delete;
    ScopedSqlite& operator=(const ScopedSqlite&) = delete;
    ScopedSqlite(ScopedSqlite&&) = delete;
    ScopedSqlite& operator=(ScopedSqlite&&) = delete;
};

struct ScopedStmt {
    sqlite3_stmt* stmt = nullptr;
    ScopedStmt() = default;
    ~ScopedStmt()
    {
        if (stmt)
            sqlite3_finalize(stmt);
    }
    ScopedStmt(const ScopedStmt&) = delete;
    ScopedStmt& operator=(const ScopedStmt&) = delete;
    ScopedStmt(ScopedStmt&&) = delete;
    ScopedStmt& operator=(ScopedStmt&&) = delete;
};

using FnDeserialize = int (*)(sqlite3*, const char*, sqlite3_uint64*, sqlite3_int64, sqlite3_int64, unsigned int);
using FnMalloc64 = void* (*)(sqlite3_uint64);

std::wstring Utf8ToWide(std::string_view s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), out.data(), n);
    return out;
}

std::wstring TrimWide(std::wstring s)
{
    while (!s.empty() && iswspace(s.back()))
        s.pop_back();
    const size_t a = s.find_first_not_of(L" \t\r\n");
    return a == std::wstring::npos ? std::wstring() : s.substr(a);
}

bool IsAsciiAlpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

int HexDigit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

bool ParseHexBytes(std::string_view hex, uint8_t* out, size_t byteCount)
{
    if (hex.size() < byteCount * 2)
        return false;
    for (size_t i = 0; i < byteCount; ++i) {
        const int hi = HexDigit(hex[i * 2]);
        const int lo = HexDigit(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool IsProbableKey(const std::array<uint8_t, 32>& key)
{
    std::array<bool, 256> seen{};
    size_t unique = 0;
    for (uint8_t b : key) {
        if (!seen[b]) {
            seen[b] = true;
            ++unique;
        }
    }
    return unique >= 15;
}

std::wstring NormalizeRootPath(std::wstring p)
{
    p = TrimWide(std::move(p));
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) {
        if (p.size() == 3 && p[1] == L':')
            break;
        p.pop_back();
    }
    if (p.size() == 2 && p[1] == L':' && ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')))
        p.push_back(L'\\');
    return p;
}

std::string UnescapeJsonString(std::string_view in)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            const char nxt = in[++i];
            out.push_back(nxt == 't' ? '\t' : nxt);
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::string ExtractJsonConfigField(std::string_view s)
{
    constexpr const char* kKeys[] = {"\"dataDir\"", "\"data_dir\"", "\"fileSavePath\"", "\"savePath\"", "\"path\"", "\"defaultFileSavePath\""};
    for (const char* key : kKeys) {
        const size_t kp = s.find(key);
        if (kp == std::string_view::npos)
            continue;
        size_t pos = s.find(':', kp + std::strlen(key));
        if (pos == std::string_view::npos)
            continue;
        ++pos;
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n'))
            ++pos;
        if (pos >= s.size() || s[pos] != '"')
            continue;
        const size_t start = ++pos;
        while (pos < s.size()) {
            if (s[pos] == '\\' && pos + 1 < s.size()) {
                pos += 2;
                continue;
            }
            if (s[pos] == '"')
                break;
            ++pos;
        }
        if (pos < s.size()) {
            std::string val = UnescapeJsonString(s.substr(start, pos - start));
            if (val.size() >= 3 && IsAsciiAlpha(val[0]) && val[1] == ':' && (val[2] == '\\' || val[2] == '/'))
                return val;
        }
    }
    return {};
}

uint32_t ReadBe32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

void WriteBe32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

bool DecryptSinglePage(BCRYPT_KEY_HANDLE keyHandle, const uint8_t* pageIn, size_t pgno, bool plainHeader48, uint8_t* pageOut)
{
    constexpr size_t kCipherEnd = kWeChatDbPageSize - kWeChatDbReserveSize;
    std::array<uint8_t, 16> iv{};
    std::memcpy(iv.data(), pageIn + kCipherEnd, 16);
    const size_t encStart = pgno == 1 ? 16 : 0;
    const ULONG encLen = static_cast<ULONG>(kCipherEnd - encStart);
    ULONG outLen = 0;
    const NTSTATUS st = BCryptDecrypt(keyHandle, const_cast<PUCHAR>(pageIn + encStart), encLen, nullptr, iv.data(), static_cast<ULONG>(iv.size()),
                                      pageOut + encStart, encLen, &outLen, 0);
    if (st < 0 || outLen != encLen)
        return false;
    if (pgno == 1)
        std::memcpy(pageOut, plainHeader48 ? pageIn : kSqliteHeader, 16);
    std::memset(pageOut + kCipherEnd, 0, kWeChatDbReserveSize);
    return true;
}

bool CreateAesCbcKey(const uint8_t key32[32], ScopedAlg& alg, ScopedKey& keyHandle)
{
    if (BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0)
        return false;
    if (BCryptSetProperty(alg.h, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CBC)), sizeof(BCRYPT_CHAIN_MODE_CBC),
                          0) < 0)
        return false;
    return BCryptGenerateSymmetricKey(alg.h, &keyHandle.h, nullptr, 0, const_cast<PUCHAR>(key32), 32, 0) >= 0;
}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out, size_t maxBytes = kWeChatMaxDbBytes)
{
    out.clear();
    const HANDLE h =
        CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER sz{};
    const bool sizeOk = GetFileSizeEx(h, &sz) && sz.QuadPart >= 0 && static_cast<uint64_t>(sz.QuadPart) <= maxBytes;
    bool readComplete = sizeOk;
    if (sizeOk && sz.QuadPart > 0) {
        const auto expectedSize = static_cast<size_t>(sz.QuadPart);
        out.resize(expectedSize);
        size_t total = 0;
        while (total < expectedSize) {
            const DWORD want = static_cast<DWORD>(std::min<size_t>(expectedSize - total, 1u << 24));
            DWORD got = 0;
            if (!ReadFile(h, out.data() + total, want, &got, nullptr) || got == 0) {
                readComplete = false;
                break;
            }
            total += got;
        }
        if (!readComplete || total != expectedSize) {
            readComplete = false;
            out.clear();
        }
    }
    CloseHandle(h);
    return readComplete;
}

bool ReadPage1(const std::wstring& path, std::array<uint8_t, kWeChatDbPageSize>& page1)
{
    const HANDLE h =
        CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD got = 0;
    const BOOL ok = ReadFile(h, page1.data(), static_cast<DWORD>(page1.size()), &got, nullptr);
    CloseHandle(h);
    return ok && got == page1.size();
}

WeChatFileStamp QueryFileStamp(const std::wstring& path)
{
    WeChatFileStamp st;
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info))
        return st;
    st.exists = true;
    st.size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    st.mtime = (static_cast<uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) | info.ftLastWriteTime.dwLowDateTime;
    return st;
}

bool ValidWalNonZeroBtreePage(uint8_t pageType) { return pageType == 0 || pageType == 2 || pageType == 5 || pageType == 10 || pageType == 13; }

void AppendCandidateRootDirs(const std::wstring& root, std::vector<std::wstring>& out, std::unordered_set<std::wstring>& seen)
{
    const std::wstring base = NormalizeRootPath(root);
    if (base.empty())
        return;
    std::error_code ec;
    if (!fs::is_directory(base, ec))
        return;
    for (const wchar_t* sub : {L"", L"xwechat_files", L"WeChat Files", L"xwechat_files_data"}) {
        fs::path p = *sub ? (fs::path(base) / sub) : fs::path(base);
        const std::wstring norm = NormalizeRootPath(p.wstring());
        const std::wstring low = FoldCase(norm);
        if (!norm.empty() && seen.insert(low).second)
            out.push_back(norm);
    }
}

void CollectConfigRootHints(std::vector<std::wstring>& hints)
{
    auto envVar = [](const wchar_t* name) -> std::wstring {
        wchar_t buf[32768];
        const DWORD n = GetEnvironmentVariableW(name, buf, DWORD(std::size(buf)));
        return n > 0 && n < std::size(buf) ? std::wstring(buf, n) : std::wstring();
    };
    const std::wstring appData = envVar(L"APPDATA");
    const std::wstring localAppData = envVar(L"LOCALAPPDATA");
    std::vector<fs::path> cfgDirs;
    for (const std::wstring& base : {appData, localAppData}) {
        if (base.empty())
            continue;
        cfgDirs.push_back(fs::path(base) / L"Tencent" / L"xwechat" / L"config");
        cfgDirs.push_back(fs::path(base) / L"Tencent" / L"xwechat" / L"All Users" / L"config");
        cfgDirs.push_back(fs::path(base) / L"Tencent" / L"xwechat");
        cfgDirs.push_back(fs::path(base) / L"Tencent" / L"WeChat");
    }
    std::error_code ec;
    for (const fs::path& dir : cfgDirs) {
        if (!fs::is_directory(dir, ec))
            continue;
        for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_regular_file(ec) || entry.file_size(ec) > 65536)
                continue;
            std::ifstream in(entry.path(), std::ios::binary);
            if (!in)
                continue;
            std::string raw(8192, '\0');
            in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
            raw.resize(static_cast<size_t>(in.gcount()));
            if (const std::wstring path = ExtractPathFromWeChatConfig(raw); !path.empty())
                hints.push_back(path);
        }
    }
}

void CollectRegistryAndDocRootHints(std::vector<std::wstring>& hints)
{
    for (const wchar_t* sub : {L"Software\\Tencent\\xwechat", L"Software\\Tencent\\xwechat\\config", L"Software\\Tencent\\WeChat"}) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_READ, &key) != ERROR_SUCCESS)
            continue;
        for (DWORD idx = 0;; ++idx) {
            wchar_t name[256]{};
            DWORD nameLen = 256, type = 0, dataBytes = 0;
            if (RegEnumValueW(key, idx, name, &nameLen, nullptr, &type, nullptr, &dataBytes) != ERROR_SUCCESS)
                break;
            if (type != REG_SZ && type != REG_EXPAND_SZ)
                continue;
            const std::wstring low = FoldCase(name);
            if (low.find(L"path") == std::wstring::npos && low.find(L"dir") == std::wstring::npos && low.find(L"save") == std::wstring::npos)
                continue;
            std::wstring val(dataBytes / sizeof(wchar_t) + 1, L'\0');
            DWORD sz = dataBytes;
            nameLen = 256;
            if (RegEnumValueW(key, idx, name, &nameLen, nullptr, &type, reinterpret_cast<LPBYTE>(val.data()), &sz) == ERROR_SUCCESS) {
                while (!val.empty() && val.back() == L'\0')
                    val.pop_back();
                if (!val.empty())
                    hints.push_back(std::move(val));
            }
        }
        RegCloseKey(key);
    }
    PWSTR docs = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) && docs) {
        hints.emplace_back(docs);
        CoTaskMemFree(docs);
    }
    wchar_t prof[32768];
    if (const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", prof, DWORD(std::size(prof))); n > 0 && n < std::size(prof)) {
        const fs::path p(std::wstring(prof, n));
        hints.push_back((p / L"Documents").wstring());
        hints.push_back(p.wstring());
    }
}

bool OpenInMemorySqlite(std::vector<uint8_t>& plainDb, ScopedSqlite& outDb)
{
    outDb.Reset();
    static const FnDeserialize kDeserialize = [] {
        (void)sqlite3_libversion(); // ensure winsqlite3.dll is mapped
        const HMODULE mod = GetModuleHandleW(L"winsqlite3.dll");
        return mod ? reinterpret_cast<FnDeserialize>(GetProcAddress(mod, "sqlite3_deserialize")) : nullptr;
    }();
    static const FnMalloc64 kMalloc64 = [] {
        (void)sqlite3_libversion();
        const HMODULE mod = GetModuleHandleW(L"winsqlite3.dll");
        return mod ? reinterpret_cast<FnMalloc64>(GetProcAddress(mod, "sqlite3_malloc64")) : nullptr;
    }();
    if (!kDeserialize || !kMalloc64 || plainDb.size() < kWeChatDbPageSize)
        return false;
    if (sqlite3_open_v2(":memory:", &outDb.db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK || !outDb.db) {
        outDb.Reset();
        return false;
    }
    void* mem = kMalloc64(plainDb.size());
    if (!mem) {
        outDb.Reset();
        return false;
    }
    std::memcpy(mem, plainDb.data(), plainDb.size());
    const int rc = kDeserialize(outDb.db, "main", static_cast<sqlite3_uint64*>(mem), static_cast<sqlite3_int64>(plainDb.size()),
                                static_cast<sqlite3_int64>(plainDb.size()), kSqliteDeserializeFreeOnClose | kSqliteDeserializeReadOnly);
    if (rc != SQLITE_OK) {
        outDb.Reset();
        return false;
    }
    return true;
}

std::wstring ColumnWide(sqlite3_stmt* stmt, int col)
{
    if (sqlite3_column_type(stmt, col) != SQLITE_TEXT)
        return {};
    const unsigned char* text = sqlite3_column_text(stmt, col);
    const int bytes = sqlite3_column_bytes(stmt, col);
    if (!text || bytes <= 0)
        return {};
    return Utf8ToWide(std::string_view(reinterpret_cast<const char*>(text), static_cast<size_t>(bytes)));
}

std::wstring NormalizeSummary(std::wstring s)
{
    for (wchar_t& ch : s) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t')
            ch = L' ';
    }
    s = TrimWide(std::move(s));
    if (s.size() > kMaxSummaryChars) {
        size_t cut = kMaxSummaryChars;
        if (cut > 0 && IS_HIGH_SURROGATE(s[cut - 1]))
            --cut;
        s.resize(cut);
        s.push_back(L'\u2026');
    }
    return s;
}

std::vector<uintptr_t> FindBytesInProcess(HANDLE proc, const uint8_t* needle, size_t needleLen)
{
    std::vector<uintptr_t> hits;
    uintptr_t addr = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    std::vector<uint8_t> buf;
    while (VirtualQueryEx(proc, reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == sizeof(mbi)) {
        const auto base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const size_t size = mbi.RegionSize;
        const bool readable =
            mbi.State == MEM_COMMIT && ((mbi.Protect & 0xFFu) & 0xE6u) != 0 && (mbi.Protect & PAGE_GUARD) == 0 && size > 0 && size < 0x10000000;
        if (readable) {
            buf.resize(size);
            SIZE_T br = 0;
            if (ReadProcessMemory(proc, mbi.BaseAddress, buf.data(), size, &br) && br >= needleLen) {
                for (size_t pos = 0; pos + needleLen <= br; ++pos) {
                    const void* found = std::memchr(buf.data() + pos, needle[0], br - pos - needleLen + 1);
                    if (!found)
                        break;
                    pos = static_cast<size_t>(static_cast<const uint8_t*>(found) - buf.data());
                    if (std::memcmp(buf.data() + pos, needle, needleLen) == 0)
                        hits.push_back(base + pos);
                }
            }
        }
        const uintptr_t next = base + size;
        if (next <= addr)
            break;
        addr = next;
    }
    return hits;
}

std::vector<uintptr_t> FindConfigCipherPointersInProcess(HANDLE proc, const std::unordered_set<uint64_t>& needleSet)
{
    std::vector<uintptr_t> hits;
    if (needleSet.empty())
        return hits;
    std::array<uint8_t, 8> lenBytes{};
    const uint64_t len64 = kConfigCipherLen;
    std::memcpy(lenBytes.data(), &len64, 8);

    uintptr_t addr = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    std::vector<uint8_t> buf;
    while (VirtualQueryEx(proc, reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == sizeof(mbi)) {
        const auto base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const size_t size = mbi.RegionSize;
        const bool readable =
            mbi.State == MEM_COMMIT && ((mbi.Protect & 0xFFu) & 0xE6u) != 0 && (mbi.Protect & PAGE_GUARD) == 0 && size > 0 && size < 0x10000000;
        if (readable) {
            buf.resize(size);
            SIZE_T br = 0;
            if (ReadProcessMemory(proc, mbi.BaseAddress, buf.data(), size, &br) && br >= 16) {
                for (size_t pos = 8; pos + 8 <= br; ++pos) {
                    const void* found = std::memchr(buf.data() + pos, lenBytes[0], br - pos - 7);
                    if (!found)
                        break;
                    pos = static_cast<size_t>(static_cast<const uint8_t*>(found) - buf.data());
                    if (std::memcmp(buf.data() + pos, lenBytes.data(), 8) != 0)
                        continue;
                    uint64_t ptr64 = 0;
                    std::memcpy(&ptr64, buf.data() + pos - 8, 8);
                    if (needleSet.contains(ptr64))
                        hits.push_back(base + pos - 8);
                }
            }
        }
        const uintptr_t next = base + size;
        if (next <= addr)
            break;
        addr = next;
    }
    return hits;
}

std::vector<WeChatDbKeyCandidate> ScanConfigCipherKeysFromProcess(DWORD pid)
{
    std::vector<WeChatDbKeyCandidate> out;
    const HANDLE proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!proc)
        return out;
    auto readExact = [proc](uint64_t addr, void* dst, size_t len) -> bool {
        if (addr < 0x10000 || addr >= 0x800000000000ULL)
            return false;
        SIZE_T br = 0;
        return ReadProcessMemory(proc, reinterpret_cast<LPCVOID>(static_cast<uintptr_t>(addr)), dst, len, &br) && br == len;
    };
    const std::vector<uintptr_t> needles = FindBytesInProcess(proc, reinterpret_cast<const uint8_t*>(kConfigCipherName), kConfigCipherLen);
    std::unordered_set<uint64_t> needleSet;
    needleSet.reserve(needles.size());
    for (uintptr_t na : needles)
        needleSet.insert(static_cast<uint64_t>(na));

    for (uintptr_t qa : FindConfigCipherPointersInProcess(proc, needleSet)) {
        std::array<uint8_t, 0x40> node{};
        if (qa < 0x10 || !readExact(qa - 0x10, node.data(), node.size()))
            continue;
        uint64_t p0 = 0, pLen = 0, cfgPtr = 0;
        std::memcpy(&p0, node.data() + 0x10, 8);
        std::memcpy(&pLen, node.data() + 0x18, 8);
        std::memcpy(&cfgPtr, node.data() + 0x28, 8);
        if (pLen != kConfigCipherLen || !needleSet.contains(p0))
            continue;
        std::array<uint8_t, 0x20> obj{};
        if (!readExact(cfgPtr + 0x88, obj.data(), obj.size()))
            continue;
        uint64_t dptr = 0, dlen = 0;
        std::memcpy(&dptr, obj.data() + 0x8, 8);
        std::memcpy(&dlen, obj.data() + 0x10, 8);
        if (dlen == 0 || dlen > 1024)
            continue;
        std::string blob(static_cast<size_t>(dlen), '\0');
        if (!readExact(dptr, blob.data(), blob.size()))
            continue;
        for (size_t i = 0; i < blob.size(); ++i)
            blob[i] = static_cast<char>(static_cast<uint8_t>(blob[i]) ^ kConfigXorMask[i % kConfigXorMask.size()]);
        for (const auto& cand : ExtractHexKeyCandidates(blob)) {
            const bool dup = std::ranges::any_of(out, [&](const WeChatDbKeyCandidate& e) {
                return e.key == cand.key && e.hasExplicitSalt == cand.hasExplicitSalt && (!e.hasExplicitSalt || e.explicitSalt == cand.explicitSalt);
            });
            if (!dup)
                out.push_back(cand);
        }
        SecureZeroMemory(blob.data(), blob.size());
    }
    CloseHandle(proc);
    return out;
}

} // namespace

std::wstring ExtractPathFromWeChatConfig(std::string_view raw)
{
    if (raw.size() >= 3 && static_cast<uint8_t>(raw[0]) == 0xEF && static_cast<uint8_t>(raw[1]) == 0xBB && static_cast<uint8_t>(raw[2]) == 0xBF)
        raw.remove_prefix(3);
    while (!raw.empty() && (raw.front() == '\0' || raw.front() == ' ' || raw.front() == '\t' || raw.front() == '\r' || raw.front() == '\n'))
        raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == '\0' || raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n'))
        raw.remove_suffix(1);
    if (raw.empty())
        return {};
    if (raw.front() == '{') {
        if (const std::string field = ExtractJsonConfigField(raw); !field.empty())
            return NormalizeRootPath(Utf8ToWide(field));
    }
    if (raw.size() >= 3 && IsAsciiAlpha(raw[0]) && raw[1] == ':' && (raw[2] == '\\' || raw[2] == '/')) {
        const size_t eol = raw.find_first_of("\r\n\0");
        return NormalizeRootPath(Utf8ToWide(raw.substr(0, eol)));
    }
    for (size_t i = 0; i + 2 < raw.size(); ++i) {
        if (!IsAsciiAlpha(raw[i]) || raw[i + 1] != ':' || (raw[i + 2] != '\\' && raw[i + 2] != '/'))
            continue;
        size_t end = i + 3;
        while (end < raw.size() && static_cast<uint8_t>(raw[end]) >= 0x20 && raw[end] != '"' && raw[end] != '\'' && raw[end] != '<' && raw[end] != '>')
            ++end;
        return NormalizeRootPath(Utf8ToWide(raw.substr(i, end - i)));
    }
    return {};
}

std::vector<WeChatDbKeyCandidate> ExtractHexKeyCandidates(std::string_view decoded)
{
    std::vector<WeChatDbKeyCandidate> out;
    for (size_t i = 0; i + 67 <= decoded.size(); ++i) {
        if ((decoded[i] != 'x' && decoded[i] != 'X') || decoded[i + 1] != '\'')
            continue;
        size_t j = i + 2;
        while (j < decoded.size() && j - (i + 2) <= 192 && HexDigit(decoded[j]) >= 0)
            ++j;
        const size_t hexLen = j - (i + 2);
        if (j >= decoded.size() || decoded[j] != '\'' || hexLen < 64 || hexLen > 192)
            continue;
        const std::string_view run = decoded.substr(i + 2, hexLen);
        std::vector<size_t> starts{0};
        if (run.size() > 96) {
            for (size_t s = 32; s + 64 <= run.size(); s += 32)
                starts.push_back(s);
            if (run.size() - 64 != starts.back())
                starts.push_back(run.size() - 64);
        }
        for (size_t s : starts) {
            WeChatDbKeyCandidate cand;
            if (!ParseHexBytes(run.substr(s, 64), cand.key.data(), cand.key.size()) || !IsProbableKey(cand.key))
                continue;
            if (s + 96 <= run.size())
                cand.hasExplicitSalt = ParseHexBytes(run.substr(s + 64, 32), cand.explicitSalt.data(), cand.explicitSalt.size());
            out.push_back(cand);
        }
        i = j;
    }
    return out;
}

bool VerifySqlCipher4Page1(const uint8_t key32[32], const uint8_t page1[kWeChatDbPageSize], const uint8_t* explicitSalt16)
{
    if (!key32 || !page1)
        return false;
    const uint8_t* salt = explicitSalt16 ? explicitSalt16 : page1;
    std::array<uint8_t, 16> macSalt{};
    for (size_t i = 0; i < 16; ++i)
        macSalt[i] = static_cast<uint8_t>(salt[i] ^ 0x3Au);

    ScopedAlg pbkdfAlg, hmacAlg;
    if (BCryptOpenAlgorithmProvider(&pbkdfAlg.h, BCRYPT_SHA512_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0)
        return false;
    std::array<uint8_t, 32> macKey{};
    if (BCryptDeriveKeyPBKDF2(pbkdfAlg.h, const_cast<PUCHAR>(key32), 32, macSalt.data(), 16, 2, macKey.data(), 32, 0) < 0)
        return false;
    if (BCryptOpenAlgorithmProvider(&hmacAlg.h, BCRYPT_SHA512_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0)
        return false;
    ScopedHash hash;
    if (BCryptCreateHash(hmacAlg.h, &hash.h, nullptr, 0, macKey.data(), static_cast<ULONG>(macKey.size()), 0) < 0)
        return false;
    const uint8_t* hmacData = page1 + 16;
    constexpr ULONG kHmacDataLen = static_cast<ULONG>(kWeChatDbPageSize - kWeChatDbReserveSize);
    const uint8_t pgLe[4] = {1, 0, 0, 0};
    if (BCryptHashData(hash.h, const_cast<PUCHAR>(hmacData), kHmacDataLen, 0) < 0 || BCryptHashData(hash.h, const_cast<PUCHAR>(pgLe), 4, 0) < 0)
        return false;
    std::array<uint8_t, 64> digest{};
    if (BCryptFinishHash(hash.h, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        return false;
    SecureZeroMemory(macKey.data(), macKey.size());
    const uint8_t* stored = page1 + kWeChatDbPageSize - 64;
    uint8_t diff = 0;
    for (size_t i = 0; i < 64; ++i)
        diff |= digest[i] ^ stored[i];
    return diff == 0;
}

bool DecryptSqlCipher4Buffer(const std::vector<uint8_t>& rawDb, const uint8_t key32[32], bool plainHeader48, std::vector<uint8_t>& outPlain)
{
    if (rawDb.size() < kWeChatDbPageSize || !key32)
        return false;
    ScopedAlg alg;
    ScopedKey keyHandle;
    if (!CreateAesCbcKey(key32, alg, keyHandle))
        return false;
    const size_t pages = (rawDb.size() + kWeChatDbPageSize - 1) / kWeChatDbPageSize;
    outPlain.assign(pages * kWeChatDbPageSize, 0);
    std::array<uint8_t, kWeChatDbPageSize> padded{};
    for (size_t pg = 1; pg <= pages; ++pg) {
        const size_t off = (pg - 1) * kWeChatDbPageSize;
        const size_t avail = std::min(kWeChatDbPageSize, rawDb.size() - off);
        const uint8_t* inPtr = rawDb.data() + off;
        if (avail < kWeChatDbPageSize) {
            padded.fill(0);
            std::memcpy(padded.data(), inPtr, avail);
            inPtr = padded.data();
        }
        if (!DecryptSinglePage(keyHandle.h, inPtr, pg, plainHeader48, outPlain.data() + off))
            return false;
    }
    return true;
}

void UpdateWeChatWalChecksum(const uint8_t* data, size_t byteLen, bool bigEndian, uint32_t& s0, uint32_t& s1)
{
    auto read32 = [bigEndian](const uint8_t* p) -> uint32_t {
        if (bigEndian)
            return ReadBe32(p);
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    };
    for (size_t i = 0; i + 8 <= byteLen; i += 8) {
        s0 += read32(data + i) + s1;
        s1 += read32(data + i + 4) + s0;
    }
}

WeChatWalHeader ValidateWeChatWalHeader(const uint8_t* hdr, size_t len)
{
    WeChatWalHeader out;
    if (!hdr || len < kWeChatWalHeaderSize)
        return out;
    const uint32_t magic = ReadBe32(hdr);
    if (magic != kWalMagicLittle && magic != kWalMagicBig)
        return out;
    if (ReadBe32(hdr + 4) != kWalFormatVersion || ReadBe32(hdr + 8) != kWeChatDbPageSize)
        return out;
    const bool bigEndian = (magic == kWalMagicBig);
    uint32_t s0 = 0, s1 = 0;
    UpdateWeChatWalChecksum(hdr, 24, bigEndian, s0, s1);
    if (s0 != ReadBe32(hdr + 24) || s1 != ReadBe32(hdr + 28))
        return out;
    out.valid = true;
    out.bigEndianChecksum = bigEndian;
    out.s0 = s0;
    out.s1 = s1;
    std::memcpy(out.salt.data(), hdr + 16, 8);
    return out;
}

bool VerifyWeChatWalFrameChecksum(const uint8_t* frameHdr, const uint8_t* framePage, bool bigEndian, uint32_t& ioS0, uint32_t& ioS1)
{
    if (!frameHdr || !framePage)
        return false;
    uint32_t s0 = ioS0, s1 = ioS1;
    UpdateWeChatWalChecksum(frameHdr, 8, bigEndian, s0, s1);
    UpdateWeChatWalChecksum(framePage, kWeChatDbPageSize, bigEndian, s0, s1);
    if (s0 != ReadBe32(frameHdr + 16) || s1 != ReadBe32(frameHdr + 20))
        return false;
    ioS0 = s0;
    ioS1 = s1;
    return true;
}

bool MergeEncryptedWalInMemory(std::vector<uint8_t>& plainDb, const std::vector<uint8_t>& rawWal, const uint8_t key32[32], bool plainHeader48)
{
    if (plainDb.size() < kWeChatDbPageSize || !key32)
        return false;
    if (rawWal.size() <= kWeChatWalHeaderSize)
        return true;
    const WeChatWalHeader walHdr = ValidateWeChatWalHeader(rawWal.data(), rawWal.size());
    if (!walHdr.valid)
        return false;
    ScopedAlg alg;
    ScopedKey keyHandle;
    if (!CreateAesCbcKey(key32, alg, keyHandle))
        return false;
    constexpr size_t kFrameStride = kWeChatWalFrameHeaderSize + kWeChatDbPageSize;
    const size_t frameCount = (rawWal.size() - kWeChatWalHeaderSize) / kFrameStride;
    uint32_t s0 = walHdr.s0, s1 = walHdr.s1;
    uint32_t lastCommittedPages = 0;
    std::vector<std::pair<uint32_t, std::array<uint8_t, kWeChatDbPageSize>>> pending;
    std::vector<std::pair<uint32_t, std::array<uint8_t, kWeChatDbPageSize>>> committed;
    std::array<uint8_t, kWeChatDbPageSize> pt{};
    for (size_t i = 0; i < frameCount; ++i) {
        const uint8_t* hdr = rawWal.data() + kWeChatWalHeaderSize + i * kFrameStride;
        const uint8_t* encPage = hdr + kWeChatWalFrameHeaderSize;
        if (std::memcmp(hdr + 8, walHdr.salt.data(), 8) != 0)
            break;
        if (!VerifyWeChatWalFrameChecksum(hdr, encPage, walHdr.bigEndianChecksum, s0, s1)) {
            if (lastCommittedPages == 0)
                return false;
            pending.clear();
            break;
        }
        const uint32_t pgno = ReadBe32(hdr);
        const uint32_t nTruncate = ReadBe32(hdr + 4);
        if (pgno == 0 || pgno > kWeChatMaxDbPages || nTruncate > kWeChatMaxDbPages)
            return false;
        if (!DecryptSinglePage(keyHandle.h, encPage, pgno, plainHeader48, pt.data()))
            return false;
        const bool pageValid = pgno == 1 ? (plainHeader48 ? ((pt[16] == 0x10 && pt[17] == 0x00) || (pt[16] == 0x01 && pt[17] == 0x01)) :
                                                            (std::memcmp(pt.data(), kSqliteHeader, 16) == 0)) :
                                           ValidWalNonZeroBtreePage(pt[0]);
        if (pageValid)
            pending.emplace_back(pgno, pt);
        if (nTruncate > 0) {
            committed.insert(committed.end(), pending.begin(), pending.end());
            pending.clear();
            lastCommittedPages = nTruncate;
        }
    }
    auto maxPg = static_cast<uint32_t>(plainDb.size() / kWeChatDbPageSize);
    for (const auto& [txPg, txData] : committed) {
        if (txPg > maxPg) {
            plainDb.resize(static_cast<size_t>(txPg) * kWeChatDbPageSize, 0);
            maxPg = txPg;
        }
        std::memcpy(plainDb.data() + static_cast<size_t>(txPg - 1) * kWeChatDbPageSize, txData.data(), kWeChatDbPageSize);
    }
    const uint32_t hdrPages = ReadBe32(plainDb.data() + 28);
    if (lastCommittedPages > 0) {
        plainDb.resize(static_cast<size_t>(lastCommittedPages) * kWeChatDbPageSize, 0);
        WriteBe32(plainDb.data() + 28, lastCommittedPages);
    } else if (maxPg != hdrPages) {
        WriteBe32(plainDb.data() + 28, std::max(hdrPages, maxPg));
    }
    plainDb[18] = 1;
    plainDb[19] = 1;
    return true;
}

WeChatRow BuildWeChatDbRow(const WeChatDbSessionRecord& rec, const WeChatContactPolicy* contact)
{
    WeChatRow r;
    r.chat = (contact && !contact->displayName.empty()) ? contact->displayName : rec.username;
    r.summary = NormalizeSummary(rec.summary);
    r.unread = std::max(0, rec.unread);

    const std::wstring low = FoldCase(rec.username);
    const bool isInternal = low.starts_with(L"@placeholder_") || low == L"newsapp" || low == L"weixin" || low == L"weixinreminder" ||
                            low == L"userexperience_alarm" || low == L"notification_messages";
    const bool isKnownOfficial = low.starts_with(L"gh_") || low == L"brandsessionholder" || low == L"brandservicesessionholder" || low == L"officialaccounts";
    r.collapsed = isInternal || IsCollapsedWeChatRow(r.chat);
    r.official = (contact && contact->officialAccount) || isKnownOfficial || IsOfficialWeChatRow(r.chat);
    r.muted = r.collapsed || (contact && contact->mutedGroup);
    r.selfSent = rec.selfSent;
    return r;
}

bool IsOwnWeChatAccountSender(std::wstring_view accountDir, std::wstring_view rawLastSender)
{
    if (accountDir.empty() || rawLastSender.empty())
        return false;
    while (!accountDir.empty() && (accountDir.back() == L'\\' || accountDir.back() == L'/'))
        accountDir.remove_suffix(1);
    const size_t slash = accountDir.find_last_of(L"\\/");
    std::wstring_view leaf = slash == std::wstring_view::npos ? accountDir : accountDir.substr(slash + 1);
    if (leaf.empty())
        return false;
    const std::wstring sender = FoldCase(std::wstring(rawLastSender));
    const std::wstring leafFold = FoldCase(std::wstring(leaf));
    if (sender == leafFold)
        return true;
    const size_t us = leafFold.rfind(L'_');
    if (us != std::wstring::npos && us > 0 && leafFold.size() - us - 1 >= 3 && leafFold.size() - us - 1 <= 8) {
        const std::wstring_view suffix = std::wstring_view(leafFold).substr(us + 1);
        const bool allHex = std::ranges::all_of(suffix, [](wchar_t ch) { return (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f'); });
        const bool isWxidPrefixed = leafFold.starts_with(L"wxid_");
        if (allHex && (!isWxidPrefixed || leafFold.find(L'_', 5) != std::wstring::npos))
            return sender == leafFold.substr(0, us);
    }
    return false;
}

bool ProcessHasWeixinDll(DWORD pid)
{
    if (!pid)
        return false;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    MODULEENTRY32W me{sizeof(me)};
    bool found = false;
    for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
        if (_wcsicmp(me.szModule, L"weixin.dll") == 0) {
            found = true;
            break;
        }
    }
    CloseHandle(snap);
    return found;
}

std::vector<WeChatAccountDbPaths> DiscoverWeChatDbAccounts()
{
    std::vector<std::wstring> hints;
    CollectConfigRootHints(hints);
    CollectRegistryAndDocRootHints(hints);
    std::vector<std::wstring> dirs;
    std::unordered_set<std::wstring> seenDirs;
    for (const std::wstring& h : hints)
        AppendCandidateRootDirs(h, dirs, seenDirs);

    std::vector<WeChatAccountDbPaths> out;
    std::unordered_set<std::wstring> seenAccounts;
    std::error_code ec;
    for (const std::wstring& parent : dirs) {
        for (const auto& entry : fs::directory_iterator(parent, fs::directory_options::skip_permission_denied, ec)) {
            if (!entry.is_directory(ec))
                continue;
            const fs::path dbStorage = entry.path() / L"db_storage";
            if (!fs::is_directory(dbStorage, ec))
                continue;
            WeChatAccountDbPaths item;
            item.accountDir = entry.path().wstring();
            const std::wstring key = FoldCase(item.accountDir);
            if (!seenAccounts.insert(key).second)
                continue;
            for (const auto& f : fs::recursive_directory_iterator(dbStorage, fs::directory_options::skip_permission_denied, ec)) {
                if (!f.is_regular_file(ec))
                    continue;
                const std::wstring fn = FoldCase(f.path().filename().wstring());
                if (fn == L"session.db" && item.sessionDb.empty())
                    item.sessionDb = f.path().wstring();
                else if (fn == L"contact.db" && item.contactDb.empty())
                    item.contactDb = f.path().wstring();
            }
            if (!item.sessionDb.empty()) {
                out.push_back(std::move(item));
                if (out.size() >= kMaxAccounts)
                    return out;
            }
        }
    }
    return out;
}

WeChatDbReader::~WeChatDbReader() { Reset(); }

void WeChatDbReader::Reset()
{
    SecureZeroMemory(sessionKey_.key.data(), sessionKey_.key.size());
    SecureZeroMemory(contactKey_.key.data(), contactKey_.key.size());
    sessionKey_ = {};
    contactKey_ = {};
    attached_ = false;
    sessionQueryFailCount_ = 0;
    nextRetryTick_ = 0;
    lastContactRefreshTick_ = 0;
    paths_ = {};
    contactDbStamp_ = {};
    contactWalStamp_ = {};
    sessionDbStamp_ = {};
    sessionWalStamp_ = {};
    contacts_.clear();
    lastRows_.clear();
}

bool WeChatDbReader::AttachAndExtractKeys(DWORD pid)
{
    const std::vector<WeChatAccountDbPaths> accounts = DiscoverWeChatDbAccounts();
    if (accounts.empty())
        return false;
    const std::vector<WeChatDbKeyCandidate> cands = ScanConfigCipherKeysFromProcess(pid);
    if (cands.empty())
        return false;

    auto tryMatch = [&](const std::wstring& dbPath, DbKey& outKey) {
        if (dbPath.empty() || outKey.valid)
            return;
        std::array<uint8_t, kWeChatDbPageSize> page1{};
        if (!ReadPage1(dbPath, page1))
            return;
        for (const auto& c : cands) {
            if (VerifySqlCipher4Page1(c.key.data(), page1.data(), nullptr)) {
                outKey = {c.key, false, true};
                return;
            }
            if (c.hasExplicitSalt && VerifySqlCipher4Page1(c.key.data(), page1.data(), c.explicitSalt.data())) {
                outKey = {c.key, true, true};
                return;
            }
        }
    };

    for (const auto& acct : accounts) {
        DbKey sKey, cKey;
        tryMatch(acct.sessionDb, sKey);
        if (!sKey.valid)
            continue;
        tryMatch(acct.contactDb, cKey);
        paths_ = acct;
        sessionKey_ = sKey;
        contactKey_ = cKey;
        attached_ = true;
        Log(L"wechat: pid %lu local database ready (contact=%d)", pid, contactKey_.valid);
        return true;
    }
    return false;
}

bool WeChatDbReader::DecryptDbSnapshot(const std::wstring& path, const DbKey& dbKey, bool includeWal, std::vector<uint8_t>& outPlain,
                                       WeChatFileStamp& outDbStamp, WeChatFileStamp& outWalStamp) const
{
    outDbStamp = QueryFileStamp(path);
    const std::wstring walPath = path + L"-wal";
    outWalStamp = includeWal ? QueryFileStamp(walPath) : WeChatFileStamp{};
    if (!outDbStamp.exists || outDbStamp.size < kWeChatDbPageSize)
        return false;
    std::vector<uint8_t> rawDb;
    if (!ReadFileBytes(path, rawDb) || rawDb.size() < kWeChatDbPageSize)
        return false;
    if (!VerifySqlCipher4Page1(dbKey.key.data(), rawDb.data(), nullptr) && !dbKey.plainHeader48)
        return false;
    if (!DecryptSqlCipher4Buffer(rawDb, dbKey.key.data(), dbKey.plainHeader48, outPlain))
        return false;
    if (includeWal && outWalStamp.exists && outWalStamp.size > kWeChatWalHeaderSize) {
        std::vector<uint8_t> rawWal;
        if (!ReadFileBytes(walPath, rawWal) || !MergeEncryptedWalInMemory(outPlain, rawWal, dbKey.key.data(), dbKey.plainHeader48))
            return false;
    } else if (outPlain.size() >= 20) {
        outPlain[18] = 1;
        outPlain[19] = 1;
    }
    return true;
}

template<typename ReaderFn> bool WeChatDbReader::TryQuerySnapshot(const std::wstring& path, const DbKey& dbKey, bool includeWal, WeChatFileStamp& outDbStamp,
                                                                  WeChatFileStamp& outWalStamp, ReaderFn&& reader) const
{
    std::vector<uint8_t> plain;
    ScopedSqlite db;
    const bool ok = DecryptDbSnapshot(path, dbKey, includeWal, plain, outDbStamp, outWalStamp) && OpenInMemorySqlite(plain, db) && reader(db.db);
    db.Reset();
    if (!plain.empty())
        SecureZeroMemory(plain.data(), plain.size());
    return ok;
}

bool WeChatDbReader::RefreshContacts(ULONGLONG nowTick, bool force)
{
    if (!contactKey_.valid || paths_.contactDb.empty())
        return false;
    if (!force && lastContactRefreshTick_ && nowTick - lastContactRefreshTick_ < kContactRefreshMs)
        return true;
    const WeChatFileStamp curDb = QueryFileStamp(paths_.contactDb);
    const WeChatFileStamp curWal = QueryFileStamp(paths_.contactDb + L"-wal");
    if (!force && curDb == contactDbStamp_ && curWal == contactWalStamp_) {
        lastContactRefreshTick_ = nowTick;
        return true;
    }
    std::unordered_map<std::wstring, WeChatContactPolicy> next;
    auto readContacts = [&](sqlite3* db) -> bool {
        ScopedStmt st;
        constexpr const char* kSql = "SELECT username, nick_name, remark, chat_room_notify, verify_flag FROM contact";
        if (sqlite3_prepare_v2(db, kSql, -1, &st.stmt, nullptr) != SQLITE_OK)
            return false;
        next.clear();
        int stepRc = SQLITE_OK;
        while ((stepRc = sqlite3_step(st.stmt)) == SQLITE_ROW) {
            const std::wstring username = ColumnWide(st.stmt, 0);
            if (username.empty())
                continue;
            const std::wstring nick = ColumnWide(st.stmt, 1);
            const std::wstring remark = ColumnWide(st.stmt, 2);
            const int chatRoomNotify = sqlite3_column_int(st.stmt, 3);
            const int verifyFlag = sqlite3_column_int(st.stmt, 4);
            WeChatContactPolicy policy;
            policy.displayName = !remark.empty() ? remark : nick;
            policy.mutedGroup = FoldCase(username).ends_with(L"@chatroom") && chatRoomNotify == 0;
            policy.officialAccount = (verifyFlag & 8) != 0;
            next.emplace(username, std::move(policy));
        }
        return stepRc == SQLITE_DONE;
    };
    WeChatFileStamp usedDb, usedWal;
    if (!TryQuerySnapshot(paths_.contactDb, contactKey_, true, usedDb, usedWal, readContacts) &&
        !TryQuerySnapshot(paths_.contactDb, contactKey_, false, usedDb, usedWal, readContacts)) {
        return false;
    }
    contacts_ = std::move(next);
    contactDbStamp_ = usedDb;
    contactWalStamp_ = usedWal;
    lastContactRefreshTick_ = nowTick;
    return true;
}

bool WeChatDbReader::RefreshSessions(std::vector<std::pair<std::wstring, WeChatRow>>& outRows)
{
    const WeChatFileStamp curDb = QueryFileStamp(paths_.sessionDb);
    const WeChatFileStamp curWal = QueryFileStamp(paths_.sessionDb + L"-wal");
    if (!lastRows_.empty() && curDb == sessionDbStamp_ && curWal == sessionWalStamp_) {
        outRows = lastRows_;
        return true;
    }
    std::array<uint8_t, kWeChatDbPageSize> page1{};
    if (!ReadPage1(paths_.sessionDb, page1) || (!sessionKey_.plainHeader48 && !VerifySqlCipher4Page1(sessionKey_.key.data(), page1.data(), nullptr))) {
        Reset();
        return false;
    }
    std::vector<std::pair<std::wstring, WeChatRow>> next;
    auto readSessions = [&](sqlite3* db) -> bool {
        ScopedStmt st;
        constexpr const char* kSql = "SELECT username, unread_count, summary, last_timestamp, last_msg_sender, last_sender_display_name, last_msg_type "
                                     "FROM SessionTable WHERE is_hidden=0 ORDER BY sort_timestamp DESC LIMIT ?";
        if (sqlite3_prepare_v2(db, kSql, -1, &st.stmt, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_int(st.stmt, 1, static_cast<int>(kSessionLimit));
        next.clear();
        int stepRc = SQLITE_OK;
        while ((stepRc = sqlite3_step(st.stmt)) == SQLITE_ROW) {
            WeChatDbSessionRecord rec;
            rec.username = ColumnWide(st.stmt, 0);
            if (rec.username.empty())
                continue;
            rec.unread = sqlite3_column_int(st.stmt, 1);
            rec.summary = ColumnWide(st.stmt, 2);
            rec.lastTimestamp = sqlite3_column_int64(st.stmt, 3);
            const std::wstring rawSender = ColumnWide(st.stmt, 4);
            const std::wstring displaySender = ColumnWide(st.stmt, 5);
            rec.lastSender = !displaySender.empty() ? displaySender : rawSender;
            rec.lastMsgType = sqlite3_column_int(st.stmt, 6);
            rec.selfSent = IsOwnWeChatAccountSender(paths_.accountDir, rawSender);
            const auto it = contacts_.find(rec.username);
            WeChatRow row = BuildWeChatDbRow(rec, it != contacts_.end() ? &it->second : nullptr);
            if (!row.chat.empty())
                next.emplace_back(std::move(rec.username), std::move(row));
        }
        return stepRc == SQLITE_DONE;
    };
    WeChatFileStamp usedDb, usedWal;
    if (!TryQuerySnapshot(paths_.sessionDb, sessionKey_, true, usedDb, usedWal, readSessions) &&
        !TryQuerySnapshot(paths_.sessionDb, sessionKey_, false, usedDb, usedWal, readSessions)) {
        ++sessionQueryFailCount_;
        if ((sessionKey_.plainHeader48 && sessionQueryFailCount_ >= 2) || sessionQueryFailCount_ >= 5) {
            Reset();
            return false;
        }
        if (!lastRows_.empty()) {
            outRows = lastRows_;
            return true;
        }
        return false;
    }
    sessionQueryFailCount_ = 0;
    lastRows_ = std::move(next);
    sessionDbStamp_ = usedDb;
    sessionWalStamp_ = usedWal;
    outRows = lastRows_;
    return true;
}

WeChatDbReader::PollStatus WeChatDbReader::Poll(DWORD pid, ULONGLONG nowTick, std::vector<std::pair<std::wstring, WeChatRow>>& outRows)
{
    outRows.clear();
    if (pid != attachedPid_) {
        Reset();
        attachedPid_ = pid;
        mainProcessChecked_ = false;
        isMainProcess_ = false;
    }
    if (!mainProcessChecked_) {
        isMainProcess_ = ProcessHasWeixinDll(pid);
        mainProcessChecked_ = true;
    }
    if (!isMainProcess_)
        return PollStatus::NotMainProcess;
    if (!attached_) {
        if (nowTick < nextRetryTick_)
            return PollStatus::Unavailable;
        if (!AttachAndExtractKeys(pid)) {
            nextRetryTick_ = nowTick + kRetryBackoffMs;
            return PollStatus::Unavailable;
        }
        RefreshContacts(nowTick, true);
    } else {
        RefreshContacts(nowTick, false);
    }
    if (!RefreshSessions(outRows)) {
        nextRetryTick_ = nowTick + kRetryBackoffMs;
        return PollStatus::Unavailable;
    }
    return PollStatus::Ready;
}

} // namespace atrium
