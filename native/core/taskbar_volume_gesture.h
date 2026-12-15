// Accumulates high-resolution wheel motion without carrying it between app icons.
#pragma once

#include <string>

namespace atrium {

// Keep partial wheel notches only while the pointer stays on the same target.
class TaskbarVolumeWheel {
public:
    int Add(const std::wstring& key, int delta)
    {
        if (key != key_) {
            key_ = key;
            remainder_ = 0;
        }
        if (key.empty())
            return remainder_ = 0;
        remainder_ += delta;
        const int notches = remainder_ / 120;
        remainder_ %= 120;
        return notches;
    }
    void Reset()
    {
        key_.clear();
        remainder_ = 0;
    }

private:
    std::wstring key_;
    int remainder_ = 0;
};

} // namespace atrium
