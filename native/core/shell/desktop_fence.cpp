#include "shell/desktop_fence.h"

#include "log.h"
#include <commctrl.h>
#include <mmsystem.h>
#include <windowsx.h>
#pragma comment(lib, "winmm.lib")

#include <objbase.h>
#include <servprov.h>
#include <exdisp.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlguid.h>
#include <tlhelp32.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <numeric>
#include <set>
#include <thread>
#include <utility>
#include <vector>

namespace to {

namespace {

struct PathLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const
    { return CompareStringOrdinal(a.data(), int(a.size()), b.data(), int(b.size()), TRUE) == CSTR_LESS_THAN; }
};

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

// A small always-on-top window that follows the pointer while an icon is dragged. 360 paints its
// own icons, which is why its drag is smooth; this is the same idea for a view whose icons still
// belong to the shell — paint the lifted icon once, then only move a window. Asking the shell to
// reposition the real icon on every mouse step is what made the first version crawl.
constexpr int kGhostW = 96;
constexpr int kGhostH = 100;

struct DragGhost {
    HWND hwnd = nullptr;
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;

    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

    void Create(HICON icon, const wchar_t* label);
    void Move(POINT screen, POINT grab);
    void Destroy();
};

HBITMAP NewDib(HDC screen, int w, int h, void** bits)
{
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    return CreateDIBSection(screen, &bi, DIB_RGB_COLORS, bits, nullptr, 0);
}

void PaintOne(HDC dc, HICON icon, const wchar_t* label, COLORREF back, COLORREF ink)
{
    RECT all{0, 0, kGhostW, kGhostH};
    HBRUSH brush = CreateSolidBrush(back);
    FillRect(dc, &all, brush);
    DeleteObject(brush);
    if (icon)
        DrawIconEx(dc, (kGhostW - 48) / 2, 6, icon, 48, 48, 0, nullptr, DI_NORMAL);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    RECT text{4, 58, kGhostW - 4, kGhostH - 4};
    DrawTextW(dc, label, -1, &text, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
}

// GDI draws no alpha, so the same icon is drawn twice — over black and over white — and the
// difference between the two passes is exactly how much of the pixel the icon covered.
HBITMAP ComposeGhost(HICON icon, const wchar_t* label, HDC* outDc)
{
    HDC screen = GetDC(nullptr);
    void* bitsA = nullptr;
    void* bitsB = nullptr;
    void* bitsC = nullptr;
    HBITMAP black = NewDib(screen, kGhostW, kGhostH, &bitsA);
    HBITMAP white = NewDib(screen, kGhostW, kGhostH, &bitsB);
    HBITMAP fin = NewDib(screen, kGhostW, kGhostH, &bitsC);
    if (!black || !white || !fin) {
        if (black) DeleteObject(black);
        if (white) DeleteObject(white);
        if (fin) DeleteObject(fin);
        ReleaseDC(nullptr, screen);
        *outDc = nullptr;
        return nullptr;
    }
    HDC dcB = CreateCompatibleDC(screen);
    HDC dcW = CreateCompatibleDC(screen);
    HDC dcF = CreateCompatibleDC(screen);
    HGDIOBJ oldB = SelectObject(dcB, black);
    HGDIOBJ oldW = SelectObject(dcW, white);
    HGDIOBJ oldF = SelectObject(dcF, fin);
    (void)oldF;
    HFONT font = HFONT(GetStockObject(DEFAULT_GUI_FONT));
    HGDIOBJ oldFB = SelectObject(dcB, font);
    HGDIOBJ oldFW = SelectObject(dcW, font);
    PaintOne(dcB, icon, label, RGB(0, 0, 0), RGB(255, 255, 255));
    PaintOne(dcW, icon, label, RGB(255, 255, 255), RGB(0, 0, 0));
    GdiFlush();
    const BYTE* a = static_cast<const BYTE*>(bitsA);
    const BYTE* b = static_cast<const BYTE*>(bitsB);
    BYTE* f = static_cast<BYTE*>(bitsC);
    for (int i = 0; i < kGhostW * kGhostH; ++i) {
        const int cb = a[i * 4], cg = a[i * 4 + 1], cr = a[i * 4 + 2];
        const int wb = b[i * 4], wg = b[i * 4 + 1], wr = b[i * 4 + 2];
        const int cover = 255 - ((wr - cr) + (wg - cg) + (wb - cb)) / 3;
        f[i * 4] = BYTE(cb), f[i * 4 + 1] = BYTE(cg), f[i * 4 + 2] = BYTE(cr);
        f[i * 4 + 3] = BYTE(std::clamp(cover, 0, 255));
    }
    SelectObject(dcB, oldFB);
    SelectObject(dcW, oldFW);
    SelectObject(dcB, oldB);
    SelectObject(dcW, oldW);
    DeleteDC(dcB);
    DeleteDC(dcW);
    DeleteObject(black);
    DeleteObject(white);
    ReleaseDC(nullptr, screen);
    *outDc = dcF;
    return fin;
}

void DragGhost::Create(HICON icon, const wchar_t* label)
{
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"TO.FenceDragGhost";
        RegisterClassExW(&wc);
        registered = true;
    }
    hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOPMOST, L"TO.FenceDragGhost",
                           L"", WS_POPUP, 0, 0, kGhostW, kGhostH, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd)
        return;
    bmp = ComposeGhost(icon, label, &dc);
    if (!dc)
        return;
    SIZE size{kGhostW, kGhostH};
    POINT src{0, 0}, dst{0, 0};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    HDC screen = GetDC(nullptr);
    UpdateLayeredWindow(hwnd, screen, &dst, &size, dc, &src, 0, &blend, ULW_ALPHA);
    ReleaseDC(nullptr, screen);
}

void DragGhost::Move(POINT screen, POINT grab)
{
    if (!hwnd)
        return;
    // The icon is painted 24 px in from the window edge and 6 px down; subtracting the grab puts
    // the picture under the same point of the icon the pointer picked up.
    const int x = screen.x - grab.x - (kGhostW - 48) / 2;
    const int y = screen.y - grab.y - 6;
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void DragGhost::Destroy()
{
    if (hwnd) {
        DestroyWindow(hwnd);
        hwnd = nullptr;
    }
    if (dc) {
        DeleteDC(dc);
        dc = nullptr;
    }
    if (bmp) {
        DeleteObject(bmp);
        bmp = nullptr;
    }
}

// ---- OLE drag: the shell's own feedback ------------------------------------------------
// 360 (and Explorer) give drag feedback through a real OLE drag loop: DoDragDrop with
// CF_HDROP in the data object, the shell drag-image manager (IDropTargetHelper) driving the
// drag picture, and DROPDESCRIPTION text in the data object ("移动到 xx" over a folder,
// "用 xx 打开" over a program). The grouped desktop view drags the same way.

CLIPFORMAT DropDescriptionFormat()
{
    static const CLIPFORMAT f = CLIPFORMAT(RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION));
    return f;
}

struct FenceDragData : winrt::implements<FenceDragData, IDataObject> {
    std::wstring path; // empty for shell-virtual items (This PC, Recycle Bin)
    struct Entry {
        FORMATETC fe{};
        HGLOBAL mem = nullptr;
        IStream* stream = nullptr;
    };
    std::vector<Entry> extra; // blobs the drag helpers put in (drag image bits, drop description)
    ~FenceDragData()
    {
        for (auto& e : extra) {
            if (e.mem)
                GlobalFree(e.mem);
            if (e.stream)
                e.stream->Release();
        }
    }

