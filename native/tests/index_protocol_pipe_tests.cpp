// Unit and loopback named-pipe tests for the binary indexer protocol and PipeServer impersonation/privacy.
#include "frecency_store.h"
#include "index_protocol.h"
#include "pipe_server.h"
#include "query.h"
#include "volume_store.h"

#include <gtest/gtest.h>
#include <sddl.h>

#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace atrium::index;

bool PipeRoundTrip(HANDLE pipe, OVERLAPPED& ov, const std::vector<uint8_t>& req, std::vector<uint8_t>& replyOut)
{
    return SendPipeMessage(pipe, ov, nullptr, 5000, req) && ReceivePipeMessage(pipe, ov, nullptr, 5000, replyOut);
}

VolumeStore BuildPrivacyTestStore()
{
    constexpr uint64_t kRoot = 5;
    VolumeStore store(L"C:", kRoot, 1);
    store.Upsert(10, kRoot, L"Users", kFlagFolder);
    store.Upsert(11, 10, L"OtherSecretUser_XYZ", kFlagFolder);
    store.Upsert(12, 11, L"pipe_probe_file.txt", 0);
    store.Upsert(13, kRoot, L"System Volume Information", kFlagFolder);
    store.Upsert(14, 13, L"pipe_probe_file.txt", 0);
    store.Upsert(15, kRoot, L"PublicData", kFlagFolder);
    store.Upsert(16, 15, L"pipe_probe_file.txt", 0);
    return store;
}

TEST(IndexProtocolTest, QueryRequestAndReplyRoundTrip)
{
    QueryRequestMsg req{42, 150, 3, L"\"季度 报告\" ext:docx"};
    std::vector<uint8_t> buf;
    ASSERT_TRUE(EncodeQueryRequest(req, buf));
    MessageType type{};
    ASSERT_TRUE(PeekMessageType(buf.data(), buf.size(), type));
    EXPECT_EQ(type, MessageType::QueryRequest);

    QueryRequestMsg decodedReq;
    ASSERT_TRUE(DecodeQueryRequest(buf.data(), buf.size(), decodedReq));
    EXPECT_EQ(decodedReq.requestId, req.requestId);
    EXPECT_EQ(decodedReq.maxResults, req.maxResults);
    EXPECT_EQ(decodedReq.flags, req.flags);
    EXPECT_EQ(decodedReq.text, req.text);

    QueryReplyMsg reply;
    reply.requestId = 42;
    reply.totalMatches = 1234567;
    reply.items.push_back(QueryReplyItem{kItemFlagFolder, 0, 1000, L"C:\\Users\\Alice\\Documents"});
    reply.items.push_back(QueryReplyItem{0, 8192, 2000, L"C:\\Users\\Alice\\Documents\\季度报告.docx"});
    ASSERT_TRUE(EncodeQueryReply(reply, buf));

    QueryReplyMsg decodedReply;
    ASSERT_TRUE(DecodeQueryReply(buf.data(), buf.size(), decodedReply));
    EXPECT_EQ(decodedReply.requestId, 42u);
    EXPECT_EQ(decodedReply.totalMatches, 1234567u);
    ASSERT_EQ(decodedReply.items.size(), 2u);
    EXPECT_EQ(decodedReply.items[0].flags, kItemFlagFolder);
    EXPECT_EQ(decodedReply.items[1].size, 8192u);
    EXPECT_EQ(decodedReply.items[1].fullPath, L"C:\\Users\\Alice\\Documents\\季度报告.docx");
}

