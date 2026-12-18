#include "shell/organize/organize_input.h"

#include "log.h"

#include <commctrl.h> // SetWindowSubclass
#include <richedit.h>
#include <shellapi.h>
#include <shlobj.h> // DROPFILES

#include <windowsx.h>

namespace to {
namespace organize {

namespace {

// A file dragged in (or pasted) joins the text as its path, quoted when it has spaces —
// the same shape the title/notes fields already store.
std::wstring QuotedPath(const std::wstring& p)
{
    return p.find(L' ') != std::wstring::npos ? L"\"" + p + L"\"" : p;
}

bool DataHasFiles(IDataObject* data)
{
    if (!data)
        return false;
    FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return data->QueryGetData(&fe) == S_OK;
}

// CF_HDROP → the paths, one per line (single-line fields keep the first).
std::wstring FilesFrom(IDataObject* data)
{
    FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM med{};
    if (FAILED(data->GetData(&fe, &med)) || !med.hGlobal)
        return {};
    std::wstring out;
    if (auto* files = static_cast<DROPFILES*>(GlobalLock(med.hGlobal))) {
        const wchar_t* p = reinterpret_cast<const wchar_t*>(reinterpret_cast<const char*>(files) + files->pFiles);
        while (*p) {
            if (!out.empty())
                out += L"\n";
            out += QuotedPath(p);
            p += wcslen(p) + 1;
        }
        GlobalUnlock(med.hGlobal);
    }
    ReleaseStgMedium(&med);
    return out;
}

} // namespace

bool EditHost::Create(HWND owner, HINSTANCE instance, bool multiLine, unsigned limit)
{
    Destroy();
    limit_ = limit;
    static bool loaded = false;
    if (!loaded) {
        // riched20 hosts the classic RichEdit20W class; msftedit brings it on systems where the
        // old DLL is not registered. Either one gives the same control.
        if (!LoadLibraryW(L"msftedit.dll"))
            LoadLibraryW(L"riched20.dll");
        loaded = true;
    }
    // A frameless popup (owned by the shell's host): the field gets its own hit-testing, the glass
    // shows through its transparent background, and it never becomes a taskbar entry.
    const DWORD style = WS_POPUP | WS_CLIPSIBLINGS | ES_AUTOHSCROLL | (multiLine ? ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL : 0);
    edit_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"RichEdit20W", L"", style, 0, 0, 10, 10, owner, nullptr, instance, nullptr);
    if (!edit_) {
        Log(L"organize input: RichEdit20W unavailable (err %lu)", GetLastError());
        return false;
    }
    // No border, no background: the shell's glass paints under the text.
    SetWindowLongW(edit_, GWL_EXSTYLE, GetWindowLongW(edit_, GWL_EXSTYLE) & ~WS_EX_CLIENTEDGE);
    SendMessageW(edit_, EM_SETBKGNDCOLOR, 0, 0 /* transparent */);
    SendMessageW(edit_, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_SELCHANGE);
    SendMessageW(edit_, EM_EXLIMITTEXT, 0, limit_);
    SendMessageW(edit_, EM_SETLANGOPTIONS, 0, IMF_AUTOKEYBOARD | IMF_UIFONTS); // IME composes normally
    ole_ = new EditOleCallback(); // ref 1, ours; the control AddRefs on EM_SETOLECALLBACK
    SendMessageW(edit_, EM_SETOLECALLBACK, 0, reinterpret_cast<LPARAM>(ole_));
    SetWindowSubclass(edit_, Proc, 1, reinterpret_cast<DWORD_PTR>(this));
    // The field takes files as text — the input area's one OLE dependency besides the callback.
    dropSink_.owner = this;
    auto target = winrt::make_self<FenceDropTarget>();
    target->sink = &dropSink_;
    drop_ = nullptr;
    drop_.attach(target.detach());
    if (FAILED(RegisterDragDrop(edit_, drop_.get())))
        Log(L"organize input: RegisterDragDrop failed");
    SyncFont();
    return true;
}

void EditHost::Destroy()
{
    if (edit_) {
        RevokeDragDrop(edit_);
        RemoveWindowSubclass(edit_, Proc, 1);
        DestroyWindow(edit_); // the control releases its callback ref on the way out
        edit_ = nullptr;
    }
    drop_ = nullptr;
    if (ole_) {
        ole_->Release(); // ours; deletes once the control is gone
        ole_ = nullptr;
    }
    if (font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

void EditHost::SetBounds(const RECT& r)
{
    if (edit_)
        SetWindowPos(edit_, nullptr, r.left, r.top, std::max(1L, r.right - r.left), std::max(1L, r.bottom - r.top),
                     SWP_NOZORDER | SWP_NOACTIVATE);
}

void EditHost::SetTextColor(COLORREF ink)
{
    if (!edit_)
        return;
    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.crTextColor = ink;
    SendMessageW(edit_, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&cf));
}

void EditHost::SetFont(const wchar_t* face, float pxHeight, bool bold)
{
    face_ = face ? face : L"Segoe UI";
    pxHeight_ = pxHeight;
    bold_ = bold;
    SyncFont();
}

void EditHost::SyncFont()
{
    if (!edit_)
        return;
    if (font_)
        DeleteObject(font_);
    // CreateFont takes a negative height for the face's em box; the surface is already scaled.
    font_ = CreateFontW(-int(pxHeight_ + 0.5f), 0, 0, 0, bold_ ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face_.c_str());
    if (font_)
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
}

void EditHost::SetText(const std::wstring& text)
{
    if (edit_) {
        SetWindowTextW(edit_, text.c_str());
        SendMessageW(edit_, EM_SETSEL, text.size(), text.size());
        changed_ = false;
    }
}

std::wstring EditHost::GetText() const
{
    if (!edit_)
        return {};
    const int n = GetWindowTextLengthW(edit_);
    std::wstring out(size_t(n), L'\0');
    GetWindowTextW(edit_, out.data(), n + 1);
    return out;
}

void EditHost::SelectAll()
{
    if (edit_)
        SendMessageW(edit_, EM_SETSEL, 0, -1);
}

void EditHost::Show(bool visible)
{
    if (edit_)
        ShowWindow(edit_, visible ? SW_SHOW : SW_HIDE);
}

void EditHost::Focus()
{
    if (edit_)
        SetFocus(edit_);
}

bool EditHost::TakeChanged()
{
    const bool c = changed_;
    changed_ = false;
    return c;
}

LRESULT CALLBACK EditHost::Proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref)
{
    (void)id;
    auto* self = reinterpret_cast<EditHost*>(ref);
    if (self)
        return self->Handle(h, m, w, l);
    return DefSubclassProc(h, m, w, l);
}

LRESULT EditHost::Handle(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_KEYDOWN:
        if (w == VK_RETURN && !(GetWindowLongW(h, GWL_STYLE) & ES_MULTILINE)) {
            if (onCommit)
                onCommit();
            return 0;
        }
        if (w == VK_ESCAPE) {
            // The shell decides what an escape means (drop the rename); just stop the beep.
            return 0;
        }
        break;
    case WM_KILLFOCUS:
        if (onCommit)
            onCommit();
        break;
    case WM_GETDLGCODE:
        return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTARROWS;
    default:
        break;
    }
    return DefSubclassProc(h, m, w, l);
}

