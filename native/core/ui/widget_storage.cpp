#include "ui/widget_internal.h"
#include "ui/stage_merge.h"

#include "localization.h"
#include "log.h"
#include "settings.h"
#include "shell/displays.h"
#include "../posted.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <random>
#include <tuple>

namespace json = winrt::Windows::Data::Json;

namespace to {

namespace widget_detail {

namespace {

struct KindName {
    WidgetKind kind;
    const wchar_t* name;
};

const KindName kKinds[] = {{WidgetKind::Clock, L"clock"},         {WidgetKind::Calendar, L"calendar"}, {WidgetKind::Battery, L"battery"},
                           {WidgetKind::Digital, L"digital"},     {WidgetKind::System, L"system"},     {WidgetKind::Notes, L"notes"},
                           {WidgetKind::Reminders, L"reminders"}, {WidgetKind::Photos, L"photos"},     {WidgetKind::Weather, L"weather"},
                           {WidgetKind::Bluetooth, L"bluetooth"}, {WidgetKind::Network, L"network"},   {WidgetKind::Music, L"music"},
                           {WidgetKind::Water, L"water"},         {WidgetKind::DeskBox, L"deskbox"}};

} // namespace

const wchar_t* NameOf(WidgetKind kind)
{
    const auto* it = std::ranges::find(kKinds, kind, &KindName::kind);
    return it != std::end(kKinds) ? it->name : L"clock";
}

bool ParseKind(const std::wstring& name, WidgetKind& kind)
{
    const auto* it = std::ranges::find(kKinds, name, &KindName::name);
    if (it != std::end(kKinds)) {
        kind = it->kind;
        return true;
    }
    // The two earlier organizer kinds were merged into the one box kind.
    if (name == L"deskfiles" || name == L"deskapps") {
        kind = WidgetKind::DeskBox;
        return true;
    }
    return false;
}

std::wstring ClampText(std::wstring text, size_t max)
{
    if (text.size() <= max)
        return text;
    return text.substr(0, max - (max && IS_HIGH_SURROGATE(text[max - 1]) ? 1 : 0));
}

// The first city of the local time zone's name: "(UTC+08:00) 北京，重庆，…" -> "北京".
std::wstring LocalCity()
{
    DYNAMIC_TIME_ZONE_INFORMATION tz{};
    if (GetDynamicTimeZoneInformation(&tz) == TIME_ZONE_ID_INVALID)
        return {};
    std::wstring key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\" + std::wstring(tz.TimeZoneKeyName);
    wchar_t display[256] = {};
    DWORD size = sizeof(display);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"Display", RRF_RT_REG_SZ, nullptr, display, &size) != ERROR_SUCCESS)
        return {};
    std::wstring d = display;
    size_t open = d.find(L") ");
    if (open != std::wstring::npos)
        d = d.substr(open + 2);
    size_t end = d.find_first_of(L"，,");
    return CanonicalCity(end == std::wstring::npos ? d : d.substr(0, end));
}

} // namespace widget_detail

using namespace widget_detail;

namespace {
std::wstring WaterPath()
{
    const auto path = SettingsPath();
    return path.substr(0, path.find_last_of(L'\\')) + L"\\water.json";
}

// Use local calendar days so daylight saving changes never skip or repeat a column.
std::wstring WaterKey(const SYSTEMTIME& t, int offset)
{
    const std::chrono::year_month_day date{std::chrono::sys_days{std::chrono::year{t.wYear} / t.wMonth / t.wDay} + std::chrono::days{offset}};
    return std::to_wstring(int(date.year()) * 10000 + int(unsigned(date.month())) * 100 + int(unsigned(date.day())));
}

json::JsonObject ReadWaterHistory()
{
    json::JsonObject data;
    const auto text = ReadTextFile(WaterPath());
    if (!text.empty() && !json::JsonObject::TryParse(text, data)) {
        Log(L"water: invalid water.json");
        return nullptr;
    }
    return data;
}

// Cache only plain values. WinRT objects must be released before COM shuts down.
struct WaterCache {
    WORD year{}, month{}, day{};
    WaterSummary summary;
};
thread_local WaterCache waterCache;
} // namespace

WaterSummary WaterWeek(const SYSTEMTIME& today)
{
    auto& cache = waterCache;
    if (cache.year == today.wYear && cache.month == today.wMonth && cache.day == today.wDay)
        return cache.summary;
    const auto history = ReadWaterHistory();
    WaterSummary week;
    week.available = bool(history);
    if (history) {
        week.goal = int(std::clamp(history.GetNamedNumber(L"goal", 8), 1., 99.));
        for (int i = 0; i < 7; ++i)
            week.cups[size_t(i)] = int(std::clamp(history.GetNamedNumber(WaterKey(today, i - 6), 0), 0., 999.));
    }
    cache = {today.wYear, today.wMonth, today.wDay, week};
    return week;
}

