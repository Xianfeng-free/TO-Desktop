// Compact UTF-8/ASCII byte string pool and invariant Unicode case folding helpers.
#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace atrium::index {

inline const std::array<wchar_t, 65536>& BmpFoldTable()
{
    static std::array<wchar_t, 65536> table{};
    static std::once_flag once;
    std::call_once(once, [] {
        for (uint32_t i = 0; i < 65536; ++i) {
            const auto ch = static_cast<wchar_t>(i);
            if (i < 128) {
                table[i] = (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch + 32) : ch;
                continue;
            }
            // Skip surrogates and CJK/Hangul blocks that have no case mapping.
            if ((i >= 0x3400 && i <= 0x9FFF) || (i >= 0xAC00 && i <= 0xDFFF)) {
                table[i] = ch;
                continue;
            }
            wchar_t mapped = ch;
            const int written = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, &ch, 1, &mapped, 1, nullptr, nullptr, 0);
            table[i] = (written == 1) ? mapped : ch;
        }
    });
    return table;
}

inline wchar_t FoldChar(wchar_t c)
{
    if (c < 128)
        return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c + 32) : c;
    return BmpFoldTable()[static_cast<uint16_t>(c)];
}

inline std::wstring FoldString(std::wstring_view text)
{
    std::wstring out;
    out.resize(text.size());
    for (size_t i = 0; i < text.size(); ++i)
        out[i] = FoldChar(text[i]);
    return out;
}

inline bool IsAsciiWide(std::wstring_view text)
{
    return std::ranges::all_of(text, [](wchar_t c) { return static_cast<uint16_t>(c) < 128u; });
}

inline bool IsAsciiUtf8(std::string_view text)
{
    return std::ranges::all_of(text, [](char c) { return static_cast<unsigned char>(c) < 128u; });
}

inline void EncodeUtf8Into(std::wstring_view wide, std::string& out)
{
    out.clear();
    if (wide.empty())
        return;
    bool ascii = true;
    for (const wchar_t c : wide) {
        if (static_cast<uint16_t>(c) >= 128u) {
            ascii = false;
            break;
        }
    }
    if (ascii) {
        out.resize(wide.size());
        for (size_t i = 0; i < wide.size(); ++i)
            out[i] = static_cast<char>(wide[i]);
        return;
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0)
        return;
    out.resize(static_cast<size_t>(needed));
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
}

inline std::string EncodeUtf8(std::wstring_view wide)
{
    std::string out;
    EncodeUtf8Into(wide, out);
    return out;
}

inline void AppendUtf8AsWide(std::string_view utf8, bool isAscii, std::wstring& out)
{
    if (utf8.empty())
        return;
    if (isAscii) {
        const size_t base = out.size();
        out.resize(base + utf8.size());
        for (size_t i = 0; i < utf8.size(); ++i)
            out[base + i] = static_cast<wchar_t>(static_cast<unsigned char>(utf8[i]));
        return;
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0)
        return;
    const size_t base = out.size();
    out.resize(base + static_cast<size_t>(needed));
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data() + base, needed);
}

inline std::wstring Utf8ToWide(std::string_view utf8, bool isAscii = false)
{
    std::wstring out;
    AppendUtf8AsWide(utf8, isAscii, out);
    return out;
}

inline bool EqualsFolded(std::wstring_view orig, std::wstring_view foldedTarget)
{
    if (orig.size() != foldedTarget.size())
        return false;
    for (size_t i = 0; i < orig.size(); ++i) {
        if (FoldChar(orig[i]) != foldedTarget[i])
            return false;
    }
    return true;
}

inline bool StartsWithFolded(std::wstring_view orig, std::wstring_view foldedPrefix)
{
    if (orig.size() < foldedPrefix.size())
        return false;
    for (size_t i = 0; i < foldedPrefix.size(); ++i) {
        if (FoldChar(orig[i]) != foldedPrefix[i])
            return false;
    }
    return true;
}

inline bool EndsWithFolded(std::wstring_view orig, std::wstring_view foldedSuffix)
{
    if (orig.size() < foldedSuffix.size())
        return false;
    const size_t base = orig.size() - foldedSuffix.size();
    for (size_t i = 0; i < foldedSuffix.size(); ++i) {
        if (FoldChar(orig[base + i]) != foldedSuffix[i])
            return false;
    }
    return true;
}

