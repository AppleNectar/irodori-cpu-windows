# Native Windows build script for irodori-cpu-windows using LLVM clang-cl (preferred) or MSVC cl.exe.
# Works without CMake installed; uses CMakeLists.txt as the single source of truth for version.
#
# Usage:
#   .\build.ps1                            # Build release build\irodori-cpu-windows.exe (auto-detects clang-cl)
#   .\build.ps1 -StaticRuntime             # Build standalone exe with static CRT (/MT)
#   .\build.ps1 -Tests                     # Also build test executables and peak.exe
#   .\build.ps1 -Compiler cl               # Force MSVC cl.exe instead of clang-cl
#   .\build.ps1 -Clean                     # Clean build directory before building

param(
    [switch]$Tests,
    [switch]$StaticRuntime,
    [switch]$DebugBuild,
    [switch]$Clean,
    [ValidateSet("auto", "clang-cl", "cl")]
    [string]$Compiler = "auto",
    [string]$BuildDir = "build"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$Root = $PSScriptRoot
$OutDir = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $Root $BuildDir }

if ($Clean -and (Test-Path $OutDir)) {
    Remove-Item -Recurse -Force $OutDir
}

function Find-VcVars64 {
    $candidates = @()
    $pf86 = ${env:ProgramFiles(x86)}
    if ($pf86) {
        $vswhere = Join-Path $pf86 "Microsoft Visual Studio\Installer\vswhere.exe"
        if (Test-Path $vswhere) {
            $installs = & $vswhere -all -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null
            foreach ($dir in $installs) {
                if ($dir) { $candidates += (Join-Path $dir "VC\Auxiliary\Build\vcvars64.bat") }
            }
        }
    }
    foreach ($year in @("18", "2026", "2022", "2019")) {
        foreach ($edition in @("Community", "Professional", "Enterprise", "BuildTools")) {
            $candidates += "C:\Program Files\Microsoft Visual Studio\$year\$edition\VC\Auxiliary\Build\vcvars64.bat"
            if ($pf86) { $candidates += "$pf86\Microsoft Visual Studio\$year\$edition\VC\Auxiliary\Build\vcvars64.bat" }
        }
    }
    foreach ($p in $candidates | Select-Object -Unique) {
        if (Test-Path $p) { return $p }
    }
    throw "Could not find Visual Studio vcvars64.bat. Install Visual Studio 2022 or Build Tools with C++ x64 workload."
}

