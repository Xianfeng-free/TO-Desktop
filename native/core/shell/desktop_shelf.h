// Desktop shortcuts and stored files, updated on a background thread.
#pragma once

#include "icon_image.h"
#include "shell/file_organizer.h"

#include <windows.h>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace to {

enum class ShelfKind { App, Document, Picture, Folder, Archive, Other };

struct ShelfItem {
    std::wstring name; // as the desktop shows it (no .lnk, .url)
    std::wstring path;
    std::wstring cell; // stored items: the cell folder it lies in
    ShelfKind kind = ShelfKind::Other;
    int64_t modified = 0; // FILETIME ticks
    std::shared_ptr<const IconImage> icon; // null until read
    bool stored = false;
};

// The kind of a desktop entry, by what it is and its extension (pure).
ShelfKind ShelfKindOf(const std::wstring& name, bool folder);

class DesktopShelf {
public:
    DesktopShelf(HWND notify, UINT msg, std::vector<std::wstring> dirs = {});
    ~DesktopShelf();
    DesktopShelf(const DesktopShelf&) = delete;
    DesktopShelf& operator=(const DesktopShelf&) = delete;

    // Read (and kept up to date) only while an organizer box shows; px: the icons' size.
    void SetActive(bool on, int px);
    void Request(FileRequest request);
    std::vector<ShelfItem> Latest() const;
    bool Read() const; // the first reading is in

private:
    void Run();
    void LoadIcons();

    HWND notify_;
    UINT msg_;
    std::vector<std::wstring> dirs_;
    HANDLE wake_ = nullptr;
    mutable std::mutex mu_;
    std::vector<ShelfItem> items_;
    bool read_ = false, active_ = false, stop_ = false;
    std::vector<FileRequest> requests_;
    int px_ = 64;
    HANDLE iconWake_ = nullptr;
    uint64_t generation_ = 0;
    std::thread thread_, iconThread_;
};

} // namespace to
