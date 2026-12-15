#include "shell/desktop_icons.h"

#include "log.h"
#include "settings.h"

#include <exdisp.h>
#include <objbase.h>
#include <servprov.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <winrt/base.h>

#include <algorithm>
#include <climits>
#include <cmath>

namespace atrium {

namespace {

constexpr DWORD kRecheckMs = 5000; // an icon dragged under the bar
constexpr DWORD kSettleMs = 700;   // after a file comes to the desktop: Explorer places its icon first

bool Overlaps(const RECT& a, const RECT& b) { return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom; }

LONG FloorDiv(LONG a, LONG b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// A grid's cells, numbered column by column (the desktop's order), and which the bar may cover.
struct Cells {
    const IconGrid& grid;
    RECT blocked;
    LONG cols = 0, rows = 0;
    Cells(const IconGrid& g, const RECT& b) : grid(g), blocked(b)
    {
        if (g.spacing.cx > 0 && g.spacing.cy > 0) {
            cols = std::max<LONG>(0, (g.area.right - g.origin.x) / g.spacing.cx);
            rows = std::max<LONG>(0, (g.area.bottom - g.origin.y) / g.spacing.cy);
        }
    }
    LONG Count() const { return cols * rows; }
    RECT Rect(LONG cell) const
    {
        const LONG c = cell / rows, r = cell % rows, sx = grid.spacing.cx, sy = grid.spacing.cy;
        return RECT{grid.origin.x + c * sx, grid.origin.y + r * sy, grid.origin.x + (c + 1) * sx, grid.origin.y + (r + 1) * sy};
    }
    POINT Corner(LONG cell) const
    {
        const RECT r = Rect(cell);
        return POINT{r.left, r.top};
    }
    bool Blocked(LONG cell) const { return Overlaps(Rect(cell), blocked); }
    // The cell an icon at `p` is in; -1 off the grid.
    LONG Of(POINT p) const
    {
        if (Count() <= 0)
            return -1;
        const LONG c = LONG(std::lround(double(p.x - grid.origin.x) / grid.spacing.cx));
        const LONG r = LONG(std::lround(double(p.y - grid.origin.y) / grid.spacing.cy));
        return c >= 0 && c < cols && r >= 0 && r < rows ? c * rows + r : -1;
    }
};

// While Atrium arranges the desktop in its stead, a mark in the data directory: auto arrange is
// given back on the next start should Atrium end without doing so.
std::wstring ArrangingMark() { return DataDirectory() + L"\\desktop-icons-arranging"; }

// The desktop's folder view, through the shell's own window list.
winrt::com_ptr<IFolderView2> DesktopView(HWND& listView)
{
    listView = nullptr;
    winrt::com_ptr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(windows.put()))) || !windows)
        return nullptr;
    VARIANT empty{};
    VariantInit(&empty);
    long hwnd = 0;
    winrt::com_ptr<IDispatch> disp;
    if (windows->FindWindowSW(&empty, &empty, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, disp.put()) != S_OK || !disp)
        return nullptr;
    auto provider = disp.try_as<IServiceProvider>();
    winrt::com_ptr<IShellBrowser> browser;
    if (!provider || FAILED(provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(browser.put()))) || !browser)
        return nullptr;
    winrt::com_ptr<IShellView> view;
    if (FAILED(browser->QueryActiveShellView(view.put())) || !view)
        return nullptr;
    HWND defView = nullptr;
    if (FAILED(view->GetWindow(&defView)) || !defView)
        return nullptr;
    listView = FindWindowExW(defView, nullptr, L"SysListView32", nullptr);
    return listView ? view.try_as<IFolderView2>() : nullptr;
}

