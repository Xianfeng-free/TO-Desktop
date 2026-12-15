// What lies on the desktop (the user's and the public one), for the organizer widgets: each file and
// folder with its kind (an app's shortcut, a document, a picture, a folder, an archive, anything else)
// and its icon, read on a thread of its own and looked at again every few seconds while asked for.
// The owner hears of a change by `msg` posted to its window and takes Latest().
#pragma once

#include "icon_image.h"

#include <windows.h>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace atrium {

enum class ShelfKind { App, Document, Picture, Folder, Archive, Other };

// What a user added to an organizer: an app (its shortcut, or shell:AppsFolder\<id>) or a file.
struct ShelfPin {
    std::wstring path, name;
    bool operator==(const ShelfPin&) const = default;
};

struct ShelfItem {
    std::wstring name; // as the desktop shows it (no .lnk, .url)
    std::wstring path;
    bool pinned = false; // added to an organizer, not on the desktop
    ShelfKind kind = ShelfKind::Other;
    int64_t modified = 0; // FILETIME ticks
    std::shared_ptr<const IconImage> icon; // null until read
};

// The kind of a desktop entry, by what it is and its extension (pure).
ShelfKind ShelfKindOf(const std::wstring& name, bool folder);

class DesktopShelf {
public:
    DesktopShelf(HWND notify, UINT msg, std::vector<std::wstring> dirs = {});
    ~DesktopShelf();
    DesktopShelf(const DesktopShelf&) = delete;
    DesktopShelf& operator=(const DesktopShelf&) = delete;

    // Read (and kept up to date) only while an organizer widget shows; px: the icons' size.
    void SetActive(bool on, int px);
    // What the organizers had added to them, read with the desktop (after it, once each).
    void SetPins(std::vector<ShelfPin> pins);
    std::vector<ShelfItem> Latest() const;
    bool Read() const; // the first reading is in

private:
    void Run();
    void ReadIcons(std::vector<ShelfItem>& now, int px, std::map<std::wstring, std::shared_ptr<const IconImage>>& icons);

    HWND notify_;
    UINT msg_;
    std::vector<std::wstring> dirs_;
    HANDLE wake_ = nullptr;
    mutable std::mutex mu_;
    std::vector<ShelfItem> items_;
    std::vector<ShelfPin> pins_;
    bool read_ = false, active_ = false, stop_ = false, pinsChanged_ = false;
    int px_ = 64;
    std::thread thread_;
};

} // namespace atrium