bool ChangeWater(WaterAction action, const SYSTEMTIME& today)
{
    auto history = ReadWaterHistory();
    if (!history)
        return false;
    const bool goal = action == WaterAction::RaiseGoal || action == WaterAction::LowerGoal;
    const int delta = action == WaterAction::Add || action == WaterAction::RaiseGoal ? 1 : -1;
    const std::wstring key = goal ? L"goal" : WaterKey(today, 0);
    const int old = int(std::clamp(history.GetNamedNumber(key, goal ? 8 : 0), goal ? 1. : 0., goal ? 99. : 999.));
    const int count = std::clamp(old + delta, goal ? 1 : 0, goal ? 99 : 999);
    if (old == count)
        return true;
    history.SetNamedValue(key, json::JsonValue::CreateNumberValue(count));
    if (!WriteTextFile(WaterPath(), history.Stringify().c_str())) {
        Log(L"water: failed to save water.json");
        return false;
    }
    waterCache = {};
    return true;
}

namespace {

std::wstring LayoutPath()
{
    std::wstring p = SettingsPath();
    return p.substr(0, p.find_last_of(L'\\')) + L"\\widgets.json";
}

std::vector<std::wstring> ParseCityList(const json::JsonObject& e)
{
    std::vector<std::wstring> cities;
    if (!e.HasKey(L"cities") || e.GetNamedValue(L"cities").ValueType() != json::JsonValueType::Array)
        return cities;
    for (const auto& cv : e.GetNamedArray(L"cities"))
        if (cv.ValueType() == json::JsonValueType::String)
            cities.emplace_back(CanonicalCity(std::wstring(cv.GetString())));
    return cities;
}

std::vector<Reminder> ParseReminderItems(const json::JsonObject& e)
{
    std::vector<Reminder> items;
    if (!e.HasKey(L"items") || e.GetNamedValue(L"items").ValueType() != json::JsonValueType::Array)
        return items;
    for (const auto& iv : e.GetNamedArray(L"items")) {
        if (iv.ValueType() != json::JsonValueType::Object)
            continue;
        json::JsonObject io = iv.GetObject();
        items.push_back({ClampText(std::wstring(io.GetNamedString(L"text", L"")), kMaxReminderText), io.GetNamedBoolean(L"done", false)});
    }
    return items;
}

WidgetContent ParseWidgetContent(const json::JsonObject& e)
{
    WidgetContent content;
    content.text = ClampText(std::wstring(e.GetNamedString(L"text", L"")), kMaxNoteText);
    content.folder = e.GetNamedString(L"folder", L"");
    content.cities = ParseCityList(e);
    content.items = ParseReminderItems(e);
    content.shelfTitle = ClampText(std::wstring(e.GetNamedString(L"groupTitle", L"")), kMaxShelfTitle);
    content.rolledUp = e.GetNamedBoolean(L"rolledUp", false);
    content.stackOrder = int(std::clamp(e.GetNamedNumber(L"stackOrder", content.rolledUp ? -1 : 0), -1., 100000.));
    content.hideNames = e.GetNamedBoolean(L"hideNames", false);
    if (e.HasKey(L"order") && e.GetNamedValue(L"order").ValueType() == json::JsonValueType::Array)
        for (const auto& sv : e.GetNamedArray(L"order")) {
            if (content.order.size() >= kMaxShelfItems * 2 || sv.ValueType() != json::JsonValueType::String)
                continue;
            std::wstring s(sv.GetString());
            if (!s.empty() && s.size() < 32768)
                content.order.push_back(std::move(s));
        }
    return content;
}

json::JsonObject SerializeWidget(WidgetKind kind, WidgetSize size, int col, int row, const std::wstring& display, const WidgetContent& c)
{
    json::JsonObject e;
    e.SetNamedValue(L"kind", json::JsonValue::CreateStringValue(NameOf(kind)));
    e.SetNamedValue(L"size", json::JsonValue::CreateStringValue(SizeName(size)));
    e.SetNamedValue(L"col", json::JsonValue::CreateNumberValue(col));
    e.SetNamedValue(L"row", json::JsonValue::CreateNumberValue(row));
    if (!display.empty())
        e.SetNamedValue(L"display", json::JsonValue::CreateStringValue(display));
    if (kind == WidgetKind::Notes)
        e.SetNamedValue(L"text", json::JsonValue::CreateStringValue(c.text));
    if (kind == WidgetKind::Reminders) {
        json::JsonArray items;
        for (const Reminder& r : c.items) {
            if (r.text.empty())
                continue; // one being typed
            json::JsonObject io;
            io.SetNamedValue(L"text", json::JsonValue::CreateStringValue(r.text));
            io.SetNamedValue(L"done", json::JsonValue::CreateBooleanValue(r.done));
            items.Append(io);
        }
        e.SetNamedValue(L"items", items);
    }
    if (kind == WidgetKind::DeskBox) {
        if (!c.shelfTitle.empty())
            e.SetNamedValue(L"groupTitle", json::JsonValue::CreateStringValue(c.shelfTitle));
        if (c.rolledUp || c.stackOrder > 0)
            e.SetNamedValue(L"stackOrder", json::JsonValue::CreateNumberValue(std::max(0, c.stackOrder)));
        if (c.rolledUp)
            e.SetNamedValue(L"rolledUp", json::JsonValue::CreateBooleanValue(true));
        if (c.hideNames)
            e.SetNamedValue(L"hideNames", json::JsonValue::CreateBooleanValue(true));
        if (!c.order.empty()) {
            json::JsonArray order;
            for (const std::wstring& s : c.order)
                order.Append(json::JsonValue::CreateStringValue(s));
            e.SetNamedValue(L"order", order);
        }
    }
    if (kind == WidgetKind::Photos && !c.folder.empty())
        e.SetNamedValue(L"folder", json::JsonValue::CreateStringValue(c.folder));
    if (!c.cities.empty()) {
        json::JsonArray cities;
        for (const std::wstring& city : c.cities)
            cities.Append(json::JsonValue::CreateStringValue(city));
        e.SetNamedValue(L"cities", cities);
    }
    return e;
}

std::wstring PicturesFolder()
{
    PWSTR path = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &path)))
        out = path;
    CoTaskMemFree(path);
    return out;
}

