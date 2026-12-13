#include "mod/ArkeOptimizedMod.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <dirent.h>
#include <dlfcn.h>
#include <EGL/egl.h>
#include <vulkan/vulkan.h>

#include <nlohmann/json.hpp>

namespace arke_optimized {
namespace {

using EglSwapBuffersFn = EGLBoolean(EGLAPIENTRY*)(EGLDisplay, EGLSurface);
using VkQueuePresentFn = VkResult(VKAPI_PTR*)(VkQueue, const VkPresentInfoKHR*);

EglSwapBuffersFn gOriginalEglSwapBuffers = nullptr;
VkQueuePresentFn gOriginalVkQueuePresent = nullptr;

std::atomic<bool> gPacingEnabled{false};
std::atomic<int> gTargetFps{60};
std::atomic<std::int64_t> gNextDeadlineNs{0};
std::atomic<std::int64_t> gLastHookEntryNs{0};

std::int64_t steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void paceBeforePresent() noexcept {
    if (!gPacingEnabled.load(std::memory_order_relaxed)) {
        return;
    }

    const int fps = gTargetFps.load(std::memory_order_relaxed);
    if (fps < 1) {
        return;
    }

    const std::int64_t intervalNs = 1'000'000'000LL / fps;
    const std::int64_t nowNs = steadyNowNs();

    // EGL and Vulkan can both be present in one process. Ignore near-simultaneous
    // callbacks so a frame is not paced twice if both paths are reached.
    const std::int64_t previousEntry = gLastHookEntryNs.exchange(nowNs, std::memory_order_relaxed);
    if (previousEntry > 0 && nowNs - previousEntry < std::min<std::int64_t>(2'000'000LL, intervalNs / 4)) {
        return;
    }

    std::int64_t previousDeadline = gNextDeadlineNs.load(std::memory_order_relaxed);
    std::int64_t deadlineNs = nowNs;

    for (;;) {
        if (previousDeadline == 0 || previousDeadline < nowNs - intervalNs * 2) {
            deadlineNs = nowNs;
        } else {
            deadlineNs = std::max(nowNs, previousDeadline);
        }

        const std::int64_t nextDeadline = deadlineNs + intervalNs;
        if (gNextDeadlineNs.compare_exchange_weak(
                previousDeadline, nextDeadline, std::memory_order_relaxed, std::memory_order_relaxed)) {
            break;
        }
    }

    if (deadlineNs > nowNs) {
        std::this_thread::sleep_until(
            std::chrono::steady_clock::time_point(std::chrono::nanoseconds(deadlineNs)));
    }
}

EGLBoolean EGLAPIENTRY eglSwapBuffersDetour(EGLDisplay display, EGLSurface surface) {
    paceBeforePresent();
    if (gOriginalEglSwapBuffers == nullptr) {
        return EGL_FALSE;
    }
    return gOriginalEglSwapBuffers(display, surface);
}

VkResult VKAPI_CALL vkQueuePresentDetour(VkQueue queue, const VkPresentInfoKHR* presentInfo) {
    paceBeforePresent();
    if (gOriginalVkQueuePresent == nullptr) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    return gOriginalVkQueuePresent(queue, presentInfo);
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

bool readTextFile(const std::filesystem::path& path, std::string& value) {
    std::ifstream input(path);
    if (!input) {
        return false;
    }
    std::getline(input, value);
    return !value.empty();
}

bool readTemperature(const std::filesystem::path& path, float& temperatureC) {
    std::string raw;
    if (!readTextFile(path, raw)) {
        return false;
    }

    char* end = nullptr;
    const float value = std::strtof(raw.c_str(), &end);
    if (end == raw.c_str() || value <= 0.0F) {
        return false;
    }

    // Most Linux/Android thermal-zone interfaces report milli-degrees Celsius.
    temperatureC = value > 1000.0F ? value / 1000.0F : value;
    return temperatureC >= 1.0F && temperatureC <= 130.0F;
}

struct ThermalReadings {
    bool hasSoc{false};
    bool hasSurface{false};
    float socC{0.0F};
    float surfaceC{0.0F};
};

ThermalReadings readThermalZones() {
    ThermalReadings readings;
    DIR* directory = opendir("/sys/class/thermal");
    if (directory == nullptr) {
        return readings;
    }

    while (dirent* entry = readdir(directory)) {
        const std::string name(entry->d_name);
        if (name.rfind("thermal_zone", 0) != 0) {
            continue;
        }

        const std::filesystem::path zonePath = std::filesystem::path("/sys/class/thermal") / name;
        std::string type;
        float temperature = 0.0F;
        if (!readTextFile(zonePath / "type", type) ||
            !readTemperature(zonePath / "temp", temperature)) {
            continue;
        }

        const std::string normalizedType = lower(type);
        const bool isSurface = normalizedType.find("skin") != std::string::npos ||
                               normalizedType.find("battery") != std::string::npos ||
                               normalizedType.find("batt") != std::string::npos;
        const bool isSoc = normalizedType.find("cpu") != std::string::npos ||
                           normalizedType.find("gpu") != std::string::npos ||
                           normalizedType.find("soc") != std::string::npos ||
                           normalizedType.find("ap") != std::string::npos ||
                           normalizedType.find("cluster") != std::string::npos ||
                           normalizedType.find("junction") != std::string::npos;

        if (isSurface) {
            readings.hasSurface = true;
            readings.surfaceC = std::max(readings.surfaceC, temperature);
        } else if (isSoc) {
            readings.hasSoc = true;
            readings.socC = std::max(readings.socC, temperature);
        }
    }

    closedir(directory);
    return readings;
}

nlohmann::json defaultConfigJson() {
    return {
        {"enabled", true},
        {"max_fps", 60},
        {"min_fps", 30},
        {"thermal_governor", true},
        {"soc_warm_c", 65},
        {"soc_hot_c", 70},
        {"soc_critical_c", 78},
        {"surface_warm_c", 40},
        {"surface_hot_c", 42},
        {"surface_critical_c", 45},
        {"recovery_seconds", 20},
        {"sample_interval_ms", 1500}
    };
}

} // namespace

ArkeOptimizedMod& ArkeOptimizedMod::instance() {
    static ArkeOptimizedMod mod;
    return mod;
}

ArkeOptimizedMod::ArkeOptimizedMod() : mSelf(*ll::mod::NativeMod::current()) {}

bool ArkeOptimizedMod::loadConfig() {
    std::error_code error;
    std::filesystem::create_directories(mSelf.getConfigDir(), error);
    if (error) {
        mSelf.getLogger().error("Could not create config directory: {}", error.message());
        return false;
    }

    const auto configPath = mSelf.getConfigDir() / "config.json";
    if (!std::filesystem::exists(configPath, error)) {
        std::ofstream output(configPath);
        if (!output) {
            mSelf.getLogger().error("Could not create {}", configPath.string());
            return false;
        }
        output << defaultConfigJson().dump(2) << '\n';
    }

    try {
        std::ifstream input(configPath);
        if (!input) {
            mSelf.getLogger().error("Could not read {}", configPath.string());
            return false;
        }
        nlohmann::json json;
        input >> json;

        mConfig.enabled = json.value("enabled", true);
        mConfig.maxFps = std::clamp(json.value("max_fps", 60), 30, 120);
        mConfig.minFps = std::clamp(json.value("min_fps", 30), 20, mConfig.maxFps);
        mConfig.thermalGovernor = json.value("thermal_governor", true);
        mConfig.socWarmC = std::clamp(json.value("soc_warm_c", 65), 45, 95);
        mConfig.socHotC = std::clamp(json.value("soc_hot_c", 70), mConfig.socWarmC, 100);
        mConfig.socCriticalC = std::clamp(json.value("soc_critical_c", 78), mConfig.socHotC, 110);
        mConfig.surfaceWarmC = std::clamp(json.value("surface_warm_c", 40), 30, 55);
        mConfig.surfaceHotC = std::clamp(json.value("surface_hot_c", 42), mConfig.surfaceWarmC, 60);
        mConfig.surfaceCriticalC = std::clamp(json.value("surface_critical_c", 45), mConfig.surfaceHotC, 65);
        mConfig.recoverySeconds = std::clamp(json.value("recovery_seconds", 20), 5, 180);
        mConfig.sampleIntervalMs = std::clamp(json.value("sample_interval_ms", 1500), 500, 10000);
    } catch (const std::exception& exception) {
        mSelf.getLogger().error("Invalid config.json: {}", exception.what());
        return false;
    }

    return true;
}

bool ArkeOptimizedMod::load() {
    mSelf.getLogger().info("Loading Arke Optimized for Android");
    if (!loadConfig()) {
        return false;
    }

    mCurrentFps = mConfig.maxFps;
    gTargetFps.store(mCurrentFps, std::memory_order_relaxed);
    return true;
}

bool ArkeOptimizedMod::installPresentHooks() {
    bool installedAny = false;

    mEglLibrary = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    if (mEglLibrary != nullptr) {
        void* target = dlsym(mEglLibrary, "eglSwapBuffers");
        if (target != nullptr) {
            mEglHook = pl::memory::HookHandle(
                target,
                reinterpret_cast<void*>(&eglSwapBuffersDetour),
                reinterpret_cast<void**>(&gOriginalEglSwapBuffers),
                pl::memory::HookPriority::Low);
            installedAny = mEglHook.installed() || installedAny;
        }
    }

    mVulkanLibrary = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (mVulkanLibrary != nullptr) {
        void* target = dlsym(mVulkanLibrary, "vkQueuePresentKHR");
        if (target != nullptr) {
            mVulkanHook = pl::memory::HookHandle(
                target,
                reinterpret_cast<void*>(&vkQueuePresentDetour),
                reinterpret_cast<void**>(&gOriginalVkQueuePresent),
                pl::memory::HookPriority::Low);
            installedAny = mVulkanHook.installed() || installedAny;
        }
    }

    if (mEglHook.installed()) {
        mSelf.getLogger().info("Installed EGL presentation hook");
    }
    if (mVulkanHook.installed()) {
        mSelf.getLogger().info("Installed Vulkan presentation hook");
    }
    if (!installedAny) {
        mSelf.getLogger().warn("No EGL/Vulkan present hook was available; this device may not be supported yet");
    }

    return installedAny;
}

bool ArkeOptimizedMod::enable() {
    if (!mConfig.enabled) {
        mSelf.getLogger().info("Optimizer disabled by config");
        return true;
    }

    const bool hooksInstalled = installPresentHooks();
    if (!hooksInstalled) {
        return true;
    }

    gNextDeadlineNs.store(0, std::memory_order_relaxed);
    gLastHookEntryNs.store(0, std::memory_order_relaxed);
    gTargetFps.store(mCurrentFps, std::memory_order_relaxed);
    gPacingEnabled.store(true, std::memory_order_release);

    if (mConfig.thermalGovernor) {
        mStopThermal.store(false, std::memory_order_release);
        mThermalThread = std::thread([this]() { thermalLoop(); });
    }

    mSelf.getLogger().info(
        "Arke Optimized active: max {} FPS, thermal governor {}",
        mConfig.maxFps,
        mConfig.thermalGovernor ? "on" : "off");
    return true;
}

void ArkeOptimizedMod::thermalLoop() {
    using Clock = std::chrono::steady_clock;
    auto lastRecovery = Clock::now();
    bool warnedNoSensor = false;

    while (!mStopThermal.load(std::memory_order_acquire)) {
        const ThermalReadings readings = readThermalZones();
        if (!readings.hasSoc && !readings.hasSurface) {
            if (!warnedNoSensor) {
                mSelf.getLogger().warn("No readable CPU/GPU/SoC or skin/battery thermal zones; fixed FPS cap remains active");
                warnedNoSensor = true;
            }
        } else {
            int requestedFps = mConfig.maxFps;
            bool critical = false;
            bool hot = false;
            bool warm = false;

            if (readings.hasSoc) {
                critical = critical || readings.socC >= static_cast<float>(mConfig.socCriticalC);
                hot = hot || readings.socC >= static_cast<float>(mConfig.socHotC);
                warm = warm || readings.socC >= static_cast<float>(mConfig.socWarmC);
            }
            if (readings.hasSurface) {
                critical = critical || readings.surfaceC >= static_cast<float>(mConfig.surfaceCriticalC);
                hot = hot || readings.surfaceC >= static_cast<float>(mConfig.surfaceHotC);
                warm = warm || readings.surfaceC >= static_cast<float>(mConfig.surfaceWarmC);
            }

            if (critical) {
                requestedFps = mConfig.minFps;
            } else if (hot) {
                requestedFps = std::max(mConfig.minFps, (mConfig.maxFps * 3) / 4);
            } else if (warm) {
                requestedFps = std::max(mConfig.minFps, (mConfig.maxFps * 5) / 6);
            }

            const auto now = Clock::now();
            if (requestedFps < mCurrentFps) {
                mCurrentFps = requestedFps;
                lastRecovery = now;
            } else if (requestedFps > mCurrentFps) {
                if (now - lastRecovery >= std::chrono::seconds(mConfig.recoverySeconds)) {
                    mCurrentFps = std::min(requestedFps, mCurrentFps + 5);
                    lastRecovery = now;
                }
            } else {
                lastRecovery = now;
            }

            const int previousTarget = gTargetFps.exchange(mCurrentFps, std::memory_order_relaxed);
            if (previousTarget != mCurrentFps) {
                mSelf.getLogger().info(
                    "Thermal governor changed presentation cap to {} FPS (SoC {:.1f} C, surface {:.1f} C)",
                    mCurrentFps,
                    readings.hasSoc ? readings.socC : -1.0F,
                    readings.hasSurface ? readings.surfaceC : -1.0F);
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(mConfig.sampleIntervalMs));
    }
}

void ArkeOptimizedMod::stopThermalLoop() {
    mStopThermal.store(true, std::memory_order_release);
    if (mThermalThread.joinable()) {
        mThermalThread.join();
    }
}

bool ArkeOptimizedMod::disable() {
    gPacingEnabled.store(false, std::memory_order_release);
    stopThermalLoop();

    mEglHook.reset();
    mVulkanHook.reset();

    gOriginalEglSwapBuffers = nullptr;
    gOriginalVkQueuePresent = nullptr;
    gNextDeadlineNs.store(0, std::memory_order_relaxed);
    gLastHookEntryNs.store(0, std::memory_order_relaxed);

    if (mEglLibrary != nullptr) {
        dlclose(mEglLibrary);
        mEglLibrary = nullptr;
    }
    if (mVulkanLibrary != nullptr) {
        dlclose(mVulkanLibrary);
        mVulkanLibrary = nullptr;
    }

    mSelf.getLogger().info("Arke Optimized disabled");
    return true;
}

bool ArkeOptimizedMod::unload() {
    return disable();
}

} // namespace arke_optimized