struct ScopedChildPidl {
    PITEMID_CHILD pidl = nullptr;
    ScopedChildPidl() = default;
    explicit ScopedChildPidl(PITEMID_CHILD p) : pidl(p) {}
    ScopedChildPidl(ScopedChildPidl&& o) noexcept : pidl(std::exchange(o.pidl, nullptr)) {}
    ScopedChildPidl& operator=(ScopedChildPidl&&) = delete;
    ScopedChildPidl(const ScopedChildPidl&) = delete;
    ScopedChildPidl& operator=(const ScopedChildPidl&) = delete;
    ~ScopedChildPidl() { CoTaskMemFree(pidl); }
};

DWORD WaitAndPumpSta(DWORD count, const HANDLE* handles, DWORD timeoutMs)
{
    auto pump = [] {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    };
    pump();
    const ULONGLONG deadline = timeoutMs == INFINITE ? 0 : (GetTickCount64() + timeoutMs);
    for (;;) {
        DWORD waitMs = INFINITE;
        if (timeoutMs != INFINITE) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline)
                return WAIT_TIMEOUT;
            waitMs = static_cast<DWORD>(deadline - now);
        }
        const DWORD r = MsgWaitForMultipleObjects(count, handles, FALSE, waitMs, QS_ALLINPUT);
        if (r != WAIT_OBJECT_0 + count)
            return r;
        pump();
    }
}

} // namespace

RECT BarFootprint(BarEdge edge, const RECT& monitor, float scale, double height, double margin, bool autoWidth, double width)
{
    const EdgeFrame frame{edge, monitor};
    const float along = frame.Along(), across = frame.Across();
    const float deep = std::min(across, float((height + 2 * std::max(0.0, margin)) * scale));
    const float wide = autoWidth ? along : std::min(along, float(width * scale));
    const float x = (along - wide) / 2;
    return frame.ToArea(RECT{LONG(std::floor(x)), LONG(std::floor(across - deep)), LONG(std::ceil(x + wide)), LONG(std::ceil(across))});
}

bool InferIconGrid(const std::vector<POINT>& icons, SIZE spacing, const RECT& area, IconGrid& grid)
{
    if (spacing.cx <= 0 || spacing.cy <= 0)
        return false;
    LONG minX = LONG_MAX, minY = LONG_MAX;
    for (const POINT& p : icons)
        if (p.x >= area.left && p.x < area.right && p.y >= area.top && p.y < area.bottom)
            minX = std::min(minX, p.x), minY = std::min(minY, p.y);
    if (minX == LONG_MAX)
        return false;
    grid.spacing = spacing;
    grid.area = area;
    grid.origin = {minX - FloorDiv(minX - area.left, spacing.cx) * spacing.cx, minY - FloorDiv(minY - area.top, spacing.cy) * spacing.cy};
    return true;
}

std::vector<std::pair<size_t, POINT>> AvoidingPlaces(const std::vector<POINT>& icons, const IconGrid& grid, const RECT& blocked)
{
    std::vector<std::pair<size_t, POINT>> moves;
    const Cells cells(grid, blocked);
    // The icons on the grid, in the desktop's order (column by column).
    std::vector<std::pair<LONG, size_t>> order;
    for (size_t i = 0; i < icons.size(); ++i)
        if (const LONG cell = cells.Of(icons[i]); cell >= 0)
            order.emplace_back(cell, i);
    std::ranges::stable_sort(order, {}, &std::pair<LONG, size_t>::first);
    const auto first = std::ranges::find_if(order, [&](const auto& o) { return cells.Blocked(o.first); });
    if (first == order.end())
        return moves;
    LONG taken = -1;
    for (auto it = first; it != order.end(); ++it) {
        LONG cell = std::max(it->first, taken + 1);
        while (cell < cells.Count() && cells.Blocked(cell))
            ++cell;
        if (cell >= cells.Count())
            return {}; // no room for them all: moving some would put two in a cell
        taken = cell;
        if (cell != it->first)
            moves.emplace_back(it->second, cells.Corner(cell));
    }
    return moves;
}