// The pictures of a folder and its subfolders (two levels, a few thousand at most).
void ListPhotos(const std::wstring& dir, std::vector<std::wstring>& out, int depth = 0)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        std::wstring name = fd.cFileName;
        if (name == L"." || name == L".." || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 2)
                ListPhotos(dir + L"\\" + name, out, depth + 1);
            continue;
        }
        size_t dot = name.find_last_of(L'.');
        if (dot == std::wstring::npos)
            continue;
        std::wstring ext = name.substr(dot);
        std::ranges::transform(ext, ext.begin(), ::towlower);
        static constexpr const wchar_t* kExts[] = {L".jpg", L".jpeg", L".png", L".bmp", L".gif", L".webp", L".heic", L".tif", L".tiff"};
        if (std::ranges::find(kExts, ext) != std::end(kExts))
            out.push_back(dir + L"\\" + name);
    } while (out.size() < 5000 && FindNextFileW(h, &fd));
    FindClose(h);
}

// A photo cropped to fill w x h px (centred) and turned upright, premultiplied BGRA.
IconImage ReadPhoto(const std::wstring& path, UINT w, UINT h)
{
    IconImage out;
    winrt::com_ptr<IWICImagingFactory> f;
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(f.put()))) ||
        FAILED(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.put())) ||
        FAILED(decoder->GetFrame(0, frame.put())))
        return out;
    winrt::com_ptr<IWICBitmapSource> src = frame;
    // The camera's orientation (EXIF): phone pictures are often stored sideways.
    WICBitmapTransformOptions turn = WICBitmapTransformRotate0;
    winrt::com_ptr<IWICMetadataQueryReader> meta;
    if (SUCCEEDED(frame->GetMetadataQueryReader(meta.put()))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(meta->GetMetadataByName(L"System.Photo.Orientation", &v)) && v.vt == VT_UI2)
            turn = v.uiVal == 3 ? WICBitmapTransformRotate180 :
                   v.uiVal == 6 ? WICBitmapTransformRotate90 :
                                  (v.uiVal == 8 ? WICBitmapTransformRotate270 : WICBitmapTransformRotate0);
        PropVariantClear(&v);
    }
    if (turn != WICBitmapTransformRotate0) {
        winrt::com_ptr<IWICBitmapFlipRotator> rot;
        if (SUCCEEDED(f->CreateBitmapFlipRotator(rot.put())) && SUCCEEDED(rot->Initialize(src.get(), turn)))
            src = rot;
    }
    UINT sw = 0, sh = 0;
    if (FAILED(src->GetSize(&sw, &sh)) || !sw || !sh)
        return out;
    double k = std::max(double(w) / sw, double(h) / sh);
    UINT cw = std::min(sw, UINT(std::lround(w / k))), ch = std::min(sh, UINT(std::lround(h / k)));
    WICRect crop{INT((sw - cw) / 2), INT((sh - ch) / 2), INT(cw), INT(ch)};
    winrt::com_ptr<IWICBitmapClipper> clip;
    winrt::com_ptr<IWICBitmapScaler> scale;
    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(f->CreateBitmapClipper(clip.put())) || FAILED(clip->Initialize(src.get(), &crop)) || FAILED(f->CreateBitmapScaler(scale.put())) ||
        FAILED(scale->Initialize(clip.get(), w, h, WICBitmapInterpolationModeHighQualityCubic)) || FAILED(f->CreateFormatConverter(conv.put())) ||
        FAILED(conv->Initialize(scale.get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return out;
    std::vector<uint8_t> px(size_t(w) * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, UINT(px.size()), px.data())))
        return {};
    return IconImage::FromBgra(int(w), int(h), std::move(px));
}

bool SameWidgetDisplay(const WidgetDisplay& a, const WidgetDisplay& b)
{
    return a.id == b.id && a.monitor == b.monitor && EqualRect(&a.bounds, &b.bounds) && EqualRect(&a.work, &b.work) && a.primary == b.primary &&
           a.stageSide == b.stageSide && a.barEdge == b.barEdge && a.scale == b.scale;
}

bool SameDisplayGeometry(const std::vector<WidgetDisplay>& a, const std::vector<WidgetDisplay>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].id != b[i].id || a[i].monitor != b[i].monitor || !EqualRect(&a[i].bounds, &b[i].bounds) || !EqualRect(&a[i].work, &b[i].work) ||
            a[i].scale != b[i].scale)
            return false;
    return true;
}

void AddUniqueDisplay(std::vector<std::wstring>& list, const std::wstring& id)
{
    if (!id.empty() && std::ranges::find(list, id) == list.end())
        list.push_back(id);
}

