// Launchpad's persisted layout, %LOCALAPPDATA%\Atrium\launchpad.json:
// root order (apps, "#microsoft", "#system", "folder:<n>"), user folders,
// hidden apps, and optional per-category ordering/folders/pins/exclusions.
#pragma once

#include <cwctype>
#include <string>
#include <string_view>
#include <vector>

namespace atrium {

inline std::wstring NormalizeLaunchpadId(std::wstring_view id)
{
    std::wstring out;
    out.reserve(id.size());
    for (wchar_t ch : id) {
        if (ch == L'/')
            ch = L'\\';
        else
            ch = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(ch)));
        out.push_back(ch);
    }
    return out;
}

inline bool SameLaunchpadId(std::wstring_view a, std::wstring_view b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const wchar_t ca = a[i] == L'/' ? L'\\' : static_cast<wchar_t>(std::towlower(static_cast<wint_t>(a[i])));
        const wchar_t cb = b[i] == L'/' ? L'\\' : static_cast<wchar_t>(std::towlower(static_cast<wint_t>(b[i])));
        if (ca != cb)
            return false;
    }
    return true;
}

struct LaunchpadFolder {
    std::wstring id;                // "folder:<n>", or "#system" / "#microsoft" (the built-in ones, as arranged)
    std::wstring name;
    std::vector<std::wstring> apps; // catalog app IDs in order
};

struct LaunchpadCustomApp {
    std::wstring path;    // manually added executable or shortcut path
    std::wstring name;    // optional display name
    std::wstring target;  // resolved target executable when different from path
    std::wstring args;    // resolved shortcut arguments
    std::wstring aumid;   // resolved AppUserModelId
    std::wstring workDir; // resolved working directory
};

struct LaunchpadCategory {
    std::wstring id;                      // "preset:office" ... or "cat:<n>"
    std::wstring preset;                  // "office" | "dev" | "web" | "social" | "media" | "system", or empty for user custom
    std::wstring name;                    // empty => preset's localized title; custom => user's name
    std::vector<std::wstring> order;      // per-category tile & folder order
    std::vector<LaunchpadFolder> folders; // custom folders created inside THIS category
    std::vector<std::wstring> pinned;     // app IDs manually added to this category
    std::vector<std::wstring> excluded;   // app IDs manually removed from this preset category
};

struct LaunchpadLayout {
    std::vector<std::wstring> order;
    std::vector<LaunchpadFolder> folders;
    std::vector<std::wstring> hidden;
    std::vector<LaunchpadCategory> categories;
    std::vector<LaunchpadCustomApp> customApps;
    bool categoriesInitialized = false;
    std::wstring NewCategoryId() const;
    std::wstring NewFolderId() const;
    void Clamp();
};

LaunchpadLayout LoadLaunchpadLayout();
bool SaveLaunchpadLayout(const LaunchpadLayout& layout);
bool ParseLaunchpadLayoutJson(std::wstring_view text, LaunchpadLayout& layout);
std::wstring SerializeLaunchpadLayoutJson(const LaunchpadLayout& layout);

} // namespace atrium
