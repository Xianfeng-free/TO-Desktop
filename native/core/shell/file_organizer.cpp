#include "shell/file_organizer.h"
#include "log.h"
#include "settings.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <algorithm>
#include <sstream>
#include <stdexcept>
#include "organizer_defaults.h"

namespace to {
namespace fs = std::filesystem;
namespace {
using Path = fs::path;
using namespace winrt::Windows::Data::Json;

std::wstring Fold(std::wstring value)
{
    if (!value.empty())
        CharLowerBuffW(value.data(), DWORD(value.size()));
    return value;
}

bool Same(const Path& a, const Path& b) { return Fold(a.lexically_normal().wstring()) == Fold(b.lexically_normal().wstring()); }

bool Glob(const std::wstring& pattern, const std::wstring& name)
{
    size_t i = 0, j = 0, star = std::wstring::npos, retry = 0;
    while (i < name.size()) {
        if (j < pattern.size() && (pattern[j] == L'?' || pattern[j] == name[i])) {
            ++i;
            ++j;
        } else if (j < pattern.size() && pattern[j] == L'*') {
            star = j++;
            retry = i;
        } else if (star != std::wstring::npos) {
            j = star + 1;
            i = ++retry;
        } else
            return false;
    }
    while (j < pattern.size() && pattern[j] == L'*')
        ++j;
    return j == pattern.size();
}

std::wstring HandleIdentity(HANDLE file)
{
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info))
        return {};
    return std::to_wstring(info.dwVolumeSerialNumber) + L"-" + std::to_wstring(info.nFileIndexHigh) + L"-" + std::to_wstring(info.nFileIndexLow) + L"-" +
           std::to_wstring(info.ftCreationTime.dwHighDateTime) + L"-" + std::to_wstring(info.ftCreationTime.dwLowDateTime);
}

std::wstring Identity(const Path& path)
{
    HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return {};
    auto identity = HandleIdentity(file);
    CloseHandle(file);
    return identity;
}

bool Missing(const Path& path)
{
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
        return false;
    const auto error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool PlainDirectory(const Path& p)
{
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool ReservedDeviceName(const std::wstring& name)
{
    const auto stem = Fold(name.substr(0, name.find(L'.')));
    if (stem == L"con" || stem == L"prn" || stem == L"aux" || stem == L"nul")
        return true;
    if (stem.size() == 4 && (stem.starts_with(L"com") || stem.starts_with(L"lpt")) && stem[3] >= L'1' && stem[3] <= L'9')
        return true;
    return false;
}

void ValidateRoot(const Path& root, const Path& desktop, const Path& data)
{
    if (!root.is_absolute() || root == root.root_path() || Same(root, desktop) || Same(root, data))
        throw std::runtime_error("invalid storage root");
    fs::create_directories(root);
    if (!PlainDirectory(root) || fs::equivalent(root, desktop) || fs::equivalent(root, data))
        throw std::runtime_error("unsafe storage root");
    HANDLE dir = CreateFileW(root.c_str(), FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_LIST_DIRECTORY, FILE_SHARE_DELETE | FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (dir == INVALID_HANDLE_VALUE)
        throw std::runtime_error("storage directory is not writable");
    CloseHandle(dir);
}

// Windows' own move through the shell: when the destination name exists the shell
// asks whether to replace or skip it. The file is never renamed to a numbered copy.
bool ShellMove(const Path& from, const Path& to)
{
    winrt::com_ptr<IFileOperation> op;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(op.put()))))
        return false;
    if (FAILED(op->SetOperationFlags(FOF_NOCONFIRMMKDIR | FOF_ALLOWUNDO)))
        return false;
    winrt::com_ptr<IShellItem> item, folder;
    if (FAILED(SHCreateItemFromParsingName(from.c_str(), nullptr, IID_PPV_ARGS(item.put()))) ||
        FAILED(SHCreateItemFromParsingName(to.parent_path().c_str(), nullptr, IID_PPV_ARGS(folder.put()))))
        return false;
    if (FAILED(op->MoveItem(item.get(), folder.get(), nullptr, nullptr)) || FAILED(op->PerformOperations()))
        return false;
    BOOL aborted = FALSE;
    if (FAILED(op->GetAnyOperationsAborted(&aborted)) || aborted)
        return false;
    return Missing(from);
}
} // namespace