WidgetSize NormalizeWidgetSize(WidgetKind kind, WidgetSize size)
{
    // A size the kind no longer has (a files box was once medium too): the nearest it has.
    for (WidgetSize s : {WidgetSize::Medium, WidgetSize::Large, WidgetSize::Small})
        if (!WidgetSupports(kind, size))
            size = s;
    return size;
}

} // namespace

bool DesktopWidgets::ParseNames(const std::wstring& kind, const std::wstring& size, WidgetKind& outKind, WidgetSize& outSize)
{
    outSize = ParseSize(size);
    return ParseKind(kind, outKind);
}

// ---- pure per-display geometry, persistence, seeding and drop-target logic ---

RECT WidgetDisplayWorkArea(const WidgetDisplay& display)
{
    RECT wa = display.work;
    if (IsRectEmpty(&wa) && display.monitor) {
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(display.monitor, &mi))
            wa = mi.rcWork;
    }
    const float s = display.scale > 0.f ? display.scale : PopupScale(wa);
    if (display.barEdge) {
        const LONG room = LONG(std::lround(90 * s));
        switch (*display.barEdge) {
        case BarEdge::Top: wa.top = std::min(wa.bottom, wa.top + room); break;
        case BarEdge::Left: wa.left = std::min(wa.right, wa.left + room); break;
        case BarEdge::Right: wa.right = std::max(wa.left, wa.right - room); break;
        default: wa.bottom = std::max(wa.top, wa.bottom - room); break;
        }
    }
    const LONG strip = LONG(std::lround(kStageStripW * s));
    if (display.stageSide < 0)
        wa.left = std::min(wa.right, wa.left + strip);
    else if (display.stageSide > 0)
        wa.right = std::max(wa.left, wa.right - strip);
    return wa;
}

float WidgetDisplayScale(const WidgetDisplay& display)
{
    if (display.scale > 0.f)
        return display.scale;
    if (!IsRectEmpty(&display.work))
        return PopupScale(display.work);
    return PopupScale(WidgetDisplayWorkArea(display));
}

int WidgetDisplayCols(const WidgetDisplay& display)
{
    const RECT wa = WidgetDisplayWorkArea(display);
    const float s = WidgetDisplayScale(display);
    return std::max(1, int((float(wa.right - wa.left) / s - 2 * kMargin + kWidgetGap) / (kWidgetCell + kWidgetGap)));
}

int WidgetDisplayRows(const WidgetDisplay& display)
{
    const RECT wa = WidgetDisplayWorkArea(display);
    const float s = WidgetDisplayScale(display);
    return std::max(1, int((float(wa.bottom - wa.top) / s - 2 * kMargin + kWidgetGap) / (kWidgetCell + kWidgetGap)));
}

// One grid per display, hugging the edge the widgets live by (kMargin from it): whatever the grid
// does not fill is left at the far edge, so any two neighbours stand kWidgetGap apart.
RECT WidgetDisplayCellRect(const WidgetDisplay& display, int col, int row, WidgetSize size, bool onRight)
{
    const int maxCol = std::max(0, WidgetDisplayCols(display) - WidgetCols(size));
    const int maxRow = std::max(0, WidgetDisplayRows(display) - WidgetRows(size));
    col = std::clamp(col, 0, maxCol);
    row = std::clamp(row, 0, maxRow);
    const RECT wa = WidgetDisplayWorkArea(display);
    const float s = WidgetDisplayScale(display);
    const float step = kWidgetCell + kWidgetGap;
    const float left = onRight ? float(wa.right - wa.left) / s - kMargin - float(col) * step - WidgetWidth(size) : kMargin + float(col) * step;
    const int x = wa.left + int(std::lround(left * s));
    const int y = wa.top + int(std::lround((kMargin + float(row) * step) * s));
    return RECT{x, y, x + int(std::lround(WidgetWidth(size) * s)), y + int(std::lround(WidgetHeight(size) * s))};
}

WidgetContent CopyWidgetContent(const WidgetContent& src)
{
    WidgetContent dst;
    dst.text = src.text;
    dst.items = src.items;
    dst.folder = src.folder;
    dst.cities = src.cities;
    dst.order = src.order;
    dst.hideNames = src.hideNames;
    dst.shelfTitle = src.shelfTitle;
    dst.rolledUp = src.rolledUp;
    dst.stackOrder = src.stackOrder;
    return dst;
}

