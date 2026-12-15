// Verifies AppCatalog::PrepareQuery + MatchesPrepared parity against AppCatalog::Matches.
#include "localization.h"
#include "shell/app_catalog.h"

#include <gtest/gtest.h>

#include <vector>

namespace {

class LanguageGuard {
public:
    explicit LanguageGuard(const std::wstring& lang) { atrium::SetLanguage(lang); }
    ~LanguageGuard() { atrium::SetLanguage(L"auto"); }
    LanguageGuard(const LanguageGuard&) = delete;
    LanguageGuard& operator=(const LanguageGuard&) = delete;
};

TEST(SearchQueryTest, PreparedQueryParityAndMatching)
{
    using namespace atrium;
    const LanguageGuard guard(L"en");

    const std::vector<CatalogApp> apps = {
        {L"微信", L"WeChat.exe", L"", L"C:\\Program Files\\Tencent\\WeChat\\WeChat.exe"},
        {L"计算器", L"Microsoft.WindowsCalculator_8wekyb3d8bbwe!App", L"", L""},
        {L"Notepad", L"C:\\Windows\\notepad.exe", L"", L"C:\\Windows\\notepad.exe"},
        {L"Visual Studio Code", L"VSCode", L"", L"D:\\Apps\\VSCode\\Code.exe"},
    };
    const std::vector<std::wstring> queries = {L"", L"wx", L"WX", L"calc", L"ca", L"notepad", L"note", L"cod", L"vs", L"exe", L"xy", L"微信"};

    for (const auto& q : queries) {
        const AppCatalog::PreparedQuery pq = AppCatalog::PrepareQuery(q);
        for (const auto& app : apps)
            EXPECT_EQ(AppCatalog::MatchesPrepared(app, pq), AppCatalog::Matches(app, q)) << "PreparedQuery matches original Matches()";
    }
    EXPECT_TRUE(AppCatalog::MatchesPrepared(apps[0], AppCatalog::PrepareQuery(L"wx"))) << "Chinese initials match works";
    EXPECT_TRUE(AppCatalog::MatchesPrepared(apps[1], AppCatalog::PrepareQuery(L"calc"))) << "package tail match (>=3 chars) works";
    EXPECT_FALSE(AppCatalog::MatchesPrepared(apps[2], AppCatalog::PrepareQuery(L"ex"))) << "<3 char query does not match extension tail";
}

} // namespace
