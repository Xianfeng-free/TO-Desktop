#include "ui/widget_internal.h"

#include "localization.h"
#include "log.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace to {

using namespace widget_detail;

// ---- the organizer box's own items ----

namespace {

constexpr int kShelfAdd = 40, kShelfNames = 41, kShelfRename = 43, kRestoreFile = 46, kRestoreAll = 47, kRevealFile = 48;

} // namespace

void DesktopWidgets::ShelfMenu(Widget& w, std::vector<MenuEntry>& entries, std::wstring& item) const
{
    if (!IsShelfBox(w.kind))
        return;
    entries.push_back({Tr(L"Rename box"), kShelfRename});
    entries.push_back({Tr(L"Add files\u2026"), kShelfAdd});
    entries.push_back({Tr(L"Restore all to desktop"), kRestoreAll});
    // The small box has no room for names: they show under the pointer only.
    const bool compact = w.size == WidgetSize::Small; // not `small`: rpcndr.h defines it
    entries.push_back({Tr(L"Show names"), kShelfNames, !compact && !w.content.hideNames, compact});
    POINT at;
    GetCursorPos(&at);
    const POINT c = w.surface->ScreenToContent(at);
    const float s = w.surface->Scale(), x = float(c.x) / s, y = float(c.y) / s;
    for (const WidgetHit& h : w.hits)
        if (h.id.starts_with(L"shelf:") && x >= h.rect.left && x < h.rect.right && y >= h.rect.top && y < h.rect.bottom) {
            item = h.id.substr(6);
            entries.push_back({Tr(L"Restore to desktop"), kRestoreFile});
            entries.push_back({Tr(L"Open containing folder"), kRevealFile});
            break;
        }
    entries.push_back({});
}

bool DesktopWidgets::ShelfCommand(Widget& w, int cmd, const std::wstring& item)
{
    switch (cmd) {
    case kRestoreFile: {
        FileRequest request;
        request.action = FileRequest::Action::RestoreOne;
        request.path = item;
        shelf_->Request(std::move(request));
        return true;
    }
    case kRestoreAll: {
        FileRequest request;
        request.action = FileRequest::Action::RestoreAll;
        shelf_->Request(std::move(request));
        return true;
    }
    case kRevealFile: {
        if (auto* id = ILCreateFromPathW(item.c_str())) {
            SHOpenFolderAndSelectItems(id, 0, nullptr, 0);
            CoTaskMemFree(id);
        }
        return true;
    }
    case kShelfAdd: PickShelfFiles(w); return true;
    case kShelfRename: StartEdit(w, -1); return true;
    case kShelfNames:
        w.content.hideNames = !w.content.hideNames;
        w.content.scroll = 0;
        break;
    default: return false;
    }
    ShelfChanged();
    return true;
}

// The box's add button: picked files are moved into the box's folder.
void DesktopWidgets::PickShelfFiles(Widget& w)
{
    winrt::com_ptr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.put()))))
        return;
    FILEOPENDIALOGOPTIONS o = 0;
    dialog->GetOptions(&o);
    dialog->SetOptions(o | FOS_ALLOWMULTISELECT | FOS_FORCEFILESYSTEM | FOS_NODEREFERENCELINKS);
    dialog->SetTitle(Tr(L"Add files to the box"));
    winrt::com_ptr<IShellItem> desktop;
    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Desktop, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(desktop.put()))))
        dialog->SetFolder(desktop.get());
    Widget* wp = &w;
    winrt::com_ptr<IShellItemArray> items;
    if (FAILED(dialog->Show(host_)) || FAILED(dialog->GetResults(items.put())) || !Has(wp)) // the dialog ran its own message loop
        return;
    const std::wstring cell = ShelfCellName(wp->content);
    DWORD n = 0;
    items->GetCount(&n);
    std::vector<std::wstring> pickedPaths;
    pickedPaths.reserve(n);
    for (DWORD i = 0; i < n; ++i) {
        winrt::com_ptr<IShellItem> item;
        PWSTR path = nullptr;
        if (FAILED(items->GetItemAt(i, item.put())) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            continue;
        pickedPaths.emplace_back(path);
        CoTaskMemFree(path);
    }
    for (const auto& path : pickedPaths) {
        FileRequest request;
        request.action = FileRequest::Action::MoveToCell;
        request.path = path;
        request.cell = cell;
        shelf_->Request(std::move(request));
    }
}

// ---- files dropped on a box ----

struct DesktopWidgets::ShelfDropTarget : winrt::implements<ShelfDropTarget, IDropTarget> {
    DesktopWidgets* owner;
    HWND hwnd;
    bool accepts = false;
    ShelfDropTarget(DesktopWidgets* o, HWND h) : owner(o), hwnd(h) {}

    static bool HasFiles(IDataObject* data)
    {
        FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        return data && data->QueryGetData(&fe) == S_OK;
    }

    static std::vector<std::wstring> Paths(IDataObject* data)
    {
        std::vector<std::wstring> out;
        FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM sm{};
        if (!data || FAILED(data->GetData(&fe, &sm)))
            return out;
        if (auto* drop = static_cast<HDROP>(GlobalLock(sm.hGlobal))) {
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count && i < 256; ++i) {
                const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                if (!len)
                    continue;
                std::wstring path(size_t(len) + 1, L'\0');
                const UINT copied = DragQueryFileW(drop, i, path.data(), UINT(path.size()));
                if (copied)
                    out.emplace_back(path.data(), copied);
            }
            GlobalUnlock(sm.hGlobal);
        }
        ReleaseStgMedium(&sm);
        return out;
    }

    void Hover(bool on)
    {
        if (Widget* w = owner ? owner->ShelfByHwnd(hwnd) : nullptr; w && w->content.dropHover != on) {
            w->content.dropHover = on;
            if (w->surface)
                w->surface->Invalidate();
        }
    }

    HRESULT __stdcall DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override
    {
        accepts = HasFiles(data);
        Hover(accepts);
        if (effect)
            *effect = accepts ? DROPEFFECT_MOVE : DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT __stdcall DragOver(DWORD, POINTL, DWORD* effect) override
    {
        if (effect)
            *effect = accepts ? DROPEFFECT_MOVE : DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT __stdcall DragLeave() override
    {
        Hover(false);
        return S_OK;
    }

    HRESULT __stdcall Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override
    {
        Hover(false);
        if (effect)
            *effect = DROPEFFECT_NONE;
        auto paths = accepts ? Paths(data) : std::vector<std::wstring>{};
        accepts = false;
        if (paths.empty() || !owner)
            return S_OK;
        if (Widget* w = owner->ShelfByHwnd(hwnd)) {
            owner->DropOnShelf(*w, paths);
            if (effect)
                *effect = DROPEFFECT_MOVE;
        }
        return S_OK;
    }
};

DesktopWidgets::Widget* DesktopWidgets::ShelfByHwnd(HWND hwnd) const
{
    for (const auto& w : widgets_)
        if (w->surface && w->surface->Hwnd() == hwnd)
            return w.get();
    return nullptr;
}

void DesktopWidgets::RegisterShelfDrop(Widget& w)
{
    if (w.dropTarget || !w.surface)
        return;
    auto target = winrt::make<ShelfDropTarget>(this, w.surface->Hwnd());
    if (FAILED(RegisterDragDrop(w.surface->Hwnd(), target.get()))) {
        Log(L"widgets: a box could not accept dropped files");
        return;
    }
    w.dropTarget = target;
}

} // namespace to
