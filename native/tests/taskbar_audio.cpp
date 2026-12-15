#include "settings.h"
#include "shell/taskbar_audio.h"
#include "taskbar_volume_gesture.h"

#include <gtest/gtest.h>

#include <limits>
#include <vector>

using namespace atrium;

TEST(TaskbarAudioTest, WheelStepSetting)
{
    Settings settings;
    EXPECT_EQ(settings.taskbarAppVolumeStep, 2) << "default wheel step is two percentage points";
    settings.taskbarAppVolumeStep = 7;
    settings.Clamp();
    EXPECT_EQ(settings.taskbarAppVolumeStep, 7) << "custom wheel step is retained";
    settings.taskbarAppVolumeStep = 0;
    settings.Clamp();
    EXPECT_EQ(settings.taskbarAppVolumeStep, 1) << "wheel step has a one-point minimum";
    settings.taskbarAppVolumeStep = 99;
    settings.Clamp();
    EXPECT_EQ(settings.taskbarAppVolumeStep, 20) << "wheel step has a twenty-point maximum";
    settings.taskbarAppVolumeStep = 2.5;
    settings.Clamp();
    EXPECT_EQ(settings.taskbarAppVolumeStep, 3) << "fractional wheel step rounds to a whole percentage point";
    settings.taskbarAppVolumeStep = std::numeric_limits<double>::quiet_NaN();
    settings.Clamp();
    EXPECT_EQ(settings.taskbarAppVolumeStep, 2) << "non-number wheel step falls back to two";
}

TEST(TaskbarAudioTest, IdentityMatching)
{
    const std::vector<AppProcessIdentity> desktop{{L"C:\\Apps\\player.exe", L"Player.Desktop"}};
    EXPECT_TRUE(AudioIdentityMatches({L"c:\\apps\\PLAYER.EXE", {}}, desktop)) << "browser/helper processes match the full executable path";
    EXPECT_FALSE(AudioIdentityMatches({L"D:\\Other\\player.exe", {}}, desktop)) << "same filename in another folder must not match";
    EXPECT_FALSE(AudioIdentityMatches({{}, {}}, desktop)) << "unknown process must not match";
    EXPECT_FALSE(AudioIdentityMatches({L"C:\\Apps\\player.exe", {}}, {})) << "empty target must not match";
    const std::vector<AppProcessIdentity> packaged{{L"C:\\Apps\\host.exe", L"Package_123!Music"}};
    EXPECT_TRUE(AudioIdentityMatches({L"C:\\Apps\\helper.exe", L"package_123!music"}, packaged)) << "exact AUMID can match another executable";
    EXPECT_FALSE(AudioIdentityMatches({L"C:\\Apps\\host.exe", L"Package_123!Video"}, packaged)) << "sibling packaged app must not match";
    EXPECT_FALSE(AudioIdentityMatches({L"C:\\Apps\\host.exe", {}}, packaged)) << "missing packaged identity must not fall back to a shared executable";

    const std::vector<AppProcessIdentity> pidScoped{{L"C:\\Apps\\qq.exe", {}, 101, 5000}};
    EXPECT_TRUE(AudioIdentityMatches({L"c:\\apps\\QQ.exe", {}, 101, 5000}, pidScoped)) << "matching PID and creation time matches";
    EXPECT_FALSE(AudioIdentityMatches({L"c:\\apps\\QQ.exe", {}, 202, 6000}, pidScoped)) << "sibling messenger PID is excluded";
    EXPECT_FALSE(AudioIdentityMatches({L"c:\\apps\\QQ.exe", {}, 101, 9999}, pidScoped)) << "reused PID with different creation time is excluded";
    EXPECT_FALSE(AudioIdentityMatches({L"c:\\apps\\QQ.exe", {}, 0, 0}, pidScoped)) << "pid-scoped target does not match unknown session pid";
}

TEST(TaskbarAudioTest, WheelAccumulation)
{
    TaskbarVolumeWheel wheel;
    EXPECT_TRUE(wheel.Add(L"a", 40) == 0 && wheel.Add(L"a", 40) == 0 && wheel.Add(L"a", 40) == 1) << "partial notches accumulate";
    EXPECT_TRUE(wheel.Add(L"a", -60) == 0 && wheel.Add(L"a", -60) == -1) << "negative notches accumulate";
    EXPECT_EQ(wheel.Add(L"a", 360), 3) << "multiple notches stay intact";
    EXPECT_TRUE(wheel.Add(L"a", 90) == 0 && wheel.Add(L"b", 30) == 0) << "switching apps resets the remainder";
    wheel.Reset();
    EXPECT_EQ(wheel.Add(L"b", 90), 0) << "leaving the bar resets the remainder";
    EXPECT_TRUE(wheel.Add(L"", 120) == 0 && wheel.Add(L"b", 30) == 0) << "empty space does not carry wheel motion into an app";
}