bool ValidCellName(const std::wstring& name)
{
    if (name.empty() || name.size() > 120 || name.front() == L'.' || name.front() == L' ' || name.back() == L'.' || name.back() == L' ' ||
        name.find_first_of(L"<>:\"/\\|?*\r\n\t") != std::wstring::npos)
        return false;
    return !ReservedDeviceName(name);
}

FileRules FileRules::Parse(const std::wstring& json)
{
    auto obj = JsonObject::Parse(json);
    FileRules result;
    result.root = std::wstring(obj.GetNamedString(L"root"));
    if (!result.root.is_absolute())
        throw std::invalid_argument("root");
    result.root = result.root.lexically_normal();
    if (!result.root.has_filename())
        result.root = result.root.parent_path();
    result.automatic = obj.GetNamedBoolean(L"automatic");
    std::set<std::wstring> names;
    auto validate = [&](const std::wstring& name) {
        if (!ValidCellName(name) || !names.insert(Fold(name)).second)
            throw std::invalid_argument("invalid or duplicate cell");
    };
    auto patterns = [](const std::wstring& text) {
        std::vector<std::wstring> out;
        std::wistringstream parts{text};
        for (std::wstring p; std::getline(parts, p, L',');) {
            auto start = p.find_first_not_of(L" \t");
            if (start == std::wstring::npos)
                continue;
            p = Fold(p.substr(start, p.find_last_not_of(L" \t") - start + 1));
            if (p.find_first_of(L"*?") == std::wstring::npos)
                p = (p.front() == L'.' ? L"*" : L"*.") + p;
            out.push_back(p);
        }
        return out;
    };
    const bool cells = obj.HasKey(L"cells") && obj.GetNamedValue(L"cells").ValueType() == JsonValueType::Array;
    for (auto value : obj.GetNamedArray(cells ? L"cells" : L"rules")) {
        auto rule = value.GetObject();
        FileRule item{std::wstring(rule.GetNamedString(L"name")), patterns(std::wstring(rule.GetNamedString(L"patterns")))};
        validate(item.name);
        result.rules.push_back(std::move(item));
    }
    // An earlier rules file also had a catch-all category for unmatched files.
    if (!cells && obj.GetNamedBoolean(L"fallback")) {
        FileRule item{std::wstring(obj.GetNamedString(L"other")), {L"*"}};
        validate(item.name);
        result.rules.push_back(std::move(item));
    }
    return result;
}

std::wstring FileRules::Cell(const std::wstring& fileName) const
{
    const auto lower = Fold(fileName);
    for (const auto& rule : rules)
        for (const auto& pattern : rule.patterns)
            if (Glob(pattern, lower))
                return rule.name;
    return {};
}

bool FileOrganizer::Movable(const Path& path)
{
    const auto name = Fold(path.filename().wstring());
    if (name.empty() || name.front() == L'.' || name.starts_with(L"~$") || name == L"desktop.ini")
        return false;
    const DWORD flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && !(flags & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_REPARSE_POINT));
}

bool FileOrganizer::Eligible(const Path& path)
{
    // Automatic sorting takes files and shortcuts; folders only move when dropped on a box.
    return Movable(path) && !(GetFileAttributesW(path.c_str()) & FILE_ATTRIBUTE_DIRECTORY);
}

FileOrganizer::FileOrganizer(Path desktop, Path data) : desktop_(std::move(desktop)), data_(std::move(data)), state_(data_ / L"desktop-organizer-state.txt") { }

