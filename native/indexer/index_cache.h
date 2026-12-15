// Versioned, checksummed binary disk cache for VolumeStore plus USN journal cursor.
#pragma once

#include "volume_store.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace atrium::index {

inline constexpr uint32_t kCacheMagic = 0x58495441u; // "ATIX"
inline constexpr uint32_t kCacheVersion = 3u;

std::wstring DefaultCacheDirectory();
std::wstring CacheFilePath(std::wstring_view cacheDir, uint32_t volumeSerial);
bool EnsureDirectoryTree(std::wstring_view dirPath);

// Atomically persists a VolumeStore and its journal cursor to filePath.
bool SaveVolumeCache(const VolumeStore& store, std::wstring_view filePath, DWORD* errorOut = nullptr);

// Validates magic, version, bounds, and 64-bit checksums before populating storeOut.
// If expectedSerial != 0, rejects caches whose volumeSerial does not match.
bool LoadVolumeCache(std::wstring_view filePath, uint32_t expectedSerial, VolumeStore& storeOut, DWORD* errorOut = nullptr);

// Keeps *.idx files matching kCacheVersion and removes incompatible-version *.idx and stale *.idx.tmp.* files.
// Leaves logs, config, and subdirectories (such as frecency/) untouched. Returns the number of files removed.
size_t PruneIncompatibleCacheFiles(std::wstring_view cacheDir);

// Copies sourcePath to a sibling staging file and atomically replaces targetPath (retrying briefly on sharing contention).
bool ReplaceBinaryFileAtomically(std::wstring_view sourcePath, std::wstring_view targetPath, DWORD* errorOut = nullptr);

} // namespace atrium::index