bool ParseWidgetLayoutJson(const std::wstring& text, const std::wstring& desktopDisplayId, WidgetLayoutData& out)
{
    out = {};
    json::JsonObject o{nullptr};
    if (!json::JsonObject::TryParse(text, o) || !o.HasKey(L"widgets") || o.GetNamedValue(L"widgets").ValueType() != json::JsonValueType::Array)
        return false;
    const bool hasSeededKey = o.HasKey(L"seededDisplays") && o.GetNamedValue(L"seededDisplays").ValueType() == json::JsonValueType::Array;
    if (hasSeededKey) {
        for (const auto& sv : o.GetNamedArray(L"seededDisplays"))
            if (sv.ValueType() == json::JsonValueType::String)
                AddUniqueDisplay(out.seededDisplays, std::wstring(sv.GetString()));
    }
    for (const auto& v : o.GetNamedArray(L"widgets")) {
        if (v.ValueType() != json::JsonValueType::Object)
            continue;
        json::JsonObject e = v.GetObject();
        const std::wstring kindName(e.GetNamedString(L"kind", L""));
        WidgetKind k;
        if (!ParseKind(kindName, k))
            continue;
        const WidgetSize size = NormalizeWidgetSize(k, ParseSize(std::wstring(e.GetNamedString(L"size", L"small"))));
        std::wstring display(e.GetNamedString(L"display", L""));
        if (display.empty())
            display = desktopDisplayId;
        // Retire only the old automatically seeded category views. Their presence must never opt an
        // existing installation into real moves. Everything else becomes the one box kind.
        if ((kindName == L"deskfiles" || kindName == L"deskapps") && e.GetNamedBoolean(L"filterLocked", false))
            continue;
        WidgetContent content = ParseWidgetContent(e);
        AddUniqueDisplay(out.seededDisplays, display);
        out.widgets.push_back({k, size, int(e.GetNamedNumber(L"col", 0)), int(e.GetNamedNumber(L"row", 0)), std::move(display), std::move(content)});
    }
    // Migrate pre-stack layouts once. An explicit zero means the user detached this box.
    std::vector<WidgetRecord*> legacy;
    for (auto& item : out.widgets) {
        if (IsShelfBox(item.kind) && item.content.rolledUp && item.content.stackOrder < 0)
            legacy.push_back(&item);
        if (!IsShelfBox(item.kind) || item.content.stackOrder < 0)
            item.content.stackOrder = 0;
    }
    out.migratedShelfLayout = !legacy.empty();
    std::ranges::sort(legacy, {}, [](auto* box) { return std::tuple{box->display, box->col, WidgetCols(box->size), box->row}; });
    for (size_t i = 0; i < legacy.size();) {
        auto* first = legacy[i];
        size_t end = i + 1;
        while (end < legacy.size() && legacy[end]->display == first->display && legacy[end]->col == first->col &&
               WidgetCols(legacy[end]->size) == WidgetCols(first->size) && legacy[end]->row == legacy[end - 1]->row + WidgetRows(legacy[end - 1]->size))
            ++end;
        if (end > i + 1) {
            for (size_t j = i; j < end; ++j) {
                legacy[j]->content.stackOrder = int(j - i + 1);
                legacy[j]->row = first->row;
            }
        }
        i = end;
    }
    if (!hasSeededKey)
        AddUniqueDisplay(out.seededDisplays, desktopDisplayId);
    return true;
}

std::wstring SerializeWidgetLayoutJson(const WidgetLayoutData& data)
{
    json::JsonArray list;
    for (const WidgetRecord& w : data.widgets)
        list.Append(SerializeWidget(w.kind, w.size, w.col, w.row, w.display, w.content));
    json::JsonObject o;
    o.SetNamedValue(L"widgets", list);
    std::vector<std::wstring> seeded;
    for (const std::wstring& id : data.seededDisplays)
        AddUniqueDisplay(seeded, id);
    std::ranges::sort(seeded);
    json::JsonArray seededArr;
    for (const std::wstring& id : seeded)
        seededArr.Append(json::JsonValue::CreateStringValue(id));
    o.SetNamedValue(L"seededDisplays", seededArr);
    return std::wstring(o.Stringify());
}

bool SeedMissingWidgetDisplays(std::vector<WidgetRecord>& widgets, std::vector<std::wstring>& seededDisplays, const std::vector<WidgetDisplay>& displays,
                               const std::wstring& desktopDisplayId, bool allDisplays)
{
    if (!allDisplays)
        return false;
    bool changed = false;
    auto isSeeded = [&](const std::wstring& id) { return std::ranges::find(seededDisplays, id) != seededDisplays.end(); };
    std::vector<size_t> sourceIndices;
    for (size_t i = 0; i < widgets.size(); ++i)
        if (widgets[i].display == desktopDisplayId)
            sourceIndices.push_back(i);
    for (const WidgetDisplay& d : displays) {
        if (d.id.empty() || isSeeded(d.id))
            continue;
        if (d.id == desktopDisplayId || std::ranges::any_of(widgets, [&](const WidgetRecord& w) { return w.display == d.id; })) {
            seededDisplays.push_back(d.id);
            changed = true;
            continue;
        }
        std::vector<WidgetGridSlot> slots;
        slots.reserve(sourceIndices.size());
        for (size_t idx : sourceIndices)
            slots.push_back({widgets[idx].size, widgets[idx].col, widgets[idx].row, widgets[idx].col, widgets[idx].row, false, widgets[idx].content.stackOrder,
                             IsShelfBox(widgets[idx].kind) && widgets[idx].content.rolledUp});
        RefitShelfGrid(slots, WidgetDisplayCols(d), WidgetDisplayRows(d));
        for (size_t k = 0; k < sourceIndices.size(); ++k) {
            const WidgetRecord& src = widgets[sourceIndices[k]];
            const WidgetGridSlot& slot = slots[k];
            widgets.push_back(
                {src.kind, src.size, slot.overflowHidden ? src.col : slot.col, slot.overflowHidden ? src.row : slot.row, d.id, CopyWidgetContent(src.content)});
        }
        seededDisplays.push_back(d.id);
        changed = true;
    }
    return changed;
}

