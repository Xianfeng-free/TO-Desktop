#include "control_rows.h"

#include <algorithm>
#include <iterator>

namespace atrium {

namespace {

std::wstring Trim(const std::wstring& s)
{
    const auto blank = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\v' || c == L'\f'; };
    size_t a = 0, b = s.size();
    while (a < b && blank(s[a]))
        ++a;
    while (b > a && blank(s[b - 1]))
        --b;
    return s.substr(a, b - a);
}

bool Known(const std::wstring& id)
{
    return std::ranges::any_of(kControlModules, [&](const wchar_t* m) { return id == m; });
}

int Span(ModuleForm f) { return f == ModuleForm::Wide ? 4 : f == ModuleForm::Tile ? 2 : 1; }

// A row with places left empty, closed up: the modules in their order, in a full layout of their number.
const wchar_t* ClosedLayout(size_t filled) { return filled == 1 ? L"wide" : filled == 2 ? L"pair" : L"left"; }

} // namespace

std::vector<ModuleForm> ControlLayoutForms(const std::wstring& layout)
{
    using enum ModuleForm;
    if (layout == L"wide")
        return {Wide};
    if (layout == L"pair")
        return {Tile, Tile};
    if (layout == L"left")
        return {Tile, Circle, Circle};
    if (layout == L"right")
        return {Circle, Circle, Tile};
    if (layout == L"four")
        return {Circle, Circle, Circle, Circle};
    return {};
}

ControlRow ParseControlRow(const std::wstring& text)
{
    ControlRow row;
    const std::wstring t = Trim(text);
    const size_t colon = t.find(L':');
    row.layout = Trim(t.substr(0, colon));
    if (colon == std::wstring::npos)
        return row;
    const std::wstring rest = t.substr(colon + 1);
    for (size_t start = 0;;) {
        const size_t comma = rest.find(L',', start);
        row.slots.push_back(Trim(rest.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start)));
        if (comma == std::wstring::npos)
            break;
        start = comma + 1;
    }
    return row;
}

std::wstring ControlRowText(const ControlRow& row)
{
    std::wstring text = row.layout + L":";
    for (size_t i = 0; i < row.slots.size(); ++i)
        text += (i ? L"," : L"") + row.slots[i];
    return text;
}

void NormalizeControlRows(std::vector<std::wstring>& rows)
{
    std::vector<std::wstring> kept, used;
    for (const std::wstring& text : rows) {
        ControlRow row = ParseControlRow(text);
        const size_t places = ControlLayoutForms(row.layout).size();
        if (!places)
            continue;
        row.slots.resize(places);
        for (std::wstring& id : row.slots) {
            if (id == L"nightlight")
                id = L"darkmode";
            if (!Known(id) || std::ranges::find(used, id) != used.end())
                id.clear();
            else
                used.push_back(id);
        }
        kept.push_back(ControlRowText(row));
        if (kept.size() == kControlRowsMax)
            break;
    }
    rows = std::move(kept);
}

std::vector<std::wstring> ControlRowsFromModules(std::vector<std::wstring> modules)
{
    std::vector<std::wstring> known;
    for (std::wstring& id : modules) {
        id = Trim(id);
        if (id == L"nightlight")
            id = L"darkmode";
        if (Known(id) && std::ranges::find(known, id) == known.end())
            known.push_back(id);
    }
    std::vector<std::wstring> rows;
    for (size_t i = 0; i < known.size() && rows.size() < kControlRowsMax; i += 2)
        rows.push_back(i + 1 < known.size() ? L"pair:" + known[i] + L"," + known[i + 1] : L"wide:" + known[i]);
    return rows;
}

std::vector<ControlPlace> PlaceControlRows(const std::vector<std::wstring>& rows, int* rowCount)
{
    std::vector<ControlPlace> places;
    int drawn = 0;
    for (const std::wstring& text : rows) {
        const ControlRow row = ParseControlRow(text);
        std::vector<ModuleForm> forms = ControlLayoutForms(row.layout);
        std::vector<std::wstring> ids;
        for (size_t i = 0; i < forms.size() && i < row.slots.size(); ++i)
            if (!row.slots[i].empty())
                ids.push_back(row.slots[i]);
        if (ids.empty())
            continue;
        if (ids.size() < forms.size())
            forms = ControlLayoutForms(ClosedLayout(ids.size()));
        int cell = 0;
        for (size_t i = 0; i < ids.size(); ++i) {
            places.push_back({ids[i], forms[i], drawn, cell, Span(forms[i])});
            cell += Span(forms[i]);
        }
        ++drawn;
    }
    if (rowCount)
        *rowCount = drawn;
    return places;
}

} // namespace atrium
