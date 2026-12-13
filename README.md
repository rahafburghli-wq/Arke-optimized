# Arke Optimized

Experimental companion mod for Arke. It does not replace Arke, modify its binary, or rewrite shader packs.

## Android ARM64

The Android native build uses the Preloader SDK and is packaged as a .levipack.

- Hooks EGL and Vulkan presentation entry points when the device exposes interceptable symbols.
- Paces uncapped presentation to a configurable maximum FPS (default 60).
- Reads Android thermal-zone files when permissions and the device expose recognizable sensors.
- Reduces the FPS cap when readable SoC or skin/battery temperatures cross configured thresholds.
- Restores the cap gradually after the readings cool.

Android vendors expose different thermal-zone names and permissions. If no recognized sensor is readable, the fixed FPS cap can still work but automatic thermal step-down is unavailable. Vulkan entry-point interception is device/driver dependent.

## Windows x64

The Windows client build uses LeviLamina and is packaged as a LeviLauncher/LIP zip.

- Intercepts DXGI factory/swap-chain creation and hooks IDXGISwapChain::Present.
- Paces uncapped Present(0) calls to a configurable maximum FPS (default 60).
- Leaves VSync-controlled Present calls (SyncInterval greater than zero) untouched.
- Targets Arke 0.2.0 and the LeviLamina 26.60.x client line.

The Windows hook only catches swap chains created after the mod installs its DXGI factory hooks. If the game or Arke creates its swap chain earlier, or uses a different creation path, the log will show no effect. The governor does not read Windows GPU temperature; Windows support is currently a fixed frame-pacing cap rather than a thermal governor.

## What this can and cannot do

Reducing the presentation rate can reduce repeated GPU work when a game would otherwise render more frames than the selected cap. It can help reduce wasted work and improve frame pacing, at the cost of lower maximum FPS.

This companion cannot make an expensive shader pass cheaper without supported renderer controls or source-level integration with Arke. It does not change shader math, resolution, texture quality, shader-pack options, or Arke's shader compiler. It is not a guaranteed FPS booster and has not yet been validated in-game.

## Configuration

Android settings live in config/config.json in the .levipack.

Windows settings are created in the mod's LeviLamina config folder as config.ini. Defaults:

    enabled=true
    target_fps=60

Set target_fps from 30 to 240. Set enabled=false to turn the governor off. Restart the game after changing the file.

## Compatibility

- Android: ARM64, LeviLauncher Android, Minecraft Bedrock 1.26.x, Arke 0.2.0.
- Windows: x64, LeviLauncher with LeviLamina 26.60.x, Arke 0.2.0.

LeviLamina is not the Android loader. Android uses Preloader; Windows uses LeviLamina. See the LeviMC mod development guide at https://levimc.org/tutorials/develop/first-mod/.

## Testing

Use a clean, isolated instance. Test Arke alone first, then enable Arke Optimized. Compare the same scene and shader pack with the same graphics settings. Disable the companion immediately if the game crashes, rendering glitches, or frame pacing becomes worse.