TEST(IndexProtocolTest, StatusRequestAndReplyRoundTrip)
{
    std::vector<uint8_t> buf;
    ASSERT_TRUE(EncodeStatusRequest(buf));
    MessageType type{};
    ASSERT_TRUE(PeekMessageType(buf.data(), buf.size(), type));
    EXPECT_EQ(type, MessageType::StatusRequest);
    EXPECT_TRUE(DecodeStatusRequest(buf.data(), buf.size()));

    const StatusReplyMsg status{IndexerState::Ready, 2, 987654, 0, kProtocolVersion, kIndexerBuild};
    ASSERT_TRUE(EncodeStatusReply(status, buf));
    EXPECT_EQ(buf.size(), 40u); // 12B header + 28B v2 payload

    StatusReplyMsg decodedStatus;
    ASSERT_TRUE(DecodeStatusReply(buf.data(), buf.size(), decodedStatus));
    EXPECT_EQ(decodedStatus.state, IndexerState::Ready);
    EXPECT_EQ(decodedStatus.volumes, 2u);
    EXPECT_EQ(decodedStatus.files, 987654u);
    EXPECT_EQ(decodedStatus.lastError, 0u);
    EXPECT_EQ(decodedStatus.protocolVersion, kProtocolVersion);
    EXPECT_EQ(decodedStatus.serviceBuild, kIndexerBuild);

    // Legacy v1 StatusReply (exact 32 bytes: 12B header + 20B payload) decodes with protocol=1, build=0.
    std::vector<uint8_t> v1Buf;
    ASSERT_TRUE(EncodeStatusReply(status, v1Buf, kProtocolVersionV1));
    EXPECT_EQ(v1Buf.size(), 32u);
    StatusReplyMsg decodedV1;
    ASSERT_TRUE(DecodeStatusReply(v1Buf.data(), v1Buf.size(), decodedV1));
    EXPECT_EQ(decodedV1.state, IndexerState::Ready);
    EXPECT_EQ(decodedV1.volumes, 2u);
    EXPECT_EQ(decodedV1.files, 987654u);
    EXPECT_EQ(decodedV1.protocolVersion, kProtocolVersionV1);
    EXPECT_EQ(decodedV1.serviceBuild, 0u);

    // Forward-compatible v2+ StatusReply with extra trailing fields still decodes cleanly.
    std::vector<uint8_t> futureBuf = buf;
    const uint32_t newPayload = 28u + 4u;
    std::memcpy(futureBuf.data() + 8, &newPayload, sizeof(newPayload));
    futureBuf.insert(futureBuf.end(), {0x11, 0x22, 0x33, 0x44});
    StatusReplyMsg decodedFuture;
    ASSERT_TRUE(DecodeStatusReply(futureBuf.data(), futureBuf.size(), decodedFuture));
    EXPECT_EQ(decodedFuture.protocolVersion, kProtocolVersion);
    EXPECT_EQ(decodedFuture.serviceBuild, kIndexerBuild);

    // ClientHello round-trip.
    std::vector<uint8_t> helloBuf;
    ASSERT_TRUE(EncodeClientHello(ClientHelloMsg{kProtocolVersion}, helloBuf));
    ASSERT_TRUE(PeekMessageType(helloBuf.data(), helloBuf.size(), type));
    EXPECT_EQ(type, MessageType::ClientHello);
    ClientHelloMsg decodedHello{};
    ASSERT_TRUE(DecodeClientHello(helloBuf.data(), helloBuf.size(), decodedHello));
    EXPECT_EQ(decodedHello.protocolVersion, kProtocolVersion);

    // OpenedRequest round-trip + empty path rejection.
    std::vector<uint8_t> openedBuf;
    EXPECT_FALSE(EncodeOpenedRequest(OpenedRequestMsg{L""}, openedBuf));
    ASSERT_TRUE(EncodeOpenedRequest(OpenedRequestMsg{L"D:\\Projects\\季度报告.docx"}, openedBuf));
    ASSERT_TRUE(PeekMessageType(openedBuf.data(), openedBuf.size(), type));
    EXPECT_EQ(type, MessageType::OpenedRequest);
    OpenedRequestMsg decodedOpened{};
    ASSERT_TRUE(DecodeOpenedRequest(openedBuf.data(), openedBuf.size(), decodedOpened));
    EXPECT_EQ(decodedOpened.path, L"D:\\Projects\\季度报告.docx");
}