void FileOrganizer::Report(const std::wstring& message)
{
    if (error_ == message)
        return;
    error_ = message;
    if (!message.empty())
        Log(L"organizer: %s", message.c_str());
    (void)WriteTextFile((data_ / L"organizer-error.txt").wstring(), message);
}

// Tab and newline are invalid in Win32 filenames. A pending target is flushed
// before each move, so a power loss cannot leave a moved file unaccounted for.
void FileOrganizer::Save()
{
    std::wstring text = L"TO1\n";
    for (const auto& e : entries_)
        if (!e.current.empty())
            text += e.home.wstring() + L"\t" + e.current.wstring() + L"\t" + e.identity + L"\t" + e.pending.wstring() + L"\n";
    if (!WriteTextFile(state_.wstring(), text)) {
        blocked_ = true;
        throw std::runtime_error("cannot persist move journal");
    }
}

void FileOrganizer::Load()
{
    if (loaded_)
        return;
    if (!Missing(state_)) {
        std::wistringstream in(ReadTextFile(state_.wstring()));
        std::wstring line;
        if (!std::getline(in, line) || line != L"TO1")
            throw std::runtime_error("invalid move journal");
        std::vector<Entry> recovered;
        while (std::getline(in, line)) {
            auto a = line.find(L'\t'), b = line.find(L'\t', a + 1), d = line.find(L'\t', b + 1);
            if (a == line.npos || b == line.npos || d == line.npos)
                throw std::runtime_error("invalid journal row");
            Entry e{line.substr(0, a), line.substr(a + 1, b - a - 1), line.substr(d + 1), line.substr(b + 1, d - b - 1)};
            if (!Same(e.home.parent_path(), desktop_) || !e.current.is_absolute() || e.identity.empty())
                throw std::runtime_error("unexpected desktop or file identity");
            if (!e.pending.empty() && Missing(e.current) && Movable(e.pending)) {
                e.current = e.pending;
                e.identity = Identity(e.current);
                if (e.identity.empty())
                    throw std::runtime_error("cannot identify interrupted move");
            }
            e.pending.clear();
            if (!Same(e.current.parent_path(), desktop_) && (!Missing(e.current) || !PlainDirectory(e.current.parent_path())))
                recovered.push_back(std::move(e));
        }
        entries_ = std::move(recovered);
        Save();
    }
    loaded_ = true;
}

// The shell copies across volumes into an exclusively created directory.
// Only MoveFileW publishes a final name, never replacing an existing file.
static bool CrossVolume(const Path& from, const Path& to, const std::wstring& identity)
{
    GUID guid{};
    wchar_t token[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, token, 40))
        return false;
    const Path temp = to.parent_path() / (std::wstring(L".TO-") + token);
    if (!CreateDirectoryW(temp.c_str(), nullptr))
        return false;
    const Path copied = temp / from.filename();
    std::wstring src = from.wstring(), dest = temp.wstring();
    src.push_back(0);
    dest.push_back(0);
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_COPY;
    op.pFrom = src.c_str();
    op.pTo = dest.c_str();
    op.fFlags = FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_NOCONFIRMMKDIR;
    WIN32_FILE_ATTRIBUTE_DATA before{}, copy{};
    const bool haveSource = GetFileAttributesExW(from.c_str(), GetFileExInfoStandard, &before) != FALSE;
    bool ok = false;
    if (haveSource && !SHFileOperationW(&op) && !op.fAnyOperationsAborted && GetFileAttributesExW(copied.c_str(), GetFileExInfoStandard, &copy)) {
        // Exclude writers and renames while publishing the copy. Delete by
        // handle so a replacement at the same path cannot be removed.
        HANDLE source = CreateFileW(from.c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (source != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION after{};
            if (GetFileInformationByHandle(source, &after) && HandleIdentity(source) == identity &&
                CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) == 0 && after.nFileSizeHigh == copy.nFileSizeHigh &&
                after.nFileSizeLow == copy.nFileSizeLow && MoveFileW(copied.c_str(), to.c_str())) {
                FILE_DISPOSITION_INFO dispose{TRUE};
                ok = SetFileInformationByHandle(source, FileDispositionInfo, &dispose, sizeof(dispose)) != FALSE;
                if (!ok && !DeleteFileW(to.c_str()))
                    Log(L"organizer: rollback failed %s -> %s", from.c_str(), to.c_str());
            }
            CloseHandle(source);
        }
    }
    if (!ok)
        DeleteFileW(copied.c_str());
    RemoveDirectoryW(temp.c_str());
    return ok;
}