WidgetDropTarget ResolveWidgetDropTarget(const std::vector<WidgetDisplay>& activeDisplays, const std::wstring& sourceDisplay, int sourceCol, int sourceRow,
                                         WidgetSize size, RECT droppedRect, POINT releasePoint, bool onRight, const std::vector<WidgetPlacement>& occupied)
{
    WidgetDropTarget fallback{sourceDisplay, sourceCol, sourceRow, false};
    if (activeDisplays.empty())
        return fallback;
    auto findById = [&](const std::wstring& id) -> const WidgetDisplay* {
        for (const auto& d : activeDisplays)
            if (d.id == id)
                return &d;
        return nullptr;
    };
    const WidgetDisplay* target = nullptr;
    for (const auto& d : activeDisplays) {
        if (PtInRect(&d.bounds, releasePoint)) {
            target = &d;
            break;
        }
    }
    if (!target)
        target = findById(sourceDisplay);
    if (!target)
        return fallback;

    const RECT wa = WidgetDisplayWorkArea(*target);
    const float s = WidgetDisplayScale(*target);
    const float step = kWidgetCell + kWidgetGap;
    const float cx = float(droppedRect.left + droppedRect.right) * 0.5f;
    const float cy = float(droppedRect.top + droppedRect.bottom) * 0.5f;
    const float halfW = WidgetWidth(size) * s * 0.5f;
    const float halfH = WidgetHeight(size) * s * 0.5f;
    const float colDip = onRight ? (float(wa.right) - (cx + halfW)) / s - kMargin : ((cx - halfW) - float(wa.left)) / s - kMargin;
    const float rowDip = ((cy - halfH) - float(wa.top)) / s - kMargin;
    const float fCol = colDip / step;
    const float fRow = rowDip / step;

    const int cols = WidgetDisplayCols(*target);
    const int rows = WidgetDisplayRows(*target);
    const int spanC = WidgetCols(size);
    const int spanR = WidgetRows(size);
    auto fits = [&](int c, int r) {
        if (c < 0 || r < 0 || c + spanC > cols || r + spanR > rows)
            return false;
        return std::ranges::none_of(occupied, [&](const WidgetPlacement& o) {
            const int oRows = o.spanRows ? o.spanRows : WidgetRows(o.size);
            return o.display == target->id && c < o.col + WidgetCols(o.size) && o.col < c + spanC && r < o.row + oRows && o.row < r + spanR;
        });
    };

    float best = 1e9f;
    int bestC = sourceCol, bestR = sourceRow;
    bool found = false;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            if (!fits(c, r))
                continue;
            const float d = (float(c) - fCol) * (float(c) - fCol) + (float(r) - fRow) * (float(r) - fRow);
            if (!found || d < best) {
                best = d;
                bestC = c;
                bestR = r;
                found = true;
            }
        }
    }
    if (!found)
        return fallback;
    return {target->id, bestC, bestR, target->id != sourceDisplay || bestC != sourceCol || bestR != sourceRow};
}

// ---- displays and grid -------------------------------------------------------

void DesktopWidgets::EnsureDisplays()
{
    if (!displays_.empty())
        return;
    const auto connected = ConnectedDisplays();
    for (const DisplayInfo& d : connected)
        displays_.push_back({d.id, d.monitor, d.bounds, d.work, d.primary, 0, BarEdge::Bottom, 0.f});
    if (desktopDisplayId_.empty() && !displays_.empty()) {
        auto it = std::ranges::find_if(displays_, [](const WidgetDisplay& d) { return d.primary; });
        desktopDisplayId_ = (it != displays_.end() ? *it : displays_.front()).id;
    }
}

const WidgetDisplay* DesktopWidgets::FindDisplay(const std::wstring& id) const
{
    for (const WidgetDisplay& d : displays_)
        if (d.id == id)
            return &d;
    return nullptr;
}

bool DesktopWidgets::IsDisplayActive(const std::wstring& id) const
{
    if (id.empty() || !FindDisplay(id))
        return false;
    return allDisplays_ || id == desktopDisplayId_;
}

const WidgetDisplay* DesktopWidgets::FindActiveDisplay(const std::wstring& id) const { return IsDisplayActive(id) ? FindDisplay(id) : nullptr; }

float DesktopWidgets::ScaleFor(const std::wstring& id) const
{
    if (const WidgetDisplay* d = FindDisplay(id))
        return WidgetDisplayScale(*d);
    if (const WidgetDisplay* d = FindDisplay(desktopDisplayId_))
        return WidgetDisplayScale(*d);
    return displays_.empty() ? 1.f : WidgetDisplayScale(displays_.front());
}

float DesktopWidgets::MaxActiveScale() const
{
    float best = 0.f;
    for (const WidgetDisplay& d : displays_)
        if (IsDisplayActive(d.id))
            best = std::max(best, WidgetDisplayScale(d));
    return best > 0.f ? best : ScaleFor(desktopDisplayId_);
}

// "\\?\DISPLAY#AOC2703#5&374b919&0&UID4358#{guid}" -> "\\?\DISPLAY#AOC2703#5&374b919&0#{guid}".
// Windows gives the same monitor a fresh UID when it re-enumerates it (a remote-control
// tool's virtual display, an HDR switch, a driver update); the rest of the path stays.
std::wstring DisplayPathBase(const std::wstring& id)
{
    const size_t uid = id.find(L"&UID");
    if (uid == std::wstring::npos)
        return {};
    const size_t end = id.find(L'#', uid);
    return end == std::wstring::npos ? std::wstring{} : id.substr(0, uid) + id.substr(end);
}

