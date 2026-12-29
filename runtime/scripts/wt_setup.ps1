# Make a sibling git worktree of this checkout on a new branch and configure its build (graphics shell off: fast, no network).
#   pwsh scripts\wt_setup.ps1 svc-time          -> ..\svc-time on branch svc-time, build dir runtime\build\release configured
# The recompiler ABI header is read from recomp\include of this repository (or NXRT_RECOMP_INCLUDE; see proj.ps1) unless -AbiInclude names a folder.
param([Parameter(Mandatory = $true)][string]$Name, [string]$AbiInclude = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$parent = Split-Path -Parent $root
. (Join-Path $PSScriptRoot "proj.ps1")
if (-not $AbiInclude) { $AbiInclude = $recomp }
$dir = Join-Path $parent $Name
git -C $root worktree add -b $Name $dir HEAD
if ($LASTEXITCODE) { exit $LASTEXITCODE }
$rt = Join-Path $dir "runtime"   # the worktree holds the whole repository
$bd = Join-Path $rt "build\release"
$cfg = "cmake -S `"$rt`" -B `"$bd`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DNXRT_BUILD_GFX=OFF -DNXRT_BUILD_LIFT_TESTS=OFF -DNXRT_RECOMP_INCLUDE=`"$AbiInclude`""
$sccache = (Get-Command sccache -ErrorAction SilentlyContinue).Source
if (-not $sccache -and $env:NX_TOOLCHAIN -and (Test-Path (Join-Path $env:NX_TOOLCHAIN 'bin\sccache.exe'))) { $sccache = Join-Path $env:NX_TOOLCHAIN 'bin\sccache.exe' }
if ($sccache) {
    $sccache = $sccache.Replace('\', '/')
    $cfg += " -DCMAKE_C_COMPILER_LAUNCHER=`"$sccache`" -DCMAKE_CXX_COMPILER_LAUNCHER=`"$sccache`""
}
cmd /c "call `"$(Join-Path $rt 'scripts\env.cmd')`" && $cfg"
exit $LASTEXITCODE