    static bool SameFormat(const FORMATETC& a, const FORMATETC& b)
    {
        return a.cfFormat == b.cfFormat && a.dwAspect == b.dwAspect && a.lindex == b.lindex;
    }
    static HGLOBAL CloneGlobal(HGLOBAL src)
    {
        const SIZE_T n = GlobalSize(src);
        if (!n)
            return nullptr;
        HGLOBAL dst = GlobalAlloc(GMEM_MOVEABLE, n);
        if (!dst)
            return nullptr;
        void* a = GlobalLock(src);
        void* b = GlobalLock(dst);
        if (a && b)
            memcpy(b, a, n);
        if (b)
            GlobalUnlock(dst);
        if (a)
            GlobalUnlock(src);
        return dst;
    }
    HGLOBAL MakeHdrop() const
    {
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + (path.size() + 2) * sizeof(wchar_t));
        if (!h)
            return nullptr;
        if (auto* df = static_cast<DROPFILES*>(GlobalLock(h))) {
            df->pFiles = sizeof(DROPFILES);
            df->fWide = TRUE;
            memcpy(reinterpret_cast<char*>(df) + sizeof(DROPFILES), path.c_str(), (path.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
        }
        return h;
    }
    struct FmtEnum : winrt::implements<FmtEnum, IEnumFORMATETC> {
        std::vector<FORMATETC> all;
        size_t at = 0;
        HRESULT STDMETHODCALLTYPE Next(ULONG c, FORMATETC* out, ULONG* got) override
        {
            ULONG n = 0;
            while (n < c && at < all.size())
                out[n++] = all[at++];
            if (got)
                *got = n;
            return n == c ? S_OK : S_FALSE;
        }
        HRESULT STDMETHODCALLTYPE Skip(ULONG c) override
        {
            at = std::min(all.size(), at + size_t(c));
            return at < all.size() ? S_OK : S_FALSE;
        }
        HRESULT STDMETHODCALLTYPE Reset() override
        {
            at = 0;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** p) override
        {
            auto c = winrt::make_self<FmtEnum>();
            c->all = all;
            c->at = at;
            *p = c.detach();
            return S_OK;
        }
    };
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* fe, STGMEDIUM* med) override
    {
        if (!fe || !med)
            return E_INVALIDARG;
        med->pUnkForRelease = nullptr;
        med->tymed = TYMED_NULL;
        med->hGlobal = nullptr;
        if (fe->cfFormat == CF_HDROP && fe->dwAspect == DVASPECT_CONTENT && !path.empty() && (fe->tymed & TYMED_HGLOBAL)) {
            med->tymed = TYMED_HGLOBAL;
            med->hGlobal = MakeHdrop();
            return med->hGlobal ? S_OK : E_OUTOFMEMORY;
        }
        for (const auto& e : extra)
            if (SameFormat(e.fe, *fe)) {
                if (e.mem && (fe->tymed & TYMED_HGLOBAL)) {
                    med->tymed = TYMED_HGLOBAL;
                    med->hGlobal = CloneGlobal(e.mem);
                    return med->hGlobal ? S_OK : E_OUTOFMEMORY;
                }
                if (e.stream && (fe->tymed & TYMED_ISTREAM)) {
                    e.stream->AddRef();
                    med->tymed = TYMED_ISTREAM;
                    med->pstm = e.stream;
                    return S_OK;
                }
            }
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* fe) override
    {
        if (!fe)
            return E_INVALIDARG;
        if (fe->cfFormat == CF_HDROP && fe->dwAspect == DVASPECT_CONTENT && !path.empty() && (fe->tymed & TYMED_HGLOBAL))
            return S_OK;
        for (const auto& e : extra)
            if (SameFormat(e.fe, *fe))
                return S_OK;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* in, FORMATETC* out) override
    {
        if (!out)
            return E_INVALIDARG;
        *out = *in;
        out->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* fe, STGMEDIUM* med, BOOL release) override
    {
        if (!fe || !med)
            return E_INVALIDARG;
        void* blob = nullptr;
        IStream* strm = nullptr;
        if (med->tymed == TYMED_HGLOBAL && med->hGlobal)
            blob = CloneGlobal(med->hGlobal);
        else if (med->tymed == TYMED_ISTREAM && med->pstm) {
            med->pstm->AddRef();
            strm = med->pstm;
        }
        if (release)
            ReleaseStgMedium(med);
        if (!blob && !strm)
            return S_OK; // a medium that is not carried: declined quietly
        for (auto& e : extra)
            if (SameFormat(e.fe, *fe)) {
                if (e.mem)
                    GlobalFree(e.mem);
                if (e.stream)
                    e.stream->Release();
                e.mem = static_cast<HGLOBAL>(blob);
                e.stream = strm;
                e.fe.tymed = blob ? TYMED_HGLOBAL : TYMED_ISTREAM;
                return S_OK;
            }
        Entry e;
        e.fe = *fe;
        e.fe.ptd = nullptr;
        e.fe.tymed = blob ? TYMED_HGLOBAL : TYMED_ISTREAM;
        e.mem = static_cast<HGLOBAL>(blob);
        e.stream = strm;
        extra.push_back(e);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override
    {
        if (dir != DATADIR_GET || !out)
            return E_NOTIMPL;
        auto e = winrt::make_self<FmtEnum>();
        if (!path.empty())
            e->all.push_back(FORMATETC{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL});
        e->all.push_back(FORMATETC{DropDescriptionFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL});
        for (const auto& x : extra)
            e->all.push_back(x.fe);
        *out = e.detach();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
};

void SetDragBoolFormat(IDataObject* data, const wchar_t* name, bool value)
{
    if (!data)
        return;
    const CLIPFORMAT cf = CLIPFORMAT(RegisterClipboardFormatW(name));
    FORMATETC fe{cf, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM med{};
    med.tymed = TYMED_HGLOBAL;
    med.hGlobal = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
    if (!med.hGlobal)
        return;
    if (auto* p = static_cast<DWORD*>(GlobalLock(med.hGlobal))) {
        *p = value ? 1u : 0u;
        GlobalUnlock(med.hGlobal);
    }
    data->SetData(&fe, &med, TRUE);
}

struct FenceDropSource : winrt::implements<FenceDropSource, IDropSource> {
    DWORD lastKeys = 0xFFFFFFFF;
    BOOL lastEsc = FALSE;
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override
    {
        if (escape != lastEsc || keys != lastKeys) {
            lastEsc = escape;
            lastKeys = keys;
            Log(L"fence drag qcd: esc=%d keys=0x%x", escape ? 1 : 0, unsigned(keys));
        }
        if (escape)
            return DRAGDROP_S_CANCEL;
        if (!(keys & (MK_LBUTTON | MK_RBUTTON)))
            return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

struct FenceDropSink {
    virtual ~FenceDropSink() = default;
    virtual HRESULT OnOleDragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) = 0;
    virtual HRESULT OnOleDragOver(DWORD keys, POINTL pt, DWORD* effect) = 0;
    virtual HRESULT OnOleDragLeave() = 0;
    virtual HRESULT OnOleDrop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) = 0;
};

struct FenceDropTarget : winrt::implements<FenceDropTarget, IDropTarget> {
    FenceDropSink* sink = nullptr;
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override
    {
        return sink->OnOleDragEnter(data, keys, pt, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* effect) override { return sink->OnOleDragOver(keys, pt, effect); }
    HRESULT STDMETHODCALLTYPE DragLeave() override { return sink->OnOleDragLeave(); }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override
    {
        return sink->OnOleDrop(data, keys, pt, effect);
    }
};

// A separate Windows Shell view. Filter at enumeration time so grouped objects
// never take a cell in this view. The Explorer list is left intact underneath.
struct GroupView : winrt::implements<GroupView, IShellBrowser, ICommDlgBrowser, winrt::non_agile>, FenceDropSink {
    HWND host = nullptr;
    winrt::com_ptr<IShellView> view;
    winrt::com_ptr<IShellFolder> folder;
    std::set<std::wstring, PathLess> grouped;
    std::map<std::wstring, POINT, PathLess> positions;
    std::set<std::wstring, PathLess> roots;
    bool initialLayout = false;
    void ReadLayout(IFolderView2* original)
    {
        winrt::com_ptr<IEnumIDList> items;
        if (FAILED(original->Items(SVGIO_ALLVIEW, IID_PPV_ARGS(items.put()))) || !items)
            return;
        PITEMID_CHILD child = nullptr;
        while (items->Next(1, &child, nullptr) == S_OK) {
            STRRET name{};
            wchar_t path[32768];
            POINT p{};
            if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &name)) && SUCCEEDED(StrRetToBufW(&name, child, path, ARRAYSIZE(path))) &&
                original->GetItemPosition(child, &p) == S_OK)
                positions.emplace(path, p);
            CoTaskMemFree(child);
            child = nullptr;
        }
        initialLayout = !positions.empty();
    }
    void PlaceItems()
    {
        initialLayout = false;
        auto grid = view.try_as<IFolderView2>();
        int count = 0;
        if (!grid || FAILED(grid->ItemCount(SVGIO_ALLVIEW, &count)))
            return;
        std::vector<PCUITEMID_CHILD> ids;
        std::vector<POINT> points;
        for (int i = 0; i < count; ++i) {
            PITEMID_CHILD child = nullptr;
            if (grid->Item(i, &child) != S_OK || !child)
                continue;
            STRRET name{};
            wchar_t path[32768];
            if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &name)) && SUCCEEDED(StrRetToBufW(&name, child, path, ARRAYSIZE(path)))) {
                const auto at = positions.find(path);
                if (at != positions.end() && !grouped.contains(path)) {
                    ids.push_back(child);
                    points.push_back(at->second);
                    continue;
                }
            }
            CoTaskMemFree(child);
        }
        if (!ids.empty())
            grid->SelectAndPositionItems(UINT(ids.size()), ids.data(), points.data(), SVSI_POSITIONITEM);
        for (auto child : ids)
            CoTaskMemFree(const_cast<PITEMID_CHILD>(child));
    }
    HRESULT STDMETHODCALLTYPE GetWindow(HWND* p) override
    {
        *p = host;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE InsertMenusSB(HMENU, LPOLEMENUGROUPWIDTHS) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetMenuSB(HMENU, HOLEMENU, HWND) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RemoveMenusSB(HMENU) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetStatusTextSB(LPCOLESTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE EnableModelessSB(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE TranslateAcceleratorSB(MSG*, WORD) override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE BrowseObject(PCUIDLIST_RELATIVE id, UINT flags) override
    {
        if (!id || (flags & SBSP_PARENT))
            return E_NOTIMPL;
        // `id` is relative to the desktop root this view was made on; SEE_MASK_IDLIST needs the
        // full pidl from the namespace root. Handing the relative one over is what made a
        // double-click do nothing on the layer.
        PIDLIST_ABSOLUTE root = nullptr;
        if (FAILED(SHGetSpecialFolderLocation(nullptr, CSIDL_DESKTOP, &root)) || !root)
            return E_FAIL;
        PIDLIST_ABSOLUTE full = ILCombine(root, reinterpret_cast<PCUITEMID_CHILD>(id));
        HRESULT hr = E_FAIL;
        if (full) {
            SHELLEXECUTEINFOW info{};
            info.cbSize = sizeof(info);
            info.fMask = SEE_MASK_IDLIST;
            info.lpIDList = full;
            info.nShow = SW_SHOWNORMAL;
            hr = ShellExecuteExW(&info) ? S_OK : E_FAIL;
            CoTaskMemFree(full);
        }
        CoTaskMemFree(root);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetViewStateStream(DWORD, IStream** p) override
    {
        *p = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetControlWindow(UINT, HWND* p) override
    {
        *p = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SendControlMsg(UINT, UINT, WPARAM, LPARAM, LRESULT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryActiveShellView(IShellView** p) override
    {
        view.copy_to(p);
        return *p ? S_OK : E_FAIL;
    }
    HRESULT STDMETHODCALLTYPE OnViewWindowActive(IShellView*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetToolbarItems(LPTBBUTTONSB, UINT, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OnDefaultCommand(IShellView*) override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE OnStateChange(IShellView*, ULONG) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE IncludeObject(IShellView*, PCUITEMID_CHILD child) override
    {
        STRRET name{};
        wchar_t path[32768];
        if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &name)) && SUCCEEDED(StrRetToBufW(&name, child, path, ARRAYSIZE(path)))) {
            if (grouped.contains(path))
                return S_FALSE;
            // Shell's Desktop namespace includes extra nodes such as Libraries.
            // Admit new files immediately, but mirror Explorer for virtual items.
            if (!positions.empty() && !positions.contains(path) && !roots.empty()) {
                const std::wstring full(path);
                if (!roots.contains(full.substr(0, full.find_last_of(L'\\'))))
                    return S_FALSE;
            }
        }
        return S_OK;
    }
    // Update the local view only. Refreshing the whole desktop for one drop
    // would discard manual positions and interrupt an ongoing drag.
    bool Update(std::set<std::wstring, PathLess> next)
    {
        if (next == grouped)
            return true;
        grouped.swap(next);
        auto local = view.try_as<IShellFolderView>();
        auto grid = view.try_as<IFolderView2>();
        winrt::com_ptr<IEnumIDList> entries;
        if (!local || !grid || folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, entries.put()) != S_OK)
            return SUCCEEDED(view->Refresh());
        bool failed = false;
        PITEMID_CHILD child = nullptr;
        while (entries->Next(1, &child, nullptr) == S_OK) {
            STRRET name{};
            wchar_t path[32768];
            if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &name)) && SUCCEEDED(StrRetToBufW(&name, child, path, ARRAYSIZE(path)))) {
                const bool hide = grouped.contains(path);
                if (hide != next.contains(path)) {
                    UINT index = 0;
                    POINT at{};
                    const bool shown = grid->GetItemPosition(child, &at) == S_OK;
                    if (hide && shown)
                        failed |= FAILED(local->RemoveObject(child, &index));
                    if (!hide && !shown)
                        failed |= FAILED(local->AddObject(child, &index));
                }
            }
            CoTaskMemFree(child);
            child = nullptr;
        }
        return !failed || SUCCEEDED(view->Refresh());
    }
    HWND frame = nullptr;
    // The icons are this view's own list, made in this process, so a drag on it can be run here:
    // the shell's own drag never starts in a copy of the desktop, which is what left icons glued down.
    winrt::com_ptr<IFolderView2> originalView;
    HWND icons = nullptr;
    // The icon's own top-left, so a grab keeps the offset it was picked up with instead of
    // snapping the icon's corner to the pointer.
    POINT grab{};
    POINT originDesk{}; // the dragged icon's slot in the desktop's coordinates
    bool down = false, dragging = false;
    bool startPosted = false;
    bool onItem = false; // the press began on an icon (checked by WM_APP + 2)
    bool pressOwned = false; // the press on an icon never reached the list (no native OLE drag)
    bool pressDbl = false;
    std::vector<RECT> itemBounds;
    void RefreshBounds()
    {
        itemBounds.clear();
        if (!icons)
            return;
        const int n = int(SendMessageW(icons, LVM_GETITEMCOUNT, 0, 0));
        for (int i = 0; i < n && i < 64; ++i) {
            RECT r{};
            r.left = LVIR_BOUNDS;
            if (SendMessageW(icons, LVM_GETITEMRECT, WPARAM(i), reinterpret_cast<LPARAM>(&r)))
                itemBounds.push_back(r);
        }
    }
    bool HitBounds(POINT p) const
    {
        for (const auto& r : itemBounds)
            if (p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom)
                return true;
        return false;
    }
    bool hiRes = false;  // timeBeginPeriod(1) is in force for the gesture
    DWORD viewFlags = 0; // the copy view's live folder flags (what the right-click menu shows)
    // The right-click View submenu is served by this copy view, so it already reflects and changes
    // the copy's own state. Mirror those flags onto the real desktop view so the two agree, and
    // let a drop follow them: snap only while "align to grid" is on and auto arrange is off.
    bool SnapActive() const
    {
        return haveLattice && (viewFlags & FWF_SNAPTOGRID) && !(viewFlags & FWF_AUTOARRANGE);
    }
    void PollFlags(bool forceLog = false)
    {
        auto grid = view.try_as<IFolderView2>();
        DWORD f = 0;
        if (!grid || FAILED(grid->GetCurrentFolderFlags(&f)))
            return;
        const DWORD mask = FWF_AUTOARRANGE | FWF_SNAPTOGRID | FWF_ALIGNLEFT;
        if (forceLog || (f & mask) != (viewFlags & mask)) {
            Log(L"fence view flags: 0x%08x autoarrange=%d snap=%d align=%d", unsigned(f), (f & FWF_AUTOARRANGE) ? 1 : 0,
                (f & FWF_SNAPTOGRID) ? 1 : 0, (f & FWF_ALIGNLEFT) ? 1 : 0);
        }
        const bool changed = (f & mask) != (viewFlags & mask);
        viewFlags = f;
        if (changed && originalView) {
            // The real desktop owns the layout, so its own switches are set here and Explorer does
            // the work: auto arrange deals the icons column by column, the grid and the alignment
            // come with it. Doing it the other way round is what scrambled the icons before.
            const DWORD mirror = FWF_SNAPTOGRID | FWF_ALIGNLEFT | FWF_AUTOARRANGE;
            originalView->SetCurrentFolderFlags(mirror, f & mirror);
            Log(L"fence arrange: autoarrange %s on the desktop", (f & FWF_AUTOARRANGE) ? L"on" : L"off");
        }
        // Icon size / view mode changes (View > Large / Medium / Small icons) change the cell icons
        // live in. The desktop does that itself and re-deals its own grid, so only the cell measured
        // here is remembered and the layer picks the new positions up on the next mirror pass.
        const POINT sp = Spacing();
        if (sp.x > 0 && sp.y > 0 && (sp.x != viewSpacing.x || sp.y != viewSpacing.y)) {
            if (viewSpacing.x > 0) {
                Log(L"fence respace: %dx%d -> %dx%d", int(viewSpacing.x), int(viewSpacing.y), int(sp.x), int(sp.y));
                cell = sp;
                auto g = view.try_as<IFolderView2>();
                FOLDERVIEWMODE md{};
                int ic = 0;
                if (originalView && g && SUCCEEDED(g->GetViewModeAndIconSize(&md, &ic)) && ic > 0)
                    originalView->SetViewModeAndIconSize(md, ic);
            }
            viewSpacing = sp;
        }
        // No periodic rewrite: this list re-deals its icons on the pad its own client area gives it,
        // a few pixels off the desktop's grid, so chasing that would rewrite every poll for nothing.
        // It is only brought back in step after a rebuild, when it otherwise starts from scratch.
    }
    bool arrangePaused = false; // held still while an icon is in the air
    long long arrangeSig = 0;   // last packed layout we synced, to keep the log quiet
    POINT viewSpacing{};
    POINT Spacing() const
    {
        if (!icons)
            return POINT{0, 0};
        const DWORD v = DWORD(SendMessageW(icons, LVM_GETITEMSPACING, FALSE, 0));
        return POINT{int(LOWORD(v)), int(HIWORD(v))};
    }
    // Re-cell every icon: keep each icon's column and row index, but scale them onto the new
    // cell (large / medium / small icons) instead of leaving them on the old crowded grid.
    void Reflow(POINT nc)
    {
        auto grid = view.try_as<IFolderView2>();
        if (!grid || !icons) {
            cell = nc;
            return;
        }
        FOLDERVIEWMODE mode{};
        int iconSize = 0;
        if (originalView && SUCCEEDED(grid->GetViewModeAndIconSize(&mode, &iconSize)) && iconSize > 0)
            originalView->SetViewModeAndIconSize(mode, iconSize);
        if (!haveLattice || cell.x <= 0 || cell.y <= 0) {
            cell = nc;
            return;
        }
        const int ox = int(lattice.x % cell.x), oy = int(lattice.y % cell.y);
        const int oldW = cell.x, oldH = cell.y;
        int n = 0;
        if (FAILED(grid->ItemCount(SVGIO_ALLVIEW, &n)))
            return;
        std::vector<PCUITEMID_CHILD> ids;
        std::vector<POINT> pts;
        std::vector<POINT> news;
        std::vector<std::wstring> paths;
        for (int i = 0; i < n; ++i) {
            PITEMID_CHILD child = nullptr;
            if (grid->Item(i, &child) != S_OK || !child)
                continue;
            POINT p{};
            if (FAILED(grid->GetItemPosition(child, &p))) {
                CoTaskMemFree(child);
                continue;
            }
            const int col = int(std::lround(double(p.x - ox) / oldW));
            const int row = int(std::lround(double(p.y - oy) / oldH));
            POINT np{ox + col * nc.x, oy + row * nc.y};
            if (np.x < ox)
                np.x = ox;
            if (np.y < oy)
                np.y = oy;
            while (std::find_if(news.begin(), news.end(), [&](const POINT& q) { return q.x == np.x && q.y == np.y; }) != news.end())
                np.y += nc.y;
            news.push_back(np);
            ids.push_back(child);
            pts.push_back(np);
            std::wstring path;
            if (folder) {
                STRRET nm{};
                wchar_t buf[32768];
                if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &nm)) && SUCCEEDED(StrRetToBufW(&nm, child, buf, ARRAYSIZE(buf))))
                    path = buf;
            }
            paths.push_back(path);
        }
        if (!ids.empty()) {
            grid->SelectAndPositionItems(UINT(ids.size()), ids.data(), pts.data(), SVSI_POSITIONITEM);
            if (originalView)
                originalView->SelectAndPositionItems(UINT(ids.size()), ids.data(), pts.data(), SVSI_POSITIONITEM);
            for (size_t k = 0; k < ids.size(); ++k)
                if (!paths[k].empty())
                    positions[paths[k]] = pts[k];
            lattice = POINT{ox, oy};
            cell = nc;
            haveLattice = true;
            RECT r{};
            r.left = LVIR_BOUNDS;
            POINT sp{};
            if (SendMessageW(icons, LVM_GETITEMRECT, 0, reinterpret_cast<LPARAM>(&r)) && SUCCEEDED(grid->GetItemPosition(ids[0], &sp)))
                shift = POINT{LONG(r.left - sp.x), LONG(r.top - sp.y)};
            Log(L"fence respace: layout cell %dx%d phase %d,%d shift %d,%d items %d", int(cell.x), int(cell.y), ox, oy,
                int(shift.x), int(shift.y), int(ids.size()));
        }
        for (auto c : ids)
            CoTaskMemFree(const_cast<PITEMID_CHILD>(c));
        RefreshBounds();
    }
    // The layer mirrors the real desktop instead of inventing its own layout: Explorer owns the grid,
    // the column-first deal, the sort order and the auto arrange, and every position it sets is
    // copied onto this layer's list. That is what makes the two look like one desktop.
    bool paintMuted = false;  // paint held off while the list is being rebuilt
    ULONGLONG muteUntil = 0;
    ULONGLONG lastMirrorLog = 0;
    POINT mirrorCorr{};       // this list's snap bias against the desktop's grid, learned at runtime
    void MirrorPositions()
    {
        auto grid = view.try_as<IFolderView2>();
        if (!grid || !originalView || dragging)
            return;
        int n = 0;
        if (FAILED(grid->ItemCount(SVGIO_ALLVIEW, &n)) || n <= 0)
            return;
        std::vector<PCUITEMID_CHILD> ids;
        std::vector<POINT> pts;
        wchar_t sample[256] = L"";
        int samples = 0;
        for (int i = 0; i < n; ++i) {
            PITEMID_CHILD child = nullptr;
            if (grid->Item(i, &child) != S_OK || !child)
                continue;
            POINT here{}, there{};
            // Both lists hold the same folder but pad their client area a few pixels differently, so
            // an icon on the right cell can still read a couple of pixels off. Anything within one
            // icon's worth of padding is the same slot; chasing it would rewrite the list forever.
            const int tol = 8;
            if (SUCCEEDED(grid->GetItemPosition(child, &here)) && SUCCEEDED(originalView->GetItemPosition(child, &there)) &&
                (std::abs(int(here.x) - int(there.x)) > tol || std::abs(int(here.y) - int(there.y)) > tol)) {
                if (samples < 2) {
                    wchar_t one[128];
                    swprintf_s(one, L" [%d %d,%d vs %d,%d]", i, int(here.x), int(here.y), int(there.x), int(there.y));
                    wcscat_s(sample, one);
                    ++samples;
                }
                ids.push_back(child);
                pts.push_back(there);
            } else {
                CoTaskMemFree(child);
            }
        }
        if (ids.empty())
            return;
        HRESULT hr = grid->SelectAndPositionItems(UINT(ids.size()), ids.data(), pts.data(), SVSI_POSITIONITEM);
        if (GetTickCount64() - lastMirrorLog > 4000) {
            lastMirrorLog = GetTickCount64();
            Log(L"fence mirror: %d icons pulled onto the desktop's own positions hr=0x%08x%s", int(ids.size()), unsigned(hr), sample);
        }
        for (auto c : ids)
            CoTaskMemFree(const_cast<PITEMID_CHILD>(c));
        if (paintMuted) { // positions are right now: let it draw, once
            paintMuted = false;
            InvalidateRect(icons, nullptr, TRUE);
        }
        RefreshBounds();
    }
    // Auto arrange: the shell sorts and packs this view's icons exactly the way the desktop does
    // (by name from the top-left cell). All that is left here is copying that result onto the
    // real desktop's list so the two views stay one desktop.
    void SyncArrange()
    {
        auto grid = view.try_as<IFolderView2>();
        if (!grid || !originalView)
            return;
        int n = 0;
        if (FAILED(grid->ItemCount(SVGIO_ALLVIEW, &n)) || n <= 0)
            return;
        std::vector<PCUITEMID_CHILD> ids;
        std::vector<POINT> pts;
        std::vector<std::wstring> paths;
        long long sig = n;
        for (int i = 0; i < n; ++i) {
            PITEMID_CHILD child = nullptr;
            if (grid->Item(i, &child) != S_OK || !child)
                continue;
            POINT cp{};
            if (FAILED(grid->GetItemPosition(child, &cp))) {
                CoTaskMemFree(child);
                continue;
            }
            POINT op = cp; // GetItemPosition already speaks the shell coordinates both views share
            sig = sig * 31 + SlotKey(op);
            ids.push_back(child);
            pts.push_back(op);
            std::wstring path;
            if (folder) {
                STRRET nm{};
                wchar_t buf[32768];
                if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &nm)) && SUCCEEDED(StrRetToBufW(&nm, child, buf, ARRAYSIZE(buf))))
                    path = buf;
            }
            paths.push_back(path);
        }
        if (ids.empty() || sig == arrangeSig) {
            for (auto c : ids)
                CoTaskMemFree(const_cast<PITEMID_CHILD>(c));
            return;
        }
        arrangeSig = sig;
        HRESULT r = originalView->SelectAndPositionItems(UINT(ids.size()), ids.data(), pts.data(), SVSI_POSITIONITEM);
        int moved = 0; // the real list may shove an icon off a cell it considers occupied
        for (size_t k = 0; k < ids.size(); ++k) {
            POINT back{};
            if (SUCCEEDED(originalView->GetItemPosition(ids[k], &back)) && (back.x != pts[k].x || back.y != pts[k].y))
                ++moved;
        }
        for (size_t k = 0; k < ids.size(); ++k)
            if (!paths[k].empty())
                positions[paths[k]] = pts[k];
        Log(L"fence arrange: %d items dealt on the desktop, %d shoved by the real list hr=0x%08x", int(ids.size()), moved, unsigned(r));
        for (auto c : ids)
            CoTaskMemFree(const_cast<PITEMID_CHILD>(c));
        RefreshBounds();
    }
    // Native "auto arrange": Explorer keeps the list sorted and deals the icons from the top-left
    // cell downwards, column by column. The copy's list is already in its sorted order, so the
    // slots are handed out here in that order. Cells occupied by grouped (hidden) icons are skipped
    // so nothing is dealt underneath a box, and only the primary screen is used like Explorer does.
    void PackArrange()
    {
        auto grid = view.try_as<IFolderView2>();
        if (!grid || !originalView || !haveLattice || cell.x <= 0 || cell.y <= 0)
            return;
        int n = 0;
        if (FAILED(grid->ItemCount(SVGIO_ALLVIEW, &n)) || n <= 0)
            return;
        std::set<long long> busy;
        int m = 0;
        if (SUCCEEDED(originalView->ItemCount(SVGIO_ALLVIEW, &m))) {
            for (int i = 0; i < m; ++i) {
                PITEMID_CHILD pidl = nullptr;
                if (originalView->Item(i, &pidl) != S_OK || !pidl)
                    continue;
                STRRET nm{};
                wchar_t path[32768];
                if (SUCCEEDED(folder->GetDisplayNameOf(pidl, SHGDN_FORPARSING, &nm)) && SUCCEEDED(StrRetToBufW(&nm, pidl, path, ARRAYSIZE(path))) &&
                    grouped.contains(path)) {
                    POINT p{};
                    if (SUCCEEDED(originalView->GetItemPosition(pidl, &p)))
                        busy.insert(SlotKey(p));
                }
                CoTaskMemFree(pidl);
            }
        }
        const int ox = int(lattice.x % cell.x), oy = int(lattice.y % cell.y);
        const int rows = std::max(1, (int(GetSystemMetrics(SM_CYSCREEN)) - oy) / int(cell.y));
        const int cols = std::max(1, (int(GetSystemMetrics(SM_CXSCREEN)) - ox) / int(cell.x));
        std::vector<PCUITEMID_CHILD> ids;
        std::vector<POINT> pts;
        int slot = 0;
        for (int i = 0; i < n; ++i) {
            PITEMID_CHILD child = nullptr;
            if (grid->Item(i, &child) != S_OK || !child)
                continue;
            POINT want{};
            for (;;) {
                if (slot >= rows * cols) { // more icons than cells: stack the rest on the last column
                    want = POINT{ox + (cols - 1) * cell.x, oy + (rows - 1) * cell.y};
                    break;
                }
                want = POINT{ox + (slot / rows) * cell.x, oy + (slot % rows) * cell.y};
                ++slot;
                if (!busy.contains(SlotKey(want)))
                    break;
            }
            POINT cur{};
            if (FAILED(grid->GetItemPosition(child, &cur)) || cur.x != want.x || cur.y != want.y) {
                ids.push_back(child);
                pts.push_back(want);
            } else {
                CoTaskMemFree(child);
            }
        }
        if (!ids.empty()) {
            HRESULT r = grid->SelectAndPositionItems(UINT(ids.size()), ids.data(), pts.data(), SVSI_POSITIONITEM);
            Log(L"fence pack: %d of %d icons dealt column-wise on the layer (%d busy cells) hr=0x%08x", int(ids.size()), n,
                int(busy.size()), unsigned(r));
            arrangeSig = 0; // the real list has to be brought in step with the new layout
        }
        for (auto c : ids)
            CoTaskMemFree(const_cast<PITEMID_CHILD>(c));
    }
    // The desktop list deals its icons downwards because it is left-aligned (LVS_ALIGNLEFT); a list
    // left on the default top alignment deals them sideways, which is what flattened this layer into
    // a single row whenever the shell rebuilt it. Keep the style, and put the layer back on the
    // desktop's own layout whenever it has fallen back into a row.
    ULONGLONG lastFix = 0;
    void WatchLayout()
    {
        if (!haveLattice || dragging || arrangePaused || downIndex >= 0)
            return;
        if (GetTickCount64() - lastFix < 900)
            return;
        auto grid = view.try_as<IFolderView2>();
        int n = 0;
        if (!grid || FAILED(grid->ItemCount(SVGIO_ALLVIEW, &n)) || n < 3)
            return;
        LONG y0 = 0;
        int seen = 0;
        bool oneRow = true;
        for (int i = 0; i < n && oneRow; ++i) {
            PITEMID_CHILD child = nullptr;
            if (grid->Item(i, &child) != S_OK || !child)
                continue;
            POINT p{};
            if (SUCCEEDED(grid->GetItemPosition(child, &p))) {
                if (seen++ == 0)
                    y0 = p.y;
                else if (p.y != y0)
                    oneRow = false;
            }
            CoTaskMemFree(child);
        }
        if (!oneRow)
            return;
        lastFix = GetTickCount64();
        Log(L"fence pack: layer fell back to a single row, dealing it again from the top-left");
        PackArrange();
        SyncArrange();
    }
    std::atomic<bool> polling{false};
    std::thread poller;
    ~GroupView()
    {
        polling = false;
        if (poller.joinable())
            poller.detach();
    }
    // The list hands mouse capture to its shell host during a press, so WM_MOUSEMOVE stops
    // reaching this subclass. A small poller reads the cursor directly at ~250 Hz and posts each
    // real change, which keeps the ghost under the pointer at native frame pace.
    void StartPoller(HWND h)
    {
        polling = false;
        if (poller.joinable())
            poller.join();
        polling = true;
        poller = std::thread([this, h] {
            timeBeginPeriod(1);
            POINT last{-99999, -99999};
            while (polling.load(std::memory_order_relaxed)) {
                POINT s{};
                if (GetCursorPos(&s) && (s.x != last.x || s.y != last.y)) {
                    last = s;
                    PostMessageW(h, WM_APP + 3, 0, MAKELPARAM(s.x, s.y));
                }
                Sleep(3);
            }
            timeEndPeriod(1);
        });
    }
    POINT downPt{};
    POINT lastPt{};
    POINT origin{};
    POINT originShell{}; // the same spot in the shell's own coordinates, for restoring/cancelling
    int downIndex = -1;
    UINT_PTR dragTick = 0;
    double dragCost = 0, dragMax = 0;
    int dragCount = 0;
    // Tracked to see how often the ghost actually moved: a 16 ms timer caps it near 60 Hz and
    // WM_TIMER is low priority, so the fix is to drive the ghost from mouse-move messages.
    int ghostMoves = 0;
    int mmSeen = 0, mmDrag = 0, tickMoves = 0;
    LARGE_INTEGER dragT0{};
    double dragMs = 0;
    bool haveT0 = false;
    // Grid measured from the icons Explorer laid out on its own: step plus one known point.
    POINT cell{}, lattice{};
    POINT shift{}; // view coordinates = desktop coordinates + shift
    bool haveLattice = false;
    std::set<long long> taken;
    DragGhost ghost;