TEST(IndexProtocolTest, RejectsTruncatedGarbageOverflowAndWrongVersion)
{
    const QueryRequestMsg req{7, 10, 0, L"kernel32"};
    std::vector<uint8_t> valid;
    ASSERT_TRUE(EncodeQueryRequest(req, valid));

    QueryRequestMsg outReq;
    for (size_t cut = 0; cut < valid.size(); ++cut)
        EXPECT_FALSE(DecodeQueryRequest(valid.data(), cut, outReq));

    std::vector<uint8_t> trailing = valid;
    trailing.push_back(0xAA);
    EXPECT_FALSE(DecodeQueryRequest(trailing.data(), trailing.size(), outReq));

    std::vector<uint8_t> badVer = valid;
    badVer[0] = 99;
    EXPECT_FALSE(DecodeQueryRequest(badVer.data(), badVer.size(), outReq));

    const std::vector<uint8_t> garbage = {0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x7F, 0xDE, 0xAD};
    MessageType type{};
    EXPECT_FALSE(PeekMessageType(garbage.data(), garbage.size(), type));
    EXPECT_FALSE(DecodeStatusRequest(garbage.data(), garbage.size()));
    QueryReplyMsg outReply;
    EXPECT_FALSE(DecodeQueryReply(garbage.data(), garbage.size(), outReply));
    StatusReplyMsg outStatus;
    EXPECT_FALSE(DecodeStatusReply(garbage.data(), garbage.size(), outStatus));

    std::vector<uint8_t> statusBuf;
    ASSERT_TRUE(EncodeStatusReply(StatusReplyMsg{IndexerState::Ready, 1, 1, 0}, statusBuf));
    statusBuf[12] = 99;
    EXPECT_FALSE(DecodeStatusReply(statusBuf.data(), statusBuf.size(), outStatus));

    QueryReplyMsg tooMany;
    tooMany.items.resize(kMaxQueryResults + 1);
    std::vector<uint8_t> unused;
    EXPECT_FALSE(EncodeQueryReply(tooMany, unused));
}

TEST(PipeServerTest, ServesStatusAndQueryWithImpersonationPrivacyFilter)
{
    const VolumeStore store = BuildPrivacyTestStore();
    const std::wstring pipeName = L"\\\\.\\pipe\\AtriumIndexerTest." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    std::wstring capturedUserProfile;

    PipeServerConfig cfg;
    cfg.pipeName = pipeName;
    cfg.useProductionSecurity = false;
    cfg.workerCount = 2;
    cfg.onStatus = [&store]() { return StatusReplyMsg{IndexerState::Ready, 1, store.Size(), 0}; };
    cfg.onQuery = [&store, &capturedUserProfile](const QueryRequestMsg& req, const QueryContext& ctx) {
        capturedUserProfile = ctx.userProfileDir;
        const SearchResult sr = ExecuteQuery(store, req.text, ctx);
        QueryReplyMsg reply{req.requestId, sr.totalMatches, {}};
        for (const SearchHit& h : sr.items)
            reply.items.push_back(QueryReplyItem{h.folder ? kItemFlagFolder : 0u, h.size, h.lastWrite, h.path});
        return reply;
    };

    PipeServer server(std::move(cfg));
    DWORD err = 0;
    ASSERT_TRUE(server.Start(&err)) << "PipeServer::Start failed err=" << err;

    HANDLE pipe = CreateFileW(pipeName.c_str(), kIndexerPipeClientAccess, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, nullptr);
    ASSERT_NE(pipe, INVALID_HANDLE_VALUE);
    DWORD mode = PIPE_READMODE_MESSAGE;
    ASSERT_TRUE(SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr));

    HANDLE ioEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    OVERLAPPED ov{};
    ov.hEvent = ioEv;

    std::vector<uint8_t> wireReq;
    std::vector<uint8_t> wireReply;
    ASSERT_TRUE(EncodeStatusRequest(wireReq));
    ASSERT_TRUE(PipeRoundTrip(pipe, ov, wireReq, wireReply));
    StatusReplyMsg statusReply;
    ASSERT_TRUE(DecodeStatusReply(wireReply.data(), wireReply.size(), statusReply));
    EXPECT_EQ(statusReply.state, IndexerState::Ready);
    EXPECT_EQ(statusReply.files, store.Size());

    ASSERT_TRUE(EncodeQueryRequest(QueryRequestMsg{99, 20, 0, L"pipe_probe_file"}, wireReq));
    ASSERT_TRUE(PipeRoundTrip(pipe, ov, wireReq, wireReply));
    QueryReplyMsg qReply;
    ASSERT_TRUE(DecodeQueryReply(wireReply.data(), wireReply.size(), qReply));
    EXPECT_EQ(qReply.requestId, 99u);
    ASSERT_EQ(qReply.items.size(), 1u);
    EXPECT_EQ(qReply.items[0].fullPath, L"C:\\PublicData\\pipe_probe_file.txt");
    EXPECT_FALSE(capturedUserProfile.empty());
    EXPECT_FALSE(VerifyPipeServerIsSystem(pipe));

    // A second query on the same pipe connection reuses the cached client profile cleanly.
    const std::wstring firstProfile = capturedUserProfile;
    capturedUserProfile.clear();
    ASSERT_TRUE(EncodeQueryRequest(QueryRequestMsg{100, 20, 0, L"pipe_probe_file"}, wireReq));
    ASSERT_TRUE(PipeRoundTrip(pipe, ov, wireReq, wireReply));
    QueryReplyMsg qReply2;
    ASSERT_TRUE(DecodeQueryReply(wireReply.data(), wireReply.size(), qReply2));
    EXPECT_EQ(qReply2.requestId, 100u);
    ASSERT_EQ(qReply2.items.size(), 1u);
    EXPECT_EQ(capturedUserProfile, firstProfile);

    CloseHandle(ioEv);
    CloseHandle(pipe);
    server.Stop();
}