inline bool TailMatchesFolded(const wchar_t* data, size_t pos, const wchar_t* needle, size_t nLen)
{
    for (size_t j = 1; j < nLen; ++j) {
        const wchar_t nc = needle[j];
        const wchar_t oc = data[pos + j];
        if (nc >= L'a' && nc <= L'z') {
            if ((oc | static_cast<wchar_t>(32)) != nc)
                return false;
        } else if (oc != nc && FoldChar(oc) != nc) {
            return false;
        }
    }
    return true;
}

inline bool IsCaseInvariantBmp(wchar_t ch) { return ch < 128 || (ch >= 0x3400 && ch <= 0x9FFF) || (ch >= 0xAC00 && ch <= 0xD7AF); }

inline size_t FindFolded(std::wstring_view orig, std::wstring_view foldedNeedle, size_t startPos = 0)
{
    const size_t nLen = foldedNeedle.size();
    if (nLen == 0)
        return startPos <= orig.size() ? startPos : std::wstring_view::npos;
    if (nLen > orig.size() || startPos > orig.size() - nLen)
        return std::wstring_view::npos;

    const wchar_t first = foldedNeedle[0];
    const size_t limit = orig.size() - nLen;
    const wchar_t* data = orig.data();
    const wchar_t* needle = foldedNeedle.data();

    if (first >= L'a' && first <= L'z') {
        for (size_t i = startPos; i <= limit; ++i) {
            if ((data[i] | static_cast<wchar_t>(32)) == first && TailMatchesFolded(data, i, needle, nLen))
                return i;
        }
        return std::wstring_view::npos;
    }

    if (IsCaseInvariantBmp(first)) {
        size_t i = startPos;
        while (i <= limit) {
            const wchar_t* hit = std::wmemchr(data + i, first, limit - i + 1);
            if (!hit)
                return std::wstring_view::npos;
            const size_t pos = static_cast<size_t>(hit - data);
            if (TailMatchesFolded(data, pos, needle, nLen))
                return pos;
            i = pos + 1;
        }
        return std::wstring_view::npos;
    }

    for (size_t i = startPos; i <= limit; ++i) {
        if (FoldChar(data[i]) == first && TailMatchesFolded(data, i, needle, nLen))
            return i;
    }
    return std::wstring_view::npos;
}

// Contiguous UTF-8/ASCII byte string pool: zero slab indirection on scan, direct bulk cache I/O,
// and exact ShrinkToFit for small fallback roots.
class ByteStringPool {
public:
    ByteStringPool() = default;
    ~ByteStringPool() = default;
    ByteStringPool(const ByteStringPool&) = delete;
    ByteStringPool& operator=(const ByteStringPool&) = delete;
    ByteStringPool(ByteStringPool&&) noexcept = default;
    ByteStringPool& operator=(ByteStringPool&&) noexcept = default;

    bool TryAppendRaw(const void* ptr, size_t bytes, uint32_t& offsetOut)
    {
        offsetOut = 0;
        if (bytes == 0 || data_.size() > (std::numeric_limits<uint32_t>::max)() - bytes)
            return false;
        offsetOut = static_cast<uint32_t>(data_.size());
        data_.resize(data_.size() + bytes);
        std::memcpy(data_.data() + offsetOut, ptr, bytes);
        return true;
    }

    uint32_t AppendRaw(const void* ptr, size_t bytes)
    {
        uint32_t offset = 0;
        return TryAppendRaw(ptr, bytes, offset) ? offset : 0u;
    }

    uint32_t AppendBytes(std::string_view text) { return AppendRaw(text.data(), text.size()); }

