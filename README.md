# Arke Optimized

Experimental Android companion mod for Arke on LeviLauncher. This project is being built in the user's Arke-optimized repository.

## First milestone: Android ARM64

This build is a frame-pacing and thermal-governor companion. It does not replace Arke, modify its binary, or rewrite shader packs.

- Limits EGL/Vulkan presentation to a configurable maximum FPS.
- Reads Android thermal-zone files when permissions and the device expose recognizable sensors.
- Reduces the FPS cap when reported SoC or skin/battery temperatures cross configured thresholds.
- Restores the cap gradually after the readings cool.
- Logs which presentation hooks were installed and whether thermal sensors were readable.

## What this can and cannot do

Reducing the presentation rate can reduce GPU work when the game would otherwise render more frames than the selected cap. It may help sustained power draw and heat, at the cost of lower maximum FPS.

This companion cannot make an expensive shader pass cheaper or optimize Arke's shader compiler without supported renderer controls or source-level integration with Arke. It does not change shader math, resolution, texture quality, or shader-pack options.

Android vendors expose different thermal-zone names and permissions. If no recognized sensor is readable, the fixed FPS cap still works but automatic thermal step-down is unavailable. Android drivers may also expose Vulkan presentation through device-specific function pointers; if the exported loader symbol cannot be intercepted, the log reports that no Vulkan hook was installed.

## Defaults

- Maximum FPS: 60
- Minimum FPS at critical thermal load: 30
- SoC warm / hot / critical: 65 / 70 / 78 °C
- Surface/battery warm / hot / critical: 40 / 42 / 45 °C
- Recovery: one 5-FPS step every 20 seconds
- Sensor polling: every 1.5 seconds

Settings live in config/config.json in the mod package. The config schema is included for LeviLauncher configuration editing.

## Build and compatibility

The Android workflow builds an ARM64 .levipack using the official Preloader SDK. Android native mods use Preloader; they are not LeviLamina mods.

Intended target: Android ARM64, LeviLauncher Android, Minecraft Bedrock 1.26.x, Arke 0.2.0.

This is an experimental first build, not a verified stable release. Test it in an isolated LeviLauncher instance first. If anything crashes or rendering behaves incorrectly, disable Arke Optimized and launch with Arke alone.

A separate Windows build uses LeviLamina and will need its own renderer integration; it is not included in this Android-first milestone.
