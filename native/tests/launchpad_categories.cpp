#include "shell/app_catalog.h"
#include "shell/app_catalog_rules.h"
#include "shell/launchpad_categories.h"
#include "shell/launchpad_order.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace atrium;

namespace {

CatalogApp MakeExeApp(std::wstring name, std::wstring target, std::wstring args = {}, std::wstring aumid = {})
{
    CatalogApp app;
    app.name = std::move(name);
    app.id = target;
    app.target = std::move(target);
    app.args = std::move(args);
    app.aumid = std::move(aumid);
    return app;
}

CatalogApp MakeStoreApp(std::wstring name, std::wstring aumid, bool ms = false, bool sys = false)
{
    CatalogApp app;
    app.name = std::move(name);
    app.id = aumid;
    app.aumid = std::move(aumid);
    app.microsoft = ms;
    app.system = sys;
    return app;
}

TEST(LaunchpadCategoriesTest, PresetsMetadata)
{
    const auto defs = DefaultLaunchpadCategories();
    ASSERT_EQ(defs.size(), 6u) << "DefaultLaunchpadCategories returns 6 built-in categories";
    const wchar_t* expectedPresets[] = {L"office", L"dev", L"web", L"social", L"media", L"system"};
    const wchar_t* expectedIds[] = {L"preset:office", L"preset:dev", L"preset:web", L"preset:social", L"preset:media", L"preset:system"};
    const wchar_t* expectedKeys[] = {L"Productivity", L"Development", L"Internet", L"Communication", L"Media & Games", L"Utilities"};
    for (size_t i = 0; i < 6; ++i) {
        EXPECT_EQ(defs[i].id, expectedIds[i]) << "preset category id matches canonical order";
        EXPECT_EQ(defs[i].preset, expectedPresets[i]) << "preset category key matches canonical order";
        EXPECT_TRUE(defs[i].name.empty()) << "preset category name defaults to empty";
        EXPECT_EQ(std::wstring_view(PresetCategoryTitleKey(defs[i].preset)), expectedKeys[i]) << "PresetCategoryTitleKey matches expected key";
    }
    EXPECT_TRUE(std::wstring_view(PresetCategoryTitleKey(L"unknown")).empty()) << "unknown preset title key is empty";
}

TEST(LaunchpadCategoriesTest, ClassifierCuratedApps)
{
    struct Case {
        CatalogApp app;
        std::wstring startFolder;
        std::wstring expected;
        const char* label;
    };

    const Case cases[] = {
        // Office / Productivity (Win32, Store, Chinese, PWA)
        {MakeExeApp(L"Word", L"C:\\Program Files\\Microsoft Office\\root\\Office16\\WINWORD.EXE"), L"", L"office", "winword"},
        {MakeExeApp(L"Excel", L"C:\\Program Files\\Microsoft Office\\root\\Office16\\EXCEL.EXE"), L"", L"office", "excel"},
        {MakeExeApp(L"WPS Office", L"C:\\Users\\u\\AppData\\Local\\Kingsoft\\WPS Office\\ksolaunch.exe"), L"", L"office", "wps"},
        {MakeExeApp(L"Notion", L"C:\\Users\\u\\AppData\\Local\\Programs\\Notion\\Notion.exe"), L"", L"office", "notion"},
        {MakeExeApp(L"Obsidian", L"C:\\Users\\u\\AppData\\Local\\Obsidian\\Obsidian.exe"), L"", L"office", "obsidian"},
        {MakeExeApp(L"Typora", L"C:\\Program Files\\Typora\\Typora.exe"), L"", L"office", "typora"},
        {MakeExeApp(L"XMind", L"C:\\Program Files\\XMind\\XMind.exe"), L"", L"office", "xmind"},
        {MakeExeApp(L"Foxit PDF Reader", L"C:\\Program Files (x86)\\Foxit Software\\FoxitPDFReader.exe"), L"", L"office", "foxit"},
        {MakeExeApp(L"Adobe Acrobat", L"C:\\Program Files\\Adobe\\Acrobat DC\\Acrobat\\Acrobat.exe"), L"", L"office", "acrobat"},
        {MakeStoreApp(L"Notepad", L"Microsoft.WindowsNotepad_8wekyb3d8bbwe!App", true), L"", L"office", "store notepad"},
        {MakeStoreApp(L"Microsoft To Do", L"Microsoft.Todos_8wekyb3d8bbwe!App", true), L"", L"office", "store todo"},
        {MakeStoreApp(L"有道词典", L"Youdao.Custom", false), L"", L"office", "chinese youdao dict"},
        {MakeExeApp(L"Google Docs", L"C:\\Program Files\\Google\\Chrome\\Application\\chrome_proxy.exe", L"--app=https://docs.google.com/document/u/0/"), L"",
         L"office", "pwa docs.google"},
        {MakeExeApp(L"Overleaf", L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe", L"--app=https://www.overleaf.com/project"), L"",
         L"office", "pwa overleaf"},

        // Development
        {MakeExeApp(L"Visual Studio Code", L"C:\\Users\\u\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe"), L"", L"dev", "vscode"},
        {MakeExeApp(L"Cursor", L"C:\\Users\\u\\AppData\\Local\\Programs\\cursor\\Cursor.exe"), L"", L"dev", "cursor"},
        {MakeExeApp(L"PyCharm", L"C:\\Program Files\\JetBrains\\PyCharm\\bin\\pycharm64.exe"), L"JetBrains", L"dev", "pycharm"},
        {MakeExeApp(L"Visual Studio 2022", L"D:\\Microsoft\\Common7\\IDE\\devenv.exe"), L"", L"dev", "devenv"},
        {MakeExeApp(L"Git Bash", L"C:\\Program Files\\Git\\git-bash.exe"), L"Git", L"dev", "git-bash"},
        {MakeExeApp(L"Docker Desktop", L"C:\\Program Files\\Docker\\Docker\\Docker Desktop.exe"), L"", L"dev", "docker desktop"},
        {MakeExeApp(L"Postman", L"C:\\Users\\u\\AppData\\Local\\Postman\\Postman.exe"), L"", L"dev", "postman"},
        {MakeExeApp(L"DBeaver", L"C:\\Program Files\\DBeaver\\dbeaver.exe"), L"", L"dev", "dbeaver"},
        {MakeStoreApp(L"终端", L"Microsoft.WindowsTerminal_8wekyb3d8bbwe!App", true), L"", L"dev", "store terminal"},
        {MakeStoreApp(L"Ubuntu 22.04 LTS", L"CanonicalGroupLimited.Ubuntu22.04LTS_79rhkp1fndgsc!ubuntu2204"), L"", L"dev", "wsl ubuntu"},
        {MakeExeApp(L"Custom IDE Helper", L"C:\\Tools\\custom_helper.exe"), L"JetBrains", L"dev", "startFolder jetbrains"},
        {MakeStoreApp(L"微信开发者工具", L"Tencent.WeChatDev"), L"", L"dev", "chinese wechat devtools"},
        {MakeExeApp(L"GitHub", L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge_proxy.exe", L"--app-id=mjoklplbddabcmpepnokjaffbmgbkkgg",
                    L"MSEdge._crx_mjoklplbddabcmpepnokjaffbmgbkkgg"),
         L"", L"dev", "pwa github by app-id + name"},
        {MakeExeApp(L"Local Dev", L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", L"--app=http://localhost:5173"), L"", L"dev", "pwa localhost"},

        // Internet / Web
        {MakeExeApp(L"Microsoft Edge", L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe"), L"", L"web", "edge"},
        {MakeExeApp(L"Google Chrome", L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", L"--profile-directory=Default"), L"", L"web",
         "chrome profile shortcut is web"},
        {MakeExeApp(L"Mozilla Firefox", L"C:\\Program Files\\Mozilla Firefox\\firefox.exe"), L"", L"web", "firefox"},
        {MakeExeApp(L"Clash Verge", L"C:\\Program Files\\Clash Verge\\clash-verge.exe"), L"", L"web", "clash-verge"},
        {MakeExeApp(L"qBittorrent", L"C:\\Program Files\\qBittorrent\\qbittorrent.exe"), L"", L"web", "qbittorrent"},
        {MakeExeApp(L"百度网盘", L"C:\\Users\\u\\AppData\\Roaming\\baidu\\BaiduNetdisk\\BaiduNetdisk.exe"), L"", L"web", "baidunetdisk"},
        {MakeExeApp(L"ToDesk", L"C:\\Program Files\\ToDesk\\ToDesk.exe"), L"", L"web", "todesk"},
        {MakeExeApp(L"Random Site", L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge_proxy.exe", L"--app=https://example.org/portal"), L"",
         L"web", "pwa fallback to web"},
        {MakeStoreApp(L"QQ浏览器", L"Tencent.CustomBrowser"), L"", L"web", "chinese qq browser"},

        // Communication / Social
        {MakeExeApp(L"微信", L"C:\\Program Files\\Tencent\\WeChat\\WeChat.exe"), L"", L"social", "wechat"},
        {MakeExeApp(L"QQ", L"C:\\Program Files\\Tencent\\QQNT\\QQ.exe"), L"", L"social", "qq"},
        {MakeExeApp(L"飞书", L"C:\\Users\\u\\AppData\\Local\\Feishu\\Feishu.exe"), L"", L"social", "feishu"},
        {MakeExeApp(L"Discord", L"C:\\Users\\u\\AppData\\Local\\Discord\\app-1.0\\Discord.exe"), L"", L"social", "discord"},
        {MakeStoreApp(L"Telegram Desktop", L"TelegramMessengerLLP.TelegramDesktop_t4vj0pshhgkwm!App"), L"", L"social", "store telegram"},
        {MakeStoreApp(L"WhatsApp", L"5319275A.WhatsAppDesktop_cv1g1gvanyjgm!App"), L"", L"social", "store whatsapp"},
        {MakeStoreApp(L"Outlook", L"Microsoft.OutlookForWindows_8wekyb3d8bbwe!App", true), L"", L"social", "store outlook"},
        {MakeStoreApp(L"Microsoft Teams", L"MSTeams_8wekyb3d8bbwe!MSTeams"), L"", L"social", "store msteams"},
        {MakeExeApp(L"Outlook Web", L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", L"--app=https://outlook.office.com/mail/"), L"", L"social",
         "pwa outlook.office.com"},

        // Media & Games
        {MakeStoreApp(L"Spotify", L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify"), L"", L"media", "store spotify"},
        {MakeExeApp(L"网易云音乐", L"C:\\Program Files (x86)\\Netease\\CloudMusic\\cloudmusic.exe"), L"", L"media", "cloudmusic"},
        {MakeStoreApp(L"QQ音乐", L"Tencent.CustomMusic"), L"", L"media", "chinese qq music"},
        {MakeExeApp(L"PotPlayer", L"C:\\Program Files\\DAUM\\PotPlayer\\PotPlayerMini64.exe"), L"", L"media", "potplayer"},
        {MakeExeApp(L"Steam", L"C:\\Program Files (x86)\\Steam\\steam.exe"), L"", L"media", "steam"},
        {MakeExeApp(L"原神", L"D:\\Games\\Genshin Impact\\yuanshen.exe"), L"", L"media", "genshin"},
        {MakeExeApp(L"OBS Studio", L"C:\\Program Files\\obs-studio\\bin\\64bit\\obs64.exe"), L"", L"media", "obs64"},
        {MakeExeApp(L"Adobe Photoshop", L"C:\\Program Files\\Adobe\\Photoshop\\Photoshop.exe"), L"", L"media", "photoshop"},
        {MakeStoreApp(L"照片", L"Microsoft.Windows.Photos_8wekyb3d8bbwe!App", true), L"", L"media", "store photos"},
        {MakeStoreApp(L"Clipchamp", L"Clipchamp.Clipchamp_yxz26nhyzhsrt!App", true), L"", L"media", "store clipchamp"},
        {MakeStoreApp(L"哔哩哔哩", L"Bilibili.BilibiliPC_12345!App"), L"", L"media", "store bilibili"},
        {MakeExeApp(L"QQ Music Web", L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe", L"--app=https://y.qq.com/"), L"", L"media",
         "pwa y.qq is media not social"},

        // Utilities / System
        {MakeExeApp(L"7-Zip File Manager", L"C:\\Program Files\\7-Zip\\7zFM.exe"), L"7-Zip", L"system", "7zfm"},
        {MakeExeApp(L"Everything", L"C:\\Program Files\\Everything\\Everything.exe"), L"", L"system", "everything"},
        {MakeExeApp(L"Snipaste", L"C:\\Tools\\Snipaste\\Snipaste.exe"), L"", L"system", "snipaste"},
        {MakeExeApp(L"VMware Workstation", L"C:\\Program Files (x86)\\VMware\\VMware Workstation\\vmware.exe"), L"", L"system", "vmware"},
        {MakeExeApp(L"Bitwarden", L"C:\\Users\\u\\AppData\\Local\\Programs\\Bitwarden\\Bitwarden.exe"), L"", L"system", "bitwarden"},
        {MakeStoreApp(L"计算器", L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App", true), L"", L"system", "store calculator"},
        {MakeStoreApp(L"相机", L"Microsoft.WindowsCamera_8wekyb3d8bbwe!App", false, true), L"", L"system", "store camera"},
        {MakeStoreApp(L"设置", L"windows.immersivecontrolpanel_cw5n1h2txyewy!microsoft.windows.immersivecontrolpanel", false, true), L"", L"system",
         "settings"},
        {MakeStoreApp(L"PowerToys", L"Microsoft.PowerToys_8wekyb3d8bbwe!App"), L"", L"system", "store powertoys"},
        {MakeExeApp(L"Unknown Accessory", L"C:\\Tools\\acc.exe"), L"Windows Accessories", L"system", "startFolder Windows Accessories"},
        {MakeExeApp(L"系统小工具", L"C:\\Tools\\helper.exe"), L"系统工具", L"system", "chinese startFolder 系统工具"},
        {MakeStoreApp(L"OEM Control Center", L"Vendor.ControlCenter", false, true), L"", L"system", "system flag fallback"},
        {MakeStoreApp(L"Microsoft Helper", L"Microsoft.CustomHelper", true, false), L"", L"system", "microsoft flag fallback"},
    };

    for (const auto& c : cases) {
        const std::wstring actual = ClassifyLaunchpadPreset(c.app, c.startFolder);
        EXPECT_EQ(actual, c.expected) << c.label;
    }
    EXPECT_GE(std::size(cases), 40u) << "classifier test covers 40+ apps across all 6 categories";
}

TEST(LaunchpadCategoriesTest, FalsePositivesAndUnknown)
{
    const CatalogApp unknown = MakeExeApp(L"Acme Widget", L"C:\\Program Files\\Acme\\widget.exe");
    EXPECT_TRUE(ClassifyLaunchpadPreset(unknown).empty()) << "unknown app returns empty preset";

    const CatalogApp barcode = MakeExeApp(L"Barcode Scanner", L"C:\\Program Files\\Scanner\\barcode.exe");
    EXPECT_TRUE(ClassifyLaunchpadPreset(barcode).empty()) << "barcode does not falsely match 'code'";

    const CatalogApp hotspot = MakeExeApp(L"Hotspot Shield", L"C:\\Program Files\\Hotspot\\hotspot.exe");
    EXPECT_TRUE(ClassifyLaunchpadPreset(hotspot).empty()) << "hotspot does not falsely match 'pot'";

    const CatalogApp thumbnail = MakeExeApp(L"Thumbnail Generator", L"C:\\Program Files\\Thumb\\thumb.exe");
    EXPECT_TRUE(ClassifyLaunchpadPreset(thumbnail).empty()) << "thumbnail does not falsely match 'mail'";

    const CatalogApp archive = MakeExeApp(L"Archive Inspector", L"C:\\Program Files\\Inspector\\inspector.exe");
    EXPECT_TRUE(ClassifyLaunchpadPreset(archive).empty()) << "archive does not falsely match 'arc'";

    const CatalogApp userGame = MakeExeApp(L"Acme Tool", L"C:\\Users\\Game\\AppData\\Local\\Programs\\Acme\\acme.exe");
    EXPECT_TRUE(ClassifyLaunchpadPreset(userGame).empty()) << "username 'Game' in path does not trigger media";

    const CatalogApp wetypeIme = MakeExeApp(L"微信输入法", L"C:\\Program Files\\WeType\\wetype.exe");
    EXPECT_EQ(ClassifyLaunchpadPreset(wetypeIme), L"system") << "WeType IME classifies as system, not social";

    const CatalogApp weread = MakeExeApp(L"微信读书", L"C:\\Program Files\\WeRead\\weread.exe");
    EXPECT_EQ(ClassifyLaunchpadPreset(weread), L"office") << "WeRead classifies as office, not social";

    const CatalogApp arcPwa = MakeExeApp(L"Linear", L"Arc\\arc.exe", L"--app=https://github.com/atrium", L"");
    EXPECT_EQ(ClassifyLaunchpadPreset(arcPwa), L"dev") << "Arc PWA classifies GitHub to dev";
}

TEST(LaunchpadCategoriesTest, MultiCategoryMembership)
{
    const CatalogApp vscode = MakeExeApp(L"Visual Studio Code", L"C:\\Users\\u\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe");
    LaunchpadCategory devCat{L"preset:dev", L"dev", L"", {}, {}, {}, {}};
    LaunchpadCategory officeCat{L"preset:office", L"office", L"", {}, {}, {vscode.id}, {}};
    LaunchpadCategory customCat{L"cat:1", L"", L"Favorites", {}, {}, {vscode.id}, {}};

    EXPECT_TRUE(AppInLaunchpadCategory(vscode, L"", devCat)) << "vscode auto-classified in dev";
    EXPECT_TRUE(AppInLaunchpadCategory(vscode, L"", officeCat)) << "vscode also in office when pinned";
    EXPECT_TRUE(AppInLaunchpadCategory(vscode, L"", customCat)) << "vscode in custom category when pinned";

    devCat.excluded.push_back(vscode.id);
    EXPECT_FALSE(AppInLaunchpadCategory(vscode, L"", devCat)) << "excluded removes vscode from preset:dev";

    devCat.pinned.push_back(vscode.id);
    EXPECT_TRUE(AppInLaunchpadCategory(vscode, L"", devCat)) << "pinned wins over excluded";

    const CatalogApp other = MakeExeApp(L"Other", L"C:\\Other\\other.exe");
    EXPECT_FALSE(AppInLaunchpadCategory(other, L"", customCat)) << "custom category rejects unpinned apps";
}

TEST(LaunchpadCategoriesTest, CategoriesLayoutPersistenceAndClamp)
{
    LaunchpadLayout legacy;
    EXPECT_TRUE(ParseLaunchpadLayoutJson(LR"({"order":["A","B","#system"]})", legacy)) << "parses legacy layout";
    EXPECT_TRUE(!legacy.categoriesInitialized && legacy.categories.empty()) << "legacy JSON leaves categoriesInitialized=false";
    EXPECT_EQ(SerializeLaunchpadLayoutJson(legacy).find(L"categories"), std::wstring::npos) << "legacy layout serialization omits categories key";

    LaunchpadLayout emptyCats;
    EXPECT_TRUE(ParseLaunchpadLayoutJson(LR"({"order":[],"categories":[]})", emptyCats)) << "parses empty categories array";
    EXPECT_TRUE(emptyCats.categoriesInitialized && emptyCats.categories.empty()) << "empty categories key sets categoriesInitialized=true";
    EXPECT_NE(SerializeLaunchpadLayoutJson(emptyCats).find(L"\"categories\":[]"), std::wstring::npos)
        << "initialized empty categories still serializes categories array";

    LaunchpadLayout l;
    l.categoriesInitialized = true;
    l.hidden = {L"HiddenApp"};
    l.folders = {{L"folder:1", L"RootFolder", {L"AppR1"}}};
    l.categories = {
        {L"", L"office", L"EmptyIdDropped", {}, {}, {}, {}},
        {L"preset:office",
         L"office",
         L"",
         {L"folder:2", L"AppA", L"HiddenApp", L"AppA"},
         {{L"folder:2", L"OfficeF", {L"SharedApp", L"AppB", L"HiddenApp", L"SharedApp"}}, {L"folder:1", L"CollidesWithRoot", {L"AppC"}}},
         {L"AppP", L"", L"folder:9", L"#system", L"HiddenApp", L"AppP"},
         {L"AppP", L"AppE", L"", L"AppE"}},
        {L"preset:office", L"office", L"DuplicateCategoryDropped", {}, {}, {}, {}},
        {L"cat:3", L"", L"Custom", {L"folder:5"}, {{L"folder:5", L"CustomF", {L"SharedApp", L"AppD"}}}, {L"AppX"}, {}},
    };
    l.Clamp();

    ASSERT_EQ(l.categories.size(), 2u) << "Clamp drops empty/duplicate category IDs";
    const auto& c0 = l.categories[0];
    EXPECT_EQ(c0.id, L"preset:office") << "first category kept";
    EXPECT_EQ(c0.order, (std::vector<std::wstring>{L"folder:2", L"AppA"})) << "category order sanitized";
    ASSERT_TRUE(c0.folders.size() == 1 && c0.folders[0].id == L"folder:2") << "root folder:1 collision dropped in category";
    EXPECT_EQ(c0.folders[0].apps, (std::vector<std::wstring>{L"SharedApp", L"AppB"})) << "category folder apps sanitized";
    EXPECT_EQ(c0.pinned, (std::vector<std::wstring>{L"AppP"})) << "category pinned sanitized";
    EXPECT_EQ(c0.excluded, (std::vector<std::wstring>{L"AppE"})) << "pinned wins over excluded and excluded sanitized";

    const auto& c1 = l.categories[1];
    ASSERT_EQ(c1.folders.size(), 1u) << "same app allowed in folders across different categories";
    EXPECT_EQ(c1.folders[0].apps, (std::vector<std::wstring>{L"SharedApp", L"AppD"})) << "same app allowed in folders across different categories";
    EXPECT_EQ(l.NewCategoryId(), L"cat:4") << "NewCategoryId increments past cat:3";
    EXPECT_EQ(l.NewFolderId(), L"folder:6") << "NewFolderId scans root and all category folders";

    // Cap count at 32
    LaunchpadLayout capped;
    for (int i = 1; i <= 40; ++i)
        capped.categories.push_back({L"cat:" + std::to_wstring(i), L"", L"C", {}, {}, {}, {}});
    capped.Clamp();
    EXPECT_EQ(capped.categories.size(), 32u) << "Clamp caps categories at 32";

    // Round trip
    const std::wstring json = SerializeLaunchpadLayoutJson(l);
    LaunchpadLayout parsed;
    EXPECT_TRUE(ParseLaunchpadLayoutJson(json, parsed)) << "round-trip JSON parses cleanly";
    ASSERT_TRUE(parsed.categoriesInitialized && parsed.categories.size() == 2) << "round-trip preserves categoriesInitialized and categories";
    ASSERT_TRUE(parsed.categories[0].folders.size() == 1 && parsed.categories[0].folders[0].name == L"OfficeF") << "round-trip preserves per-category folders";
    EXPECT_TRUE(parsed.categories[0].pinned == c0.pinned && parsed.categories[0].excluded == c0.excluded) << "round-trip preserves pinned and excluded";
    EXPECT_TRUE(parsed.categories[1].id == L"cat:3" && parsed.categories[1].name == L"Custom") << "round-trip preserves custom category metadata";

    // customApps round-trip, case-insensitive deduplication, and empty omission.
    EXPECT_EQ(json.find(L"customApps"), std::wstring::npos) << "empty customApps omitted from serialized JSON";
    l.customApps = {
        {L"D:\\Portable\\MyApp.exe", L"My App"},
        {L"d:\\portable\\myapp.exe", L"Duplicate"},
        {L"", L"EmptyPathDropped"},
        {L"D:\\Portable\\Tool.lnk", L"Tool"},
    };
    l.Clamp();
    ASSERT_EQ(l.customApps.size(), 2u);
    const std::wstring customJson = SerializeLaunchpadLayoutJson(l);
    LaunchpadLayout customParsed;
    ASSERT_TRUE(ParseLaunchpadLayoutJson(customJson, customParsed));
    ASSERT_EQ(customParsed.customApps.size(), 2u);
    EXPECT_EQ(customParsed.customApps[0].path, L"D:\\Portable\\MyApp.exe");
    EXPECT_EQ(customParsed.customApps[0].name, L"My App");
    EXPECT_EQ(customParsed.customApps[1].path, L"D:\\Portable\\Tool.lnk");
    EXPECT_EQ(customParsed.customApps[1].name, L"Tool");

    // Slash/case normalization, malformed customApps entries, omitted empty "name", and 256-entry cap.
    LaunchpadLayout slashCase;
    slashCase.hidden = {L"D:\\Apps\\Hidden.exe"};
    slashCase.customApps = {
        {L"D:/Portable/SlashTool.exe", L""},
        {L"d:\\portable\\slashtool.exe", L"DupDifferentSlash"},
    };
    slashCase.order = {L"d:/apps/hidden.exe", L"D:\\Apps\\Visible.exe", L"d:/apps/visible.exe"};
    slashCase.Clamp();
    ASSERT_EQ(slashCase.customApps.size(), 1u) << "customApps dedup treats / and \\ as equivalent";
    EXPECT_EQ(slashCase.order, (std::vector<std::wstring>{L"D:\\Apps\\Visible.exe"})) << "SanitizeOrder folds case and slashes";
    const std::wstring noNameJson = SerializeLaunchpadLayoutJson(slashCase);
    EXPECT_EQ(noNameJson.find(L"\"name\""), std::wstring::npos) << "empty custom app name is omitted from JSON";

    LaunchpadLayout malformed;
    const std::wstring badJson = LR"({"order":[],"customApps":[123,{"name":"MissingPath"},{"path":42},{"path":"C:\\Ok\\App.exe","name":99}]})";
    EXPECT_TRUE(ParseLaunchpadLayoutJson(badJson, malformed));
    ASSERT_EQ(malformed.customApps.size(), 1u);
    EXPECT_EQ(malformed.customApps[0].path, L"C:\\Ok\\App.exe");
    EXPECT_TRUE(malformed.customApps[0].name.empty());

    EXPECT_TRUE(ParseLaunchpadLayoutJson(LR"({"order":[],"customApps":"not-an-array"})", malformed));
    EXPECT_TRUE(malformed.customApps.empty());

    LaunchpadLayout maxCustom;
    for (int i = 0; i < 270; ++i)
        maxCustom.customApps.push_back({L"C:\\Custom\\App" + std::to_wstring(i) + L".exe", L""});
    maxCustom.Clamp();
    EXPECT_EQ(maxCustom.customApps.size(), 256u) << "Clamp caps customApps at 256 entries";
}

TEST(LaunchpadCategoriesTest, BuildCustomCatalogAppFormats)
{
    const CatalogApp exeApp = BuildCustomCatalogApp(L"C:\\Portable\\FastCopy.exe");
    EXPECT_EQ(exeApp.id, L"C:\\Portable\\FastCopy.exe");
    EXPECT_EQ(exeApp.target, L"C:\\Portable\\FastCopy.exe");
    EXPECT_EQ(exeApp.name, L"FastCopy");
    EXPECT_FALSE(exeApp.searchOnly);

    const CatalogApp scriptApp = BuildCustomCatalogApp(L"D:\\Scripts\\launch.bat");
    EXPECT_EQ(scriptApp.name, L"launch");
    EXPECT_EQ(scriptApp.target, L"D:\\Scripts\\launch.bat");

    const CatalogApp overrideApp = BuildCustomCatalogApp(L"D:\\Tools\\tool.cmd", L"Custom Tool");
    EXPECT_EQ(overrideApp.name, L"Custom Tool");

    const CatalogApp dotFileApp = BuildCustomCatalogApp(L"D:\\Tools\\.hidden");
    EXPECT_EQ(dotFileApp.name, L".hidden");
    EXPECT_EQ(dotFileApp.target, L"D:\\Tools\\.hidden");

    const CatalogApp cachedUnc = BuildCachedCustomCatalogApp(L"\\\\fileserver\\Share\\Portable.exe");
    EXPECT_EQ(cachedUnc.id, L"\\\\fileserver\\Share\\Portable.exe");
    EXPECT_EQ(cachedUnc.name, L"Portable");
    const CatalogLaunchSpec uncSpec = BuildCatalogLaunchSpec(cachedUnc);
    EXPECT_TRUE(uncSpec.isExecutable) << "UNC path launches as filesystem executable rather than shell:AppsFolder";
    EXPECT_EQ(uncSpec.target, L"\\\\fileserver\\Share\\Portable.exe");
    EXPECT_EQ(uncSpec.workingDirectory, L"\\\\fileserver\\Share");

    // Category pin/exclusion matching + resolved custom .lnk identity round-trip for Stage Manager.
    const LaunchpadCategory cat{L"cat:1", L"office", L"Office", {}, {}, {L"d:/portable/myapp.exe"}, {L"D:\\Program Files\\Word\\winword.exe"}};
    const CatalogApp pinnedUpper = MakeExeApp(L"MyApp", L"D:\\Portable\\MyApp.exe");
    const CatalogApp excludedSlash = MakeExeApp(L"Microsoft Word", L"d:/program files/word/winword.exe");
    EXPECT_TRUE(AppInLaunchpadCategory(pinnedUpper, L"", cat));
    EXPECT_FALSE(AppInLaunchpadCategory(excludedSlash, L"", cat));

    LaunchpadLayout shortcutLayout;
    shortcutLayout.customApps.push_back(
        {L"C:\\Users\\Demo\\Desktop\\MyTool.lnk", L"My Tool", L"D:\\Apps\\MyTool\\tool.exe", L"--profile=work", L"Vendor.MyTool", L"D:\\Apps\\MyTool"});
    const std::wstring shortcutJson = SerializeLaunchpadLayoutJson(shortcutLayout);
    LaunchpadLayout shortcutParsed;
    ASSERT_TRUE(ParseLaunchpadLayoutJson(shortcutJson, shortcutParsed));
    ASSERT_EQ(shortcutParsed.customApps.size(), 1u);
    const CatalogApp restoredShortcut =
        BuildCachedCustomCatalogApp(shortcutParsed.customApps[0].path, shortcutParsed.customApps[0].name, shortcutParsed.customApps[0].target,
                                    shortcutParsed.customApps[0].args, shortcutParsed.customApps[0].aumid, shortcutParsed.customApps[0].workDir);
    EXPECT_EQ(restoredShortcut.id, L"C:\\Users\\Demo\\Desktop\\MyTool.lnk");
    EXPECT_EQ(restoredShortcut.target, L"D:\\Apps\\MyTool\\tool.exe");
    EXPECT_EQ(restoredShortcut.args, L"--profile=work");
    EXPECT_EQ(restoredShortcut.aumid, L"Vendor.MyTool");
    EXPECT_EQ(restoredShortcut.workDir, L"D:\\Apps\\MyTool");
}

TEST(LaunchpadCategoriesTest, DropIntoCategoryClampInvalidationAndEmptyFolderCleanup)
{
    LaunchpadLayout layout;
    layout.categoriesInitialized = true;
    layout.categories = {
        {L"", L"", L"InvalidEmptyIdTriggersClampRebuild", {}, {}, {}, {}},
        {L"preset:office", L"office", L"", {L"folder:1"}, {{L"folder:1", L"Docs", {L"C:\\Apps\\OnlyApp.exe"}}}, {L"C:\\Apps\\OnlyApp.exe"}, {}},
        {L"cat:2", L"", L"Work", {L"C:\\Apps\\Other.exe"}, {}, {L"C:\\Apps\\Other.exe"}, {}},
    };

    // Simulate DropIntoCategory: capture target ID before mutations and Clamp(),
    // then move OnlyApp out of folder:1 in preset:office into cat:2.
    const size_t dstIdx = 2;
    const std::wstring targetCatId = layout.categories[dstIdx].id;
    const std::wstring movedId = L"C:\\Apps\\OnlyApp.exe";
    {
        LaunchpadCategory& dst = layout.categories[dstIdx];
        dst.pinned.push_back(movedId);
        dst.order.push_back(movedId);
    }
    LaunchpadCategory& src = layout.categories[1];
    std::erase(src.pinned, movedId);
    src.folders.front().apps.clear();
    std::erase(src.order, std::wstring(L"folder:1"));
    src.excluded.push_back(movedId);

    // Clamp() drops the invalid empty-id category and rebuilds layout.categories,
    // invalidating any earlier LaunchpadCategory& reference into layout.categories.
    layout.Clamp();

    EXPECT_EQ(targetCatId, L"cat:2") << "copied targetCatId stays valid after Clamp rebuilds categories";
    ASSERT_EQ(layout.categories.size(), 2u) << "invalid empty category dropped during Clamp";
    EXPECT_EQ(layout.categories[0].id, L"preset:office");
    EXPECT_TRUE(layout.categories[0].folders.empty()) << "empty custom folder removed by Clamp";
    EXPECT_TRUE(layout.categories[0].order.empty()) << "source category order cleaned up";
    EXPECT_EQ(layout.categories[0].excluded, (std::vector<std::wstring>{movedId}));
    EXPECT_EQ(layout.categories[1].id, targetCatId);
    EXPECT_EQ(layout.categories[1].pinned, (std::vector<std::wstring>{L"C:\\Apps\\Other.exe", movedId}));
    EXPECT_EQ(layout.categories[1].order, (std::vector<std::wstring>{L"C:\\Apps\\Other.exe", movedId}));
}

} // namespace
