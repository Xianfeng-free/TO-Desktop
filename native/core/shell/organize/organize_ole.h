// The OLE dependency surface of the desktop organize layer.
//
// 360 (and Explorer) give drag feedback through a real OLE drag loop: DoDragDrop with CF_HDROP in
// the data object, the shell drag-image manager (IDropTargetHelper) driving the drag picture, and
// DROPDESCRIPTION text in the data object ("移动到 xx" over a folder, "用 xx 打开" over a program).
// The grouped desktop view drags the same way — every COM interface that drag loop needs lives
// here, together with the rich-edit OLE callback the input area hosts.
//
// This module owns every IUnknown implementation of the organize layer (drag data/source/target,
// the edit callback). Nothing else implements COM: callers get winrt::com_ptrs and sink
// interfaces, never raw vtables. Every implementation method stays inside ORGANIZE_COM_TRY —
// an exception crossing a COM boundary is what took the process down with 0xC000041D.
#pragma once

#include "log.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h> // DROPFILES (WIN32_LEAN_AND_MEAN keeps it out of windows.h)
#include <shlobj.h>
#include <objidl.h>
#include <oleidl.h>
#include <richedit.h> // CHARRANGE, which richole.h speaks
#include <richole.h>

#include <winrt/base.h>

#include <algorithm>
#include <string>
#include <vector>

namespace to {
namespace organize {

// An exception that escapes a COM method becomes a user-callback fail-fast in the host (0xC000041D).
// No method below may let one out; these two lines are the contract, spelled once.
#define ORGANIZE_COM_TRY \
    try {
#define ORGANIZE_COM_CATCH(failHr) \
    }                              \
    catch (...) {                  \
        return failHr;             \
    }

// The private clipboard format the shell drag-image manager reads its text description from.
CLIPFORMAT DropDescriptionFormat();

// A DWORD flag in the data object ("IsShowingText", "DisableDragText", "UsingDefaultDragImage"):
// the drag-image manager's private switches, toggled the way .NET's DragDropHelper does it.
void SetDragBoolFormat(IDataObject* data, const wchar_t* name, bool value);

// CF_HDROP for one path (empty path: a shell-virtual item such as This PC), plus whatever the
// drag helpers write in (drag image bits, drop description) as HGLOBAL or IStream blobs.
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
        ORGANIZE_COM_TRY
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
        ORGANIZE_COM_CATCH(E_UNEXPECTED)
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* fe) override
    {
        ORGANIZE_COM_TRY
        if (!fe)
            return E_INVALIDARG;
        if (fe->cfFormat == CF_HDROP && fe->dwAspect == DVASPECT_CONTENT && !path.empty() && (fe->tymed & TYMED_HGLOBAL))
            return S_OK;
        for (const auto& e : extra)
            if (SameFormat(e.fe, *fe))
                return S_OK;
        return DV_E_FORMATETC;
        ORGANIZE_COM_CATCH(E_UNEXPECTED)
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
        ORGANIZE_COM_TRY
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
        ORGANIZE_COM_CATCH(E_UNEXPECTED)
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override
    {
        ORGANIZE_COM_TRY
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
        ORGANIZE_COM_CATCH(E_UNEXPECTED)
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
};

// Esc cancels, button release drops; the system draws the cursors.
struct FenceDropSource : winrt::implements<FenceDropSource, IDropSource> {
    DWORD lastKeys = 0xFFFFFFFF;
    BOOL lastEsc = FALSE;
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override
    {
        ORGANIZE_COM_TRY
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
        ORGANIZE_COM_CATCH(DRAGDROP_S_CANCEL)
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

// What a drop target reports to: the view owns the policy (which item, which effect, which text),
// the target below is only the COM-shaped pipe into it.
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
        ORGANIZE_COM_TRY
        return sink->OnOleDragEnter(data, keys, pt, effect);
        ORGANIZE_COM_CATCH(DROPEFFECT_NONE)
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* effect) override
    {
        ORGANIZE_COM_TRY
        return sink->OnOleDragOver(keys, pt, effect);
        ORGANIZE_COM_CATCH(DROPEFFECT_NONE)
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        ORGANIZE_COM_TRY
        return sink->OnOleDragLeave();
        ORGANIZE_COM_CATCH(DROPEFFECT_NONE)
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override
    {
        ORGANIZE_COM_TRY
        return sink->OnOleDrop(data, keys, pt, effect);
        ORGANIZE_COM_CATCH(DROPEFFECT_NONE)
    }
};

// The rich-edit OLE callback the input area installs (EM_SETOLECALLBACK). 360's feedback window
// ships the same thing as CFeedRichEditOleCallback: the control is stock RICHEDIT20W, and OLE is
// what lets a dropped picture or file land inside the text. Storage for embedded objects is
// provided; everything else the organizers' inputs do not need is declined cleanly.
// IRichEditOleCallback carries no GUID in the SDK headers, so this one spells out IUnknown by
// hand instead of going through winrt::implements.
struct EditOleCallback : IRichEditOleCallback {
    EditOleCallback() = default;
    virtual ~EditOleCallback() = default;

    LONG refs = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
            return E_POINTER;
        // IID_IRichEditOleCallback = 00020D03-0000-0000-C000-000000000046 (richole.h's DEFINE_GUID).
        static const IID kIid = {0x00020D03, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
        if (riid == IID_IUnknown || riid == kIid) {
            *out = static_cast<IRichEditOleCallback*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ULONG(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&refs);
        if (!n)
            delete this;
        return ULONG(n);
    }

    HRESULT STDMETHODCALLTYPE GetNewStorage(IStorage** stg) override
    {
        ORGANIZE_COM_TRY
        if (!stg)
            return E_INVALIDARG;
        *stg = nullptr;
        ILockBytes* bytes = nullptr;
        if (FAILED(CreateILockBytesOnHGlobal(nullptr, TRUE, &bytes)) || !bytes)
            return E_OUTOFMEMORY;
        const HRESULT hr = StgCreateDocfileOnILockBytes(bytes, STGM_SHARE_EXCLUSIVE | STGM_READWRITE | STGM_CREATE, 0, stg);
        bytes->Release();
        return hr;
        ORGANIZE_COM_CATCH(E_OUTOFMEMORY)
    }
    HRESULT STDMETHODCALLTYPE GetInPlaceContext(IOleInPlaceFrame**, IOleInPlaceUIWindow**, OLEINPLACEFRAMEINFO*) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE ShowContainerUI(BOOL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE QueryInsertObject(CLSID*, IStorage*, LONG) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE DeleteObject(IOleObject*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE QueryAcceptData(IDataObject*, CLIPFORMAT*, DWORD, BOOL, HGLOBAL) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetClipboardData(CHARRANGE*, DWORD, IDataObject** out) override
    {
        if (out)
            *out = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetDragDropEffect(BOOL, DWORD, DWORD* effect) override
    {
        if (effect)
            *effect = DROPEFFECT_COPY;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetContextMenu(WORD, IOleObject*, CHARRANGE*, HMENU*) override { return E_NOTIMPL; }
};

} // namespace organize
} // namespace to
