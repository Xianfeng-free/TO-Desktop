// Global MTA WinRT initialization environment for GoogleTest binaries.
#include <gtest/gtest.h>
#include <winrt/base.h>

#include <memory>

namespace {

class MtaEnvironment : public ::testing::Environment {
public:
    void SetUp() override
    {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        initialized_ = true;
    }

    void TearDown() override
    {
        if (initialized_) {
            winrt::uninit_apartment();
            initialized_ = false;
        }
    }

private:
    bool initialized_ = false;
};

[[maybe_unused]] const ::testing::Environment* const kMtaEnv = ::testing::AddGlobalTestEnvironment(std::make_unique<MtaEnvironment>().release());

} // namespace
