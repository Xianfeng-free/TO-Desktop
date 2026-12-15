// Global COM initialization environment for headless WARP rendering tests.
#include <gtest/gtest.h>
#include <objbase.h>

namespace atrium::render_test {

namespace {

class ComEnvironment : public ::testing::Environment {
public:
    void SetUp() override { hr_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); }
    void TearDown() override
    {
        if (SUCCEEDED(hr_))
            CoUninitialize();
    }

private:
    HRESULT hr_ = E_FAIL;
};

[[maybe_unused]] const ::testing::Environment* const kComEnv = ::testing::AddGlobalTestEnvironment(std::make_unique<ComEnvironment>().release());

} // namespace

} // namespace atrium::render_test
