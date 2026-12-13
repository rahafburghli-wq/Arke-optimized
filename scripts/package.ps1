param(
    [string]$NdkHome = "",
    [string]$BuildDirectory = "build-arm64-v8a"
)

$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($NdkHome)) {
    if (-not [string]::IsNullOrWhiteSpace($env:ANDROID_NDK_HOME)) {
        $NdkHome = $env:ANDROID_NDK_HOME
    } elseif (-not [string]::IsNullOrWhiteSpace($env:ANDROID_HOME)) {
        $NdkHome = Join-Path $env:ANDROID_HOME "ndk/28.2.13676358"
    } else {
        throw "Set ANDROID_HOME or ANDROID_NDK_HOME, or pass -NdkHome."
    }
}

$Toolchain = Join-Path $NdkHome "build/cmake/android.toolchain.cmake"
if (-not (Test-Path $Toolchain)) {
    throw "Android NDK toolchain not found: $Toolchain"
}

cmake -S . -B $BuildDirectory -G Ninja "-DCMAKE_TOOLCHAIN_FILE=$Toolchain" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 -DANDROID_STL=c++_shared
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }
cmake --build $BuildDirectory --target levi_package
if ($LASTEXITCODE -ne 0) { throw "Android package build failed." }
Write-Host "Package created under $BuildDirectory"
