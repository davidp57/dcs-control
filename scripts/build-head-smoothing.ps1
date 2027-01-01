#Requires -Version 7
# Builds the head smoothing OpenXR layer (native/head_smoothing) into artifacts/native/head-smoothing and runs its tests:
# the filter (head_smoothing_tests) and the built DLL over a fake runtime (head_smoothing_harness). None judges the clock.
# The tests are left out when they passed with the same inputs (scripts/test-cache.ps1).
# -OpenXrInclude: the OpenXR headers when external/cheeky is not checked out next to this script (a separate worktree).
param([string]$OpenXrInclude)
$ErrorActionPreference = 'Stop'
$workspaceRoot = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'build-jobs.ps1')  # Get-BuildJobs: the compile jobs at once
. (Join-Path $PSScriptRoot 'test-cache.ps1')
$wrapper = Join-Path $PSScriptRoot 'msvc.cmd'
Assert-FullTestRun 'Head smoothing'
# dcsvr_keys.h and settings_io.hpp are pupil shift's own; the copies of the first must match.
& (Join-Path $PSScriptRoot 'check-contracts.ps1') -Only 'native/'
$source = Join-Path $workspaceRoot 'native/head_smoothing'
$build = Join-Path $workspaceRoot 'artifacts/native/head-smoothing'
$configure = @('-S', $source, '-B', $build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release')
if ($OpenXrInclude) { $configure += "-DOPENXR_INCLUDE=$($OpenXrInclude -replace '\\', '/')" }
& $wrapper cmake @configure
if ($LASTEXITCODE -ne 0) { throw 'Head smoothing configuration failed.' }
& $wrapper cmake --build $build --parallel (Get-BuildJobs)
if ($LASTEXITCODE -ne 0) { throw 'Head smoothing build failed.' }
$testFingerprint = Get-NativeTestFingerprint $build @($source) -NoDcs
if (-not (Test-NativeTestsCurrent $build $testFingerprint)) {
    Clear-NativeTestsPassed $build
    & $wrapper ctest --test-dir $build --output-on-failure --no-tests=error | Tee-Object -Variable testOutput
    if ($LASTEXITCODE -ne 0) { throw 'Head smoothing tests failed.' }
    Save-TestSkips $build $testOutput
    Save-NativeTestsPassed $build $testFingerprint
}
