#include "mod/ArkeOptimizedMod.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <windows.h>
#include <dxgi1_6.h>

#include "ll/api/memory/Hook.h"

namespace arke_optimized {
namespace {

using CreateFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);
using CreateFactory2Fn = HRESULT(WINAPI*)(UINT, REFIID, void**);

using CreateSwapChainFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory*,
    IUnknown*,
    DXGI_SWAP_CHAIN_DESC*,
    IDXGISwapChain**
);

using CreateSwapChainForHwndFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*,
    IUnknown*,
    HWND,
    const DXGI_SWAP_CHAIN_DESC1*,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*,
    IDXGIOutput*,
    IDXGISwapChain1**
);

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);

constexpr size_t kFactoryCreateSwapChainSlot = 10;
// IDXGIFactory2::CreateSwapChainForHwnd is vtable slot 13 (IUnknown=0..2, IDXGIObject=3..6, IDXGIFactory=7..11, IDXGIFactory1=12).
constexpr size_t kFactory2CreateSwapChainForHwndSlot = 13;
constexpr size_t kSwapChainPresentSlot = 8;

std::atomic<bool> gPacingEnabled{false};
std::atomic<int> gTargetFps{60};
std::atomic<std::int64_t> gNextDeadlineNs{0};

std::mutex gHookMutex;
HMODULE gDxgiModule = nullptr;
bool gOwnsDxgiReference = false;

void* gFactory1Target = nullptr;
void* gFactory1Original = nullptr;
void* gFactory2Target = nullptr;
void* gFactory2Original = nullptr;
void* gCreateSwapChainTarget = nullptr;
void* gCreateSwapChainOriginal = nullptr;
void* gCreateSwapChainForHwndTarget = nullptr;
void* gCreateSwapChainForHwndOriginal = nullptr;
void* gPresentTarget = nullptr;
void* gPresentOriginal = nullptr;

HRESULT STDMETHODCALLTYPE createSwapChainDetour(
    IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**
);
HRESULT STDMETHODCALLTYPE createSwapChainForHwndDetour(
    IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**
);
HRESULT STDMETHODCALLTYPE presentDetour(IDXGISwapChain*, UINT, UINT);
HRESULT WINAPI createFactory1Detour(REFIID, void**);
HRESULT WINAPI createFactory2Detour(UINT, REFIID, void**);

std::int64_t steadyNowNs() noexcept {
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
    std::int64_t previousDeadline = gNextDeadlineNs.load(std::memory_order_relaxed);
    std::int64_t deadlineNs = nowNs;

    for (;;) {
        if (previousDeadline == 0 || previousDeadline < nowNs - intervalNs * 2) {
            deadlineNs = nowNs;
        } else {
            deadlineNs = (std::max)(nowNs, previousDeadline);
        }

        const std::int64_t nextDeadline = deadlineNs + intervalNs;
        if (gNextDeadlineNs.compare_exchange_weak(
                previousDeadline,
                nextDeadline,
                std::memory_order_relaxed,
                std::memory_order_relaxed)) {
            break;
        }
    }

    if (deadlineNs > nowNs) {
        std::this_thread::sleep_until(
            std::chrono::steady_clock::time_point(std::chrono::nanoseconds(deadlineNs)));
    }
}

bool hookFunction(void* target, void* detour, void*& original) {
    if (target == nullptr || detour == nullptr) {
        return false;
    }

    const int result = ll::memory::hook(
        target,
        detour,
        &original,
        ll::memory::HookPriority::High,
        false
    );
    return result == 0 && original != nullptr;
}

void unhookFunction(void* target, void* detour) {
    if (target != nullptr && detour != nullptr) {
        ll::memory::unhook(target, detour, false);
    }
}

void capturePresent(IDXGISwapChain* swapChain);