function Import-VcVars64 {
    param([string]$VcVarsPath)
    if (Get-Command link.exe -ErrorAction SilentlyContinue) { return }
    Write-Host "Loading MSVC SDK environment from $VcVarsPath..."
    $lines = cmd /c "`"$VcVarsPath`" >nul && set"
    if ($LASTEXITCODE -ne 0) { throw "vcvars64.bat failed with exit code $LASTEXITCODE" }
    foreach ($line in $lines) {
        $idx = $line.IndexOf('=')
        if ($idx -gt 0) {
            $name = $line.Substring(0, $idx)
            $val = $line.Substring($idx + 1)
            [System.Environment]::SetEnvironmentVariable($name, $val, "Process")
        }
    }
}

function Find-ClangCl {
    param([string]$VcVarsPath)
    $candidates = @()
    if ($VcVarsPath) {
        $vsRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $VcVarsPath)))
        $candidates += (Join-Path $vsRoot "VC\Tools\Llvm\x64\bin\clang-cl.exe")
    }
    $cmd = Get-Command clang-cl.exe -ErrorAction SilentlyContinue
    if ($cmd) { $candidates += $cmd.Source }
    $candidates += @(
        "C:\Program Files\LLVM\bin\clang-cl.exe",
        "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\Llvm\x64\bin\clang-cl.exe",
        "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Tools\Llvm\x64\bin\clang-cl.exe",
        "C:\Program Files\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe",
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin\clang-cl.exe",
        "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Tools\Llvm\x64\bin\clang-cl.exe",
        "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
    )
    $best = $null
    $bestVer = [version]"0.0.0"
    foreach ($p in ($candidates | Select-Object -Unique)) {
        if (-not (Test-Path $p)) { continue }
        $verLine = (& $p --version 2>$null | Select-Object -First 1)
        if ($verLine -match '(\d+\.\d+\.\d+)') {
            $v = [version]$Matches[1]
            if ($v -gt $bestVer) { $bestVer = $v; $best = $p }
        } elseif (-not $best) {
            $best = $p
        }
    }
    return $best
}

$VcVarsPath = Find-VcVars64
Import-VcVars64 $VcVarsPath

$ClangClPath = Find-ClangCl $VcVarsPath
$UseClang = $false
if ($Compiler -eq "clang-cl") {
    if (-not $ClangClPath) { throw "clang-cl.exe not found. Install LLVM (winget install LLVM.LLVM) or pass -Compiler cl." }
    $UseClang = $true
} elseif ($Compiler -eq "auto" -and $ClangClPath) {
    $UseClang = $true
}

if ($UseClang) {
    Write-Host "Using compiler: $ClangClPath"
} else {
    Write-Host "Using compiler: MSVC cl.exe (install LLVM for faster clang-cl AVX2/AVX-512 codegen)"
}

# Generate version.h and release-keys.h from CMakeLists.txt + tools/release-keys.pub
$cmakeText = Get-Content -Raw -Encoding UTF8 (Join-Path $Root "CMakeLists.txt")
if ($cmakeText -notmatch 'project\(irodori-cpu\s+VERSION\s+([0-9.]+)') {
    throw "Could not parse project version from CMakeLists.txt"
}
$Version = $Matches[1]
$VersionSuffix = ""
if ($cmakeText -match 'set\(IRODORI_VERSION_SUFFIX\s+"([^"]*)"\)') {
    $VersionSuffix = $Matches[1]
}
$FullVersion = "$Version$VersionSuffix"
$Repo = "AppleNectar/irodori-cpu-windows"
if ($cmakeText -match 'set\(IRODORI_RELEASE_REPOSITORY\s+([^\s]+)\s+CACHE') {
    $Repo = $Matches[1]
}
$KeysText = Get-Content -Raw -Encoding UTF8 (Join-Path $Root "tools\release-keys.pub")

$GenDir = Join-Path $OutDir "generated"
$ObjBase = Join-Path $OutDir "obj\base"
$ObjAvx2 = Join-Path $OutDir "obj\avx2"
$ObjAvx512 = Join-Path $OutDir "obj\avx512"
$ObjRel = Join-Path $OutDir "obj\release"
$ObjCli = Join-Path $OutDir "obj\cli"
$ObjTests = Join-Path $OutDir "obj\tests"
foreach ($d in @($OutDir, $GenDir, $ObjBase, $ObjAvx2, $ObjAvx512, $ObjRel, $ObjCli, $ObjTests)) {
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}

$verContent = (Get-Content -Raw -Encoding UTF8 (Join-Path $Root "tools\version.h.in")).Replace('@IRODORI_FULL_VERSION@', $FullVersion)
$keysContent = (Get-Content -Raw -Encoding UTF8 (Join-Path $Root "tools\release-keys.h.in")).Replace('@IRODORI_RELEASE_REPOSITORY@', $Repo).Replace('@IRODORI_RELEASE_KEYS_TEXT@', $KeysText)
[System.IO.File]::WriteAllText((Join-Path $GenDir "version.h"), $verContent, (New-Object System.Text.UTF8Encoding($false)))
[System.IO.File]::WriteAllText((Join-Path $GenDir "release-keys.h"), $keysContent, (New-Object System.Text.UTF8Encoding($false)))

$crt = if ($StaticRuntime) { if ($DebugBuild) { "/MTd" } else { "/MT" } } else { if ($DebugBuild) { "/MDd" } else { "/MD" } }
$opt = if ($DebugBuild) { @("/Od", "/Z7") } elseif ($UseClang) { @("/O2", "/clang:-O3", "/DNDEBUG") } else { @("/O2", "/DNDEBUG") }
$commonFlags = @("/nologo", "/std:c++17", "/EHsc", "/W3", "/utf-8", $crt) + $opt + @(
    "/DNOMINMAX", "/DWIN32_LEAN_AND_MEAN", "/D_USE_MATH_DEFINES", "/D_CRT_SECURE_NO_WARNINGS"
)

function Quote-Arg {
    param([string]$s)
    if ($s.Length -eq 0) { return '""' }
    if ($s -notmatch '[\s"]') { return $s }
    # Follow Windows CommandLineToArgvW rules: double backslashes before '"' and before closing '"'.
    $escaped = [regex]::Replace($s, '(\\*)"', '$1$1\"')
    $escaped = [regex]::Replace($escaped, '(\\+)$', '$1$1')
    return '"' + $escaped + '"'
}

function Invoke-Compile {
    param([string[]]$Sources, [string]$ObjDir, [string[]]$ExtraFlags)
    $fullSources = @($Sources | ForEach-Object { Join-Path $Root $_ })
    if (-not $UseClang) {
        $args = @("/c", "/MP") + $commonFlags + $ExtraFlags + @("/Fo$ObjDir\") + $fullSources
        & cl.exe @args
        if ($LASTEXITCODE -ne 0) { throw "cl.exe failed (exit $LASTEXITCODE) for $ObjDir" }
        return
    }
    $maxJobs = [Math]::Max(2, [Environment]::ProcessorCount)
    $running = New-Object System.Collections.ArrayList
    $failed = $false
    foreach ($src in $fullSources) {
        while ($running.Count -ge $maxJobs) {
            Start-Sleep -Milliseconds 30
            for ($i = $running.Count - 1; $i -ge 0; $i--) {
                $item = $running[$i]
                if ($item.Proc.HasExited) {
                    $out = $item.OutTask.GetAwaiter().GetResult()
                    $err = $item.ErrTask.GetAwaiter().GetResult()
                    if ($out) { Write-Host $out.TrimEnd() }
                    if ($err) { Write-Host $err.TrimEnd() }
                    if ($item.Proc.ExitCode -ne 0) { $failed = $true }
                    $item.Proc.Dispose()
                    $running.RemoveAt($i)
                }
            }
            if ($failed) { break }
        }
        if ($failed) { break }
        $objName = [System.IO.Path]::GetFileNameWithoutExtension($src) + ".obj"
        $objPath = Join-Path $ObjDir $objName
        $argList = @("/c", "-m64") + $commonFlags + $ExtraFlags + @("/Fo$objPath", $src)
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $ClangClPath
        $psi.Arguments = ($argList | ForEach-Object { Quote-Arg $_ }) -join " "
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $proc = [System.Diagnostics.Process]::Start($psi)
        [void]$running.Add([PSCustomObject]@{
            Proc    = $proc
            OutTask = $proc.StandardOutput.ReadToEndAsync()
            ErrTask = $proc.StandardError.ReadToEndAsync()
            Src     = $src
        })
    }
    foreach ($item in $running) {
        $item.Proc.WaitForExit()
        $out = $item.OutTask.GetAwaiter().GetResult()
        $err = $item.ErrTask.GetAwaiter().GetResult()
        if ($out) { Write-Host $out.TrimEnd() }
        if ($err) { Write-Host $err.TrimEnd() }
        if ($item.Proc.ExitCode -ne 0) { $failed = $true }
        $item.Proc.Dispose()
    }
    if ($failed) { throw "clang-cl failed for $ObjDir" }
}

$CoreSources = @(
    "src\gguf.cpp", "src\codec.cpp", "src\fast-decoder.cpp", "src\codec-conv.cpp",
    "src\dit.cpp", "src\linear.cpp", "src\speaker.cpp", "src\duration.cpp",
    "src\unicode.cpp", "src\text-normalizer.cpp", "src\sentences.cpp", "src\speaking.cpp",
    "src\tokenizer.cpp", "src\text-encoder.cpp", "src\sampler.cpp", "src\options.cpp",
    "src\synthesizer.cpp", "src\json.cpp", "src\stages.cpp", "src\wav.cpp",
    "src\audio\opus.cpp", "src\audio\opus-range.cpp", "src\audio\opus-celt.cpp",
    "src\audio\opus-pitch.cpp", "src\audio\opus-analysis.cpp", "src\audio\opus-mdct.cpp",
    "src\audio\opus-energy.cpp", "src\audio\opus-allocation.cpp", "src\audio\opus-pvq.cpp",
    "src\audio\opus-silk.cpp", "src\audio\opus-silk-tables.cpp", "src\audio\opus-silk-lsf.cpp",
    "src\audio\opus-silk-code.cpp", "src\audio\opus-silk-analysis.cpp", "src\audio\opus-silk-quant.cpp",
    "src\audio\pcm.cpp", "src\audio\flac.cpp", "src\resample.cpp", "src\loudness.cpp",
    "src\encoder.cpp", "src\voice-file.cpp", "src\parallel.cpp", "src\cores.cpp", "src\pages.cpp",
    "src\kernels\dispatch.cpp", "src\kernels\plain.cpp", "src\kernels\plain-upsample.cpp",
    "src\audio\fft.cpp", "src\audio\mp3-tables.cpp", "src\audio\mp3-huffman-tables.cpp",
    "src\audio\mp3-huffman.cpp", "src\audio\mp3-filterbank.cpp", "src\audio\mp3-psycho.cpp",
    "src\audio\mp3-scalefac.cpp", "src\audio\mp3-quant.cpp", "src\audio\mp3.cpp",
    "src\audio\aac-tables.cpp", "src\audio\aac-huffman-tables.cpp", "src\audio\aac-huffman.cpp",
    "src\audio\aac-tns.cpp", "src\audio\aac-mdct.cpp", "src\audio\aac-psycho.cpp",
    "src\audio\aac-quant.cpp", "src\audio\aac.cpp"
)

$Avx2Sources = @(
    "src\kernels\avx2.cpp", "src\kernels\avx2-products.cpp", "src\kernels\avx2-codec.cpp",
    "src\kernels\avx2-pack.cpp", "src\kernels\avx2-spectral.cpp", "src\kernels\avx2-upsample.cpp"
)

$Avx512BaseSources = @(
    "src\kernels\avx512.cpp", "src\kernels\avx512-products.cpp", "src\kernels\avx512-codec.cpp",
    "src\kernels\avx512-pack.cpp", "src\kernels\avx512-spectral.cpp", "src\kernels\avx512-upsample.cpp",
    "src\kernels\avx512-skx.cpp"
)

$ReleaseSources = @(
    "tools\release.cpp", "tools\signature.cpp", "tools\p256.cpp",
    "tools\sha256.cpp", "tools\sha512.cpp", "tools\subprocess.cpp"
)

$CliSources = @(
    "tools\main.cpp", "tools\serve.cpp", "tools\worker.cpp", "tools\models.cpp",
    "tools\voice.cpp", "tools\update.cpp", "tools\http.cpp", "tools\server.cpp",
    "tools\speech-output.cpp"
)

$IncSrc = "/I$(Join-Path $Root 'src')"
$IncTools = "/I$(Join-Path $Root 'tools')"
$IncGen = "/I$GenDir"

Write-Host "[1/5] Compiling core sources..."
Invoke-Compile -Sources $CoreSources -ObjDir $ObjBase -ExtraFlags @($IncSrc)

Write-Host "[2/5] Compiling AVX2 / AVX-VNNI kernels..."
if ($UseClang) {
    Invoke-Compile -Sources $Avx2Sources -ObjDir $ObjAvx2 -ExtraFlags @($IncSrc, "/arch:AVX2", "/clang:-ffp-contract=off")
    Invoke-Compile -Sources @("src\kernels\avx-vnni.cpp") -ObjDir $ObjAvx2 -ExtraFlags @($IncSrc, "/arch:AVX2", "-mavxvnni", "/clang:-ffp-contract=off")
} else {
    Invoke-Compile -Sources ($Avx2Sources + @("src\kernels\avx-vnni.cpp")) -ObjDir $ObjAvx2 -ExtraFlags @($IncSrc, "/arch:AVX2")
}

Write-Host "[3/5] Compiling AVX-512 kernels..."
if ($UseClang) {
    Invoke-Compile -Sources $Avx512BaseSources -ObjDir $ObjAvx512 -ExtraFlags @($IncSrc, "/arch:AVX512")
    Invoke-Compile -Sources @("src\kernels\avx512-vnni.cpp") -ObjDir $ObjAvx512 -ExtraFlags @($IncSrc, "/arch:AVX512", "-mavx512vnni")
    Invoke-Compile -Sources @("src\kernels\avx512-bf16.cpp") -ObjDir $ObjAvx512 -ExtraFlags @($IncSrc, "/arch:AVX512", "-mavx512bf16")
} else {
    Invoke-Compile -Sources ($Avx512BaseSources + @("src\kernels\avx512-vnni.cpp", "src\kernels\avx512-bf16.cpp")) -ObjDir $ObjAvx512 -ExtraFlags @($IncSrc, "/arch:AVX512")
}

Write-Host "[4/5] Archiving libraries and compiling CLI..."
# Baseline objects come first in irodori.lib so shared STL COMDATs resolve without AVX2/AVX-512 instructions.
$baseObjs = @(Get-ChildItem $ObjBase -Filter "*.obj" | ForEach-Object { $_.FullName })
$avx2Objs = @(Get-ChildItem $ObjAvx2 -Filter "*.obj" | ForEach-Object { $_.FullName })
$avx512Objs = @(Get-ChildItem $ObjAvx512 -Filter "*.obj" | ForEach-Object { $_.FullName })
$IrodoriLib = Join-Path $OutDir "irodori.lib"
& lib.exe /nologo "/OUT:$IrodoriLib" @($baseObjs + $avx2Objs + $avx512Objs)
if ($LASTEXITCODE -ne 0) { throw "lib.exe failed for irodori.lib" }

Invoke-Compile -Sources $ReleaseSources -ObjDir $ObjRel -ExtraFlags @($IncSrc, $IncTools)
$relObjs = @(Get-ChildItem $ObjRel -Filter "*.obj" | ForEach-Object { $_.FullName })
$ReleaseLib = Join-Path $OutDir "irodori-release.lib"
& lib.exe /nologo "/OUT:$ReleaseLib" @relObjs
if ($LASTEXITCODE -ne 0) { throw "lib.exe failed for irodori-release.lib" }

Invoke-Compile -Sources $CliSources -ObjDir $ObjCli -ExtraFlags @($IncSrc, $IncTools, $IncGen)
$cliObjs = @(Get-ChildItem $ObjCli -Filter "*.obj" | ForEach-Object { $_.FullName })

Write-Host "[5/5] Linking irodori-cpu-windows.exe..."
$MainExe = Join-Path $OutDir "irodori-cpu-windows.exe"
& link.exe /nologo "/OUT:$MainExe" @cliObjs $IrodoriLib $ReleaseLib ws2_32.lib shell32.lib
if ($LASTEXITCODE -ne 0) { throw "link.exe failed for irodori-cpu-windows.exe" }
Write-Host "Built: $MainExe"

if ($Tests) {
    Write-Host "Building tests and benchmarks..."
    $testTargets = @(
        @{ Name = "kernels-check"; Sources = @("tests\kernels-check.cpp", "tests\kernels-check-codec.cpp"); Libs = @($IrodoriLib); Extra = @($IncSrc) },
        @{ Name = "gguf-check"; Sources = @("tests\gguf-check.cpp"); Libs = @($IrodoriLib); Extra = @($IncSrc) },
        @{ Name = "sentences-check"; Sources = @("tests\sentences-check.cpp"); Libs = @($IrodoriLib); Extra = @($IncSrc) },
        @{ Name = "parallel-check"; Sources = @("tests\parallel-check.cpp"); Libs = @($IrodoriLib); Extra = @($IncSrc) },
        @{ Name = "signature-check"; Sources = @("tests\signature-check.cpp"); Libs = @($ReleaseLib); Extra = @($IncTools) },
        @{ Name = "update-check"; Sources = @("tests\update-check.cpp"); Libs = @($ReleaseLib); Extra = @($IncTools) },
        @{ Name = "audio-check"; Sources = @("tests\audio-check.cpp"); Libs = @($IrodoriLib); Extra = @($IncSrc) },
        @{ Name = "opus-check"; Sources = @("tests\opus-check.cpp"); Libs = @($IrodoriLib); Extra = @($IncSrc) },
        @{ Name = "gguf-dump"; Sources = @("tools\gguf-dump.cpp"); Libs = @($IrodoriLib); Extra = @($IncSrc) },
        @{ Name = "peak"; Sources = @("bench\peak.cpp"); Libs = @(); Extra = @() }
    )
    foreach ($t in $testTargets) {
        $tDir = Join-Path $ObjTests $t.Name
        New-Item -ItemType Directory -Force -Path $tDir | Out-Null
        Invoke-Compile -Sources $t.Sources -ObjDir $tDir -ExtraFlags $t.Extra
        $objs = @(Get-ChildItem $tDir -Filter "*.obj" | ForEach-Object { $_.FullName })
        $exe = Join-Path $OutDir "$($t.Name).exe"
        $linkArgs = @("/nologo", "/OUT:$exe") + $objs + @($t.Libs)
        & link.exe @linkArgs
        if ($LASTEXITCODE -ne 0) { throw "link.exe failed for $($t.Name).exe" }
    }
    Write-Host "Built all test binaries in $OutDir"
}