std::vector<std::pair<size_t, POINT>> PackedPlaces(const std::vector<POINT>& icons, const std::vector<size_t>& order, const IconGrid& grid, const RECT& blocked)
{
    std::vector<std::pair<size_t, POINT>> moves;
    const Cells cells(grid, blocked);
    LONG cell = 0;
    for (const size_t i : order) {
        while (cell < cells.Count() && cells.Blocked(cell))
            ++cell;
        if (cell >= cells.Count())
            break;
        const POINT to = cells.Corner(cell++);
        if (to.x != icons[i].x || to.y != icons[i].y)
            moves.emplace_back(i, to);
    }
    return moves;
}

namespace {

// While Atrium arranges: `area`'s icons in order (the desktop's sort order, else where they are),
// packed around the bar.
std::vector<std::pair<size_t, POINT>> ArrangedPlaces(const std::vector<POINT>& places, const IconGrid& grid, const RECT& strip, const RECT& area, bool sorted)
{
    const Cells cells(grid, strip);
    std::vector<std::pair<LONG, size_t>> order;
    for (size_t i = 0; i < places.size(); ++i)
        if (PtInRect(&area, places[i]))
            order.emplace_back(sorted ? LONG(i) : cells.Of(places[i]), i);
    std::ranges::stable_sort(order, {}, &std::pair<LONG, size_t>::first);
    std::vector<size_t> indices;
    indices.reserve(order.size());
    for (const auto& o : order)
        indices.push_back(o.second);
    return PackedPlaces(places, indices, grid, strip);
}

} // namespace

DesktopIconAvoider::DesktopIconAvoider() : wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr))
{
    thread_ = std::thread([this] { Run(); });
}

DesktopIconAvoider::~DesktopIconAvoider()
{
    {
        std::lock_guard g(mu_);
        stop_ = true;
    }
    SetEvent(wake_);
    thread_.join();
    CloseHandle(wake_);
}

void DesktopIconAvoider::Set(std::vector<RECT> blocked)
{
    {
        std::lock_guard g(mu_);
        // Settings come often (a slider dragged in the settings app); only a new strip is looked at.
        if (std::ranges::equal(blocked, blocked_, [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; }))
            return;
        blocked_ = std::move(blocked);
    }
    SetEvent(wake_);
}

void DesktopIconAvoider::Run()
{
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    // A file coming to the user's or the public desktop gets an icon (perhaps under the bar).
    std::vector<HANDLE> waits{wake_};
    for (const KNOWNFOLDERID& id : {FOLDERID_Desktop, FOLDERID_PublicDesktop}) {
        PWSTR path = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path))) {
            const HANDLE h = FindFirstChangeNotificationW(path, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME);
            if (h != INVALID_HANDLE_VALUE)
                waits.push_back(h);
        }
        CoTaskMemFree(path);
    }
    arranging_ = GetFileAttributesW(ArrangingMark().c_str()) != INVALID_FILE_ATTRIBUTES; // an end without giving it back
    std::vector<RECT> blocked;
    for (;;) {
        const DWORD r = WaitAndPumpSta(DWORD(waits.size()), waits.data(), blocked.empty() ? INFINITE : kRecheckMs);
        if (r > WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + waits.size()) {
            FindNextChangeNotification(waits[r - WAIT_OBJECT_0]);
            WaitAndPumpSta(1, &wake_, kSettleMs); // or less: a Set, the end, look now
        }
        {
            std::lock_guard g(mu_);
            if (stop_)
                break;
            blocked = blocked_;
        }
        if (!blocked.empty())
            Pass(blocked, r != WAIT_TIMEOUT);
        else if (arranging_)
            GiveBackAutoArrange();
    }
    if (arranging_)
        GiveBackAutoArrange(); // Atrium ends: the desktop arranges its icons itself again
    for (size_t i = 1; i < waits.size(); ++i)
        FindCloseChangeNotification(waits[i]);
    if (SUCCEEDED(co))
        CoUninitialize();
}

