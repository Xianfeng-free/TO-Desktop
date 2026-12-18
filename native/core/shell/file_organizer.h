// Desktop storage cells: the rules that sort desktop files into folders, the moves
// (and their undo/journal) behind the boxes, and the restore path back to the desktop.
#pragma once
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace to {
// One named storage cell (格子): a folder directly under the storage root and the
// desktop file name patterns that collect files into it. The box title is the cell name.
struct FileRule {
    std::wstring name;
    std::vector<std::wstring> patterns;
};

struct FileRules {
    std::filesystem::path root;
    bool automatic = true;
    std::vector<FileRule> rules;
    static FileRules Parse(const std::wstring& json);
    std::wstring Cell(const std::wstring& fileName) const;
};

struct FileRequest {
    enum class Action { RestoreOne, RestoreAll, MoveToCell, RenameCell };
    Action action = Action::RestoreAll;
    std::wstring path;    // RestoreOne: the stored file; MoveToCell: the file to move
    std::wstring cell;    // MoveToCell: destination cell; RenameCell: the new cell name
    std::wstring oldCell; // RenameCell: the cell name before
};

// A cell name is also a folder name: never empty, no path separators or invalid characters.
bool ValidCellName(const std::wstring& name);

// All filesystem work runs on DesktopShelf's worker, including orderly shutdown.
// Explicit paths let the test harness use isolated desktop and state directories.
class FileOrganizer {
public:
    using Path = std::filesystem::path;
    FileOrganizer(Path desktop, Path data);
    static bool Eligible(const Path& path); // files (and shortcuts) the automatic sorting may take
    static bool Movable(const Path& path);  // files, shortcuts and folders a drop may move into a box
    std::vector<Path> Sync(bool enabled, const std::vector<FileRequest>& requests = {});
    void Close();

private:
    struct Entry {
        Path home, current, pending;
        std::wstring identity;
    };
    Path desktop_, data_, state_;
    std::wstring previous_, error_;
    FileRules rules_;
    std::vector<Entry> entries_;
    std::map<Path, std::wstring> excluded_;
    std::set<Path> failed_;
    bool loaded_ = false, active_ = false, blocked_ = false;
    bool Load();
    bool Save();
    void Report(const std::wstring& message);
    bool Transfer(Entry& entry, const Path& target, bool restore);
    void Restore(bool all, const Path& selected, bool remember);
    void MoveToCell(const std::wstring& path, const std::wstring& cell);
    void RenameCell(const std::wstring& from, const std::wstring& to);
    void MergeCellFolders(const Path& oldDir, const Path& newDir);
    bool RewriteCellRule(const std::wstring& from, const std::wstring& to);
    bool LoadRules(bool& changed);
    void ApplyRequests(const std::vector<FileRequest>& requests);
    void FollowStorageRoot();
    void AutoCollect();
    void CollectFiles(std::vector<Path>& files);
    bool Refresh(bool enabled, const std::vector<FileRequest>& requests, std::vector<Path>& files);
};
} // namespace to
