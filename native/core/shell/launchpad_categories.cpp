#include "shell/launchpad_categories.h"

#include "shell/app_catalog_rules.h"
#include "shell/launchpad_category_rules.h"

#include <algorithm>
#include <cwctype>
#include <span>

namespace atrium {

namespace {

struct PresetInfo {
    std::wstring_view preset;
    std::wstring_view id;
    const wchar_t* titleKey;
};

constexpr PresetInfo kPresets[] = {
    {L"office", L"preset:office", L"Productivity"},  {L"dev", L"preset:dev", L"Development"},       {L"web", L"preset:web", L"Internet"},
    {L"social", L"preset:social", L"Communication"}, {L"media", L"preset:media", L"Media & Games"}, {L"system", L"preset:system", L"Utilities"},
};

using namespace atrium::launchpad_rules;

constexpr std::wstring_view kDevNameRules[] = {
    L"visual studio",
    L"vs code",
    L"vscode",
    L"cursor",
    L"windsurf",
    L"trae",
    L"zed",
    L"intellij",
    L"pycharm",
    L"clion",
    L"webstorm",
    L"goland",
    L"rustrover",
    L"datagrip",
    L"phpstorm",
    L"rider",
    L"android studio",
    L"eclipse",
    L"sublime text",
    L"notepad++",
    L"neovim",
    L"windows terminal",
    L"terminal",
    L"powershell",
    L"command prompt",
    L"git bash",
    L"git gui",
    L"github desktop",
    L"sourcetree",
    L"gitkraken",
    L"tortoisegit",
    L"docker",
    L"podman",
    L"rancher",
    L"postman",
    L"insomnia",
    L"apifox",
    L"wireshark",
    L"fiddler",
    L"charles",
    L"navicat",
    L"dbeaver",
    L"mongodb compass",
    L"redis insight",
    L"cmake",
    L"qt creator",
    L"unity",
    L"unreal engine",
    L"godot",
    L"blender",
    L"xshell",
    L"xftp",
    L"mobaxterm",
    L"putty",
    L"winscp",
    L"finalshell",
    L"tabby",
    L"alacritty",
    L"wezterm",
    L"ubuntu",
    L"debian",
    L"kali linux",
    L"wsl",
    L"python",
    L"anaconda",
    L"jupyter",
    L"ollama",
    L"dev home",
    L"命令提示符",
    L"终端",
    L"开发者",
    L"开发工具",
    L"微信开发者工具",
    L"编译器",
    L"调试器",
    L"数据库",
};

constexpr std::wstring_view kOfficeNameRules[] = {
    L"microsoft word", L"word",       L"excel",
    L"powerpoint",     L"onenote",    L"microsoft access",
    L"publisher",      L"visio",      L"microsoft project",
    L"wps office",     L"wps",        L"libreoffice",
    L"onlyoffice",     L"notion",     L"obsidian",
    L"typora",         L"logseq",     L"siyuan",
    L"evernote",       L"xmind",      L"draw.io",
    L"edraw",          L"acrobat",    L"foxit",
    L"sumatrapdf",     L"calibre",    L"zotero",
    L"endnote",        L"texstudio",  L"overleaf",
    L"anki",           L"to do",      L"sticky notes",
    L"notepad",        L"ticktick",   L"flomo",
    L"微信读书",       L"deepl",      L"youdao",
    L"eudic",          L"whiteboard", L"journal",
    L"记事本",         L"便笺",       L"待办",
    L"印象笔记",       L"思源笔记",   L"有道词典",
    L"欧路词典",       L"福昕",       L"金山文档",
    L"石墨文档",       L"语雀",       L"滴答清单",
    L"思维导图",       L"亿图",       L"白板",
    L"文档",           L"表格",       L"演示",
    L"办公",           L"笔记",       L"翻译",
    L"阅读器",
};

constexpr std::wstring_view kMediaNameRules[] = {
    L"spotify",
    L"apple music",
    L"foobar2000",
    L"musicbee",
    L"aimp",
    L"vlc",
    L"potplayer",
    L"mpv",
    L"mpc-hc",
    L"mpc-be",
    L"kodi",
    L"plex",
    L"bilibili",
    L"iqiyi",
    L"youku",
    L"douyin",
    L"kuaishou",
    L"steam",
    L"epic games",
    L"wegame",
    L"battle.net",
    L"riot client",
    L"ea app",
    L"ubisoft connect",
    L"gog galaxy",
    L"playnite",
    L"hoyoplay",
    L"genshin impact",
    L"honkai",
    L"star rail",
    L"zenless zone zero",
    L"minecraft",
    L"xbox",
    L"obs studio",
    L"capcut",
    L"premiere",
    L"after effects",
    L"photoshop",
    L"illustrator",
    L"lightroom",
    L"davinci resolve",
    L"figma",
    L"aseprite",
    L"krita",
    L"gimp",
    L"paint.net",
    L"paint",
    L"photos",
    L"irfanview",
    L"honeyview",
    L"bandiview",
    L"quicklook",
    L"clipchamp",
    L"groove music",
    L"movies & tv",
    L"media player",
    L"3d viewer",
    L"网易云音乐",
    L"qq音乐",
    L"qq游戏",
    L"qq影音",
    L"酷狗音乐",
    L"酷我音乐",
    L"汽水音乐",
    L"哔哩哔哩",
    L"爱奇艺",
    L"优酷",
    L"腾讯视频",
    L"芒果tv",
    L"抖音",
    L"快手",
    L"小红书",
    L"剪映",
    L"米哈游",
    L"原神",
    L"崩坏",
    L"绝区零",
    L"我的世界",
    L"照片",
    L"画图",
    L"图库",
    L"播放器",
    L"音乐",
    L"视频",
    L"游戏",
    L"影院",
    L"相册",
};

constexpr std::wstring_view kWebNameRules[] = {
    L"microsoft edge",
    L"google chrome",
    L"chrome",
    L"firefox",
    L"brave",
    L"vivaldi",
    L"opera",
    L"chromium",
    L"cent browser",
    L"qq浏览器",
    L"360安全浏览器",
    L"360极速浏览器",
    L"clash",
    L"v2ray",
    L"mihomo",
    L"sing-box",
    L"nekoray",
    L"shadowsocks",
    L"motrix",
    L"internet download manager",
    L"free download manager",
    L"qbittorrent",
    L"bitcomet",
    L"onedrive",
    L"dropbox",
    L"google drive",
    L"baidu netdisk",
    L"aliyun drive",
    L"todesk",
    L"anydesk",
    L"teamviewer",
    L"parsec",
    L"moonlight",
    L"rustdesk",
    L"浏览器",
    L"百度网盘",
    L"阿里云盘",
    L"夸克网盘",
    L"迅雷",
    L"向日葵",
    L"加速器",
    L"网盘",
};

constexpr std::wstring_view kSocialNameRules[] = {
    L"wechat",  L"wecom",           L"wxwork",  L"qq",    L"tim",      L"feishu",   L"lark",       L"dingtalk", L"tencent meeting", L"voov meeting",
    L"zoom",    L"microsoft teams", L"teams",   L"slack", L"discord",  L"telegram", L"whatsapp",   L"signal",   L"kakaotalk",       L"skype",
    L"outlook", L"thunderbird",     L"foxmail", L"mail",  L"kook",     L"oopz",     L"phone link", L"微信",     L"企业微信",        L"飞书",
    L"钉钉",    L"腾讯会议",        L"邮箱",    L"邮件",  L"网易邮箱", L"手机连接", L"聊天",
};

constexpr std::wstring_view kSystemNameRules[] = {
    L"7-zip",
    L"winrar",
    L"bandizip",
    L"nanazip",
    L"everything",
    L"listary",
    L"utools",
    L"powertoys",
    L"snipaste",
    L"pixpin",
    L"sharex",
    L"flameshot",
    L"faststone",
    L"greenshot",
    L"dism++",
    L"ccleaner",
    L"wiztree",
    L"spacesniffer",
    L"treesize",
    L"hwinfo",
    L"cpu-z",
    L"gpu-z",
    L"crystaldiskinfo",
    L"crystaldiskmark",
    L"aida64",
    L"msi afterburner",
    L"rufus",
    L"ventoy",
    L"vmware",
    L"virtualbox",
    L"qemu",
    L"sandboxie",
    L"process hacker",
    L"system informer",
    L"process explorer",
    L"process monitor",
    L"autoruns",
    L"regedit",
    L"registry editor",
    L"task manager",
    L"control panel",
    L"settings",
    L"calculator",
    L"camera",
    L"alarms & clock",
    L"clock",
    L"sound recorder",
    L"voice recorder",
    L"snipping tool",
    L"snip & sketch",
    L"pc manager",
    L"microsoft store",
    L"windows security",
    L"quick assist",
    L"remote desktop",
    L"bitwarden",
    L"1password",
    L"keepass",
    L"autohotkey",
    L"translucenttb",
    L"wallpaper engine",
    L"device manager",
    L"disk cleanup",
    L"resource monitor",
    L"performance monitor",
    L"event viewer",
    L"services",
    L"system information",
    L"character map",
    L"magnifier",
    L"narrator",
    L"on-screen keyboard",
    L"copilot",
    L"weather",
    L"news",
    L"maps",
    L"get help",
    L"feedback hub",
    L"nvidia",
    L"realtek",
    L"intel",
    L"amd radeon",
    L"dolby",
    L"计算器",
    L"相机",
    L"闹钟",
    L"时钟",
    L"录音机",
    L"截图",
    L"截屏",
    L"电脑管家",
    L"微软商店",
    L"应用商店",
    L"设置",
    L"控制面板",
    L"任务管理器",
    L"注册表",
    L"设备管理器",
    L"磁盘清理",
    L"磁盘管理",
    L"系统信息",
    L"远程桌面",
    L"安全中心",
    L"快速助手",
    L"天气",
    L"地图",
    L"新闻",
    L"压缩",
    L"解压缩",
    L"虚拟机",
    L"清理",
    L"壁纸",
    L"微信输入法",
    L"输入法",
};

constexpr CategoryRuleList kNameRuleTables[] = {
    {L"dev", kDevNameRules}, {L"office", kOfficeNameRules}, {L"media", kMediaNameRules},
    {L"web", kWebNameRules}, {L"system", kSystemNameRules}, {L"social", kSocialNameRules},
};

bool ContainsToken(std::span<const std::wstring_view> list, std::wstring_view value) { return std::ranges::find(list, value) != list.end(); }

std::wstring_view MatchExactInTables(std::wstring_view value, std::span<const CategoryRuleList> tables)
{
    if (value.empty())
        return {};
    for (const auto& table : tables)
        if (ContainsToken(table.rules, value))
            return table.preset;
    return {};
}

std::wstring_view MatchWordInTables(std::wstring_view text, std::span<const CategoryRuleList> tables)
{
    if (text.empty())
        return {};
    for (const auto& table : tables)
        for (const std::wstring_view rule : table.rules)
            if (HasCatalogWordToken(text, rule))
                return table.preset;
    return {};
}

bool IsAumidSep(wchar_t c) { return c == L'.' || c == L'_' || c == L'!' || c == L'\\' || c == L'/' || c == L'-' || c == L' '; }

bool MatchAumidToken(std::wstring_view text, std::wstring_view token)
{
    if (text.empty() || token.empty() || text.size() < token.size())
        return false;
    const bool checkRight = !IsAumidSep(token.back());
    for (size_t pos = text.find(token); pos != std::wstring_view::npos; pos = text.find(token, pos + 1)) {
        const bool leftOk = pos == 0 || IsAumidSep(text[pos - 1]);
        const size_t end = pos + token.size();
        const bool rightOk = !checkRight || end == text.size() || IsAumidSep(text[end]) || iswdigit(text[end]);
        if (leftOk && rightOk)
            return true;
    }
    return false;
}

std::wstring_view MatchAumidInTables(std::wstring_view aumid, std::wstring_view id)
{
    for (const auto& table : kAumidTables) {
        for (const std::wstring_view token : table.rules) {
            if (MatchAumidToken(aumid, token) || MatchAumidToken(id, token))
                return table.preset;
        }
    }
    return {};
}

std::wstring ExtractExeStem(const std::wstring& foldedTarget, const std::wstring& foldedId)
{
    auto stemFrom = [](const std::wstring& path) -> std::wstring {
        if (path.empty())
            return {};
        const size_t slash = path.find_last_of(L"\\/");
        std::wstring file = slash == std::wstring::npos ? path : path.substr(slash + 1);
        if (!file.ends_with(L".exe"))
            return {};
        file.resize(file.size() - 4);
        return file;
    };
    std::wstring stem = stemFrom(foldedTarget);
    return !stem.empty() ? stem : stemFrom(foldedId);
}

std::wstring ExtractHintDirectories(const std::wstring& foldedTarget, const std::wstring& foldedId, std::wstring_view startFolder)
{
    std::wstring hints;
    if (!startFolder.empty())
        hints = FoldCatalogText(std::wstring(startFolder));

    auto appendPathDir = [&](std::wstring_view path) {
        const size_t slash = path.find_last_of(L'\\');
        if (slash == std::wstring::npos)
            return;
        std::wstring_view dir = path.substr(0, slash);
        constexpr std::wstring_view kStartPrograms = L"\\start menu\\programs\\";
        if (const size_t sp = dir.find(kStartPrograms); sp != std::wstring_view::npos) {
            dir = dir.substr(sp + kStartPrograms.size());
        } else if (const size_t users = dir.find(L"\\users\\"); users != std::wstring_view::npos) {
            const size_t afterUser = dir.find(L'\\', users + 7);
            dir = afterUser == std::wstring_view::npos ? std::wstring_view{} : dir.substr(afterUser + 1);
            for (const std::wstring_view prefix : {L"appdata\\local\\", L"appdata\\roaming\\"})
                if (dir.starts_with(prefix))
                    dir.remove_prefix(prefix.size());
        }
        if (!dir.empty()) {
            if (!hints.empty())
                hints.push_back(L' ');
            hints.append(dir);
        }
    };

    appendPathDir(foldedTarget);
    if (foldedId.ends_with(L".lnk"))
        appendPathDir(foldedId);
    return hints;
}

std::wstring_view ClassifyBrowserPwa(std::wstring_view exeStem, const std::wstring& foldedArgs, const std::wstring& foldedAumid, const std::wstring& foldedId,
                                     const std::wstring& foldedName)
{
    if (!ContainsToken(kBrowserStems, exeStem))
        return {};
    const bool isWebApp = exeStem == L"chrome_proxy" || exeStem == L"msedge_proxy" || foldedArgs.find(L"--app=") != std::wstring::npos ||
                          foldedArgs.find(L"--app-id=") != std::wstring::npos || foldedAumid.find(L"_crx_") != std::wstring::npos ||
                          foldedAumid.find(L".crx_") != std::wstring::npos || foldedAumid.find(L"webapp") != std::wstring::npos ||
                          foldedId.find(L"_crx_") != std::wstring::npos || foldedId.find(L".crx_") != std::wstring::npos;
    if (!isWebApp)
        return {};
    if (const auto preset = MatchWordInTables(foldedArgs, kPwaRuleTables); !preset.empty())
        return preset;
    if (const auto preset = MatchWordInTables(foldedName, kPwaRuleTables); !preset.empty())
        return preset;
    if (const auto preset = MatchWordInTables(foldedName, kNameRuleTables); !preset.empty())
        return preset;
    return L"web";
}

} // namespace

std::vector<LaunchpadCategory> DefaultLaunchpadCategories()
{
    std::vector<LaunchpadCategory> out;
    out.reserve(std::size(kPresets));
    for (const PresetInfo& p : kPresets)
        out.push_back(LaunchpadCategory{std::wstring(p.id), std::wstring(p.preset), {}, {}, {}, {}, {}});
    return out;
}

const wchar_t* PresetCategoryTitleKey(std::wstring_view preset)
{
    for (const PresetInfo& p : kPresets)
        if (p.preset == preset)
            return p.titleKey;
    return L"";
}

std::wstring ClassifyLaunchpadPreset(const CatalogApp& app, std::wstring_view startFolder)
{
    const std::wstring foldedName = FoldCatalogText(app.name);
    const std::wstring foldedId = NormalizeCatalogPath(app.id);
    const std::wstring foldedAumid = FoldCatalogText(app.aumid);
    const std::wstring foldedTarget = NormalizeCatalogPath(app.target);
    const std::wstring foldedArgs = FoldCatalogText(app.args);
    const std::wstring exeStem = ExtractExeStem(foldedTarget, foldedId);

    if (const auto pwa = ClassifyBrowserPwa(exeStem, foldedArgs, foldedAumid, foldedId, foldedName); !pwa.empty())
        return std::wstring(pwa);
    if (const auto stem = MatchExactInTables(exeStem, kStemTables); !stem.empty())
        return std::wstring(stem);
    if (const auto aumid = MatchAumidInTables(foldedAumid, foldedId); !aumid.empty())
        return std::wstring(aumid);
    const std::wstring folderHints = ExtractHintDirectories(foldedTarget, foldedId, startFolder);
    if (const auto folder = MatchWordInTables(folderHints, kFolderHintTables); !folder.empty())
        return std::wstring(folder);
    if (const auto name = MatchWordInTables(foldedName, kNameRuleTables); !name.empty())
        return std::wstring(name);
    if (app.system || app.microsoft)
        return L"system";
    return {};
}

bool AppInLaunchpadCategory(const CatalogApp& app, std::wstring_view startFolder, const LaunchpadCategory& cat)
{
    const std::wstring normId = NormalizeCatalogPath(app.id);
    auto hasNorm = [&](const std::vector<std::wstring>& ids) {
        return !normId.empty() && std::ranges::any_of(ids, [&](const std::wstring& id) { return NormalizeCatalogPath(id) == normId; });
    };
    if (hasNorm(cat.pinned))
        return true;
    if (cat.preset.empty())
        return false;
    if (hasNorm(cat.excluded))
        return false;
    return ClassifyLaunchpadPreset(app, startFolder) == cat.preset;
}

} // namespace atrium
