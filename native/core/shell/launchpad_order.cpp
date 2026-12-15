#include "shell/launchpad_order.h"

#include "log.h"
#include "settings.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <cstdlib>

namespace json = winrt::Windows::Data::Json;

namespace atrium {

namespace {

std::wstring OrderPath()
{
    std::wstring path = SettingsPath(); // ...\Atrium\settings.json
    return path.substr(0, path.find_last_of(L'\\') + 1) + L"launchpad.json";
}

std::wstring Str(const json::JsonObject& o, const wchar_t* key)
{
    return o.HasKey(key) && o.GetNamedValue(key).ValueType() == json::JsonValueType::String ? std::wstring(o.GetNamedString(key)) : std::wstring();
}

bool ContainsId(const std::vector<std::wstring>& list, std::wstring_view id)
{
    return std::ranges::any_of(list, [&](const std::wstring& existing) { return SameLaunchpadId(existing, id); });
}

void SanitizeFolders(std::vector<LaunchpadFolder>& list, std::vector<std::wstring>& seenFolderIds, const std::vector<std::wstring>& hidden)
{
    std::vector<std::wstring> seenFolderApps;
    std::vector<LaunchpadFolder> cleanFolders;
    for (LaunchpadFolder& f : list) {
        // "folder:<n>", or the built-in "#system" / "#microsoft" once the user arranged them.
        const bool custom = f.id.starts_with(L"folder:") && f.id.size() > 7;
        if ((!custom && f.id != L"#system" && f.id != L"#microsoft") || ContainsId(seenFolderIds, f.id))
            continue;
        std::vector<std::wstring> cleanApps;
        for (std::wstring& a : f.apps) {
            if (a.empty() || a.starts_with(L"folder:") || a.starts_with(L'#') || ContainsId(hidden, a))
                continue;
            if (ContainsId(seenFolderApps, a))
                continue;
            seenFolderApps.push_back(a);
            cleanApps.push_back(std::move(a));
        }
        if (cleanApps.empty())
            continue;
        seenFolderIds.push_back(f.id);
        f.apps = std::move(cleanApps);
        cleanFolders.push_back(std::move(f));
    }
    list = std::move(cleanFolders);
}

void SanitizeOrder(std::vector<std::wstring>& list, const std::vector<std::wstring>& hidden)
{
    std::vector<std::wstring> clean;
    for (std::wstring& id : list) {
        if (id.empty() || ContainsId(hidden, id) || ContainsId(clean, id))
            continue;
        clean.push_back(std::move(id));
    }
    list = std::move(clean);
}

void SanitizePinned(std::vector<std::wstring>& list, const std::vector<std::wstring>& hidden)
{
    std::vector<std::wstring> clean;
    for (std::wstring& id : list) {
        if (id.empty() || id.starts_with(L"folder:") || id.starts_with(L'#') || ContainsId(hidden, id) || ContainsId(clean, id))
            continue;
        clean.push_back(std::move(id));
    }
    list = std::move(clean);
}

void SanitizeExcluded(std::vector<std::wstring>& list, const std::vector<std::wstring>& pinned)
{
    std::vector<std::wstring> clean;
    for (std::wstring& id : list) {
        if (id.empty() || ContainsId(pinned, id) || ContainsId(clean, id))
            continue;
        clean.push_back(std::move(id));
    }
    list = std::move(clean);
}

void ReadStringArray(const json::JsonObject& o, const wchar_t* key, std::vector<std::wstring>& out, size_t maxCount)
{
    if (!o.HasKey(key) || o.GetNamedValue(key).ValueType() != json::JsonValueType::Array)
        return;
    for (const auto& v : o.GetNamedArray(key))
        if (v.ValueType() == json::JsonValueType::String && out.size() < maxCount)
            out.emplace_back(v.GetString());
}

void ReadFoldersArray(const json::JsonObject& o, const wchar_t* key, std::vector<LaunchpadFolder>& out, size_t maxFolders)
{
    if (!o.HasKey(key) || o.GetNamedValue(key).ValueType() != json::JsonValueType::Array)
        return;
    for (const auto& v : o.GetNamedArray(key)) {
        if (v.ValueType() != json::JsonValueType::Object || out.size() >= maxFolders)
            continue;
        const auto fo = v.GetObject();
        LaunchpadFolder f{Str(fo, L"id"), Str(fo, L"name"), {}};
        ReadStringArray(fo, L"apps", f.apps, 512);
        out.push_back(std::move(f));
    }
}

json::JsonArray MakeStringArray(const std::vector<std::wstring>& list)
{
    json::JsonArray arr;
    for (const std::wstring& s : list)
        arr.Append(json::JsonValue::CreateStringValue(s));
    return arr;
}

json::JsonArray MakeFoldersArray(const std::vector<LaunchpadFolder>& list)
{
    json::JsonArray folders;
    for (const LaunchpadFolder& f : list) {
        json::JsonObject fo;
        fo.SetNamedValue(L"id", json::JsonValue::CreateStringValue(f.id));
        fo.SetNamedValue(L"name", json::JsonValue::CreateStringValue(f.name));
        fo.SetNamedValue(L"apps", MakeStringArray(f.apps));
        folders.Append(fo);
    }
    return folders;
}

} // namespace

std::wstring LaunchpadLayout::NewCategoryId() const
{
    unsigned long next = 1;
    for (const LaunchpadCategory& c : categories)
        if (c.id.starts_with(L"cat:"))
            next = (std::max)(next, std::wcstoul(c.id.c_str() + 4, nullptr, 10) + 1);
    return L"cat:" + std::to_wstring(next);
}

std::wstring LaunchpadLayout::NewFolderId() const
{
    unsigned long next = 1;
    auto scan = [&](const std::vector<LaunchpadFolder>& list) {
        for (const LaunchpadFolder& f : list)
            if (f.id.starts_with(L"folder:"))
                next = (std::max)(next, std::wcstoul(f.id.c_str() + 7, nullptr, 10) + 1);
    };
    scan(folders);
    for (const LaunchpadCategory& c : categories)
        scan(c.folders);
    return L"folder:" + std::to_wstring(next);
}

void LaunchpadLayout::Clamp()
{
    std::vector<std::wstring> cleanHidden;
    for (std::wstring& id : hidden)
        if (!id.empty() && !ContainsId(cleanHidden, id))
            cleanHidden.push_back(std::move(id));
    hidden = std::move(cleanHidden);

    std::vector<LaunchpadCustomApp> cleanCustom;
    for (LaunchpadCustomApp& app : customApps) {
        if (app.path.empty() || cleanCustom.size() >= 256)
            continue;
        if (std::ranges::any_of(cleanCustom, [&](const LaunchpadCustomApp& o) { return SameLaunchpadId(o.path, app.path); }))
            continue;
        cleanCustom.push_back(std::move(app));
    }
    customApps = std::move(cleanCustom);

    std::vector<std::wstring> seenFolderIds;
    SanitizeFolders(folders, seenFolderIds, hidden);
    SanitizeOrder(order, hidden);

    std::vector<std::wstring> seenCategoryIds;
    std::vector<LaunchpadCategory> cleanCategories;
    for (LaunchpadCategory& c : categories) {
        if (c.id.empty() || ContainsId(seenCategoryIds, c.id))
            continue;
        if (cleanCategories.size() >= 32)
            break;
        seenCategoryIds.push_back(c.id);
        SanitizePinned(c.pinned, hidden);
        SanitizeExcluded(c.excluded, c.pinned);
        SanitizeFolders(c.folders, seenFolderIds, hidden);
        SanitizeOrder(c.order, hidden);
        cleanCategories.push_back(std::move(c));
    }
    categories = std::move(cleanCategories);
}

bool ParseLaunchpadLayoutJson(std::wstring_view text, LaunchpadLayout& layout)
{
    layout = {};
    json::JsonObject o{nullptr};
    if (text.empty() || !json::JsonObject::TryParse(text, o))
        return false;
    ReadStringArray(o, L"order", layout.order, 4096);
    ReadFoldersArray(o, L"folders", layout.folders, 512);
    ReadStringArray(o, L"hidden", layout.hidden, 4096);
    if (o.HasKey(L"customApps") && o.GetNamedValue(L"customApps").ValueType() == json::JsonValueType::Array) {
        for (const auto& v : o.GetNamedArray(L"customApps")) {
            if (v.ValueType() != json::JsonValueType::Object || layout.customApps.size() >= 256)
                continue;
            const auto ao = v.GetObject();
            LaunchpadCustomApp app{Str(ao, L"path"), Str(ao, L"name"), Str(ao, L"target"), Str(ao, L"args"), Str(ao, L"aumid"), Str(ao, L"workDir")};
            if (!app.path.empty())
                layout.customApps.push_back(std::move(app));
        }
    }
    if (o.HasKey(L"categories") && o.GetNamedValue(L"categories").ValueType() == json::JsonValueType::Array) {
        layout.categoriesInitialized = true;
        for (const auto& v : o.GetNamedArray(L"categories")) {
            if (v.ValueType() != json::JsonValueType::Object || layout.categories.size() >= 64)
                continue;
            const auto co = v.GetObject();
            LaunchpadCategory c{Str(co, L"id"), Str(co, L"preset"), Str(co, L"name"), {}, {}, {}, {}};
            ReadStringArray(co, L"order", c.order, 4096);
            ReadFoldersArray(co, L"folders", c.folders, 512);
            ReadStringArray(co, L"pinned", c.pinned, 4096);
            ReadStringArray(co, L"excluded", c.excluded, 4096);
            layout.categories.push_back(std::move(c));
        }
    }
    layout.Clamp();
    return true;
}

std::wstring SerializeLaunchpadLayoutJson(const LaunchpadLayout& layout)
{
    json::JsonObject o;
    o.SetNamedValue(L"order", MakeStringArray(layout.order));
    if (!layout.folders.empty())
        o.SetNamedValue(L"folders", MakeFoldersArray(layout.folders));
    if (!layout.hidden.empty())
        o.SetNamedValue(L"hidden", MakeStringArray(layout.hidden));
    if (!layout.customApps.empty()) {
        json::JsonArray custom;
        for (const LaunchpadCustomApp& app : layout.customApps) {
            json::JsonObject ao;
            ao.SetNamedValue(L"path", json::JsonValue::CreateStringValue(app.path));
            if (!app.name.empty())
                ao.SetNamedValue(L"name", json::JsonValue::CreateStringValue(app.name));
            if (!app.target.empty() && !SameLaunchpadId(app.target, app.path))
                ao.SetNamedValue(L"target", json::JsonValue::CreateStringValue(app.target));
            if (!app.args.empty())
                ao.SetNamedValue(L"args", json::JsonValue::CreateStringValue(app.args));
            if (!app.aumid.empty())
                ao.SetNamedValue(L"aumid", json::JsonValue::CreateStringValue(app.aumid));
            if (!app.workDir.empty())
                ao.SetNamedValue(L"workDir", json::JsonValue::CreateStringValue(app.workDir));
            custom.Append(ao);
        }
        o.SetNamedValue(L"customApps", custom);
    }
    if (layout.categoriesInitialized || !layout.categories.empty()) {
        json::JsonArray cats;
        for (const LaunchpadCategory& c : layout.categories) {
            json::JsonObject co;
            co.SetNamedValue(L"id", json::JsonValue::CreateStringValue(c.id));
            co.SetNamedValue(L"preset", json::JsonValue::CreateStringValue(c.preset));
            co.SetNamedValue(L"name", json::JsonValue::CreateStringValue(c.name));
            if (!c.order.empty())
                co.SetNamedValue(L"order", MakeStringArray(c.order));
            if (!c.folders.empty())
                co.SetNamedValue(L"folders", MakeFoldersArray(c.folders));
            if (!c.pinned.empty())
                co.SetNamedValue(L"pinned", MakeStringArray(c.pinned));
            if (!c.excluded.empty())
                co.SetNamedValue(L"excluded", MakeStringArray(c.excluded));
            cats.Append(co);
        }
        o.SetNamedValue(L"categories", cats);
    }
    return std::wstring(o.Stringify());
}

LaunchpadLayout LoadLaunchpadLayout()
{
    LaunchpadLayout layout;
    const std::wstring text = ReadTextFile(OrderPath());
    if (!text.empty() && !ParseLaunchpadLayoutJson(text, layout))
        Log(L"launchpad: %s is not valid JSON, ignoring", OrderPath().c_str());
    return layout;
}

bool SaveLaunchpadLayout(const LaunchpadLayout& layout)
{
    if (WriteTextFile(OrderPath(), SerializeLaunchpadLayoutJson(layout)))
        return true;
    Log(L"launchpad: could not save %s", OrderPath().c_str());
    return false;
}

} // namespace atrium