// ---- the field as a drop target: files land as path text --------------------------------

HRESULT EditHost::Drop::OnOleDragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect)
{
    ORGANIZE_COM_TRY
    if (!owner || !owner->edit_ || !DataHasFiles(data)) {
        if (effect)
            *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    if (effect)
        *effect = DROPEFFECT_COPY;
    return S_OK;
    ORGANIZE_COM_CATCH(DROPEFFECT_NONE)
}

HRESULT EditHost::Drop::OnOleDragOver(DWORD, POINTL, DWORD* effect)
{
    if (effect)
        *effect = owner && owner->edit_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    return S_OK;
}

HRESULT EditHost::Drop::OnOleDragLeave() { return S_OK; }

HRESULT EditHost::Drop::OnOleDrop(IDataObject* data, DWORD, POINTL, DWORD* effect)
{
    ORGANIZE_COM_TRY
    if (!owner || !owner->edit_) {
        if (effect)
            *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    std::wstring text = FilesFrom(data);
    if (text.empty()) {
        if (effect)
            *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    SendMessageW(owner->edit_, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.c_str()));
    owner->changed_ = true;
    if (effect)
        *effect = DROPEFFECT_COPY;
    return S_OK;
    ORGANIZE_COM_CATCH(DROPEFFECT_NONE)
}

} // namespace organize
} // namespace to