TEST(PipeServerTest, HonorsRecencySortFlagOverNamedPipe)
{
    constexpr uint64_t kRoot = 5;
    constexpr uint64_t kNow = 133800000000000000ULL;
    constexpr uint64_t kDay = 24ULL * 3600ULL * 10000000ULL;

    VolumeStore store(L"C:", kRoot, 1);
    store.Upsert(10, kRoot, L"PublicData", kFlagFolder);
    store.Upsert(11, 10, L"alpha.txt", kFlagHasMetadata, 100, kNow - 30 * kDay);
    store.Upsert(12, 10, L"z_alpha_newest.txt", kFlagHasMetadata, 100, kNow - 1000);

    const std::wstring pipeName = L"\\\\.\\pipe\\AtriumIndexerSortTest." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    PipeServerConfig cfg;
    cfg.pipeName = pipeName;
    cfg.useProductionSecurity = false;
    cfg.workerCount = 1;
    cfg.onQuery = [&store](const QueryRequestMsg& req, const QueryContext& ctx) {
        QueryContext qctx = ctx;
        qctx.nowFileTime = kNow;
        if ((req.flags & kQueryFlagSortNewest) != 0)
            qctx.sortMode = QuerySortMode::NewestFirst;
        const SearchResult sr = ExecuteQuery(store, req.text, qctx);
        QueryReplyMsg reply{req.requestId, sr.totalMatches, {}};
        reply.items.reserve(sr.items.size());
        for (const SearchHit& h : sr.items)
            reply.items.push_back(QueryReplyItem{h.folder ? kItemFlagFolder : 0u, h.size, h.lastWrite, h.path});
        return reply;
    };

    PipeServer server(std::move(cfg));
    ASSERT_TRUE(server.Start());

    HANDLE pipe = CreateFileW(pipeName.c_str(), kIndexerPipeClientAccess, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, nullptr);
    ASSERT_NE(pipe, INVALID_HANDLE_VALUE);
    DWORD mode = PIPE_READMODE_MESSAGE;
    ASSERT_TRUE(SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr));

    HANDLE ioEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    OVERLAPPED ov{};
    ov.hEvent = ioEv;

    std::vector<uint8_t> wireReq;
    std::vector<uint8_t> wireReply;

    // Default (flags = 0): exact stem alpha.txt ranks first by relevance.
    ASSERT_TRUE(EncodeQueryRequest(QueryRequestMsg{1, 10, 0, L"alpha"}, wireReq));
    ASSERT_TRUE(PipeRoundTrip(pipe, ov, wireReq, wireReply));
    QueryReplyMsg relReply;
    ASSERT_TRUE(DecodeQueryReply(wireReply.data(), wireReply.size(), relReply));
    ASSERT_EQ(relReply.items.size(), 2u);
    EXPECT_EQ(relReply.items[0].fullPath, L"C:\\PublicData\\alpha.txt");

    // Recency hint flag (kQueryFlagSortNewest): z_alpha_newest.txt ranks first.
    ASSERT_TRUE(EncodeQueryRequest(QueryRequestMsg{2, 10, kQueryFlagSortNewest, L"alpha"}, wireReq));
    ASSERT_TRUE(PipeRoundTrip(pipe, ov, wireReq, wireReply));
    QueryReplyMsg newestReply;
    ASSERT_TRUE(DecodeQueryReply(wireReply.data(), wireReply.size(), newestReply));
    ASSERT_EQ(newestReply.items.size(), 2u);
    EXPECT_EQ(newestReply.items[0].fullPath, L"C:\\PublicData\\z_alpha_newest.txt");
    EXPECT_GT(newestReply.items[0].lastWrite, newestReply.items[1].lastWrite);

    CloseHandle(ioEv);
    CloseHandle(pipe);
    server.Stop();
}