// ---- OLE drag state and hover feedback ---------------------------------------------
    bool oleDrag = false;
    bool dropHandled = false;
    winrt::com_ptr<FenceDragData> dragData_;
    winrt::com_ptr<IDropTargetHelper> dropHelper_;
    winrt::com_ptr<IDropTarget> dropTarget_;
    struct VisItem {
        int index = -1;
        POINT pos{};
        int col = 0;
        int row = 0;
    };
    std::vector<VisItem> visOrder_;
    struct TargetInfo {
        int kind = 0; // 0 not a drop target, 1 folder, 2 program
        std::wstring path;
        std::wstring label;
    };
    std::map<int, TargetInfo> targetCache;
    int hoverItem = -1;
    int hoverKind = 0;
    int hoverInsert = -1;
    int hoverMarkItem = -1;
    bool hoverMarkAfter = false;
    std::wstring descKey;

    static std::wstring DesktopLabel()
    {
        static const std::wstring name = [] {
            wchar_t buf[MAX_PATH];
            if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, buf))) {
                SHFILEINFOW sfi{};
                if (SHGetFileInfoW(buf, 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) && sfi.szDisplayName[0])
                    return std::wstring(sfi.szDisplayName);
            }
            return std::wstring(L"桌面");
        }();
        return name;
    }

    static std::wstring LowerExtOf(const std::wstring& path)
    {
        const size_t dot = path.find_last_of(L'.');
        const size_t slash = path.find_last_of(L"\\/");
        if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
            return {};
        std::wstring e = path.substr(dot);
        for (auto& ch : e)
            if (ch >= L'A' && ch <= L'Z')
                ch = wchar_t(ch - L'A' + L'a');
        return e;
    }

    static bool ResolveShortcut(const std::wstring& lnk, std::wstring& resolved)
    {
        winrt::com_ptr<IShellLinkW> link;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.put()))))
            return false;
        auto file = link.try_as<IPersistFile>();
        if (!file || FAILED(file->Load(lnk.c_str(), STGM_READ)))
            return false;
        wchar_t buf[32768];
        if (FAILED(link->GetPath(buf, ARRAYSIZE(buf), nullptr, 0)) || !buf[0])
            return false;
        resolved = buf;
        return true;
    }

    // What a desktop icon accepts when another icon is dropped on it: a folder takes it in
    // ("移动到"), a program opens it ("用 xx 打开"). Anything else is not a target.
    static int ClassifyPath(const std::wstring& path, std::wstring& target)
    {
        target.clear();
        if (path.empty() || path[0] == L':')
            return 0;
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES)
            return 0;
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
            target = path;
            return 1;
        }
        const std::wstring ext = LowerExtOf(path);
        if (ext == L".lnk") {
            std::wstring resolved;
            if (!ResolveShortcut(path, resolved) || resolved.empty())
                return 0;
            const DWORD a2 = GetFileAttributesW(resolved.c_str());
            if (a2 == INVALID_FILE_ATTRIBUTES)
                return 0;
            target = resolved;
            return (a2 & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 2;
        }
        if (ext == L".exe" || ext == L".com" || ext == L".bat" || ext == L".cmd") {
            target = path;
            return 2;
        }
        return 0;
    }

    std::wstring PathOf(int index)
    {
        auto grid = view.try_as<IFolderView2>();
        PITEMID_CHILD child = nullptr;
        std::wstring path;
        if (grid && folder && grid->Item(index, &child) == S_OK && child) {
            wchar_t buf[32768];
            STRRET n{};
            if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &n)) && SUCCEEDED(StrRetToBufW(&n, child, buf, ARRAYSIZE(buf))))
                path = buf;
            CoTaskMemFree(child);
        }
        return path;
    }

    bool ItemNames(int index, std::wstring& path, std::wstring& label)
    {
        auto grid = view.try_as<IFolderView2>();
        PITEMID_CHILD child = nullptr;
        if (!grid || !folder || grid->Item(index, &child) != S_OK || !child)
            return false;
        wchar_t buf[32768];
        STRRET n{};
        const bool ok = SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &n)) && SUCCEEDED(StrRetToBufW(&n, child, buf, ARRAYSIZE(buf)));
        if (ok)
            path = buf;
        STRRET d{};
        if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_NORMAL, &d)) && SUCCEEDED(StrRetToBufW(&d, child, buf, ARRAYSIZE(buf))))
            label = buf;
        CoTaskMemFree(child);
        return ok;
    }

    const TargetInfo& TargetAt(int index)
    {
        auto it = targetCache.find(index);
        if (it != targetCache.end())
            return it->second;
        TargetInfo info;
        std::wstring path, label;
        if (ItemNames(index, path, label)) {
            info.label = label;
            info.kind = ClassifyPath(path, info.path);
        }
        return targetCache.emplace(index, std::move(info)).first->second;
    }

    void PushDropDescription(const DROPDESCRIPTION& dd)
    {
        if (!dragData_)
            return;
        FORMATETC fe{DropDescriptionFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM med{};
        med.tymed = TYMED_HGLOBAL;
        med.hGlobal = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPDESCRIPTION));
        if (!med.hGlobal)
            return;
        if (auto* p = static_cast<DROPDESCRIPTION*>(GlobalLock(med.hGlobal))) {
            *p = dd;
            GlobalUnlock(med.hGlobal);
        }
        const HRESULT hr = dragData_->SetData(&fe, &med, TRUE);
        // Keep the shell's text switch on with every new description: the drag image manager
        // reads these two formats alongside CFSTR_DROPDESCRIPTION, and its default is "no text".
        SetDragBoolFormat(dragData_.get(), L"IsShowingText", true);
        SetDragBoolFormat(dragData_.get(), L"DisableDragText", false);
        Log(L"fence drag: drop description type=%d msg=[%s] insert=[%s] hr=0x%08x", int(dd.type), dd.szMessage, dd.szInsert, unsigned(hr));
    }

    void SetItemSelected(int index, bool on)
    {
        if (!icons || index < 0)
            return;
        LVITEMW it{};
        it.stateMask = LVIS_SELECTED;
        it.state = on ? LVIS_SELECTED : 0;
        SendMessageW(icons, LVM_SETITEMSTATE, WPARAM(index), reinterpret_cast<LPARAM>(&it));
    }

    void SetInsertMark(int item, bool after)
    {
        if (!icons)
            return;
        LVINSERTMARK im{};
        im.cbSize = sizeof(im);
        im.iItem = item;
        im.dwFlags = (item >= 0 && after) ? LVIM_AFTER : 0;
        SendMessageW(icons, LVM_SETINSERTMARK, 0, reinterpret_cast<LPARAM>(&im));
    }

    void ClearHover()
    {
        if (hoverItem >= 0)
            SetItemSelected(hoverItem, false);
        hoverItem = -1;
        if (hoverMarkItem >= 0)
            SetInsertMark(-1, false);
        hoverMarkItem = -1;
        hoverMarkAfter = false;
        descKey.clear();
    }

    void BuildVisOrder()
    {
        visOrder_.clear();
        targetCache.clear();
        auto grid = view.try_as<IFolderView2>();
        if (!grid || !haveLattice || cell.x <= 0 || cell.y <= 0)
            return;
        int n = 0;
        if (FAILED(grid->ItemCount(SVGIO_ALLVIEW, &n)) || n <= 0)
            return;
        const int ox = int(lattice.x % cell.x), oy = int(lattice.y % cell.y);
        for (int i = 0; i < n; ++i) {
            if (i == downIndex)
                continue;
            PITEMID_CHILD child = nullptr;
            if (grid->Item(i, &child) != S_OK || !child)
                continue;
            POINT p{};
            const bool ok = SUCCEEDED(grid->GetItemPosition(child, &p));
            CoTaskMemFree(child);
            if (!ok)
                continue;
            VisItem v;
            v.index = i;
            v.pos = p;
            v.col = std::max(0, int(std::lround(double(p.x - ox) / cell.x)));
            v.row = std::max(0, int(std::lround(double(p.y - oy) / cell.y)));
            visOrder_.push_back(v);
        }
        std::sort(visOrder_.begin(), visOrder_.end(), [](const VisItem& a, const VisItem& b) {
            return a.col != b.col ? a.col < b.col : a.row < b.row;
        });
    }

    void UpdateHover(POINT screenPt, DWORD keys, DWORD* effect)
    {
        const bool ctrl = (keys & MK_CONTROL) != 0;
        POINT c = screenPt;
        ScreenToClient(icons, &c);
        const int idx = ItemAt(c);
        int kind = 0;
        int item = -1;
        int insert = -1;
        int markItem = -1;
        bool markAfter = false;
        std::wstring label;
        if (idx >= 0 && idx != downIndex) {
            const TargetInfo& t = TargetAt(idx);
            if (t.kind > 0) {
                kind = t.kind;
                item = idx;
                label = t.label;
            }
        } else if (idx < 0) {
            kind = 4; // empty desktop spot
            if (haveLattice && !visOrder_.empty() && cell.x > 0 && cell.y > 0) {
                POINT desk{c.x - shift.x, c.y - shift.y};
                const int ox = int(lattice.x % cell.x), oy = int(lattice.y % cell.y);
                const int pc = int(std::lround(double(desk.x - ox) / cell.x));
                const int pr = int(std::lround(double(desk.y - oy) / cell.y));
                for (size_t j = 0; j < visOrder_.size(); ++j) {
                    if (visOrder_[j].col != pc || visOrder_[j].row != pr)
                        continue;
                    const bool after = desk.y > visOrder_[j].pos.y + cell.y / 2;
                    kind = 3; // between icons: insert before or after this one
                    insert = int(j) + (after ? 1 : 0);
                    markItem = visOrder_[j].index;
                    markAfter = after;
                    break;
                }
            }
        }
        DROPDESCRIPTION dd{};
        dd.type = DROPIMAGE_INVALID;
        if (kind == 1) {
            dd.type = ctrl ? DROPIMAGE_COPY : DROPIMAGE_MOVE;
            wcsncpy_s(dd.szMessage, ctrl ? L"复制到 %1" : L"移动到 %1", _TRUNCATE);
            wcsncpy_s(dd.szInsert, label.c_str(), _TRUNCATE);
            *effect = ctrl ? DROPEFFECT_COPY : DROPEFFECT_MOVE;
        } else if (kind == 2) {
            dd.type = DROPIMAGE_LINK;
            wcsncpy_s(dd.szMessage, L"用 %1 打开", _TRUNCATE);
            wcsncpy_s(dd.szInsert, label.c_str(), _TRUNCATE);
            *effect = DROPEFFECT_LINK;
        } else if (kind == 3 || kind == 4) {
            dd.type = DROPIMAGE_MOVE;
            wcsncpy_s(dd.szMessage, L"移动到 %1", _TRUNCATE);
            wcsncpy_s(dd.szInsert, DesktopLabel().c_str(), _TRUNCATE);
            *effect = DROPEFFECT_MOVE;
        } else {
            *effect = DROPEFFECT_NONE;
        }
        if (kind != hoverKind || insert != hoverInsert) {
            hoverKind = kind;
            hoverInsert = insert;
            Log(L"fence hover: kind=%d item=%d insert=%d label=%s", kind, item, insert, label.c_str());
        }
        wchar_t key[600];
        swprintf_s(key, L"%d|%d|%d|%s|%s", int(dd.type), kind, insert, dd.szMessage, dd.szInsert);
        if (descKey != key) {
            descKey = key;
            PushDropDescription(dd);
        }
        if (hoverItem != item) {
            if (hoverItem >= 0)
                SetItemSelected(hoverItem, false);
            if (item >= 0)
                SetItemSelected(item, true);
            hoverItem = item;
        }
        if (hoverMarkItem != markItem || hoverMarkAfter != markAfter) {
            if (markItem >= 0)
                SetInsertMark(markItem, markAfter);
            else if (hoverMarkItem >= 0)
                SetInsertMark(-1, false);
            hoverMarkItem = markItem;
            hoverMarkAfter = markAfter;
        }
    }

    // The shell calls these straight from the drag loop, outside the window-proc guard: an
    // exception here must not be allowed to unwind through OLE.
    HRESULT OnOleDragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override
    {
        try {
            return OnOleDragEnterInner(data, keys, pt, effect);
        } catch (...) {
            if (effect)
                *effect = DROPEFFECT_NONE;
            Log(L"fence drag: drop target raised in DragEnter");
            return S_OK;
        }
    }
    HRESULT OnOleDragEnterInner(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect)
    {
        if (!effect)
            return E_INVALIDARG;
        if (!dragData_ || data != static_cast<IDataObject*>(dragData_.get())) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        POINT p{pt.x, pt.y};
        if (dropHelper_) {
            const HRESULT he = dropHelper_->DragEnter(icons, data, &p, *effect);
            if (FAILED(he))
                Log(L"fence drag: helper DragEnter 0x%08x", unsigned(he));
        }
        return OnOleDragOver(keys, pt, effect);
    }
    HRESULT OnOleDragOver(DWORD keys, POINTL pt, DWORD* effect) override
    {
        try {
            return OnOleDragOverInner(keys, pt, effect);
        } catch (...) {
            if (effect)
                *effect = DROPEFFECT_NONE;
            Log(L"fence drag: drop target raised in DragOver");
            return S_OK;
        }
    }
    HRESULT OnOleDragOverInner(DWORD keys, POINTL pt, DWORD* effect)
    {
        if (!effect)
            return E_INVALIDARG;
        UpdateHover(POINT{pt.x, pt.y}, keys, effect);
        if (dropHelper_) {
            POINT p{pt.x, pt.y};
            dropHelper_->DragOver(&p, *effect);
        }
        return S_OK;
    }
    HRESULT OnOleDragLeave() override
    {
        try {
            return OnOleDragLeaveInner();
        } catch (...) {
            return S_OK;
        }
    }
    HRESULT OnOleDragLeaveInner()
    {
        ClearHover();
        DROPDESCRIPTION dd{};
        dd.type = DROPIMAGE_INVALID;
        PushDropDescription(dd);
        if (dropHelper_)
            dropHelper_->DragLeave();
        return S_OK;
    }
    HRESULT OnOleDrop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override
    {
        try {
            return OnOleDropInner(data, keys, pt, effect);
        } catch (...) {
            if (effect)
                *effect = DROPEFFECT_NONE;
            Log(L"fence drag: drop target raised in Drop");
            return S_OK;
        }
    }
    HRESULT OnOleDropInner(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect)
    {
        if (!effect)
            return E_INVALIDARG;
        POINT p{pt.x, pt.y};
        if (dropHelper_)
            dropHelper_->Drop(data, &p, *effect);
        if (!dragData_ || data != static_cast<IDataObject*>(dragData_.get())) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        ExecuteDrop(p, keys, effect);
        ClearHover();
        return S_OK;
    }

    // What a drop on the view means, from the spot under the pointer.
    void ExecuteDrop(POINT screenPt, DWORD keys, DWORD* effect)
    {
        POINT c = screenPt;
        ScreenToClient(icons, &c);
        const bool ctrl = (keys & MK_CONTROL) != 0;
        const int idx = ItemAt(c);
        if (idx >= 0 && idx != downIndex) {
            const TargetInfo& t = TargetAt(idx);
            if (t.kind == 1) {
                const bool ok = MoveIntoFolder(t.path, ctrl);
                *effect = ok ? (ctrl ? DROPEFFECT_COPY : DROPEFFECT_MOVE) : DROPEFFECT_NONE;
                if (ok)
                    dropHandled = true;
                Log(L"fence drop: %s item %d into %s -> %d", ctrl ? L"copy" : L"move", downIndex, t.path.c_str(), ok ? 1 : 0);
                return;
            }
            if (t.kind == 2) {
                const bool ok = OpenWithApp(t.path);
                *effect = ok ? DROPEFFECT_LINK : DROPEFFECT_NONE;
                Log(L"fence drop: open item %d with %s -> %d", downIndex, t.path.c_str(), ok ? 1 : 0);
                return; // the file stays on the desktop: the caller puts its icon back
            }
            *effect = DROPEFFECT_NONE;
            return;
        }
        // An empty spot: between two icons it inserts, anywhere else the nearest cell takes it.
        if (haveLattice && !visOrder_.empty() && cell.x > 0 && cell.y > 0) {
            POINT desk{c.x - shift.x, c.y - shift.y};
            const int ox = int(lattice.x % cell.x), oy = int(lattice.y % cell.y);
            const int pc = int(std::lround(double(desk.x - ox) / cell.x));
            const int pr = int(std::lround(double(desk.y - oy) / cell.y));
            for (size_t j = 0; j < visOrder_.size(); ++j) {
                if (visOrder_[j].col != pc || visOrder_[j].row != pr)
                    continue;
                const int k = int(j) + (desk.y > visOrder_[j].pos.y + cell.y / 2 ? 1 : 0);
                if (InsertAt(k)) {
                    dropHandled = true;
                    *effect = DROPEFFECT_MOVE;
                } else {
                    *effect = DROPEFFECT_NONE;
                }
                return;
            }
        }
        // The pointer keeps the offset it picked the icon up with, the way the old drop did,
        // so letting go on the icon's own cell does not read as a push to the next one.
        POINT caught{c.x - grab.x, c.y - grab.y};
        POINT desk{caught.x - shift.x, caught.y - shift.y};
        if (SnapActive())
            desk = SnapToGrid(desk);
        if (PlaceDragged(desk)) {
            dropHandled = true;
            *effect = DROPEFFECT_MOVE;
        } else {
            *effect = DROPEFFECT_NONE;
        }
    }

    bool MoveIntoFolder(const std::wstring& dir, bool copy)
    {
        if (!dragData_ || dragData_->path.empty())
            return false;
        std::wstring from = dragData_->path;
        from.push_back(L'\0');
        from.push_back(L'\0');
        std::wstring to = dir;
        if (to.empty() || to.back() != L'\\')
            to.push_back(L'\\');
        to.push_back(L'\0');
        to.push_back(L'\0');
        SHFILEOPSTRUCTW op{};
        op.wFunc = copy ? FO_COPY : FO_MOVE;
        op.pFrom = from.c_str();
        op.pTo = to.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI;
        const int r = SHFileOperationW(&op);
        return r == 0 && !op.fAnyOperationsAborted;
    }

    bool OpenWithApp(const std::wstring& app)
    {
        if (!dragData_ || dragData_->path.empty() || app.empty())
            return false;
        const std::wstring arg = L"\"" + dragData_->path + L"\"";
        const auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, nullptr, app.c_str(), arg.c_str(), nullptr, SW_SHOWNORMAL));
        return r > 32;
    }

    bool PlaceDragged(POINT deskPos)
    {
        auto grid = view.try_as<IFolderView2>();
        if (!grid || downIndex < 0)
            return false;
        const std::wstring path = PathOf(downIndex);
        PITEMID_CHILD child = nullptr;
        if (grid->Item(downIndex, &child) != S_OK || !child)
            return false;
#pragma warning(push)
#pragma warning(disable : 4090)
        const ITEMIDLIST* ids[1] = {child};
#pragma warning(pop)
        POINT mine = deskPos;
        const HRESULT r1 = grid->SelectAndPositionItems(1, ids, &mine, SVSI_POSITIONITEM);
        POINT theirs = deskPos;
        const HRESULT r2 = originalView ? originalView->SelectAndPositionItems(1, ids, &theirs, SVSI_POSITIONITEM) : E_FAIL;
        if (!path.empty())
            positions[path] = deskPos;
        Log(L"fence drop: place item %d at %d,%d hr 0x%08x/0x%08x", downIndex, int(deskPos.x), int(deskPos.y), unsigned(r1), unsigned(r2));
        CoTaskMemFree(child);
        RefreshBounds();
        return SUCCEEDED(r1);
    }

    // Puts the dragged icon between two others: it takes the slot it was dropped onto and the
    // icons from there on move one cell along (column-major, like the desktop's own deal).
    bool InsertAt(int k)
    {
        auto grid = view.try_as<IFolderView2>();
        if (!grid || !originalView || !haveLattice || cell.x <= 0 || cell.y <= 0 || downIndex < 0)
            return false;
        const int m = int(visOrder_.size());
        if (k < 0 || k > m)
            k = m;
        const int ox = int(lattice.x % cell.x), oy = int(lattice.y % cell.y);
        if (m == 0)
            return PlaceDragged(POINT{ox, oy});
        std::vector<std::wstring> paths(m);
        std::set<std::wstring, PathLess> ours;
        for (int j = 0; j < m; ++j) {
            paths[j] = PathOf(visOrder_[j].index);
            ours.insert(paths[j]);
        }
        const std::wstring dragPath = PathOf(downIndex);
        ours.insert(dragPath);
        std::set<long long> busy;
        int total = 0;
        if (SUCCEEDED(originalView->ItemCount(SVGIO_ALLVIEW, &total))) {
            for (int i = 0; i < total; ++i) {
                PITEMID_CHILD pidl = nullptr;
                if (originalView->Item(i, &pidl) != S_OK || !pidl)
                    continue;
                wchar_t buf[32768];
                STRRET n{};
                std::wstring path;
                if (folder && SUCCEEDED(folder->GetDisplayNameOf(pidl, SHGDN_FORPARSING, &n)) && SUCCEEDED(StrRetToBufW(&n, pidl, buf, ARRAYSIZE(buf))))
                    path = buf;
                POINT p{};
                if (!path.empty() && !ours.contains(path) && SUCCEEDED(originalView->GetItemPosition(pidl, &p)))
                    busy.insert(SlotKey(p));
                CoTaskMemFree(pidl);
            }
        }
        for (int j = 0; j < k && j < m; ++j)
            busy.insert(SlotKey(visOrder_[j].pos));
        const int rows = std::max(1, (int(GetSystemMetrics(SM_CYSCREEN)) - oy) / int(cell.y));
        const int cols = std::max(1, (int(GetSystemMetrics(SM_CXSCREEN)) - ox) / int(cell.x));
        auto inv = [&](int slot) -> POINT { return POINT{ox + (slot / rows) * cell.x, oy + (slot % rows) * cell.y}; };
        auto nextFree = [&](POINT cur) -> POINT {
            const int c0 = std::clamp(int((cur.x - ox) / cell.x), 0, cols - 1);
            const int r0 = std::clamp(int((cur.y - oy) / cell.y), 0, rows - 1);
            for (int s = c0 * rows + r0 + 1; s < rows * cols; ++s) {
                const POINT p = inv(s);
                if (!busy.contains(SlotKey(p))) {
                    busy.insert(SlotKey(p));
                    return p;
                }
            }
            return cur;
        };
        std::vector<POINT> newPos(m + 1);
        for (int j = 0; j < k; ++j)
            newPos[j] = visOrder_[j].pos;
        if (k == m) {
            newPos[m] = nextFree(visOrder_[m - 1].pos);
        } else {
            for (int j = m - 1; j >= k; --j)
                newPos[j + 1] = nextFree(visOrder_[j].pos);
            newPos[k] = visOrder_[k].pos;
        }
        std::vector<PCUITEMID_CHILD> ids;
        std::vector<POINT> pts;
        std::vector<std::wstring> got;
        for (int j = 0; j <= m; ++j) {
            const int index = j < k ? visOrder_[j].index : (j == k ? downIndex : visOrder_[j - 1].index);
            PITEMID_CHILD child = nullptr;
            if (grid->Item(index, &child) != S_OK || !child)
                continue;
            ids.push_back(child);
            pts.push_back(newPos[j]);
            got.push_back(j < k ? paths[j] : (j == k ? dragPath : paths[j - 1]));
        }
        if (ids.empty())
            return false;
        const HRESULT r1 = grid->SelectAndPositionItems(UINT(ids.size()), ids.data(), pts.data(), SVSI_POSITIONITEM);
        const HRESULT r2 = originalView->SelectAndPositionItems(UINT(ids.size()), ids.data(), pts.data(), SVSI_POSITIONITEM);
        for (size_t j = 0; j < ids.size(); ++j)
            if (!got[j].empty())
                positions[got[j]] = pts[j];
        Log(L"fence insert: item %d -> slot %d of %d (hr 0x%08x/0x%08x, %d icons dealt)", downIndex, k, m + 1, unsigned(r1), unsigned(r2),
            int(ids.size()));
        for (auto c : ids)
            CoTaskMemFree(const_cast<PITEMID_CHILD>(c));
        RefreshBounds();
        return SUCCEEDED(r1);
    }

    void LiftIcon(int index, std::wstring& path, std::wstring& label, HICON& icon)
    {
        POINT at{};
        RECT r{};
        r.left = LVIR_BOUNDS;
        if (icons && SendMessageW(icons, LVM_GETITEMRECT, WPARAM(index), reinterpret_cast<LPARAM>(&r)))
            at = POINT{r.left, r.top};
        origin = at;
        grab = POINT{downPt.x - at.x, downPt.y - at.y};
        originShell = POINT{at.x - shift.x, at.y - shift.y};

        auto grid = view.try_as<IFolderView2>();
        PITEMID_CHILD child = nullptr;
        icon = nullptr;
        if (grid && grid->Item(index, &child) == S_OK && child) {
            POINT shellAt{};
            if (SUCCEEDED(grid->GetItemPosition(child, &shellAt)))
                originShell = shellAt;
            wchar_t buf[32768];
            STRRET n{};
            if (folder && SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &n)) && SUCCEEDED(StrRetToBufW(&n, child, buf, ARRAYSIZE(buf))))
                path = buf;
            STRRET d{};
            if (folder && SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_NORMAL, &d)) && SUCCEEDED(StrRetToBufW(&d, child, buf, ARRAYSIZE(buf))))
                label = buf;
            SHFILEINFOW pinfo{};
            if (SUCCEEDED(SHGetFileInfoW(reinterpret_cast<LPCWSTR>(child), 0, &pinfo, sizeof(pinfo), SHGFI_PIDL | SHGFI_ICON | SHGFI_LARGEICON)))
                icon = pinfo.hIcon;
            CoTaskMemFree(child);
        }
        originDesk = originShell;
        SHFILEINFOW info{};
        if (!icon && !path.empty() && SHGetFileInfoW(path.c_str(), 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON))
            icon = info.hIcon;
        if (!icon)
            Log(L"fence lift: item %d has no icon (label=%s)", index, label.c_str());
    }

    void DropGhost(int index, POINT at, bool commit)
    {
        if (!commit) {
            PlaceAt(index, originShell, false);
            ghost.Destroy();
            return;
        }
        POINT target{at.x - grab.x, at.y - grab.y};
        Log(L"fence drop: cursor %d,%d grab %d,%d target %d,%d", int(at.x), int(at.y), int(grab.x), int(grab.y), int(target.x), int(target.y));
        // Put the icon down in this view first (one shell call, a few ms), take the ghost away at
        // once, then let the desktop's own list and the slot tally catch up from a posted message.
        FastDrop(index, target);
        ghost.Destroy();
    }

    // The visible half of a drop: snap, move the icon in this view, and queue the desktop sync.
    void FastDrop(int index, POINT at)
    {
        auto grid = view.try_as<IFolderView2>();
        if (!grid || index < 0)
            return;
        PITEMID_CHILD child = nullptr;
        if (grid->Item(index, &child) != S_OK || !child)
            return;
#pragma warning(push)
#pragma warning(disable : 4090) // the shell declares these pointers without __unaligned
        const ITEMIDLIST* ids[1] = {child};
#pragma warning(pop)
        POINT desk{at.x - shift.x, at.y - shift.y};
        if (SnapActive())
            desk = SnapToGrid(desk);
        // Both views speak the same shell coordinates: hand them the same snapped point. (The
        // extra shift was only ever the difference between how each view paints that point, and
        // feeding it back into SelectAndPositionItems moved the icon 21 px off the column.)
        POINT here = desk;
        LARGE_INTEGER t0{}, t1{}, freq{};
        QueryPerformanceCounter(&t0);
        HRESULT r1 = grid->SelectAndPositionItems(1, ids, &here, SVSI_POSITIONITEM);
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&freq);
        const double ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart);
        dragCost += ms, dragMax = (ms > dragMax ? ms : dragMax), ++dragCount;
        Log(L"fence drop copy: item %d settled %d,%d hr=0x%08x %.1fms", index, int(here.x), int(here.y), unsigned(r1), ms);
        CoTaskMemFree(child);
        PostMessageW(icons, WM_APP + 4, WPARAM(index), MAKELPARAM(desk.x, desk.y));
    }

    // One way out of a drag. Everything that can end a drag goes through here, so a ghost can
    // never outlive the gesture and an icon can never be left parked off screen.
    void FinishDrag(POINT at, bool commit)
    {
        polling = false;
        KillTimer(icons, 8);
        if (hiRes) {
            timeEndPeriod(1);
            hiRes = false;
        }
        down = false;
        if (!dragging) {
            // Auto arrange stays off: the press turned it off to keep the layout still, and the
            // user placing an icon by hand is what "arranged manually" means. Turning it back on
            // here re-dealt every icon into its sorted cell on the next refresh.
            arrangePaused = false;
            ghost.Destroy();
            downIndex = -1;
            return;
        }
        dragging = false;
        if (haveT0) {
            LARGE_INTEGER now{}, freq{};
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&freq);
            dragMs = double(now.QuadPart - dragT0.QuadPart) * 1000.0 / double(freq.QuadPart);
            Log(L"fence ghost: %d moves in %.0f ms (%.0f Hz) move avg %.2f max %.2f lift %.1f maxgap %.0f mmseen %d mmdrag %d tick %d",
                ghostMoves, dragMs, dragMs > 0 ? ghostMoves * 1000.0 / dragMs : 0.0, ghostMoves ? moveCost / ghostMoves : 0.0, moveMax, liftMs, maxGap, mmSeen, mmDrag, tickMoves);
            haveT0 = false;
        }
        DropGhost(downIndex, at, commit);
        downIndex = -1;
        arrangePaused = false; // auto arrange stays off after a hand-placed drop
        RefreshBounds();
    }

    void MoveGhost(POINT s, POINT c)
    {
        LARGE_INTEGER a{}, b{};
        QueryPerformanceCounter(&a);
        ghost.Move(s, grab);
        QueryPerformanceCounter(&b);
        const double ms = double(b.QuadPart - a.QuadPart) * 1000.0 / qpf();
        moveCost += ms, moveMax = (ms > moveMax ? ms : moveMax);
        lastPt = c;
        ++ghostMoves;
    }

    static double qpf()
    {
        static double f = [] { LARGE_INTEGER q{}; QueryPerformanceFrequency(&q); return double(q.QuadPart); }();
        return f;
    }
    double moveCost = 0, moveMax = 0, liftMs = 0;

    void BeginDrag(HWND h, POINT c)
    {
        downIndex = ItemAt(downPt);
        if (downIndex < 0) {
            down = false;
            KillTimer(h, 8);
            return;
        }
        dragging = true;
        lastPt = c;
        QueryPerformanceCounter(&dragT0);
        haveT0 = true;
        KillTimer(h, 8);
        std::wstring path, label;
        HICON icon = nullptr;
        LiftIcon(downIndex, path, label, icon);
        if (viewFlags & FWF_AUTOARRANGE) {
            if (auto g = view.try_as<IFolderView2>())
                g->SetCurrentFolderFlags(FWF_AUTOARRANGE, 0);
            arrangePaused = true;
        }
        BuildVisOrder();
        dropHandled = false;
        dragData_ = winrt::make_self<FenceDragData>();
        dragData_->path = path;
        {
            DROPDESCRIPTION dd{};
            dd.type = DROPIMAGE_INVALID;
            PushDropDescription(dd);
        }
        if (icon) {
            HDC dc = nullptr;
            HBITMAP dib = ComposeGhost(icon, label.c_str(), &dc);
            if (dib && dc) {
                // IDragSourceHelper wants a plain 32bpp bitmap: a DIB section is turned away with
                // E_OUTOFMEMORY, so the same pixels are copied into a CreateBitmap one.
                HBITMAP dragBmp = nullptr;
                DIBSECTION ds{};
                if (GetObjectW(dib, sizeof(ds), &ds) && ds.dsBm.bmBits) {
                    HDC screen = GetDC(nullptr);
                    dragBmp = CreateBitmap(kGhostW, kGhostH, 1, 32, nullptr);
                    if (dragBmp && screen) {
                        BITMAPINFO bi{};
                        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                        bi.bmiHeader.biWidth = kGhostW;
                        bi.bmiHeader.biHeight = -kGhostH;
                        bi.bmiHeader.biPlanes = 1;
                        bi.bmiHeader.biBitCount = 32;
                        bi.bmiHeader.biCompression = BI_RGB;
                        SetDIBits(screen, dragBmp, 0, UINT(kGhostH), ds.dsBm.bmBits, &bi, DIB_RGB_COLORS);
                    }
                    if (screen)
                        ReleaseDC(nullptr, screen);
                }
                if (dragBmp) {
                    SHDRAGIMAGE sdi{};
                    sdi.sizeDragImage.cx = kGhostW;
                    sdi.sizeDragImage.cy = kGhostH;
                    sdi.ptOffset.x = grab.x + (kGhostW - 48) / 2;
                    sdi.ptOffset.y = grab.y + 6;
                    sdi.hbmpDragImage = dragBmp;
                    sdi.crColorKey = CLR_NONE;
                    winrt::com_ptr<IDragSourceHelper> sourceHelper;
                    const HRESULT ceSource = CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(sourceHelper.put()));
                    if (SUCCEEDED(ceSource)) {
                        winrt::com_ptr<IDragSourceHelper2> withText;
                        const HRESULT qi2 = sourceHelper->QueryInterface(IID_PPV_ARGS(withText.put()));
                        const HRESULT fl = SUCCEEDED(qi2) ? withText->SetFlags(DSH_ALLOWDROPDESCRIPTIONTEXT) : qi2;
                        const HRESULT init = sourceHelper->InitializeFromBitmap(&sdi, dragData_.get());
                        if (FAILED(init) || FAILED(fl))
                            Log(L"fence drag: source helper 0x%08x qi2 0x%08x flags 0x%08x bitmap 0x%08x", unsigned(ceSource), unsigned(qi2),
                                unsigned(fl), unsigned(init));
                        if (FAILED(init)) {
                            DeleteObject(dragBmp);
                        } else {
                            // The shell only draws the DROPDESCRIPTION text over a custom drag
                            // image once the source says it is showing text (what the .NET
                            // drag-drop helper does as well).
                            SetDragBoolFormat(dragData_.get(), L"IsShowingText", true);
                            SetDragBoolFormat(dragData_.get(), L"UsingDefaultDragImage", false);
                        }
                    } else {
                        Log(L"fence drag: source helper 0x%08x", unsigned(ceSource));
                        DeleteObject(dragBmp);
                    }
                }
            }
            if (dc)
                DeleteDC(dc);
            DestroyIcon(icon);
        }
        PlaceAt(downIndex, POINT{-400, -400}, false); // the drag image stands in for it while it travels
        dropHelper_ = nullptr;
        const HRESULT ceDrop = CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dropHelper_.put()));
        if (FAILED(ceDrop))
            Log(L"fence drag: target helper 0x%08x", unsigned(ceDrop));
        auto sink = winrt::make_self<FenceDropTarget>();
        sink->sink = this;
        dropTarget_ = nullptr;
        dropTarget_.attach(sink.detach());
        const HRESULT reg = RegisterDragDrop(icons, dropTarget_.get());
        if (FAILED(reg))
            Log(L"fence drag: RegisterDragDrop 0x%08x", unsigned(reg));
        oleDrag = true;
        auto source = winrt::make_self<FenceDropSource>();
        DWORD out = 0;
        const HRESULT hr = DoDragDrop(dragData_.get(), source.get(), DROPEFFECT_MOVE | DROPEFFECT_LINK | DROPEFFECT_COPY, &out);
        oleDrag = false;
        if (SUCCEEDED(reg))
            RevokeDragDrop(icons);
        Log(L"fence drag: OLE drop effect 0x%08x handled=%d hr=0x%08x", unsigned(out), dropHandled ? 1 : 0, unsigned(hr));
        ClearHover();
        if (!dropHandled)
            PlaceAt(downIndex, originShell, false);
        dropHelper_ = nullptr;
        dropTarget_ = nullptr;
        dragData_ = nullptr;
        visOrder_.clear();
        targetCache.clear();
        down = false;
        dragging = false;
        onItem = false;
        pressOwned = false;
        startPosted = false;
        downIndex = -1;
        arrangePaused = false;
        if (hiRes) {
            timeEndPeriod(1);
            hiRes = false;
        }
        RefreshBounds();
    }
    double maxGap = 0;
    LARGE_INTEGER lastMsgT{};

    // Safety net for the gesture: the ghost is moved straight from mouse-move messages, but the
    // release is read from the button state here, so a swallowed mouse-up can no longer leave an
    // icon glued to the pointer.
    void TickDrag(HWND h)
    {
        if (oleDrag)
            return;
        if (!down) {
            FinishDrag(lastPt, false);
            return;
        }
        if (!onItem)
            return;
        // GetAsyncKeyState, not GetKeyState: this thread does not pump the mouse queue often
        // enough for the synchronous state to be trustworthy, and a stale "up" ends a drag early.
        const bool held = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        POINT s{};
        GetCursorPos(&s);
        POINT c = s;
        ScreenToClient(h, &c);
        if (!dragging) {
            if (!held || std::abs(c.x - downPt.x) + std::abs(c.y - downPt.y) <= 4) {
                if (!held)
                    FinishDrag(c, false);
                return;
            }
            BeginDrag(h, c);
            if (!dragging)
                return;
        }
        if (ghost.hwnd && (c.x != lastPt.x || c.y != lastPt.y)) {
            ++tickMoves;
            MoveGhost(s, c);
        }
        if (!held) {
            ghost.Move(s, grab);
            FinishDrag(c, true);
        }
    }

    int ItemAt(POINT client) const
    {
        if (!icons)
            return -1;
        LVHITTESTINFO hit{};
        hit.pt = client;
        return int(SendMessageW(icons, LVM_HITTEST, 0, reinterpret_cast<LPARAM>(&hit)));
    }

    // Puts the icon where the pointer is. While dragging, only this view is touched — asking the
    // desktop's own list and the name lookup on every mouse move is what made the drag crawl.
    void PlaceAt(int index, POINT client, bool final)
    {
        auto grid = view.try_as<IFolderView2>();
        if (!grid || index < 0)
            return;
        PITEMID_CHILD child = nullptr;
        if (grid->Item(index, &child) != S_OK || !child)
            return;
        POINT at = client;
#pragma warning(push)
#pragma warning(disable : 4090) // the shell declares these pointers without __unaligned
        const ITEMIDLIST* ids[1] = {child};
#pragma warning(pop)
        LARGE_INTEGER t0{}, t1{}, freq{};
        QueryPerformanceCounter(&t0);
        HRESULT r1 = S_OK;
        HRESULT r2 = S_OK;
        // Snapping and the free-slot check both live in the desktop's coordinates; the same spot is
        // then handed to this view shifted back, so the two never disagree by half a cell.
        POINT settled = at;
        if (final) {
            POINT desk{at.x - shift.x, at.y - shift.y};
            if (SnapActive())
                desk = SnapToGrid(desk);
            settled = desk;
            if (originalView && folder) {
                POINT asked = desk;
                r2 = originalView->SelectAndPositionItems(1, ids, &asked, SVSI_POSITIONITEM);
                STRRET name{};
                wchar_t path[32768];
                if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &name)) && SUCCEEDED(StrRetToBufW(&name, child, path, ARRAYSIZE(path))))
                    positions[std::wstring(path)] = desk;
            }
        }
        POINT here = settled;
        r1 = grid->SelectAndPositionItems(1, ids, &here, SVSI_POSITIONITEM);
        QueryPerformanceCounter(&t1);
        QueryPerformanceFrequency(&freq);
        const double ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart);
        dragCost += ms, dragMax = (ms > dragMax ? ms : dragMax), ++dragCount;
        if (final)
            Log(L"fence drag: item %d -> asked %d,%d settled %d,%d copy=0x%08x original=0x%08x calls=%d avg=%.1fms max=%.1fms",
                index, int(at.x), int(at.y), int(settled.x), int(settled.y), unsigned(r1), unsigned(r2), dragCount, dragCost / (dragCount ? dragCount : 1), dragMax);
        if (final) {
            POINT mine{}, theirs{};
            grid->GetItemPosition(child, &mine);
            if (originalView)
                originalView->GetItemPosition(child, &theirs);
            Log(L"fence match: item %d this %d,%d desktop %d,%d", index, int(mine.x), int(mine.y), int(theirs.x), int(theirs.y));
        }
        CoTaskMemFree(child);
    }

    // Nearest slot on the lattice Explorer is using, measured at startup from its own icons. Slots
    // the desktop already fills are skipped: this view only draws the ungrouped handful, and a drop
    // onto a slot held by one of the icons it never draws makes Explorer relocate the icon later.
    POINT SnapToGrid(POINT p)
    {
        if (!haveLattice || cell.x <= 0 || cell.y <= 0)
            return p;
        POINT q = p;
        const int ox = int(lattice.x % cell.x), oy = int(lattice.y % cell.y);
        q.x = ox + int(std::lround(double(p.x - ox) / double(cell.x))) * cell.x;
        q.y = oy + int(std::lround(double(p.y - oy) / double(cell.y))) * cell.y;
        // A drag that has not crossed half a cell would fall back into the slot it started from
        // and read as "the icon cannot be moved". A deliberate push (over 18 px) still takes the
        // neighbouring slot in the direction it was pushed, so every real drag visibly moves it.
        if (q.x == originDesk.x && q.y == originDesk.y) {
            const int dx = p.x - originDesk.x, dy = p.y - originDesk.y;
            if (std::abs(dx) > 18 || std::abs(dy) > 18) {
                RECT client{};
                GetClientRect(icons, &client);
                if (std::abs(dx) >= std::abs(dy)) {
                    const int nx = q.x + (dx > 0 ? cell.x : -cell.x);
                    if (nx >= 0 && nx + cell.x <= client.right)
                        q.x = nx;
                } else {
                    const int ny = q.y + (dy > 0 ? cell.y : -cell.y);
                    if (ny >= 0 && ny + cell.y <= client.bottom)
                        q.y = ny;
                }
            }
        }
        return q;
    }

    long long SlotKey(POINT p) const
    {
        return (long long(p.x) << 32) ^ (long long(p.y) & 0xffffffffLL);
    }

    void ReadTaken()
    {
        taken.clear();
        if (!originalView)
            return;
        int n = 0;
        if (FAILED(originalView->ItemCount(SVGIO_ALLVIEW, &n)) || n <= 0)
            return;
        for (int i = 0; i < n; ++i) {
            PITEMID_CHILD pidl = nullptr;
            if (FAILED(originalView->Item(i, &pidl)) || !pidl)
                continue;
            POINT p{};
            if (SUCCEEDED(originalView->GetItemPosition(pidl, &p)))
                taken.insert(SlotKey(p));
            CoTaskMemFree(pidl);
        }
        Log(L"fence taken: %d of %d desktop slots in use", int(taken.size()), n);
    }

    LRESULT OnIcons(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        try {
            return OnIconsInner(h, msg, wp, lp);
        } catch (...) {
            Log(L"fence mouse: callback raised");
            down = false, dragging = false;
            return 0;
        }
    }

    LRESULT OnIconsInner(HWND h, UINT msg, WPARAM wp, LPARAM lp)
    {
        // The shell empties and refills this list on every refresh, and for a few frames the items
        // sit at their default spots before the mirror puts them where the desktop has them. Painting
        // is muted for that window so the wrong layout is never on screen.
        if (msg == WM_PAINT || msg == WM_ERASEBKGND) {
            if (paintMuted && GetTickCount64() < muteUntil) {
                ValidateRect(h, nullptr);
                return 0;
            }
            paintMuted = false;
        }
        if (msg == LVM_DELETEALLITEMS || msg == LVM_DELETEITEM || msg == LVM_INSERTITEM) {
            paintMuted = true;
            muteUntil = GetTickCount64() + 250; // a blank moment is shorter than a wrong one
            PostMessageW(h, WM_APP + 5, 0, 0);
        }
        switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            // A press that lands on an icon is kept from the list entirely: once the list sees a
            // button-down it runs its own OLE drag inside the message, which raises the red
            // no-drop cursor over our ghost. Clicks are replayed to the list on release instead.
            // Presses on empty desktop still go to the list for marquee selection.
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (ghost.hwnd) {
                ghost.Destroy();
                if (downIndex >= 0)
                    PlaceAt(downIndex, originShell, false);
            }
            down = true, dragging = false, startPosted = false, onItem = false, pressOwned = false;
            pressDbl = (msg == WM_LBUTTONDBLCLK);
            downPt = p;
            downIndex = -1;
            dragCost = 0, dragMax = 0, dragCount = 0;
            if (!hiRes) {
                timeBeginPeriod(1);
                hiRes = true;
            }
            SetTimer(h, 8, 4, nullptr); // 4 ms beats: the timer is the pacing for the ghost
            RefreshBounds();             // the shell may have re-flowed the view since the last drop
            if (HitBounds(p)) {
                onItem = true, pressOwned = true;
                return 0;
            }
            PostMessageW(h, WM_APP + 2, 0, 0);
            break;
        }
        case WM_APP + 2: {
            // Safe context for the hit test: the press message has returned.
            if (!down)
                return 0;
            onItem = ItemAt(downPt) >= 0;
            if (!onItem) {
                down = false; // empty desktop: leave the marquee and clicks to the list
                KillTimer(h, 8);
                if (hiRes) {
                    timeEndPeriod(1);
                    hiRes = false;
                }
            }
            return 0;
        }
        case WM_APP + 5: {
            MirrorPositions();
            return 0;
        }
        case WM_TIMER: {
            if (wp == 8) {
                TickDrag(h);
                return 0;
            }
            if (wp == 7) {
                KillTimer(h, 7);
                LogIcons();
                PostMessageW(h, WM_APP + 5, 0, 0);
                return 0;
            }
            if (wp == 9) {
                PollFlags();
                // Only after a rebuild: the layout work re-enters the list and is not worth doing
                // while nothing has changed.
                if (paintMuted)
                    PostMessageW(h, WM_APP + 5, 0, 0);
                return 0;
            }
            break;
        }
        case WM_MOUSEMOVE: {
            // While the pointer is down on an icon, every move is ours: the list never sees it,
            // so it can never start its own OLE drag loop (which swallowed mouse moves and left
            // the ghost stepping on the timer at 20 Hz). The ghost moves straight from here.
            if (oleDrag)
                return 0;
            if (down) {
                if (!onItem)
                    return 0; // wait for the posted hit test: a move handed to the list here starts its own OLE drag (the red no-drop cursor)
                POINT c{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ++mmSeen;
                if (dragging && ghost.hwnd) {
                    if (c.x != lastPt.x || c.y != lastPt.y) {
                        POINT s = c;
                        ClientToScreen(h, &s);
                        ++mmDrag;
                        MoveGhost(s, c);
                    }
                    return 0;
                }
                if (!dragging && !startPosted && std::abs(c.x - downPt.x) + std::abs(c.y - downPt.y) > 4) {
                    startPosted = true;
                    PostMessageW(h, WM_APP + 1, 0, 0);
                }
                return 0;
            }
            break;
        }
        case WM_APP + 1: {
            startPosted = false;
            if (down && onItem && !dragging) {
                POINT s{};
                GetCursorPos(&s);
                POINT c = s;
                ScreenToClient(h, &c);
                BeginDrag(h, c);
                if (dragging && ghost.hwnd)
                    MoveGhost(s, c);
            }
            return 0;
        }
        case WM_APP + 3: {
            // Posted by the cursor poller: (x, y) in screen coordinates.
            if (oleDrag || !down || !onItem)
                return 0;
            POINT s{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            POINT c = s;
            ScreenToClient(h, &c);
            if (!dragging) {
                if (std::abs(c.x - downPt.x) + std::abs(c.y - downPt.y) > 4) {
                    BeginDrag(h, c);
                    if (dragging && ghost.hwnd)
                        MoveGhost(s, c);
                }
                return 0;
            }
            if (ghost.hwnd && (c.x != lastPt.x || c.y != lastPt.y)) {
                ++mmDrag;
                MoveGhost(s, c);
            }
            if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0)
                FinishDrag(c, true);
            return 0;
        }
        case WM_APP + 4: {
            // Desktop sync after the icon is already back on screen: wp = item, lp = desktop slot.
            const int index = int(wp);
            POINT desk{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            auto grid = view.try_as<IFolderView2>();
            PITEMID_CHILD child = nullptr;
            if (grid && grid->Item(index, &child) == S_OK && child) {
                POINT mine{};
                grid->GetItemPosition(child, &mine);
                // With auto arrange on the shell has already packed this icon into its sorted
                // cell; follow that, not the raw drop point. GetItemPosition speaks the shell
                // coordinates both views share, so it goes to the desktop list unchanged.
                const POINT asked = desk;
                HRESULT r2 = S_OK;
                if (originalView && folder) {
#pragma warning(push)
#pragma warning(disable : 4090) // the shell declares these pointers without __unaligned
                    const ITEMIDLIST* ids[1] = {child};
#pragma warning(pop)
                    POINT at2 = asked;
                    r2 = originalView->SelectAndPositionItems(1, ids, &at2, SVSI_POSITIONITEM);
                    STRRET name{};
                    wchar_t path[32768];
                    if (SUCCEEDED(folder->GetDisplayNameOf(child, SHGDN_FORPARSING, &name)) && SUCCEEDED(StrRetToBufW(&name, child, path, ARRAYSIZE(path))))
                        positions[std::wstring(path)] = asked;
                }
                POINT theirs{};
                if (originalView)
                    originalView->GetItemPosition(child, &theirs);
                Log(L"fence drag: item %d -> settled %d,%d original=0x%08x calls=%d", index, int(mine.x), int(mine.y), unsigned(r2), dragCount);
                Log(L"fence match: item %d this %d,%d desktop %d,%d", index, int(mine.x), int(mine.y), int(theirs.x), int(theirs.y));
                CoTaskMemFree(child);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (down && onItem) {
                if (pressOwned) {
                    if (dragging) {
                        FinishDrag(p, true);
                        return 0;
                    }
                    // A click we kept from the list: replay it so selection, opening and
                    // double-click activation work exactly as before.
                    FinishDrag(p, false);
                    const LPARAM dlp = MAKELPARAM(downPt.x, downPt.y);
                    DefSubclassProc(h, pressDbl ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN, MK_LBUTTON, dlp);
                    DefSubclassProc(h, WM_LBUTTONUP, 0, lp);
                    return 0;
                }
                FinishDrag(p, dragging);
                if (!dragging) {
                    // a plain click: the list sees the release it was waiting for and selects
                }
            }
            break;
        }
        case WM_CAPTURECHANGED:
            if (oleDrag)
                break; // the OLE drag loop takes the capture; our gesture is still on
            if (dragging) {
                FinishDrag(lastPt, false);
                down = false;
            }
            break;
        case WM_SETCURSOR:
            // A drag of our own keeps the plain arrow: no no-drop sign over our ghost.
            if (down && (onItem || dragging)) {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                return TRUE;
            }
            break;
        default: break;
        }
        return DefSubclassProc(h, msg, wp, lp);
    }

    // COMCTL32 turns any exception that escapes a subclassed window procedure into a fatal
    // user-callback fail-fast (0xc000041d), which took the whole process down every so often.
    // The C++ try/catch inside OnIconsInner only catches C++ exceptions; this structural guard
    // is the last net for the hardware-level ones, after which the message just goes to the list.
    static LRESULT CALLBACK IconsProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref)
    {
        auto* self = reinterpret_cast<GroupView*>(ref);
        if (!self)
            return DefSubclassProc(h, msg, wp, lp);
        __try {
            return self->OnIcons(h, msg, wp, lp);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            // The fault came from inside the list's own procedure (a shell message arriving while
            // the list is rebuilt, an IME callback after a focus change). Handing the same message
            // straight back to DefSubclassProc hit the fault a second time, and that one took the
            // process down with 0xC000041D. Drop the message and put the view back in step.
            Log(L"fence mouse: seh 0x%08x msg 0x%04x wp 0x%llx lp 0x%llx", GetExceptionCode(), unsigned(msg),
                (unsigned long long)wp, (unsigned long long)lp);
            self->RecoverAfterFault(h);
            return 0;
        }
    }

    void RecoverAfterFault(HWND h)
    {
        down = false;
        dragging = false;
        downIndex = -1;
        if (ghost.hwnd)
            ghost.Destroy();
        if (hiRes) {
            timeEndPeriod(1);
            hiRes = false;
        }
        KillTimer(h, 8);
        polling = false;
        PostMessageW(h, WM_APP + 5, 0, 0);
    }

    void HookIcons()
    {
        icons = FindWindowExW(frame, nullptr, L"SysListView32", nullptr);
        if (icons) {
            // Two style bits decide what this list does with the positions it is given.
            // LVS_AUTOARRANGE makes it throw them away and deal the icons on its own grid — that is
            // why the layer never matched the desktop and flattened into rows whenever it rebuilt.
            // LVS_ALIGNLEFT is what makes a list stack downwards in columns, like the desktop.
            const LONG style = GetWindowLongW(icons, GWL_STYLE);
            const LONG fixed = (style & ~LONG(LVS_AUTOARRANGE)) | LVS_ALIGNLEFT;
            if (fixed != style) {
                SetWindowLongW(icons, GWL_STYLE, fixed);
                Log(L"fence layout: list freed from its own auto arrange (style 0x%08x -> 0x%08x)", unsigned(style),
                    unsigned(GetWindowLongW(icons, GWL_STYLE)));
            }
            SetWindowSubclass(icons, IconsProc, 1, reinterpret_cast<DWORD_PTR>(this));
        }
        viewSpacing = Spacing();
        if (icons)
            PollFlags(true);
        if (icons)
            SetTimer(icons, 7, 4000, nullptr); // items arrive after the view is up; look again then
        if (icons)
            SetTimer(icons, 9, 400, nullptr); // the right-click View submenu edits this view's flags
    }

    void LogIcons()
    {
        if (!icons)
            return;
        RECT wr{};
        GetWindowRect(icons, &wr);
        const int n = int(SendMessageW(icons, LVM_GETITEMCOUNT, 0, 0));
        Log(L"fence icons: list at %d,%d size %dx%d items %d", int(wr.left), int(wr.top), int(wr.right - wr.left), int(wr.bottom - wr.top), n);
        std::vector<POINT> spots;
        for (int i = 0; i < n && i < 12; ++i) {
            RECT r{};
            r.left = LVIR_BOUNDS;
            if (SendMessageW(icons, LVM_GETITEMRECT, WPARAM(i), reinterpret_cast<LPARAM>(&r))) {
                Log(L"fence icons: [%d] %d,%d %dx%d", i, int(r.left), int(r.top), int(r.right - r.left), int(r.bottom - r.top));
                spots.push_back(POINT{r.left, r.top});
            }
        }
        Log(L"fence count: copy view draws %d icons, %d kept in boxes", n, int(grouped.size()));
        Log(L"fence layout: list style 0x%08x (alignleft=%d autoarrange=%d)", unsigned(GetWindowLongW(icons, GWL_STYLE)),
            (GetWindowLongW(icons, GWL_STYLE) & LVS_ALIGNLEFT) ? 1 : 0, (GetWindowLongW(icons, GWL_STYLE) & LVS_AUTOARRANGE) ? 1 : 0);
        if (originalView) {
            DWORD flags = 0;
            if (SUCCEEDED(originalView->GetCurrentFolderFlags(&flags))) {
                Log(L"fence flags: 0x%08x autoarrange=%d snap=%d", unsigned(flags), (flags & FWF_AUTOARRANGE) ? 1 : 0,
                    (flags & FWF_SNAPTOGRID) ? 1 : 0);
            }
        }
        // Both views hold the same folder, but their client origins are not the same place: the
        // desktop's list sits inside Explorer's own view window. Measure the offset per item so a
        // drop can be written to both in coordinates that mean the same spot on screen, and take
        // the grid from the desktop's own coordinates while we are at it.
        std::vector<POINT> theirs;
        if (originalView) {
            auto grid = this->view.try_as<IFolderView2>();
            for (int i = 0; grid && i < n && i < 12; ++i) {
                PITEMID_CHILD child = nullptr;
                if (FAILED(grid->Item(i, &child)) || !child)
                    continue;
                RECT r{};
                r.left = LVIR_BOUNDS;
                POINT at{};
                const bool ok = SUCCEEDED(originalView->GetItemPosition(child, &at));
                SendMessageW(icons, LVM_GETITEMRECT, WPARAM(i), reinterpret_cast<LPARAM>(&r));
                Log(L"fence pair: [%d] view %d,%d desktop %d,%d", i, int(r.left), int(r.top), ok ? int(at.x) : -1, ok ? int(at.y) : -1);
                if (ok) {
                    theirs.push_back(at);
                    if (shift.x == 0 && shift.y == 0) {
                        shift.x = LONG(r.left - at.x);
                        shift.y = LONG(r.top - at.y);
                        Log(L"fence shift: view = desktop + %d,%d", int(shift.x), int(shift.y));
                    }
                }
                CoTaskMemFree(child);
            }
        }
        // The grid step is the greatest common divisor of the gaps Explorer itself left: the closest
        // pair is not reliable, because neighbouring cells are often both empty.
        if (theirs.size() >= 2) {
            int stepX = 0, stepY = 0;
            for (size_t a = 0; a < theirs.size(); ++a)
                for (size_t b = 0; b < theirs.size(); ++b) {
                    const int dx = std::abs(int(theirs[b].x - theirs[a].x)), dy = std::abs(int(theirs[b].y - theirs[a].y));
                    if (dx > 0)
                        stepX = stepX ? std::gcd(stepX, dx) : dx;
                    if (dy > 0)
                        stepY = stepY ? std::gcd(stepY, dy) : dy;
                }
            // A flat layout has gaps in one axis only; take the missing step from the list's cell.
            const POINT sp = Spacing();
            if (!(stepY >= 40 && stepY <= 400) && sp.y >= 40 && sp.y <= 400)
                stepY = sp.y;
            if (!(stepX >= 40 && stepX <= 400) && sp.x >= 40 && sp.x <= 400)
                stepX = sp.x;
            if (stepX >= 40 && stepX <= 400 && stepY >= 40 && stepY <= 400) {
                cell.x = stepX, cell.y = stepY;
                lattice = theirs.front();
                haveLattice = true;
                Log(L"fence grid: step %dx%d phase %d,%d", stepX, stepY, int(lattice.x % stepX), int(lattice.y % stepY));
            }
        }
        // A flat layout (every icon on one row) has no vertical gap to measure. The list still knows
        // the cell Explorer uses for this icon size, so the grid is taken from it around the first icon.
        if (!haveLattice && !theirs.empty()) {
            const POINT sp = Spacing();
            if (sp.x >= 40 && sp.y >= 40) {
                cell = sp;
                lattice = theirs.front();
                haveLattice = true;
                Log(L"fence grid: flat layout, cell %dx%d from the list, phase %d,%d", int(cell.x), int(cell.y),
                    int(lattice.x % cell.x), int(lattice.y % cell.y));
            }
        }
        RefreshBounds();
    }

    bool Create(HWND parent, RECT rect, IFolderView2* original)
    {
        host = parent;
        if (FAILED(SHGetDesktopFolder(folder.put())) || FAILED(folder->CreateViewObject(host, IID_PPV_ARGS(view.put()))))
            return false;
        for (const auto* id : {&FOLDERID_Desktop, &FOLDERID_PublicDesktop}) {
            PWSTR root = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(*id, KF_FLAG_DONT_VERIFY, nullptr, &root)))
                roots.insert(root);
            CoTaskMemFree(root);
        }
        ReadLayout(original);
        originalView.copy_from(original);
        FOLDERSETTINGS settings{FVM_ICON,
                                FWF_DESKTOP | FWF_TRANSPARENT | FWF_NOCLIENTEDGE | FWF_NOSCROLL | FWF_ALIGNLEFT | FWF_SNAPTOGRID | FWF_NOBROWSERVIEWSTATE};
        if (FAILED(view->CreateViewWindow(nullptr, &settings, static_cast<IShellBrowser*>(this), &rect, &frame)) || !frame)
            return false;
        auto grid = view.try_as<IFolderView2>();
        FOLDERVIEWMODE mode{};
        int size = 0;
        if (grid && SUCCEEDED(original->GetViewModeAndIconSize(&mode, &size)) && size > 0)
            grid->SetViewModeAndIconSize(FVM_ICON, size);
        // Start from the real desktop's View options (auto arrange / align to grid) so the
        // right-click View submenu of this layer opens on the same state.
        DWORD origFlags = 0;
        if (grid && SUCCEEDED(original->GetCurrentFolderFlags(&origFlags))) {
            const DWORD mask = FWF_AUTOARRANGE | FWF_SNAPTOGRID | FWF_ALIGNLEFT;
            grid->SetCurrentFolderFlags(mask, origFlags & mask);
        }
        PollFlags();
        return true;
    }
    void Close()
    {
        if (view && frame && IsWindow(frame)) {
            view->UIActivate(SVUIA_DEACTIVATE);
            view->DestroyViewWindow();
        }
        view = nullptr;
    }
};

