#pragma once

#include <atomic>
#include <thread>

#include <pl/Mod.hpp>
#include <pl/memory/Hook.hpp>

namespace arke_optimized {

struct OptimizerConfig {
    bool enabled{true};
    int maxFps{60};
    int minFps{30};
    bool thermalGovernor{true};
    int socWarmC{65};
    int socHotC{70};
    int socCriticalC{78};
    int surfaceWarmC{40};
    int surfaceHotC{42};
    int surfaceCriticalC{45};
    int recoverySeconds{20};
    int sampleIntervalMs{1500};
};

class ArkeOptimizedMod {
public:
    static ArkeOptimizedMod& instance();

    ArkeOptimizedMod();
    bool load();
    bool enable();
    bool disable();
    bool unload();

private:
    bool loadConfig();
    bool installPresentHooks();
    void thermalLoop();
    void stopThermalLoop();

    ll::mod::NativeMod& mSelf;
    OptimizerConfig mConfig;
    std::thread mThermalThread;
    std::atomic<bool> mStopThermal{false};
    int mCurrentFps{60};
    void* mEglLibrary{nullptr};
    void* mVulkanLibrary{nullptr};
    pl::memory::HookHandle mEglHook;
    pl::memory::HookHandle mVulkanHook;
};

} // namespace arke_optimized