bool FileOrganizer::Transfer(Entry& e, const Path& target, bool restore)
{
    const auto src = e.current;
    if (failed_.contains(src))
        return false;
    const wchar_t* action = restore ? L"restore" : Same(e.home, src) ? L"collect" : L"migrate";
    try {
        if (e.identity.empty() || !Movable(src) || Identity(src) != e.identity)
            throw std::runtime_error("source unavailable or replaced");
        if (!restore) {
            fs::create_directories(target.parent_path());
            if (!PlainDirectory(target.parent_path()) || fs::equivalent(target.parent_path(), desktop_))
                throw std::runtime_error("invalid cell directory");
        }
        e.pending = target;
        Save();
        bool moved = false;
        const bool occupied = GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (occupied || PlainDirectory(src)) {
            // A taken name asks replace or skip; folders move through the shell too, so a locked
            // file inside is reported by Windows itself instead of failing without a word.
            if (!ShellMove(src, target))
                throw std::runtime_error(occupied ? "replace skipped" : "move failed");
            moved = true;
        } else if (MoveFileExW(src.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
            moved = true;
        } else if (GetLastError() == ERROR_NOT_SAME_DEVICE) {
            moved = CrossVolume(src, target, e.identity);
            if (!moved)
                throw std::runtime_error("move failed");
        } else {
            throw std::runtime_error("move failed");
        }
        Log(L"organizer %s: %s -> %s", action, src.c_str(), target.c_str());
        e.current = target;
        e.pending.clear();
        const auto identity = Identity(e.current);
        if (!identity.empty())
            e.identity = identity;
        if (restore) {
            excluded_[e.current] = e.identity;
            e.current.clear();
        }
        Save();
        return true;
    } catch (const std::exception& ex) {
        const auto& dest = e.pending.empty() ? target : e.pending;
        Log(L"organizer %s failed: %s -> %s (%hs, %lu)", action, src.c_str(), dest.c_str(), ex.what(), GetLastError());
        if (blocked_)
            throw;
        if (std::string_view(ex.what()) != "replace skipped")
            Report(L"移动失败，请检查权限或文件占用情况。 " + src.wstring() + L" → " + dest.wstring());
        e.pending.clear();
        failed_.insert(src);
        if (Same(src, e.home))
            e.current.clear();
        Save();
        return false;
    }
}

void FileOrganizer::Restore(bool all, const Path& selected, bool remember)
{
    // Existing files in cell folders are visible but never claimed automatically.
    // Only an explicit single-file restore may take one out.
    if (!all && !rules_.root.empty() && Same(selected.parent_path().parent_path(), rules_.root) && PlainDirectory(selected.parent_path()) &&
        Movable(selected) && std::ranges::none_of(entries_, [&](const Entry& e) { return Same(e.current, selected); })) {
        auto id = Identity(selected);
        if (!id.empty())
            entries_.push_back({desktop_ / selected.filename(), selected, {}, id});
    }
    for (auto& e : entries_) {
        if (e.current.empty() || (!all && !Same(e.current, selected)))
            continue;
        failed_.erase(e.current);
        Transfer(e, e.home, true);
    }
    std::erase_if(entries_, [](const Entry& e) { return e.current.empty(); });
    if (!remember)
        excluded_.clear();
}

// An explicit move into a cell: dropping a file or shortcut on a box, or picking it
// with the box's add button. It goes into that box's folder whatever the rules say.
void FileOrganizer::MoveToCell(const std::wstring& path, const std::wstring& cell)
{
    if (path.empty() || !ValidCellName(cell))
        return;
    const Path src(path);
    if (!Movable(src))
        return;
    const Path target = rules_.root / cell / src.filename();
    if (Same(src, target))
        return;
    excluded_.erase(src);
    failed_.erase(src);
    for (auto& e : entries_) {
        if (e.current.empty() || !Same(e.current, src))
            continue;
        Transfer(e, target, false);
        return;
    }
    Entry fresh{Same(src.parent_path(), desktop_) ? src : desktop_ / src.filename(), src, {}, Identity(src)};
    if (fresh.identity.empty())
        return;
    entries_.push_back(std::move(fresh));
    if (!Transfer(entries_.back(), target, false))
        entries_.pop_back();
}

// Renaming a box renames its folder and its rule: files stay in the box.
void FileOrganizer::RenameCell(const std::wstring& from, const std::wstring& to)
{
    if (from.empty() || from == to || !ValidCellName(to))
        return;
    const Path oldDir = rules_.root / from, newDir = rules_.root / to;
    if (PlainDirectory(oldDir)) {
        if (Missing(newDir)) {
            if (MoveFileExW(oldDir.c_str(), newDir.c_str(), 0)) {
                for (auto& e : entries_)
                    if (!e.current.empty() && Same(e.current.parent_path(), oldDir))
                        e.current = newDir / e.current.filename();
            } else {
                Report(L"重命名收纳文件夹失败。 " + oldDir.wstring() + L" → " + newDir.wstring());
            }
        } else if (PlainDirectory(newDir)) {
            // The target folder exists: merge the recorded files, then whatever else it holds.
            for (auto& e : entries_)
                if (!e.current.empty() && Same(e.current.parent_path(), oldDir))
                    Transfer(e, newDir / e.current.filename(), false);
            for (const auto& f : fs::directory_iterator(oldDir, fs::directory_options::skip_permission_denied))
                if (Missing(newDir / f.path().filename()))
                    MoveFileExW(f.path().c_str(), (newDir / f.path().filename()).c_str(), 0);
            RemoveDirectoryW(oldDir.c_str());
        }
    }
    const Path config = data_ / L"organizer-rules.json";
    try {
        auto obj = JsonObject::Parse(ReadTextFile(config.wstring()));
        if (!obj.HasKey(L"cells") || obj.GetNamedValue(L"cells").ValueType() != JsonValueType::Array)
            return;
        const auto existing = obj.GetNamedArray(L"cells");
        bool target = false;
        for (const auto& v : existing)
            if (v.ValueType() == JsonValueType::Object && Fold(std::wstring(v.GetObject().GetNamedString(L"name", L""))) == Fold(to))
                target = true;
        JsonArray cells;
        bool touched = false;
        for (const auto& v : existing) {
            if (v.ValueType() != JsonValueType::Object) {
                cells.Append(v);
                continue;
            }
            auto c = v.GetObject();
            if (Fold(std::wstring(c.GetNamedString(L"name", L""))) == Fold(from)) {
                touched = true;
                if (target)
                    continue; // the new name already has a rule: this one goes
                c.SetNamedValue(L"name", JsonValue::CreateStringValue(to));
            }
            cells.Append(c);
        }
        if (!touched)
            return;
        obj.SetNamedValue(L"cells", cells);
        const auto text = std::wstring(obj.Stringify());
        if (!WriteTextFile(config.wstring(), text))
            return;
        previous_ = text;
        std::vector<FileRule> next;
        for (auto& rule : rules_.rules) {
            if (Fold(rule.name) == Fold(from)) {
                if (target)
                    continue; // the new name already has a rule
                rule.name = to;
            }
            next.push_back(std::move(rule));
        }
        rules_.rules = std::move(next);
    } catch (const std::exception& ex) {
        Log(L"organizer: could not rename cell rule: %hs", ex.what());
    }
    Save();
}

std::vector<Path> FileOrganizer::Refresh(bool enabled, const std::vector<FileRequest>& requests)
{
    if (desktop_.empty() || data_.empty() || !fs::is_directory(desktop_))
        return {};
    Load();
    if (!enabled) {
        // No box is showing: keep every stored file where it is.
        active_ = false;
        return {};
    }
    const Path config = data_ / L"organizer-rules.json";
    if (Missing(config) && !WriteTextFile(config.wstring(), kOrganizerDefaults))
        throw std::runtime_error("cannot save defaults");
    const auto raw = ReadTextFile(config.wstring());
    const bool changed = raw != previous_ || previous_.empty();
    if (changed) {
        auto next = FileRules::Parse(raw);
        ValidateRoot(next.root, desktop_, data_);
        rules_ = std::move(next);
        previous_ = raw;
        failed_.clear();
        error_.clear();
        (void)WriteTextFile((data_ / L"organizer-error.txt").wstring(), L"");
    }
    for (const auto& request : requests) {
        switch (request.action) {
        case FileRequest::Action::RenameCell: RenameCell(request.oldCell, request.cell); break;
        case FileRequest::Action::RestoreOne: Restore(false, request.path, true); break;
        case FileRequest::Action::RestoreAll: Restore(true, {}, true); break;
        case FileRequest::Action::MoveToCell: MoveToCell(request.path, request.cell); break;
        }
    }
    active_ = true;
    if (!PlainDirectory(rules_.root))
        throw std::runtime_error("storage unavailable");
    if (changed) {
        // The storage root may have moved: the recorded files follow it into the same cell folder.
        for (auto& e : entries_) {
            if (e.current.empty())
                continue;
            const Path cell = e.current.parent_path().filename();
            if (!Same(e.current.parent_path(), rules_.root / cell))
                Transfer(e, rules_.root / cell / e.current.filename(), false);
        }
    }
    if (rules_.automatic) {
        std::vector<Path> candidates;
        for (const auto& f : fs::directory_iterator(desktop_)) {
            const auto& path = f.path();
            if (failed_.contains(path) || !Eligible(path))
                continue;
            auto skip = excluded_.find(path);
            if (skip != excluded_.end() && skip->second == Identity(path))
                continue;
            candidates.push_back(path);
        }
        for (const auto& p : candidates) {
            const auto cell = rules_.Cell(p.filename().wstring());
            if (cell.empty())
                continue;
            entries_.push_back({p, p, {}, Identity(p)});
            if (!Transfer(entries_.back(), rules_.root / cell / p.filename(), false))
                entries_.pop_back();
        }
    }
    std::set<Path> files;
    for (const auto& d : fs::directory_iterator(rules_.root)) {
        if (!PlainDirectory(d.path()) || d.path().filename().wstring().starts_with(L".TO-") || fs::equivalent(d.path(), desktop_))
            continue;
        for (const auto& f : fs::directory_iterator(d.path(), fs::directory_options::skip_permission_denied))
            if (Movable(f.path()))
                files.insert(f.path());
    }
    for (auto& e : entries_)
        if (Movable(e.current))
            files.insert(e.current);
    return {files.begin(), files.end()};
}

std::vector<Path> FileOrganizer::Sync(bool enabled, const std::vector<FileRequest>& requests)
{
    try {
        if (!blocked_)
            return Refresh(enabled, requests);
    } catch (...) {
        Report(L"收纳已暂停，请检查目录写入权限、规则及收纳记录。");
    }
    std::vector<Path> result;
    for (const auto& e : entries_)
        if (Movable(e.current))
            result.push_back(e.current);
    return result;
}

void FileOrganizer::Close() { active_ = false; }
} // namespace to