// Only TO-owned windows are painted or shown. The desktop underneath is
// never hidden, moved, subclassed or used to store recovery state.
LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND || msg == WM_PRINTCLIENT) {
        const HDC dc = reinterpret_cast<HDC>(wp);
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        if (!PaintDesktop(dc))
            FillRect(dc, &bounds, GetSysColorBrush(COLOR_DESKTOP));
        return 1;
    }
    if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE || msg == WM_THEMECHANGED)
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Two desktop managers must not compete for the Explorer icon window.
bool OtherDesktopActive()
{
    const HANDLE processes = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (processes == INVALID_HANDLE_VALUE)
        return true;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    bool found = false;
    for (BOOL ok = Process32FirstW(processes, &entry); ok; ok = Process32NextW(processes, &entry)) {
        DWORD id = 0;
        if ((!_wcsicmp(entry.szExeFile, L"360DesktopLite64.exe") || !_wcsicmp(entry.szExeFile, L"360DesktopLite.exe")) &&
            ProcessIdToSessionId(entry.th32ProcessID, &id) && id == session) {
            found = true;
            break;
        }
    }
    CloseHandle(processes);
    return found;
}

// Keep the native desktop intact and restore it even if the secondary view fails.
struct Layer {
    HWND original = nullptr;
    HWND host = nullptr;
    winrt::com_ptr<GroupView> browser;
    void Clear()
    {
        original = nullptr;
        if (browser)
            browser->Close();
        browser = nullptr;
        if (host && IsWindow(host))
            DestroyWindow(host);
        host = nullptr;
    }
    bool Apply(const std::vector<std::wstring>& paths)
    {
        if (browser && (!IsWindow(original) || !IsWindow(browser->frame) || GetParent(original) != GetParent(host) || !IsWindowVisible(original)))
            Clear();
        if (browser) {
            RECT r{};
            if (!GetClientRect(GetParent(original), &r))
                return false;
            RECT current{};
            if (!GetClientRect(host, &current) || !EqualRect(&current, &r)) {
                SetWindowPos(host, nullptr, 0, 0, r.right, r.bottom, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
                SetWindowPos(browser->frame, nullptr, 0, 0, r.right, r.bottom, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
            }
            return browser->Update({paths.begin(), paths.end()});
        }
        HWND list = nullptr;
        auto desktop = DesktopView(list);
        if (!desktop || !IsWindowVisible(list))
            return false;
        const HWND parent = GetParent(list);
        RECT r{};
        if (!GetClientRect(parent, &r) || !r.right || !r.bottom)
            return false;
        WNDCLASSW wc{};
        wc.lpfnWndProc = OverlayProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"TO.DesktopGroups.View";
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return false;
        host = CreateWindowExW(0, wc.lpszClassName, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, r.right, r.bottom, parent, nullptr,
                               wc.hInstance, nullptr);
        if (!host)
            return false;
        browser = winrt::make_self<GroupView>();
        browser->grouped.insert(paths.begin(), paths.end());
        if (!browser->Create(host, r, desktop.get()))
            return false;
        HWND icons = FindWindowExW(browser->frame, nullptr, L"SysListView32", nullptr);
        if (!icons)
            return false;
        browser->HookIcons();
        original = list;
        browser->view->UIActivate(SVUIA_ACTIVATE_NOFOCUS);
        ShowWindow(icons, SW_SHOWNA);
        ShowWindow(browser->frame, SW_SHOWNA);
        return SetWindowPos(host, HWND_TOP, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW) != FALSE;
    }
};
DWORD WaitAndPumpSta(DWORD count, const HANDLE* handles, DWORD timeoutMs, GroupView* browser)
{
    auto pump = [browser] {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (browser && browser->view && msg.message >= WM_KEYFIRST && msg.message <= WM_KEYLAST && browser->view->TranslateAcceleratorW(&msg) == S_OK)
                continue;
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

DesktopFence::DesktopFence() : wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr))
{
    if (wake_)
        thread_ = std::thread([this] { Run(); });
}

DesktopFence::~DesktopFence()
{
    {
        std::lock_guard g(mu_);
        stop_ = true;
    }
    if (wake_) {
        SetEvent(wake_);
        thread_.join();
        CloseHandle(wake_);
    }
}

void DesktopFence::SetPlan(std::vector<std::wstring> paths)
{
    std::lock_guard g(mu_);
    if (paths == plan_ || !wake_)
        return;
    plan_ = std::move(paths);
    SetEvent(wake_);
}

void DesktopFence::Run()
{
    if (FAILED(OleInitialize(nullptr)))
        return;
    Layer layer;
    bool failed = false;
    for (;;) {
        std::vector<std::wstring> plan;
        {
            std::lock_guard g(mu_);
            if (stop_)
                break;
            plan = plan_;
        }
        const bool ok = plan.empty() || (!OtherDesktopActive() && layer.Apply(plan));
        if (!ok || plan.empty())
            layer.Clear();
        if (!ok && !failed)
            Log(L"desktop groups: filtered view unavailable, leaving original desktop visible");
        failed = !ok;
        const bool placing = layer.browser && layer.browser->initialLayout;
        const DWORD wait = WaitAndPumpSta(1, &wake_, plan.empty() ? INFINITE : (placing ? 400 : 5000), layer.browser.get());
        if (wait == WAIT_FAILED)
            break;
        if (placing && wait == WAIT_TIMEOUT && IsWindow(layer.browser->frame))
            layer.browser->PlaceItems();
    }
    layer.Clear();
    OleUninitialize();
}

} // namespace to
