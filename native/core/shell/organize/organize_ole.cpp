#include "shell/organize/organize_ole.h"

#include <shlobj.h> // CFSTR_DROPDESCRIPTION

namespace to {
namespace organize {

CLIPFORMAT DropDescriptionFormat()
{
    static const CLIPFORMAT f = CLIPFORMAT(RegisterClipboardFormatW(CFSTR_DROPDESCRIPTION));
    return f;
}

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

} // namespace organize
} // namespace to