bool DesktopWidgets::RebindStaleDisplays()
{
    auto present = [&](const std::wstring& id) { return std::ranges::any_of(displays_, [&](const WidgetDisplay& d) { return d.id == id; }); };
    bool changed = false;
    for (auto& wp : widgets_) {
        Widget& w = *wp;
        if (w.display.empty() || present(w.display))
            continue;
        const std::wstring base = DisplayPathBase(w.display);
        const WidgetDisplay* match = nullptr;
        for (const WidgetDisplay& d : displays_) {
            if (base.empty() || DisplayPathBase(d.id) != base)
                continue;
            if (IsDisplayActive(d.id)) {
                match = &d;
                break;
            }
            if (!match)
                match = &d;
        }
        if (!match && displays_.size() == 1)
            match = &displays_.front(); // a single screen: whatever its new id is
        if (!match)
            continue;
        Log(L"widgets: display id is gone, %s follows %s", NameOf(w.kind), match->id.c_str());
        w.display = match->id;
        w.displayActive = IsDisplayActive(w.display);
        AddUniqueDisplay(seededDisplays_, w.display);
        changed = true;
    }
    return changed;
}

void DesktopWidgets::SetDisplays(std::vector<WidgetDisplay> displays, std::wstring desktopDisplayId, bool allDisplays, bool refresh)
{
    const bool sameList = displays.size() == displays_.size() && std::ranges::equal(displays, displays_, SameWidgetDisplay);
    if (sameList && desktopDisplayId == desktopDisplayId_ && allDisplays == allDisplays_ && !refresh)
        return;
    const bool onlyInsetsChanged = !refresh && desktopDisplayId == desktopDisplayId_ && allDisplays == allDisplays_ && SameDisplayGeometry(displays, displays_);
    displays_ = std::move(displays);
    desktopDisplayId_ = std::move(desktopDisplayId);
    allDisplays_ = allDisplays;
    if (!addTargetDisplay_.empty() && !IsDisplayActive(addTargetDisplay_))
        ClearAddTarget();
    if (!enabled_)
        return;
    const bool rebound = RebindStaleDisplays();
    const bool seeded = SeedActiveDisplays();
    RefitToGrid(onlyInsetsChanged);
    if (seeded || rebound) {
        Build();
        Save();
    }
    Restack();
}

bool DesktopWidgets::Fits(const WidgetDisplay& display, int col, int row, WidgetSize size, const Widget* except) const
{
    if (col < 0 || row < 0 || col + WidgetCols(size) > WidgetDisplayCols(display) || row + WidgetRows(size) > WidgetDisplayRows(display))
        return false;
    return std::ranges::none_of(widgets_, [&](const auto& w) {
        return w.get() != except && w->display == display.id && w->displayActive && !w->overflowHidden && col < w->col + WidgetCols(w->size) &&
               w->col < col + WidgetCols(size) && row < w->row + w->OccupiedRows() && w->row < row + WidgetRows(size);
    });
}

bool DesktopWidgets::FreeCellNear(const WidgetDisplay& display, float col, float row, WidgetSize size, const Widget* except, int& outCol, int& outRow) const
{
    float best = 1e9f;
    const int cols = WidgetDisplayCols(display), rows = WidgetDisplayRows(display);
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) {
            if (!Fits(display, c, r, size, except))
                continue;
            float d = (float(c) - col) * (float(c) - col) + (float(r) - row) * (float(r) - row);
            if (d < best) {
                best = d;
                outCol = c;
                outRow = r;
            }
        }
    return best < 1e9f;
}

// ---- persistence -------------------------------------------------------------

bool DesktopWidgets::AddLoadedWidget(WidgetKind kind, WidgetSize size, int col, int row, const std::wstring& display, const WidgetContent& content)
{
    size = NormalizeWidgetSize(kind, size);
    Widget& w = Create(kind, size, col, row, display);
    w.savedCol = col;
    w.savedRow = row;
    w.overflowHidden = false;
    w.displayActive = IsDisplayActive(display);
    w.content = content;
    if (kind == WidgetKind::DeskBox && w.content.shelfTitle.empty()) {
        const std::wstring base = Tr(L"Storage box");
        std::wstring name = base;
        for (int n = 2; std::ranges::any_of(
                 widgets_, [&](const auto& o) { return o->kind == WidgetKind::DeskBox && o.get() != &w && ShelfPathEqual(o->content.shelfTitle, name); });
             ++n)
            name = base + L" " + std::to_wstring(n);
        w.content.shelfTitle = name;
    }
    return true;
}

bool DesktopWidgets::LoadFromJson(const std::wstring& text)
{
    WidgetLayoutData data;
    if (!ParseWidgetLayoutJson(text, desktopDisplayId_, data))
        return false;
    seededDisplays_ = std::move(data.seededDisplays);
    for (const WidgetRecord& r : data.widgets)
        AddLoadedWidget(r.kind, r.size, r.col, r.row, r.display, r.content);
    RefitToGrid(false);
    if (data.migratedShelfLayout)
        Save();
    return true;
}