void DesktopIconAvoider::GiveBackAutoArrange()
{
    HWND listView = nullptr;
    const auto view = DesktopView(listView);
    if (!view)
        return;
    const HRESULT hr = view->SetCurrentFolderFlags(FWF_AUTOARRANGE, FWF_AUTOARRANGE);
    Log(L"desktop icons: auto arrange given back to the desktop (0x%08X)", unsigned(hr));
    if (SUCCEEDED(hr)) {
        DeleteFileW(ArrangingMark().c_str());
        arranging_ = false;
    }
}

void DesktopIconAvoider::Pass(const std::vector<RECT>& blocked, bool resort)
{
    HWND listView = nullptr;
    const auto view = DesktopView(listView);
    if (!view)
        return;
    DWORD flags = 0;
    if (FAILED(view->GetCurrentFolderFlags(&flags)))
        return;
    bool autoArrange = (flags & FWF_AUTOARRANGE) != 0;
    if (autoArrange && !arranging_) {
        // Atrium arranges in its stead from now on (and says so, should it end without giving it back).
        if (const HANDLE mark = CreateFileW(ArrangingMark().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            mark != INVALID_HANDLE_VALUE)
            CloseHandle(mark);
        arranging_ = true;
        Log(L"desktop icons: auto arrange is on; Atrium arranges them around the bar instead");
    }
    if (arranging_ && resort && !autoArrange)
        autoArrange = SUCCEEDED(view->SetCurrentFolderFlags(FWF_AUTOARRANGE, FWF_AUTOARRANGE)); // the desktop sorts them once more
    POINT spacing{};
    if (FAILED(view->GetSpacing(&spacing)) || spacing.x <= 0 || spacing.y <= 0)
        return;
    // Arranged by the desktop just now: its view order is its sort order. Otherwise the order is where
    // they are (column by column), as AvoidingPlaces and the packing read it.
    const bool sorted = arranging_ && autoArrange;
    winrt::com_ptr<IEnumIDList> items;
    if (FAILED(view->Items(SVGIO_ALLVIEW | (sorted ? SVGIO_FLAG_VIEWORDER : 0), IID_PPV_ARGS(items.put()))) || !items)
        return;
    if (arranging_ && autoArrange && FAILED(view->SetCurrentFolderFlags(FWF_AUTOARRANGE, 0)))
        return;
    // The view's positions are its window's client coordinates.
    POINT client{};
    ClientToScreen(listView, &client);
    std::vector<ScopedChildPidl> pidls;
    std::vector<POINT> places;
    for (PITEMID_CHILD child = nullptr; items->Next(1, &child, nullptr) == S_OK; child = nullptr) {
        POINT p{};
        ScopedChildPidl owned(child);
        if (FAILED(view->GetItemPosition(child, &p)))
            continue;
        places.push_back({p.x + client.x, p.y + client.y});
        pidls.push_back(std::move(owned));
    }
    std::vector<PCUITEMID_CHILD> moved;
    std::vector<POINT> to;
    for (const RECT& strip : blocked) {
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(MonitorFromRect(&strip, MONITOR_DEFAULTTONEAREST), &mi))
            continue;
        IconGrid grid;
        if (!InferIconGrid(places, SIZE{spacing.x, spacing.y}, mi.rcWork, grid))
            continue;
        const auto moves = arranging_ ? ArrangedPlaces(places, grid, strip, mi.rcWork, sorted) : AvoidingPlaces(places, grid, strip);
        for (const auto& [i, place] : moves) {
            moved.push_back(pidls[i].pidl);
            to.push_back({place.x - client.x, place.y - client.y});
            places[i] = place;
        }
    }
    if (moved.empty())
        return;
    const HRESULT hr = view->SelectAndPositionItems(UINT(moved.size()), moved.data(), to.data(), SVSI_POSITIONITEM);
    if (movedLogged_ < 20) {
        ++movedLogged_;
        Log(L"desktop icons: %zu moved clear of the bar (0x%08X)", moved.size(), unsigned(hr));
    }
}

} // namespace atrium