TEST(PipeServerTest, VersionHandshakeSupportsOldAndNewClientsBidirectionally)
{
    const std::wstring pipeName = L"\\\\.\\pipe\\AtriumIndexerVerTest." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    PipeServerConfig cfg;
    cfg.pipeName = pipeName;
    cfg.useProductionSecurity = false;
    cfg.workerCount = 2;
    cfg.onStatus = []() { return StatusReplyMsg{IndexerState::Ready, 2, 42000, 0, kProtocolVersion, kIndexerBuild}; };

    PipeServer server(std::move(cfg));
    ASSERT_TRUE(server.Start());

    auto connect = [&]() {
        for (int attempt = 0; attempt < 5; ++attempt) {
            HANDLE h = CreateFileW(pipeName.c_str(), kIndexerPipeClientAccess, 0, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                DWORD mode = PIPE_READMODE_MESSAGE;
                SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
                return h;
            }
            if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeW(pipeName.c_str(), 2000))
                break;
        }
        return INVALID_HANDLE_VALUE;
    };

    HANDLE ioEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ASSERT_NE(ioEv, nullptr);
    OVERLAPPED ov{};
    ov.hEvent = ioEv;

    // 1. Legacy v1 client (no ClientHello): new server MUST return exact 32-byte v1 StatusReply.
    {
        HANDLE pipe = connect();
        ASSERT_NE(pipe, INVALID_HANDLE_VALUE);
        std::vector<uint8_t> req;
        std::vector<uint8_t> rep;
        ASSERT_TRUE(EncodeStatusRequest(req));
        ASSERT_TRUE(PipeRoundTrip(pipe, ov, req, rep));
        EXPECT_EQ(rep.size(), 32u);
        StatusReplyMsg status{};
        ASSERT_TRUE(DecodeStatusReply(rep.data(), rep.size(), status));
        EXPECT_EQ(status.state, IndexerState::Ready);
        EXPECT_EQ(status.files, 42000u);
        EXPECT_EQ(status.protocolVersion, kProtocolVersionV1);
        EXPECT_EQ(status.serviceBuild, 0u);
        CloseHandle(pipe);
    }

    // 2. New v2 client (sends ClientHello + StatusRequest): new server returns 40-byte v2 StatusReply with build.
    {
        HANDLE pipe = connect();
        ASSERT_NE(pipe, INVALID_HANDLE_VALUE);
        std::vector<uint8_t> hello;
        std::vector<uint8_t> req;
        std::vector<uint8_t> rep;
        ASSERT_TRUE(EncodeClientHello(ClientHelloMsg{kProtocolVersion}, hello));
        ASSERT_TRUE(EncodeStatusRequest(req));
        ASSERT_TRUE(SendPipeMessage(pipe, ov, nullptr, 5000, hello));
        ASSERT_TRUE(PipeRoundTrip(pipe, ov, req, rep));
        EXPECT_EQ(rep.size(), 40u);
        StatusReplyMsg status{};
        ASSERT_TRUE(DecodeStatusReply(rep.data(), rep.size(), status));
        EXPECT_EQ(status.protocolVersion, kProtocolVersion);
        EXPECT_EQ(status.serviceBuild, kIndexerBuild);
        CloseHandle(pipe);
    }

    // 3. Future client (ClientHello protocol 99): server clamps to kProtocolVersion and replies cleanly.
    {
        HANDLE pipe = connect();
        ASSERT_NE(pipe, INVALID_HANDLE_VALUE);
        std::vector<uint8_t> hello;
        std::vector<uint8_t> req;
        std::vector<uint8_t> rep;
        ASSERT_TRUE(EncodeClientHello(ClientHelloMsg{99u}, hello));
        ASSERT_TRUE(EncodeStatusRequest(req));
        ASSERT_TRUE(SendPipeMessage(pipe, ov, nullptr, 5000, hello));
        ASSERT_TRUE(PipeRoundTrip(pipe, ov, req, rep));
        StatusReplyMsg status{};
        ASSERT_TRUE(DecodeStatusReply(rep.data(), rep.size(), status));
        EXPECT_EQ(status.protocolVersion, kProtocolVersion);
        EXPECT_EQ(status.serviceBuild, kIndexerBuild);
        CloseHandle(pipe);
    }

    CloseHandle(ioEv);
    server.Stop();
}

