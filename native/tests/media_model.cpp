#include "shell/media_players.h"
#include "shell/media_timeline.h"
#include "shell/netease_tracks.h"
#include "shell/shell_icon.h"

#include <gtest/gtest.h>
#include <roapi.h>
#include <wincodec.h>
#include <winrt/base.h>

#include <limits>

using namespace atrium;

namespace {

struct RoInitGuard {
    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);

    RoInitGuard() = default;
    ~RoInitGuard()
    {
        if (SUCCEEDED(hr))
            RoUninitialize();
    }

    RoInitGuard(const RoInitGuard&) = delete;
    RoInitGuard& operator=(const RoInitGuard&) = delete;

    bool Ok() const { return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE; }
};

TEST(MediaModelTest, Players)
{
    EXPECT_EQ(PlayerOf(L"cloudmusic.exe"), MediaPlayer::Netease) << "NetEase Cloud Music by its exe";
    EXPECT_TRUE(PlayerOf(L"QQMusic.exe") == MediaPlayer::QqMusic && PlayerOf(L"Tencent.QQMusic") == MediaPlayer::QqMusic) << "QQ Music, old and new names";
    EXPECT_TRUE(PlayerOf(L"Tencent.QQ") == MediaPlayer::Other && PlayerOf(L"QQMusic.exe.bak") == MediaPlayer::Other) << "not QQ Music";
    EXPECT_TRUE(PlayerOf(L"Spotify.exe") == MediaPlayer::Spotify && PlayerOf(L"C:\\Users\\u\\AppData\\Roaming\\Spotify\\Spotify.exe") == MediaPlayer::Spotify &&
                PlayerOf(L"SPOTIFY.EXE") == MediaPlayer::Spotify && PlayerOf(L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify") == MediaPlayer::Spotify)
        << "Spotify, desktop path and Store AUMID";
    EXPECT_TRUE(PlayerOf(L"SpotifyAB.SpotifyMusicFake") == MediaPlayer::Other && PlayerOf(L"spot.exe") == MediaPlayer::Other) << "not Spotify";
    EXPECT_EQ(PlayerOf(L"AppleInc.AppleMusicWin_nzyj5cx40ttqa!App"), MediaPlayer::AppleMusic) << "Apple Music";
    EXPECT_EQ(PlayerOf(L"msedge.exe"), MediaPlayer::Other) << "a browser is another player";
    std::wstring artist = L"\u738B\u83F2 \u2014 \u53EA\u7231\u964C\u751F\u4EBA", album;
    SplitAppleArtist(artist, album);
    EXPECT_TRUE(artist == L"\u738B\u83F2" && album == L"\u53EA\u7231\u964C\u751F\u4EBA") << "Apple Music's artist and album apart";
    std::wstring named = L"Artist \u2014 Alias", other = L"Other Album";
    SplitAppleArtist(named, other);
    EXPECT_EQ(named, L"Artist \u2014 Alias") << "a dash in a name with another album stays";
}

TEST(MediaModelTest, Estimate)
{
    TimelineEstimate e;
    MediaTimeline t;
    e.Update(L"a", true, 180'000'000, 0, t);
    EXPECT_FALSE(t.Seekable()) << "a track under way when first seen has no timeline";
    e.Update(L"b", true, 200'000'000, 1000, t);
    EXPECT_TRUE(t.Seekable() && t.endUs == 200'000'000) << "a track seen to start gets the length";
    EXPECT_EQ(t.PositionUs(11'000), 10'000'000) << "its position counts from the change";
    MediaTimeline paused;
    e.Update(L"b", false, 200'000'000, 21'000, paused);
    EXPECT_TRUE(!paused.playing && paused.PositionUs(90'000) == 20'000'000) << "a pause holds the position";
    MediaTimeline resumed;
    e.Update(L"b", true, 200'000'000, 50'000, resumed);
    EXPECT_EQ(resumed.PositionUs(55'000), 25'000'000) << "playing again goes on from there";
    MediaTimeline again;
    e.Update(L"b", true, 200'000'000, 300'000, again);
    EXPECT_EQ(again.PositionUs(300'000), 0) << "past the end on the same track: played again from 0";
    MediaTimeline unknown;
    e.Update(L"c", true, 0, 400'000, unknown);
    EXPECT_FALSE(unknown.Seekable()) << "no length: no timeline";

    TimelineEstimate emptyFirst;
    MediaTimeline emptyOut;
    emptyFirst.Update(L"", true, 180'000'000, 0, emptyOut);
    emptyFirst.Update(L"\nSome Artist", true, 180'000'000, 500, emptyOut);
    emptyFirst.Update(L"First Real\nSome Artist", true, 180'000'000, 1000, emptyOut);
    EXPECT_FALSE(emptyOut.Seekable()) << "initial empty title does not mark first real track as seen from start";
    emptyFirst.Update(L"Second Real\nSome Artist", true, 190'000'000, 2000, emptyOut);
    EXPECT_TRUE(emptyOut.Seekable() && emptyOut.endUs == 190'000'000) << "second real track after empty initial titles gets timeline";
}

TEST(MediaModelTest, Timeline)
{
    MediaTimeline tl;
    tl.startUs = 10'000'000;
    tl.endUs = 70'000'000;
    tl.anchorPosUs = 20'000'000;
    tl.anchorMs = 1000.0;
    tl.rate = 1.0;
    tl.playing = false;

    EXPECT_TRUE(tl.Seekable()) << "positive range is seekable";
    EXPECT_EQ(tl.PositionUs(5000.0), 20'000'000) << "paused timeline stays at anchor";

    tl.playing = true;
    EXPECT_EQ(tl.PositionUs(2500.0), 21'500'000) << "1x playback advances linearly";

    tl.rate = 1.5;
    EXPECT_EQ(tl.PositionUs(3000.0), 23'000'000) << "1.5x playback scales elapsed time";

    EXPECT_EQ(tl.PositionUs(100'000.0), 70'000'000) << "timeline clamps to endUs";
    EXPECT_EQ(tl.PositionUs(-100'000.0), 10'000'000) << "timeline clamps to startUs";

    MediaTimeline live;
    live.startUs = 0;
    live.endUs = 0;
    live.anchorPosUs = 5'000'000;
    live.anchorMs = 1000.0;
    live.playing = true;
    EXPECT_FALSE(live.Seekable()) << "endUs <= startUs is live and not seekable";
    EXPECT_EQ(live.PositionUs(2000.0), 6'000'000) << "live timeline still advances";
    EXPECT_EQ(live.PositionUs(-10'000.0), 0) << "live timeline clamps at startUs";

    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    MediaTimeline extreme = tl;
    extreme.playing = true;
    extreme.rate = inf;
    EXPECT_EQ(extreme.PositionUs(2000.0), 20'000'000) << "+Inf playback rate is ignored safely";
    extreme.rate = qnan;
    EXPECT_EQ(extreme.PositionUs(2000.0), 20'000'000) << "NaN playback rate is ignored safely";
    extreme.rate = -1.0;
    EXPECT_EQ(extreme.PositionUs(2000.0), 20'000'000) << "non-positive playback rate is ignored safely";
    extreme.rate = 1e300;
    EXPECT_EQ(extreme.PositionUs(2000.0), 70'000'000) << "extreme finite playback rate clamps cleanly to endUs";
    extreme.rate = 1.0;
    EXPECT_EQ(extreme.PositionUs(qnan), 20'000'000) << "NaN nowMs is ignored safely";
    EXPECT_EQ(extreme.PositionUs(inf), 20'000'000) << "+Inf nowMs is ignored safely";
    EXPECT_EQ(extreme.PositionUs(1e300), 70'000'000) << "extreme finite nowMs clamps cleanly to endUs";

    MediaTimeline a;
    a.startUs = 0;
    a.endUs = 180'000'000;
    a.anchorPosUs = 0;
    a.anchorMs = 1000.0;
    a.rate = 1.0;
    a.playing = true;
    MediaTimeline b = a;
    b.anchorMs = 1050.0;
    EXPECT_FALSE(TimelineChanged(a, b)) << "small anchorMs clock jitter while playing is ignored";
    b.anchorMs = 2000.0;
    EXPECT_TRUE(TimelineChanged(a, b)) << "Repeat-One / seek-to-0 anchorMs jump while playing is detected";
    a.playing = false;
    b.playing = false;
    b.anchorMs = 9000.0;
    EXPECT_FALSE(TimelineChanged(a, b)) << "anchorMs drift while paused does not trigger timeline change";
}

TEST(MediaModelTest, AppFilter)
{
    EXPECT_TRUE(MediaAppAllowed(L"Spotify.exe", L"all", {L"Spotify.exe"})) << "all mode ignores list";
    EXPECT_TRUE(MediaAppAllowed(L"Spotify.exe", L"", {L"Spotify.exe"})) << "empty mode defaults to all";

    const std::vector<std::wstring> list{
        L"spotify", L"cloudmusic.exe", L"Microsoft.ZuneMusic_", L"SpotifyAB.SpotifyMusic", L"C:\\Apps\\\u00c9diteur\\Player.exe",
    };

    EXPECT_TRUE(MediaAppAllowed(L"C:\\Users\\a\\AppData\\Spotify.exe", L"allow", list)) << "stem matches full path exe";
    EXPECT_TRUE(MediaAppAllowed(L"Spotify.EXE", L"allow", list)) << "case-insensitive exe matches stem";
    EXPECT_TRUE(MediaAppAllowed(L"D:\\Music\\CloudMusic.exe", L"allow", list)) << "exe name matches different install path";
    EXPECT_TRUE(MediaAppAllowed(L"cloudmusic", L"allow", list)) << "appId without .exe matches .exe entry";
    EXPECT_TRUE(MediaAppAllowed(L"microsoft.zunemusic_8wekyb3d8bbwe!App", L"allow", list)) << "trailing underscore package prefix matches";
    EXPECT_TRUE(MediaAppAllowed(L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify", L"allow", list)) << "package name prefix matches before underscore";
    EXPECT_TRUE(MediaAppAllowed(L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify", L"allow", {L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!"}))
        << "Store package family prefix with ! matches";
    EXPECT_FALSE(MediaAppAllowed(L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!Spotify", L"block", {L"SpotifyAB.SpotifyMusic_zpdnekdrzrea0!"}))
        << "block mode rejects Store package family prefix";
    EXPECT_TRUE(MediaAppAllowed(L"c:\\apps\\\u00e9diteur\\player.exe", L"allow", list)) << "non-ASCII path matches case-insensitively";

    EXPECT_FALSE(MediaAppAllowed(L"D:\\Other\\Player.exe", L"allow", list)) << "full path entry does not match different path";
    EXPECT_FALSE(MediaAppAllowed(L"spot.exe", L"allow", list)) << "partial name does not false-match";
    EXPECT_FALSE(MediaAppAllowed(L"Microsoft.Zune_8wekyb3d8bbwe!App", L"allow", list)) << "shorter package name does not false-match";
    EXPECT_FALSE(MediaAppAllowed(L"", L"allow", list)) << "empty appId is rejected in allow mode";

    EXPECT_FALSE(MediaAppAllowed(L"Spotify.exe", L"block", list)) << "block mode rejects listed app";
    EXPECT_TRUE(MediaAppAllowed(L"vlc.exe", L"block", list)) << "block mode allows unlisted app";
    EXPECT_TRUE(MediaAppAllowed(L"", L"block", list)) << "empty appId is not blocked";
}

TEST(MediaModelTest, PickSession)
{
    EXPECT_EQ(PickMediaSession({}, true, L"all", {}, L""), -1) << "empty sessions returns -1";

    const std::vector<MediaSessionSummary> sessions{
        {L"closed", L"spotify.exe", L"Song A", MediaPlaybackState::Closed, true, 900.0},
        {L"empty_paused", L"spotify.exe", L"", MediaPlaybackState::Paused, false, 800.0},
        {L"paused_old", L"vlc.exe", L"Movie", MediaPlaybackState::Paused, false, 100.0},
        {L"paused_new", L"foobar2000.exe", L"Track", MediaPlaybackState::Paused, false, 500.0},
        {L"playing_recent", L"chrome.exe", L"Video", MediaPlaybackState::Playing, false, 700.0},
        {L"playing_current", L"spotify.exe", L"Song B", MediaPlaybackState::Playing, true, 400.0},
    };

    EXPECT_EQ(PickMediaSession(sessions, true, L"all", {}, L""), 5) << "Playing + isSystemCurrent wins";
    EXPECT_EQ(PickMediaSession(sessions, true, L"block", {L"spotify"}, L""), 4) << "blocked current falls back to recent Playing";
    EXPECT_EQ(PickMediaSession(sessions, true, L"allow", {L"vlc", L"foobar2000"}, L""), 3) << "no Playing falls back to most recent Paused";
    EXPECT_EQ(PickMediaSession(sessions, false, L"allow", {L"vlc", L"foobar2000"}, L""), -1) << "showPaused=false skips Paused";
    EXPECT_EQ(PickMediaSession(sessions, true, L"all", {}, L"paused_old"), 2) << "pinnedId selects eligible session";
    EXPECT_EQ(PickMediaSession(sessions, false, L"all", {}, L"paused_old"), 5) << "ineligible pinnedId falls back to normal priority";
    EXPECT_EQ(PickMediaSession(sessions, true, L"all", {}, L"empty_paused"), 5) << "empty-title paused session is ignored";

    const std::vector<MediaSessionSummary> emptyTitlePlaying{
        {L"radio", L"foobar2000.exe", L"", MediaPlaybackState::Playing, false, 10.0},
    };
    EXPECT_EQ(PickMediaSession(emptyTitlePlaying, true, L"all", {}, L""), 0) << "Playing session without title is still eligible";
}

TEST(MediaModelTest, NeteaseQueueCache)
{
    const RoInitGuard roInit;
    ASSERT_TRUE(roInit.Ok()) << "RoInitialize succeeds for NeteaseQueueCache";

    NeteaseQueueCache cache;
    const std::wstring validJson = LR"({"list":[{"track":{"name":"Blue Bird","duration":215000,"artists":[{"name":"Ikimonogakari"}]}},)"
                                   LR"({"track":{"name":"BadZero","duration":0}},{"track":{"name":"BadHuge","duration":90000000}},)"
                                   LR"({"track":{"name":"BadNeg","duration":-500}}]})";
    EXPECT_TRUE(cache.NeedsRead(100, 200)) << "fresh cache needs read";
    EXPECT_TRUE(cache.Update(validJson, 100, 200)) << "valid queue JSON parses";
    EXPECT_FALSE(cache.NeedsRead(100, 200)) << "matching stamp/size skips re-read";
    EXPECT_EQ(cache.FindLengthUs(L"Blue Bird", L"Ikimonogakari"), 215'000'000) << "valid track duration parsed";
    EXPECT_EQ(cache.FindLengthUs(L"BadZero", L""), 0) << "zero duration ignored";
    EXPECT_EQ(cache.FindLengthUs(L"BadHuge", L""), 0) << "out-of-range duration ignored";
    EXPECT_EQ(cache.FindLengthUs(L"BadNeg", L""), 0) << "negative duration ignored";

    EXPECT_FALSE(cache.Update(L"", 101, 0)) << "empty text fails update";
    EXPECT_FALSE(cache.Update(LR"({"list":)", 101, 9)) << "truncated JSON fails update";
    EXPECT_FALSE(cache.Update(LR"({"other":1})", 101, 11)) << "JSON missing list array fails update";
    EXPECT_FALSE(cache.NeedsRead(100, 200)) << "transient failure preserves previous file stamp/size";
    EXPECT_EQ(cache.FindLengthUs(L"Blue Bird", L"Ikimonogakari"), 215'000'000) << "transient failure preserves previous tracks";
}

TEST(MediaModelTest, SparseGsmtcTimeline)
{
    GsmtcTimelineTracker tr;
    MediaTimeline tl = tr.Update(0, 180'000'000, 10'000'000, 100'000'000, 120'000'000, 5000.0, 1.0, true);
    EXPECT_EQ(tl.PositionUs(8000.0), 15'000'000) << "sparse GSMTC advances linearly from LastUpdatedTime";
    tl = tr.Update(0, 180'000'000, 10'000'000, 100'000'000, 150'000'000, 8000.0, 1.5, true);
    EXPECT_EQ(tl.PositionUs(10'000.0), 18'000'000) << "podcast rate 1.5x advances from rebased position";
    tl = tr.Update(0, 180'000'000, 10'000'000, 100'000'000, 170'000'000, 10'000.0, 1.5, false);
    EXPECT_TRUE(!tl.playing && tl.PositionUs(50'000.0) == 18'000'000) << "pause freezes at extrapolated position";
    tl = tr.Update(0, 180'000'000, 10'000'000, 100'000'000, 570'000'000, 50'000.0, 1.0, true);
    EXPECT_EQ(tl.PositionUs(55'000.0), 23'000'000) << "resume continues from frozen position without pause time";
    tl = tr.Update(0, 180'000'000, 0, 600'000'000, 599'000'000, 60'000.0, 1.0, true);
    EXPECT_TRUE(tl.PositionUs(60'000.0) == 0 && tl.PositionUs(61'000.0) == 1'000'000) << "raw change resets and negative age clamps to 0";
    tr.Reset();
    tl = tr.Update(0, 120'000'000, 5'000'000, 0, 100'000'000, 1000.0, 1.0, true);
    tl = tr.Update(0, 120'000'000, 5'000'000, 0, 105'000'000, 1500.0, 1.0, true);
    EXPECT_EQ(tl.PositionUs(2000.0), 6'000'000) << "updated==0 keeps single anchor across refreshes";
    tl = tr.Update(0, 0, 0, 0, 110'000'000, 3000.0, 1.0, true);
    EXPECT_FALSE(tl.Seekable()) << "endUs==0 is not seekable";
}

TEST(MediaModelTest, CropToSquare)
{
    for (const auto& [w, h] : {std::pair{8, 8}, std::pair{16, 8}, std::pair{8, 16}}) {
        std::vector<uint8_t> px(size_t(w) * size_t(h) * 4, 255);
        const int side = std::min(w, h), x0 = (w - side) / 2, y0 = (h - side) / 2;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                px[(size_t(y) * size_t(w) + size_t(x)) * 4 + 2] = (x >= x0 && x < x0 + side && y >= y0 && y < y0 + side) ? 220 : 10;
        const IconImage img = IconImage::FromBgra(w, h, std::move(px));
        const IconImage out = CropToSquare(img, 4);
        ASSERT_TRUE(out.width == 4 && out.height == 4) << "CropToSquare crops centred square";
        EXPECT_TRUE(out.Data()[2] == 220 && out.Data()[3] == 255) << "CropToSquare crops centred square";
    }
}

std::vector<uint8_t> EncodeTestPng(IWICImagingFactory* wic, UINT w, UINT h, const std::vector<uint8_t>& bgra)
{
    winrt::com_ptr<IStream> memStream;
    winrt::com_ptr<IWICBitmap> bitmap;
    winrt::com_ptr<IWICBitmapEncoder> encoder;
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, memStream.put())) ||
        FAILED(wic->CreateBitmapFromMemory(w, h, GUID_WICPixelFormat32bppPBGRA, w * 4, static_cast<UINT>(bgra.size()), const_cast<BYTE*>(bgra.data()),
                                           bitmap.put())) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put())) || FAILED(encoder->Initialize(memStream.get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(frame.put(), nullptr)) || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h)))
        return {};
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt)) || FAILED(frame->WriteSource(bitmap.get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return {};
    STATSTG st{};
    LARGE_INTEGER zero{};
    if (FAILED(memStream->Stat(&st, STATFLAG_NONAME)) || FAILED(memStream->Seek(zero, STREAM_SEEK_SET, nullptr)))
        return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(st.cbSize.QuadPart));
    ULONG read = 0;
    return SUCCEEDED(memStream->Read(bytes.data(), static_cast<ULONG>(bytes.size()), &read)) && read == bytes.size() ? bytes : std::vector<uint8_t>{};
}

std::vector<uint8_t> MakeFramedArtworkBgra(UINT w, UINT h, UINT borderPx)
{
    const UINT side = std::min(w, h), x0 = (w - side) / 2, y0 = (h - side) / 2;
    std::vector<uint8_t> px(size_t(w) * size_t(h) * 4, 0);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            uint8_t* p = &px[(size_t(y) * w + x) * 4];
            if (x < x0 || x >= x0 + side || y < y0 || y >= y0 + side) {
                p[2] = 240, p[3] = 255; // red outside centre square (must be clipped away)
            } else if (x >= x0 + borderPx && x < x0 + side - borderPx && y >= y0 + borderPx && y < y0 + side - borderPx) {
                p[1] = 200, p[3] = 255; // opaque green centre
            }
        }
    return px;
}

TEST(MediaModelTest, DecodeWicSquareImage)
{
    const RoInitGuard roInit;
    ASSERT_TRUE(roInit.Ok()) << "RoInitialize succeeds for DecodeWicSquareImage";
    winrt::com_ptr<IWICImagingFactory> wic;
    ASSERT_TRUE(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put()))) && wic) << "Create WIC factory";

    for (const auto& [w, h] : {std::pair{640u, 320u}, std::pair{320u, 640u}, std::pair{32u, 16u}, std::pair{128u, 128u}}) {
        const UINT border = std::min(w, h) / 4;
        auto png = EncodeTestPng(wic.get(), w, h, MakeFramedArtworkBgra(w, h, border));
        IconImage out;
        ASSERT_TRUE(!png.empty() && DecodeWicSquareImage(wic.get(), png, 128, out)) << "DecodeWicSquareImage succeeds";
        ASSERT_TRUE(out.width == 128 && out.height == 128) << "DecodeWicSquareImage outputs 128x128";
        const uint8_t* mid = out.Data() + (size_t(64) * 128 + 64) * 4;
        const uint8_t* edge = out.Data();
        EXPECT_TRUE(mid[1] >= 195 && mid[2] <= 5 && mid[3] == 255) << "DecodeWicSquareImage keeps opaque green centre";
        EXPECT_TRUE(edge[0] == 0 && edge[1] == 0 && edge[2] == 0 && edge[3] == 0) << "DecodeWicSquareImage keeps transparent outer edge";
        bool premulOk = true, redAbsent = true;
        for (size_t i = 0; i < out.Bytes().size(); i += 4) {
            premulOk &= out.Data()[i] <= out.Data()[i + 3] && out.Data()[i + 1] <= out.Data()[i + 3] && out.Data()[i + 2] <= out.Data()[i + 3];
            redAbsent &= out.Data()[i + 2] < 16;
        }
        EXPECT_TRUE(premulOk && redAbsent) << "DecodeWicSquareImage preserves premultiplied alpha and crops red borders";
    }

    auto largePng = EncodeTestPng(wic.get(), 4096, 2048, MakeFramedArtworkBgra(4096, 2048, 0));
    IconImage largeOut;
    ASSERT_TRUE(!largePng.empty() && DecodeWicSquareImage(wic.get(), largePng, 128, largeOut) && largeOut.width == 128 && largeOut.height == 128)
        << "DecodeWicSquareImage decodes 4096x2048 cover cleanly";
    const uint8_t* largeMid = largeOut.Data() + (size_t(64) * 128 + 64) * 4;
    EXPECT_TRUE(largeMid[1] >= 195 && largeMid[2] == 0 && largeMid[3] == 255) << "DecodeWicSquareImage 4096x2048 centre matches crop";

    std::vector<uint8_t> empty, junk{1, 2, 3, 4};
    IconImage badOut;
    EXPECT_TRUE(!DecodeWicSquareImage(wic.get(), empty, 128, badOut) && !DecodeWicSquareImage(wic.get(), junk, 128, badOut))
        << "DecodeWicSquareImage rejects empty and corrupt buffers";
}

} // namespace
