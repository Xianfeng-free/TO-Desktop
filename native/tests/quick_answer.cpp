#include "shell/quick_answer.h"

#include <gtest/gtest.h>

using namespace atrium::quick;

TEST(QuickAnswerTest, CalculatesArithmetic)
{
    EXPECT_DOUBLE_EQ(*Calculate(L"12*(3+4)"), 84);
    EXPECT_DOUBLE_EQ(*Calculate(L"2^10"), 1024);
    EXPECT_DOUBLE_EQ(*Calculate(L"2**3^2"), 512); // right to left
    EXPECT_DOUBLE_EQ(*Calculate(L"-3 + 5"), 2);
    EXPECT_DOUBLE_EQ(*Calculate(L"１２×３"), 36); // full width, as an input method types it
    EXPECT_DOUBLE_EQ(*Calculate(L"1,000/8"), 125);
    EXPECT_NEAR(*Calculate(L"sqrt(2)"), 1.41421356, 1e-8);
    EXPECT_NEAR(*Calculate(L"sin(30)"), 0.5, 1e-12); // degrees
    EXPECT_NEAR(*Calculate(L"2*pi"), 6.28318531, 1e-8);
}

TEST(QuickAnswerTest, LeavesWhatIsNotArithmetic)
{
    EXPECT_FALSE(Calculate(L"42"));       // a lone number: a search
    EXPECT_FALSE(Calculate(L"kernel32")); // a name
    EXPECT_FALSE(Calculate(L"1/0"));
    EXPECT_FALSE(Calculate(L"sqrt(-1)"));
    EXPECT_FALSE(Calculate(L"(1+2"));
    EXPECT_FALSE(Calculate(L"5 km"));
    EXPECT_FALSE(Calculate(std::wstring(500, L'(')));
}

TEST(QuickAnswerTest, FormatsAsWritten)
{
    EXPECT_EQ(FormatNumber(0.1 + 0.2), L"0.3");
    EXPECT_EQ(FormatNumber(84), L"84");
    EXPECT_EQ(FormatNumber(-2.5), L"-2.5");
    EXPECT_EQ(FormatNumber(1.0 / 3), L"0.3333333333");
    EXPECT_EQ(FormatNumber(1e20), L"1e+20");
}

TEST(QuickAnswerTest, ConvertsUnits)
{
    auto first = [](const wchar_t* q) {
        const auto a = Answers(q);
        return a.empty() ? std::wstring() : a.front().value;
    };
    EXPECT_EQ(first(L"5 km"), L"3.10686 mi");
    EXPECT_EQ(first(L"5km to m"), L"5000 m");
    EXPECT_EQ(first(L"100 c"), L"212 °F");
    EXPECT_EQ(first(L"72 F to C"), L"22.2222 °C");
    EXPECT_EQ(first(L"3斤转kg"), L"1.5 kg");
    EXPECT_EQ(first(L"1.5 GB in MB"), L"1536 MB");
    EXPECT_EQ(first(L"5 in to cm"), L"12.7 cm");
    EXPECT_EQ(first(L"90 min"), L"1.5 h");
    EXPECT_TRUE(Answers(L"5 km to kg").empty()); // not the same kind of thing
    EXPECT_TRUE(Answers(L"5 apples").empty());
    EXPECT_TRUE(Answers(L"report").empty());
    EXPECT_EQ(Answers(L"12*(3+4)").front().value, L"84");
}