TEST(IndexProtocolTest, ReadsVersionInfoFromBuiltIndexerExecutable)
{
    EXPECT_EQ(ReadIndexerBuildFromExecutable(L""), 0u);
    EXPECT_EQ(ReadIndexerBuildFromExecutable(L"Z:\\nonexistent_atrium_indexer_probe.exe"), 0u);

    wchar_t selfPath[MAX_PATH]{};
    ASSERT_GT(GetModuleFileNameW(nullptr, selfPath, MAX_PATH), 0u);
    std::wstring dir(selfPath);
    const size_t slash = dir.find_last_of(L"\\/");
    ASSERT_NE(slash, std::wstring::npos);
    dir.resize(slash);

    // Search likely build-tree sibling locations for AtriumIndexer.exe (Ninja single-config or VS multi-config).
    const std::vector<std::wstring> candidates = {
        dir + L"\\AtriumIndexer.exe",
        dir + L"\\..\\AtriumIndexer.exe",
        dir + L"\\..\\..\\Release\\AtriumIndexer.exe",
        dir + L"\\..\\..\\Debug\\AtriumIndexer.exe",
        dir + L"\\..\\..\\AtriumIndexer.exe",
    };
    std::wstring foundExe;
    for (const std::wstring& c : candidates) {
        if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) {
            foundExe = c;
            break;
        }
    }
    ASSERT_FALSE(foundExe.empty()) << "AtriumIndexer.exe not found in sibling build directories";
    EXPECT_EQ(ReadIndexerBuildFromExecutable(foundExe), kIndexerBuild) << foundExe;
}