void DesktopWidgets::LoadDefaults()
{
    // First run: a column of widgets at the top left, as macOS starts.
    AddLoadedWidget(WidgetKind::Clock, WidgetSize::Small, 0, 0, desktopDisplayId_, {});
    AddLoadedWidget(WidgetKind::Battery, WidgetSize::Small, 1, 0, desktopDisplayId_, {});
    AddLoadedWidget(WidgetKind::Calendar, WidgetSize::Medium, 0, 1, desktopDisplayId_, {});
    AddLoadedWidget(WidgetKind::Clock, WidgetSize::Medium, 0, 2, desktopDisplayId_, {});
    AddUniqueDisplay(seededDisplays_, desktopDisplayId_);
    RefitToGrid(false);
}

bool DesktopWidgets::SeedActiveDisplays()
{
    std::vector<WidgetRecord> records;
    records.reserve(widgets_.size());
    for (const auto& w : widgets_)
        records.push_back({w->kind, w->size, w->savedCol, w->savedRow, w->display, CopyWidgetContent(w->content)});
    const size_t before = records.size();
    if (!SeedMissingWidgetDisplays(records, seededDisplays_, displays_, desktopDisplayId_, allDisplays_))
        return false;
    for (size_t i = before; i < records.size(); ++i)
        AddLoadedWidget(records[i].kind, records[i].size, records[i].col, records[i].row, records[i].display, records[i].content);
    return true;
}

void DesktopWidgets::Load()
{
    EnsureDisplays();
    widgets_.clear();
    seededDisplays_.clear();
    std::wstring text = ReadTextFile(LayoutPath());
    bool read = false;
    if (!text.empty()) {
        read = LoadFromJson(text);
        if (!read)
            Log(L"widgets: %s is not valid, starting afresh", LayoutPath().c_str());
    }
    if (!read)
        LoadDefaults();
    const bool rebound = RebindStaleDisplays();
    const bool seeded = SeedActiveDisplays();
    if (rebound || seeded) {
        RefitToGrid(false);
        Save();
    }
}

void DesktopWidgets::Save() const
{
    WidgetLayoutData data;
    data.widgets.reserve(widgets_.size());
    for (const auto& w : widgets_)
        data.widgets.push_back({w->kind, w->size, w->savedCol, w->savedRow, w->display, w->content});
    data.seededDisplays = seededDisplays_;
    if (!WriteTextFile(LayoutPath(), SerializeWidgetLayoutJson(data)))
        Log(L"widgets: could not save the layout");
}

void DesktopWidgets::SaveSoon() { SetTimer(host_, kSaveTimer, kSaveMs, nullptr); }

// ---- photos ------------------------------------------------------------------

void DesktopWidgets::PickFolder(Widget& w)
{
    winrt::com_ptr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.put()))))
        return;
    FILEOPENDIALOGOPTIONS o = 0;
    dialog->GetOptions(&o);
    dialog->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(Tr(L"Choose a photo folder"));
    Widget* wp = &w;
    winrt::com_ptr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dialog->Show(host_)) || FAILED(dialog->GetResult(item.put())) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
        return;
    if (Has(wp)) { // the dialog ran its own message loop
        wp->content.folder = path;
        Save();
        LoadPhoto(*wp, true);
        Log(L"widgets: photos from a chosen folder");
    }
    CoTaskMemFree(path);
}

// another: a different picture of the folder; else the one shown, read again (a new size).
void DesktopWidgets::LoadPhoto(Widget& w, bool another)
{
    if (!w.surface)
        return;
    const float s = ScaleFor(w.display);
    UINT pw = UINT(std::lround(WidgetWidth(w.size) * s)), ph = UINT(std::lround(WidgetHeight(w.size) * s));
    unsigned gen = w.photoGen = ++photoGen_;
    w.photoAt = GetTickCount64(); // no second request while this one runs
    {
        std::lock_guard g(photoMu_);
        std::erase_if(photoJobs_, [&](const PhotoJob& j) { return j.widget == &w; });
        photoJobs_.push_back({w.content.photo, another, w.content.folder.empty() ? PicturesFolder() : w.content.folder, &w, gen, pw, ph, host_});
        if (!photoWorker_.joinable() && !photoStop_)
            photoWorker_ = std::thread([this] { PhotoWorker(); });
    }
    photoCv_.notify_one();
}

void DesktopWidgets::PhotoWorker()
{
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    std::mt19937 rng{std::random_device{}()};
    for (PhotoJob job;;) {
        {
            std::unique_lock g(photoMu_);
            photoCv_.wait(g, [this] { return photoStop_ || !photoJobs_.empty(); });
            if (photoStop_)
                break;
            job = std::move(photoJobs_.front());
            photoJobs_.pop_front();
        }
        std::wstring path = job.current;
        if (job.another || path.empty()) {
            std::vector<std::wstring> all;
            ListPhotos(job.folder, all);
            if (all.size() > 1)
                std::erase(all, job.current);
            path = all.empty() ? L"" : all[std::uniform_int_distribution<size_t>(0, all.size() - 1)(rng)];
        }
        auto img = path.empty() ? IconImage{} : ReadPhoto(path, job.pw, job.ph);
        PostOwned(job.host, WM_WIDGET_PHOTO, 0, std::make_unique<PhotoRead>(PhotoRead{job.widget, job.gen, path, std::move(img)}));
    }
    if (com)
        CoUninitialize();
}

} // namespace to