void captureFactory(IUnknown* factoryUnknown) {
    if (factoryUnknown == nullptr) {
        return;
    }

    IDXGIFactory2* factory2 = nullptr;
    const HRESULT queryResult = factoryUnknown->QueryInterface(
        __uuidof(IDXGIFactory2),
        reinterpret_cast<void**>(&factory2)
    );
    if (FAILED(queryResult) || factory2 == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(gHookMutex);
    void** vtable = *reinterpret_cast<void***>(factory2);

    if (gCreateSwapChainTarget == nullptr && vtable[kFactoryCreateSwapChainSlot] != nullptr) {
        void* target = vtable[kFactoryCreateSwapChainSlot];
        if (hookFunction(
                target,
                ll::memory::toFuncPtr(&createSwapChainDetour),
                gCreateSwapChainOriginal)) {
            gCreateSwapChainTarget = target;
        }
    }

    if (gCreateSwapChainForHwndTarget == nullptr &&
        vtable[kFactory2CreateSwapChainForHwndSlot] != nullptr) {
        void* target = vtable[kFactory2CreateSwapChainForHwndSlot];
        if (hookFunction(
                target,
                ll::memory::toFuncPtr(&createSwapChainForHwndDetour),
                gCreateSwapChainForHwndOriginal)) {
            gCreateSwapChainForHwndTarget = target;
        }
    }

    factory2->Release();
}

void capturePresent(IDXGISwapChain* swapChain) {
    if (swapChain == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(gHookMutex);
    if (gPresentTarget != nullptr) {
        return;
    }

    void** vtable = *reinterpret_cast<void***>(swapChain);
    void* target = vtable[kSwapChainPresentSlot];
    if (target == nullptr) {
        return;
    }

    if (hookFunction(target, ll::memory::toFuncPtr(&presentDetour), gPresentOriginal)) {
        gPresentTarget = target;
    }
}

HRESULT STDMETHODCALLTYPE createSwapChainDetour(
    IDXGIFactory* factory,
    IUnknown* device,
    DXGI_SWAP_CHAIN_DESC* description,
    IDXGISwapChain** swapChain
) {
    auto original = reinterpret_cast<CreateSwapChainFn>(gCreateSwapChainOriginal);
    if (original == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }

    const HRESULT result = original(factory, device, description, swapChain);
    if (SUCCEEDED(result) && swapChain != nullptr && *swapChain != nullptr) {
        capturePresent(*swapChain);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE createSwapChainForHwndDetour(
    IDXGIFactory2* factory,
    IUnknown* device,
    HWND window,
    const DXGI_SWAP_CHAIN_DESC1* description,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreenDescription,
    IDXGIOutput* restrictToOutput,
    IDXGISwapChain1** swapChain
) {
    auto original = reinterpret_cast<CreateSwapChainForHwndFn>(gCreateSwapChainForHwndOriginal);
    if (original == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }

    const HRESULT result = original(
        factory,
        device,
        window,
        description,
        fullscreenDescription,
        restrictToOutput,
        swapChain
    );
    if (SUCCEEDED(result) && swapChain != nullptr && *swapChain != nullptr) {
        capturePresent(static_cast<IDXGISwapChain*>(*swapChain));
    }
    return result;
}

HRESULT STDMETHODCALLTYPE presentDetour(IDXGISwapChain* swapChain, UINT syncInterval, UINT flags) {
    auto original = reinterpret_cast<PresentFn>(gPresentOriginal);
    if (original == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }

    // Leave VSync-controlled presentation untouched. The limiter only handles
    // uncapped Present(0) calls, avoiding a second frame limiter on top of VSync.
    if (syncInterval == 0) {
        paceBeforePresent();
    } else {
        gNextDeadlineNs.store(0, std::memory_order_relaxed);
    }

    return original(swapChain, syncInterval, flags);
}

HRESULT WINAPI createFactory1Detour(REFIID interfaceId, void** factory) {
    auto original = reinterpret_cast<CreateFactory1Fn>(gFactory1Original);
    if (original == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }

    const HRESULT result = original(interfaceId, factory);
    if (SUCCEEDED(result) && factory != nullptr && *factory != nullptr) {
        captureFactory(static_cast<IUnknown*>(*factory));
    }
    return result;
}

HRESULT WINAPI createFactory2Detour(UINT flags, REFIID interfaceId, void** factory) {
    auto original = reinterpret_cast<CreateFactory2Fn>(gFactory2Original);
    if (original == nullptr) {
        return DXGI_ERROR_INVALID_CALL;
    }

    const HRESULT result = original(flags, interfaceId, factory);
    if (SUCCEEDED(result) && factory != nullptr && *factory != nullptr) {
        captureFactory(static_cast<IUnknown*>(*factory));
    }
    return result;
}

bool installExportHook(HMODULE module, const char* exportName, void* detour, void*& target, void*& original) {
    if (module == nullptr || target != nullptr) {
        return target != nullptr;
    }

    const FARPROC proc = GetProcAddress(module, exportName);
    if (proc == nullptr) {
        return false;
    }

    void* resolvedTarget = ll::memory::toFuncPtr(proc);
    if (!hookFunction(resolvedTarget, detour, original)) {
        return false;
    }

    target = resolvedTarget;
    return true;
}

bool installDxgiHooks() {
    gDxgiModule = GetModuleHandleW(L"dxgi.dll");
    if (gDxgiModule == nullptr) {
        gDxgiModule = LoadLibraryW(L"dxgi.dll");
        gOwnsDxgiReference = gDxgiModule != nullptr;
    }
    if (gDxgiModule == nullptr) {
        return false;
    }

    const bool factory1 = installExportHook(
        gDxgiModule,
        "CreateDXGIFactory1",
        ll::memory::toFuncPtr(&createFactory1Detour),
        gFactory1Target,
        gFactory1Original
    );
    const bool factory2 = installExportHook(
        gDxgiModule,
        "CreateDXGIFactory2",
        ll::memory::toFuncPtr(&createFactory2Detour),
        gFactory2Target,
        gFactory2Original
    );

    return factory1 || factory2;
}

void uninstallDxgiHooks() {
    gPacingEnabled.store(false, std::memory_order_release);

    unhookFunction(gPresentTarget, ll::memory::toFuncPtr(&presentDetour));
    unhookFunction(
        gCreateSwapChainForHwndTarget,
        ll::memory::toFuncPtr(&createSwapChainForHwndDetour)
    );
    unhookFunction(gCreateSwapChainTarget, ll::memory::toFuncPtr(&createSwapChainDetour));
    unhookFunction(gFactory2Target, ll::memory::toFuncPtr(&createFactory2Detour));
    unhookFunction(gFactory1Target, ll::memory::toFuncPtr(&createFactory1Detour));

    gPresentTarget = nullptr;
    gPresentOriginal = nullptr;
    gCreateSwapChainForHwndTarget = nullptr;
    gCreateSwapChainForHwndOriginal = nullptr;
    gCreateSwapChainTarget = nullptr;
    gCreateSwapChainOriginal = nullptr;
    gFactory2Target = nullptr;
    gFactory2Original = nullptr;
    gFactory1Target = nullptr;
    gFactory1Original = nullptr;
    gNextDeadlineNs.store(0, std::memory_order_relaxed);

    if (gOwnsDxgiReference && gDxgiModule != nullptr) {
        FreeLibrary(gDxgiModule);
    }
    gDxgiModule = nullptr;
    gOwnsDxgiReference = false;
}

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

} // namespace

ArkeOptimizedMod& ArkeOptimizedMod::instance() {
    static ArkeOptimizedMod mod;
    return mod;
}

ArkeOptimizedMod::ArkeOptimizedMod() : mSelf(*ll::mod::NativeMod::current()) {}

bool ArkeOptimizedMod::loadConfig() {
    std::error_code error;
    const auto configDir = mSelf.getConfigDir();
    std::filesystem::create_directories(configDir, error);
    if (error) {
        mSelf.getLogger().error("Could not create config directory: {}", error.message());
        return false;
    }

    const auto configPath = configDir / "config.ini";
    if (!std::filesystem::exists(configPath, error)) {
        std::ofstream output(configPath);
        if (!output) {
            mSelf.getLogger().error("Could not create {}", configPath.string());
            return false;
        }
        output << "enabled=true\n";
        output << "target_fps=60\n";
    }

    std::ifstream input(configPath);
    if (!input) {
        mSelf.getLogger().error("Could not read {}", configPath.string());
        return false;
    }

    std::string line;
    while (std::getline(input, line)) {
        line = trim(std::move(line));
        if (line.empty() || line.front() == '#' || line.front() == ';') {
            continue;
        }

        const auto separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }

        const std::string key = trim(line.substr(0, separator));
        const std::string value = trim(line.substr(separator + 1));

        if (key == "enabled") {
            mConfigEnabled = (value == "true" || value == "1" || value == "on");
        } else if (key == "target_fps") {
            try {
                mTargetFps = std::clamp(std::stoi(value), 30, 240);
            } catch (...) {
                mSelf.getLogger().warn("Invalid target_fps '{}'; using 60", value);
                mTargetFps = 60;
            }
        }
    }

    return true;
}

bool ArkeOptimizedMod::load() {
    mSelf.getLogger().info("Loading Arke Optimized Windows client mod");
    return loadConfig();
}

bool ArkeOptimizedMod::enable() {
    if (!mConfigEnabled) {
        mSelf.getLogger().info("Frame pacing is disabled in config.ini");
        return true;
    }

    gTargetFps.store(mTargetFps, std::memory_order_relaxed);
    gNextDeadlineNs.store(0, std::memory_order_relaxed);

    if (!installDxgiHooks()) {
        mSelf.getLogger().warn(
            "Could not hook DXGI factory creation. No frame-pacing changes were applied."
        );
        return true;
    }

    gPacingEnabled.store(true, std::memory_order_release);
    mSelf.getLogger().info(
        "DXGI factory hooks installed. Uncapped Present(0) calls will be limited to {} FPS; "
        "VSync-controlled calls are left untouched.",
        mTargetFps
    );
    mSelf.getLogger().warn(
        "This is an experimental frame-pacing governor. It does not rewrite Arke shader code "
        "or reduce the cost of an individual shader pass."
    );
    return true;
}

bool ArkeOptimizedMod::disable() {
    uninstallDxgiHooks();
    mSelf.getLogger().info("Arke Optimized Windows frame pacing disabled");
    return true;
}

} // namespace arke_optimized