TEST(IndexProtocolTest, BuildIndexerPipeSddlEnforcesExactDaclAndMediumIntegritySacl)
{
    const std::wstring sddl = BuildIndexerPipeSddl();
    PSECURITY_DESCRIPTOR sd = nullptr;
    ASSERT_TRUE(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr));
    ASSERT_NE(sd, nullptr);
    struct SdGuard {
        PSECURITY_DESCRIPTOR ptr = nullptr;
        explicit SdGuard(PSECURITY_DESCRIPTOR p) noexcept : ptr(p) {}
        SdGuard(const SdGuard&) = delete;
        SdGuard& operator=(const SdGuard&) = delete;
        ~SdGuard()
        {
            if (ptr != nullptr)
                LocalFree(ptr);
        }
    } sdGuard{sd};

    BOOL daclPresent = FALSE;
    BOOL daclDefaulted = FALSE;
    PACL dacl = nullptr;
    ASSERT_TRUE(GetSecurityDescriptorDacl(sd, &daclPresent, &dacl, &daclDefaulted));
    ASSERT_TRUE(daclPresent);
    ASSERT_NE(dacl, nullptr);

    auto makeWellKnownSid = [](WELL_KNOWN_SID_TYPE type) {
        std::vector<uint8_t> buf(SECURITY_MAX_SID_SIZE);
        DWORD sz = static_cast<DWORD>(buf.size());
        EXPECT_TRUE(CreateWellKnownSid(type, nullptr, buf.data(), &sz));
        buf.resize(sz);
        return buf;
    };
    const auto sidSystem = makeWellKnownSid(WinLocalSystemSid);
    const auto sidAdmins = makeWellKnownSid(WinBuiltinAdministratorsSid);
    const auto sidInteractive = makeWellKnownSid(WinInteractiveSid);
    const auto sidAuthUsers = makeWellKnownSid(WinAuthenticatedUserSid);
    const auto sidWorld = makeWellKnownSid(WinWorldSid);

    bool seenSystem = false;
    bool seenAdmins = false;
    bool seenInteractive = false;
    bool seenAuthUsers = false;

    for (WORD i = 0; i < dacl->AceCount; ++i) {
        LPVOID rawAce = nullptr;
        ASSERT_TRUE(GetAce(dacl, i, &rawAce));
        const auto* hdr = static_cast<const ACE_HEADER*>(rawAce);
        ASSERT_EQ(hdr->AceType, ACCESS_ALLOWED_ACE_TYPE);
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
        PSID aceSid = const_cast<DWORD*>(&ace->SidStart);

        EXPECT_FALSE(EqualSid(aceSid, const_cast<uint8_t*>(sidWorld.data())));
        if (EqualSid(aceSid, const_cast<uint8_t*>(sidSystem.data()))) {
            seenSystem = true;
            EXPECT_EQ(ace->Mask, static_cast<ACCESS_MASK>(GENERIC_ALL));
        } else if (EqualSid(aceSid, const_cast<uint8_t*>(sidAdmins.data()))) {
            seenAdmins = true;
            EXPECT_EQ(ace->Mask, static_cast<ACCESS_MASK>(GENERIC_ALL));
        } else if (EqualSid(aceSid, const_cast<uint8_t*>(sidInteractive.data()))) {
            seenInteractive = true;
            EXPECT_EQ(ace->Mask, kIndexerPipeClientAccess);
            EXPECT_EQ(ace->Mask & FILE_CREATE_PIPE_INSTANCE, 0u);
            EXPECT_EQ(ace->Mask & (WRITE_DAC | WRITE_OWNER | GENERIC_ALL), 0u);
        } else if (EqualSid(aceSid, const_cast<uint8_t*>(sidAuthUsers.data()))) {
            seenAuthUsers = true;
            EXPECT_EQ(ace->Mask, kIndexerPipeClientAccess);
            EXPECT_EQ(ace->Mask & FILE_CREATE_PIPE_INSTANCE, 0u);
            EXPECT_EQ(ace->Mask & (WRITE_DAC | WRITE_OWNER | GENERIC_ALL), 0u);
        } else {
            ADD_FAILURE() << "Unexpected SID in pipe DACL";
        }
    }
    EXPECT_TRUE(seenSystem);
    EXPECT_TRUE(seenAdmins);
    EXPECT_TRUE(seenInteractive);
    EXPECT_TRUE(seenAuthUsers);

    BOOL saclPresent = FALSE;
    BOOL saclDefaulted = FALSE;
    PACL sacl = nullptr;
    ASSERT_TRUE(GetSecurityDescriptorSacl(sd, &saclPresent, &sacl, &saclDefaulted));
    ASSERT_TRUE(saclPresent);
    ASSERT_NE(sacl, nullptr);
    ASSERT_EQ(sacl->AceCount, 1);
    LPVOID saclAce = nullptr;
    ASSERT_TRUE(GetAce(sacl, 0, &saclAce));
    const auto* mlAce = static_cast<const SYSTEM_MANDATORY_LABEL_ACE*>(saclAce);
    EXPECT_EQ(mlAce->Header.AceType, SYSTEM_MANDATORY_LABEL_ACE_TYPE);
    EXPECT_EQ(mlAce->Mask, static_cast<ACCESS_MASK>(SYSTEM_MANDATORY_LABEL_NO_WRITE_UP));
    SID_IDENTIFIER_AUTHORITY mlAuth = SECURITY_MANDATORY_LABEL_AUTHORITY;
    PSID mediumSid = nullptr;
    ASSERT_TRUE(AllocateAndInitializeSid(&mlAuth, 1, SECURITY_MANDATORY_MEDIUM_RID, 0, 0, 0, 0, 0, 0, 0, &mediumSid));
    EXPECT_TRUE(EqualSid(const_cast<DWORD*>(&mlAce->SidStart), mediumSid));
    FreeSid(mediumSid);
}

