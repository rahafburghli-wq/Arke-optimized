#pragma once

#include "ll/api/mod/NativeMod.h"

namespace arke_optimized {

class ArkeOptimizedMod {
public:
    static ArkeOptimizedMod& instance();

    ArkeOptimizedMod();

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return mSelf; }

    bool load();
    bool enable();
    bool disable();

private:
    bool loadConfig();

    ll::mod::NativeMod& mSelf;
    bool mConfigEnabled{true};
    int  mTargetFps{60};
};

} // namespace arke_optimized
