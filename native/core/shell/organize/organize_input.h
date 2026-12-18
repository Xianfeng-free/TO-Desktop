// The input area of the desktop organize windows.
//
// The shell around the text is self-drawn (organize_paint); typing is not. Following the 360
// feedback window's split — MiniUI-drawn chrome around a stock RICHEDIT20W with an OLE callback —
// every text field of the organizers (the group title being renamed today; notes tomorrow) is a
// real rich-edit control, so IME composition, selection, clipboard and dropped-in files behave
// exactly as the system does them, and OLE is the one dependency the input area may have.
//
// This module owns the control's lifetime and wires it to organize_ole's EditOleCallback and to a
// drop target of its own (a file dropped onto the field lands as its path text). Painting stays
// with the shell: the control is made transparent and borderless so the glass shows through.
#pragma once

#include "shell/organize/organize_ole.h"

#include <windows.h>

#include <functional>
#include <string>

namespace to {
namespace organize {

class EditHost {
public:
    EditHost() = default;
    ~EditHost() { Destroy(); }
    EditHost(const EditHost&) = delete;
    EditHost& operator=(const EditHost&) = delete;

    // `multiLine` selects the notes shape (wraps, Enter inserts) from the title shape (one line,
    // Enter commits). The control is its own frameless popup over the shell (the widgets' focus
    // proxy is click-through by design, so the field cannot live under it), owned by `owner`.
    // False on failure (riched20/msftedit missing): callers keep their fallback.
    bool Create(HWND owner, HINSTANCE instance, bool multiLine, unsigned limit);
    void Destroy();
    bool Valid() const { return edit_ != nullptr; }
    HWND Hwnd() const { return edit_; }

    // The glass shows through: transparent background, no border, the shell paints everything.
    void SetBounds(const RECT& r);
    void SetTextColor(COLORREF ink);
    // `pxHeight` is the face's pixel height (the caller scales the type token for the display).
    void SetFont(const wchar_t* face, float pxHeight, bool bold);
    void SetText(const std::wstring& text);
    std::wstring GetText() const;
    void SelectAll();
    void Show(bool visible);
    void Focus();
    // EN_CHANGE (or the drop target inserting text) fired since the last call.
    bool TakeChanged();

    std::function<void()> onCommit; // Enter in a single-line field, or the focus leaving for good

private:
    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR ref);
    LRESULT Handle(HWND h, UINT m, WPARAM w, LPARAM l);
    void SyncFont();

    HWND edit_ = nullptr;
    HFONT font_ = nullptr;
    std::wstring face_ = L"Segoe UI";
    float pxHeight_ = 13.f;
    bool bold_ = false;
    unsigned limit_ = 40;
    bool changed_ = false;
    EditOleCallback* ole_ = nullptr; // the control holds a ref while it lives; ours drops on Destroy
    winrt::com_ptr<FenceDropTarget> drop_; // FenceDropSink below: text fields take files as paths
    // FenceDropSink's shape, filled with the small policy this field needs (files in → their
    // paths as text; anything else refused).
    struct Drop : FenceDropSink {
        EditHost* owner = nullptr;
        HRESULT OnOleDragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override;
        HRESULT OnOleDragOver(DWORD keys, POINTL pt, DWORD* effect) override;
        HRESULT OnOleDragLeave() override;
        HRESULT OnOleDrop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override;
    };
    Drop dropSink_;
    friend struct Drop;
};

} // namespace organize
} // namespace to