TEST(PipeServerTest, OpenedRequestBoostsSubsequentQueriesAndPersistsPerClientSid)
{
    constexpr uint64_t kRoot = 5;
    constexpr uint64_t kNow = 133800000000000000ULL;
    constexpr uint64_t kDay = 24ULL * 3600ULL * 10000000ULL;

    wchar_t tempBuf[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempBuf);
    const std::filesystem::path cacheDir =
        std::filesystem::path(tempBuf) / (L"atrium-pipe-frec-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(cacheDir);

    VolumeStore store(L"D:", kRoot, 1);
    store.Upsert(10, kRoot, L"PublicData", kFlagFolder);
    store.Upsert(11, 10, L"alpha_best.txt", kFlagHasMetadata, 100, kNow - 1 * kDay);
    store.Upsert(12, 10, L"alpha_secondary_longer.txt", kFlagHasMetadata, 100, kNow - 30 * kDay);

    FrecencyManager frecency(cacheDir.wstring());
    std::wstring capturedSid;

    const std::wstring pipeName = L"\\\\.\\pipe\\AtriumIndexerFrecTest." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    PipeServerConfig cfg;
    cfg.pipeName = pipeName;
    cfg.useProductionSecurity = false;
    cfg.workerCount = 1;
    cfg.onOpened = [&frecency, &capturedSid](const OpenedRequestMsg& msg, const QueryContext& ctx) {
        capturedSid = ctx.clientSid;
        frecency.NoteOpened(ctx.clientSid, msg.path, kNow);
    };
    cfg.onQuery = [&store, &frecency](const QueryRequestMsg& req, const QueryContext& ctx) {
        QueryContext qctx = ctx;
        qctx.nowFileTime = kNow;
        qctx.frecency = frecency.SnapshotForSid(ctx.clientSid);
        const SearchResult sr = ExecuteQuery(store, req.text, qctx);
        QueryReplyMsg reply{req.requestId, sr.totalMatches, {}};
        for (const SearchHit& h : sr.items)
            reply.items.push_back(QueryReplyItem{h.folder ? kItemFlagFolder : 0u, h.size, h.lastWrite, h.path});
        return reply;
    };

    PipeServer server(std::move(cfg));
    ASSERT_TRUE(server.Start());

    HANDLE pipe = CreateFileW(pipeName.c_str(), kIndexerPipeClientAccess, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, nullptr);
    ASSERT_NE(pipe, INVALID_HANDLE_VALUE);
    DWORD mode = PIPE_READMODE_MESSAGE;
    ASSERT_TRUE(SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr));

    HANDLE ioEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    OVERLAPPED ov{};
    ov.hEvent = ioEv;

    std::vector<uint8_t> req;
    std::vector<uint8_t> rep;
    // Baseline: alpha_best.txt ranks #1.
    ASSERT_TRUE(EncodeQueryRequest(QueryRequestMsg{1, 10, 0, L"alpha"}, req));
    ASSERT_TRUE(PipeRoundTrip(pipe, ov, req, rep));
    QueryReplyMsg before;
    ASSERT_TRUE(DecodeQueryReply(rep.data(), rep.size(), before));
    ASSERT_EQ(before.items.size(), 2u);
    EXPECT_EQ(before.items[0].fullPath, L"D:\\PublicData\\alpha_best.txt");

    // Send two OpenedRequest notifications for alpha_secondary_longer.txt, then query immediately (strict pipe FIFO).
    ASSERT_TRUE(EncodeOpenedRequest(OpenedRequestMsg{L"D:\\PublicData\\alpha_secondary_longer.txt"}, req));
    ASSERT_TRUE(SendPipeMessage(pipe, ov, nullptr, 5000, req));
    ASSERT_TRUE(SendPipeMessage(pipe, ov, nullptr, 5000, req));

    ASSERT_TRUE(EncodeQueryRequest(QueryRequestMsg{2, 10, 0, L"alpha"}, req));
    ASSERT_TRUE(PipeRoundTrip(pipe, ov, req, rep));
    QueryReplyMsg after;
    ASSERT_TRUE(DecodeQueryReply(rep.data(), rep.size(), after));
    ASSERT_EQ(after.items.size(), 2u);
    EXPECT_EQ(after.items[0].fullPath, L"D:\\PublicData\\alpha_secondary_longer.txt");
    EXPECT_TRUE(IsValidSidFileStem(capturedSid));
    EXPECT_TRUE(std::filesystem::exists(frecency.FilePathForSid(capturedSid)));

    CloseHandle(ioEv);
    CloseHandle(pipe);
    server.Stop();
    std::error_code ec;
    std::filesystem::remove_all(cacheDir, ec);
}

} // namespace
