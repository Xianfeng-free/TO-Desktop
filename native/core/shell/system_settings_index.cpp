#include "shell/system_search.h"

#include <shlobj.h>
#include <winrt/base.h>

#include <functional>

namespace atrium::system_search_detail {
namespace {

// Optional, Windows-owned cache. Its schema is not an API: failure falls back to
// the OS XML/resources. Never create, migrate, or write the Settings database.
class SettingsDatabase {
public:
    SettingsDatabase() : module_(LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {}
    ~SettingsDatabase()
    {
        if (database_ && close_)
            close_(database_);
        if (module_)
            FreeLibrary(module_);
    }
    SettingsDatabase(const SettingsDatabase&) = delete;
    SettingsDatabase& operator=(const SettingsDatabase&) = delete;

    bool Open(const std::wstring& path)
    {
        if (!module_)
            return false;
        open_ = Load<decltype(open_)>("sqlite3_open_v2");
        close_ = Load<decltype(close_)>("sqlite3_close");
        prepare_ = Load<decltype(prepare_)>("sqlite3_prepare_v2");
        step_ = Load<decltype(step_)>("sqlite3_step");
        text_ = Load<decltype(text_)>("sqlite3_column_text16");
        finalize_ = Load<decltype(finalize_)>("sqlite3_finalize");
        auto busy = Load<int (*)(void*, int)>("sqlite3_busy_timeout");
        if (!open_ || !close_ || !prepare_ || !step_ || !text_ || !finalize_ || !busy)
            return false;
        const auto utf8 = winrt::to_string(path);
        if (open_(utf8.c_str(), &database_, 0x1 /* SQLITE_OPEN_READONLY */, nullptr) != 0)
            return false;
        busy(database_, 100);
        return true;
    }

    bool Read(const char* sql, const std::function<void(const std::wstring&, const std::wstring&)>& row)
    {
        void* statement = nullptr;
        if (prepare_(database_, sql, -1, &statement, nullptr) != 0)
            return false;
        int result = 0;
        size_t count = 0;
        while ((result = step_(statement)) == 100 /* SQLITE_ROW */ && ++count <= 100000) {
            const auto* id = static_cast<const wchar_t*>(text_(statement, 0));
            const auto* value = static_cast<const wchar_t*>(text_(statement, 1));
            if (id && value && wcslen(value) <= 16384)
                row(id, value);
        }
        finalize_(statement);
        return result == 101; // SQLITE_DONE
    }

private:
    template<typename T> T Load(const char* name) { return reinterpret_cast<T>(GetProcAddress(module_, name)); }
    HMODULE module_ = nullptr;
    void* database_ = nullptr;
    int (*open_)(const char*, void**, int, const char*) = nullptr;
    int (*close_)(void*) = nullptr;
    int (*prepare_)(void*, const char*, int, void**, const char**) = nullptr;
    int (*step_)(void*) = nullptr;
    const void* (*text_)(void*, int) = nullptr;
    int (*finalize_)(void*) = nullptr;
};

} // namespace

SettingNames ReadSettingNames()
{
    SettingNames names;
    PWSTR local = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
        return names;
    const std::wstring path = std::wstring(local) + L"\\Packages\\windows.immersivecontrolpanel_cw5n1h2txyewy\\LocalState\\Search\\settings.db";
    CoTaskMemFree(local);
    SettingsDatabase database;
    if (!database.Open(path))
        return names;
    if (!database.Read("SELECT id, displayName FROM settings", [&](const auto& id, const auto& name) { names.entries[id] = {name}; }))
        return {};
    names.available = !names.entries.empty();
    return names;
}

} // namespace atrium::system_search_detail