    // Appends folded UTF-8 + optional original UTF-8 into a single packed entry:
    // - kFlagFoldedSame: [folded (foldedLen bytes)]
    // - kFlagAscii && !kFlagFoldedSame: [folded (foldedLen bytes)][orig (foldedLen bytes)]
    // - !kFlagAscii && !kFlagFoldedSame: [folded (foldedLen bytes)][uint16_t origLen][orig (origLen bytes)]
    bool TryAppendFoldedAndOrig(std::string_view foldedUtf8, std::string_view origUtf8, bool isAscii, bool foldedSame, uint32_t& offsetOut)
    {
        offsetOut = 0;
        if (foldedUtf8.empty())
            return false;
        if (foldedSame)
            return TryAppendRaw(foldedUtf8.data(), foldedUtf8.size(), offsetOut);
        if (isAscii) {
            const size_t total = foldedUtf8.size() * 2u;
            if (data_.size() > (std::numeric_limits<uint32_t>::max)() - total)
                return false;
            offsetOut = static_cast<uint32_t>(data_.size());
            data_.resize(data_.size() + total);
            std::memcpy(data_.data() + offsetOut, foldedUtf8.data(), foldedUtf8.size());
            std::memcpy(data_.data() + offsetOut + foldedUtf8.size(), origUtf8.data(), origUtf8.size());
            return true;
        }
        const auto origLen = static_cast<uint16_t>(origUtf8.size());
        const size_t total = foldedUtf8.size() + sizeof(uint16_t) + origLen;
        if (data_.size() > (std::numeric_limits<uint32_t>::max)() - total)
            return false;
        offsetOut = static_cast<uint32_t>(data_.size());
        data_.resize(data_.size() + total);
        std::memcpy(data_.data() + offsetOut, foldedUtf8.data(), foldedUtf8.size());
        std::memcpy(data_.data() + offsetOut + foldedUtf8.size(), &origLen, sizeof(uint16_t));
        if (origLen > 0)
            std::memcpy(data_.data() + offsetOut + foldedUtf8.size() + sizeof(uint16_t), origUtf8.data(), origLen);
        return true;
    }

    uint32_t AppendFoldedAndOrig(std::string_view foldedUtf8, std::string_view origUtf8, bool isAscii, bool foldedSame)
    {
        uint32_t offset = 0;
        return TryAppendFoldedAndOrig(foldedUtf8, origUtf8, isAscii, foldedSame, offset) ? offset : 0u;
    }

    std::string_view View(uint32_t offset, uint16_t len) const
    {
        if (len == 0 || static_cast<size_t>(offset) + len > data_.size())
            return {};
        return {reinterpret_cast<const char*>(data_.data() + offset), len};
    }

    std::string_view OrigView(uint32_t offset, uint16_t foldedLen, bool isAscii, bool foldedSame) const
    {
        if (foldedLen == 0)
            return {};
        if (foldedSame)
            return View(offset, foldedLen);
        if (isAscii)
            return View(offset + foldedLen, foldedLen);
        const size_t lenPos = static_cast<size_t>(offset) + foldedLen;
        if (lenPos + sizeof(uint16_t) > data_.size())
            return {};
        uint16_t origLen = 0;
        std::memcpy(&origLen, data_.data() + lenPos, sizeof(uint16_t));
        const size_t origPos = lenPos + sizeof(uint16_t);
        if (origPos + origLen > data_.size())
            return {};
        return {reinterpret_cast<const char*>(data_.data() + origPos), origLen};
    }

    size_t EntryBytes(uint32_t offset, uint16_t foldedLen, bool isAscii, bool foldedSame) const
    {
        if (foldedLen == 0)
            return 0;
        if (foldedSame)
            return foldedLen;
        if (isAscii)
            return static_cast<size_t>(foldedLen) * 2u;
        const size_t lenPos = static_cast<size_t>(offset) + foldedLen;
        if (lenPos + sizeof(uint16_t) > data_.size())
            return foldedLen;
        uint16_t origLen = 0;
        std::memcpy(&origLen, data_.data() + lenPos, sizeof(uint16_t));
        return static_cast<size_t>(foldedLen) + sizeof(uint16_t) + origLen;
    }

    void NoteFreed(size_t bytes) { wastedBytes_ += bytes; }

    void Clear()
    {
        data_.clear();
        wastedBytes_ = 0;
    }

    void ReserveBytes(size_t bytes)
    {
        if (bytes > data_.capacity())
            data_.reserve(bytes);
    }

    void ShrinkToFit() { data_.shrink_to_fit(); }

    void AdoptBulkData(std::vector<uint8_t>&& raw)
    {
        data_ = std::move(raw);
        wastedBytes_ = 0;
    }

    const std::vector<uint8_t>& RawBytes() const { return data_; }
    uint64_t TotalBytes() const { return data_.size(); }
    uint64_t WastedBytes() const { return wastedBytes_; }
    uint64_t TotalChars() const { return data_.size(); }
    uint64_t WastedChars() const { return wastedBytes_; }
    size_t MemoryBytes() const { return data_.capacity(); }

private:
    std::vector<uint8_t> data_;
    uint64_t wastedBytes_ = 0;
};

using StringPool = ByteStringPool;

} // namespace atrium::index
