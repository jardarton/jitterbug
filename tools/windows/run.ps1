<#
.SYNOPSIS
jitterbug's Vulkan backend tested on this machine's own drivers.

.DESCRIPTION
Runs the Windows build's test programs (bin\, from nix build
.#windows-vk-tests) on one Vulkan device: first the software renderer
alone against the stored hashes (no GPU), then the Vulkan backend against
the software one (parity, depth export too), against the stored hashes
and in the public API's own tests, then jb-bench on both. Each step's output goes to a log of its own in the results
directory, and summary.txt there lists every step's result, the pass and
fail counts and the bench tables.

No validation layer is needed (-Validation asks for one). The device is
chosen with JB_VULKAN_DEVICE, which the programs read: a substring of the
device's name (case-sensitive, as "NVIDIA" or "Intel"), or its index.
Without -Device the devices are listed and nothing is run.

.PARAMETER Device
The device to run on: a substring of its name or its index.

.PARAMETER SeedScale
Multiplies the number of fuzz seeds of each parity step (default 1).

.PARAMETER Quick
A short run: a quarter of the fuzz seeds, the 8x steps and the bench left
out, and the API tests in their short form (--short).

.PARAMETER Only
Runs only the steps whose names match this regular expression (as
"^vk-parity-fuzz" or "soft|seed"); one that matches none is an error
(exit status 2).

.PARAMETER NoBench
Leaves jb-bench out.

.PARAMETER Validation
Runs the Vulkan steps with Khronos' validation layer (JB_VULKAN_VALIDATION=1;
it must be installed, as with the Vulkan SDK).

.PARAMETER KeepImplicitLayers
Leaves the implicit Vulkan layers on (overlays and the like, which other
software installs); by default they are off (VK_LOADER_LAYERS_DISABLE),
as on Linux the tests run without them.

.PARAMETER Jobs
How many steps run side by side (default 3): most of a step is the software
renderer it compares with, not the GPU. The bench always runs alone. A GPU
reset takes every step then running with it: look for the cause with -Jobs 1.

.PARAMETER TimeoutMinutes
A step running longer is stopped and fails (default 20).

.PARAMETER Results
The directory the results go to (default results\<device>-<time> here).

.EXAMPLE
powershell -ExecutionPolicy Bypass -File run.ps1
Lists the Vulkan devices.

.EXAMPLE
powershell -ExecutionPolicy Bypass -File run.ps1 -Device NVIDIA
Runs every step on the device whose name contains NVIDIA.
#>
param(
    [string]$Device = "",
    [int]$SeedScale = 1,
    [switch]$Quick,
    [string]$Only = "",
    [switch]$NoBench,
    [switch]$Validation,
    [switch]$KeepImplicitLayers,
    [int]$Jobs = 3,
    [int]$TimeoutMinutes = 20,
    [string]$Results = ""
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = "Stop"

$Root = $PSScriptRoot
$Bin = Join-Path $Root "bin"
# The programs are given paths with forward slashes: they name files by
# what follows the last one (tests/seed_replay.c).
function Fwd([string]$p) { return $p.Replace('\', '/') }
$Data = Fwd (Join-Path $Root "data")
$Seeds = @(Get-ChildItem (Join-Path $Root "data\seed") -Filter *.jbt | Sort-Object Name |
           ForEach-Object { Fwd $_.FullName })
$Lists = @(Get-ChildItem (Join-Path $Root "data\conformance") -Filter *.jbc | Sort-Object Name |
           ForEach-Object { Fwd $_.FullName })
$Scaled = "$Data/seed/scaled"
$Expected = "$Data/first-light/expected.txt"
$ExpectedDepth = "$Data/first-light/expected-depth.txt"
$DemoExpected = "$Data/demo/expected.txt"
$Scenes = "$Data/scenes"

foreach ($v in "JB_TEST_BACKEND", "JB_VULKAN_DEVICE", "JB_VULKAN_VALIDATION", "JB_VK_FORCE_PHANTOM") {
    Remove-Item "Env:$v" -ErrorAction SilentlyContinue
}
if (-not $KeepImplicitLayers) { $env:VK_LOADER_LAYERS_DISABLE = "~implicit~" }

# ---------------------------------------------------------------------------
# Running a program

# One argument as the C runtime splits a command line.
function Quote([string]$a) {
    if ($a -eq "") { return '""' }
    if ($a -notmatch '[\s"]') { return $a }
    return '"' + ($a -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
}

# Starts bin\<exe> with its arguments in dir, its output to go to log.
function Start-Program([string]$exe, [string[]]$arguments, [string]$log, [string]$dir) {
    $start = @{
        FilePath = (Join-Path $Bin $exe); WorkingDirectory = $dir; NoNewWindow = $true
        PassThru = $true; RedirectStandardOutput = "$log.stdout"; RedirectStandardError = "$log.stderr"
    }
    $line = ""
    if ($arguments.Count -gt 0) {
        $line = ($arguments | ForEach-Object { Quote $_ }) -join " "
        $start.ArgumentList = $line
    }
    Set-Content -Path $log -Value "> $exe $line" -Encoding ASCII
    $p = Start-Process @start
    $null = $p.Handle # so that ExitCode is kept
    return $p
}

# Waits up to ms for a program to end (stopping it then), puts its output
# (stdout, then stderr) in log and returns its exit status, -1 when stopped.
function Complete-Program($p, [string]$log, [int]$ms) {
    if (-not $p.HasExited -and -not $p.WaitForExit($ms)) {
        try { $p.Kill() } catch { }
        [void]$p.WaitForExit(30000)
        $status = -1
    } else {
        $status = $p.ExitCode
    }
    foreach ($part in "$log.stdout", "$log.stderr") {
        if (Test-Path $part) {
            Get-Content $part | Add-Content -Path $log -Encoding ASCII
            # A step started meanwhile may hold it open: gone at the end.
            Remove-Item $part -ErrorAction SilentlyContinue
        }
    }
    if ($status -eq -1) {
        Add-Content -Path $log -Encoding ASCII `
            -Value "> timed out after $TimeoutMinutes min: stopped (the output above is what it printed)"
    }
    return $status
}

# What fails a run whatever its exit status (as ctest's
# FAIL_REGULAR_EXPRESSION does on Linux).
$FailPattern = "Vulkan validation error|jb_vk_force: no context on Vulkan|" +
               "jb_vk_force: [0-9]+ primitives? not drawn on Vulkan"

$Steps = New-Object System.Collections.ArrayList
$Running = New-Object System.Collections.ArrayList
$Made = New-Object System.Collections.ArrayList # the steps' logs and directories
$StepNo = 0

# A step: bin\<exe> with its arguments, on Vulkan when vk
# (JB_TEST_BACKEND=vk, and the device), what it proves for the summary,
# and expect, a pattern its output must have. Starts it once fewer than
# Jobs run, and returns whether it is one of the run's.
function Step([string]$name, [string]$what, [bool]$vk, [string]$exe, [string[]]$arguments,
              [string]$expect = "") {
    if ($Only -ne "" -and $name -notmatch $Only) { return $false }
    Wait-Steps ([Math]::Max(1, $Jobs) - 1)
    $script:StepNo++
    $log = Join-Path $ResultsDir ("{0:D2}-{1}.log" -f $script:StepNo, $name)
    $dir = Join-Path $ResultsDir "out\$name"
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    if ($vk) {
        $env:JB_TEST_BACKEND = "vk"
        $env:JB_VULKAN_DEVICE = $Device
        if ($Validation) { $env:JB_VULKAN_VALIDATION = "1" }
    }
    [void]$script:Made.Add([pscustomobject]@{ Log = $log; Dir = $dir })
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    $process = Start-Program $exe $arguments $log $dir
    foreach ($v in "JB_TEST_BACKEND", "JB_VULKAN_DEVICE", "JB_VULKAN_VALIDATION") {
        Remove-Item "Env:$v" -ErrorAction SilentlyContinue
    }
    $step = [pscustomobject]@{
        Name = $name; Result = ""; Seconds = 0.0; Why = ""; What = $what
        Log = (Split-Path $log -Leaf)
    }
    [void]$script:Steps.Add($step)
    [void]$script:Running.Add([pscustomobject]@{
        Step = $step; No = $script:StepNo; Process = $process; Clock = $clock
        Log = $log; Expect = $expect
    })
    return $true
}

# Waits until at most most steps run, finishing each as it ends.
function Wait-Steps([int]$most) {
    while ($true) {
        foreach ($r in @($script:Running)) {
            if ($r.Process.HasExited -or $r.Clock.Elapsed.TotalMinutes -ge $TimeoutMinutes) {
                $script:Running.Remove($r)
                Complete-Step $r
            }
        }
        if ($script:Running.Count -le $most) { return }
        Start-Sleep -Milliseconds 50
    }
}

# A step that ended, or ran out of time: its result, kept and printed.
function Complete-Step($r) {
    $status = Complete-Program $r.Process $r.Log 0
    $secs = $r.Clock.Elapsed.TotalSeconds
    $text = Get-Content $r.Log -Raw
    $result = "PASS"
    $why = ""
    if ($status -eq -1) {
        $result = "FAIL"; $why = ("timed out: stopped after {0:N0} s (-TimeoutMinutes {1})" -f $secs, $TimeoutMinutes)
    } elseif ($status -ne 0) {
        $result = "FAIL"; $why = "exit status $status"
    } elseif ($text -match $FailPattern) {
        $result = "FAIL"; $why = "the log says: " + $Matches[0]
    } elseif ($r.Expect -ne "" -and $text -notmatch $r.Expect) {
        $result = "FAIL"; $why = "the log lacks: $($r.Expect)"
    }
    $r.Step.Result = $result
    $r.Step.Seconds = $secs
    $r.Step.Why = $why
    $color = "Green"
    if ($result -ne "PASS") { $color = "Red" }
    Write-Host ("[{0:D2}] {1,-30} {2} {3,7:N1} s {4}" -f $r.No, $r.Step.Name, $result, $secs, $why) `
        -ForegroundColor $color
}

# ---------------------------------------------------------------------------
# The devices: test_vk_wide on each index in turn, which names the device
# the backend sees there (and checks its 64- and 128-bit maths), until an
# index has none.

function Get-Devices([string]$dir) {
    $found = @()
    for ($i = 0; $i -lt 16; $i++) {
        $env:JB_VULKAN_DEVICE = "$i"
        $log = Join-Path $dir "device-$i.log"
        $p = Start-Program "test_vk_wide.exe" @() $log $dir
        Remove-Item Env:JB_VULKAN_DEVICE
        $status = Complete-Program $p $log ($TimeoutMinutes * 60 * 1000)
        $text = Get-Content $log -Raw
        if ($text -match "Vulkan device [0-9]+ \((.+)\) lacks (.+)") {
            $name = $Matches[1]
            $ok = "unsuitable: lacks " + $Matches[2].Trim()
        } elseif ($text -match "(?m)^device: (.+)$") {
            $name = $Matches[1].Trim()
            $ok = "vk_wide passed"
            if ($status -ne 0) { $ok = "vk_wide FAILED (exit status $status)" }
        } else {
            if ($i -eq 0) { Write-Host ($text.Trim()) }
            Remove-Item $log
            break
        }
        $found += [pscustomobject]@{ Index = $i; Name = $name; Wide = $ok }
    }
    return $found
}

$listDir = Join-Path ([System.IO.Path]::GetTempPath()) ("jitterbug-devices-" + [guid]::NewGuid())
New-Item -ItemType Directory -Force -Path $listDir | Out-Null
Write-Host "Vulkan devices, as jitterbug's backend sees them (JB_VULKAN_DEVICE=index):"
$Devices = @(Get-Devices $listDir)
foreach ($d in $Devices) { Write-Host ("  {0}: {1}  [{2}]" -f $d.Index, $d.Name, $d.Wide) }
$vulkaninfo = Get-Command vulkaninfo -ErrorAction SilentlyContinue

if ($Device -eq "") {
    Remove-Item -Recurse $listDir
    if ($vulkaninfo) { Write-Host "`n(vulkaninfo --summary shows the drivers' versions.)" }
    Write-Host "`nChoose one: run.ps1 -Device <a substring of its name, or its index>, as -Device NVIDIA"
    exit 0
}

$chosen = @($Devices | Where-Object {
    ($Device -match '^[0-9]+$' -and $_.Index -eq [int]$Device) -or
    ($Device -notmatch '^[0-9]+$' -and $_.Name.Contains($Device)) })
if ($chosen.Count -eq 0) {
    Remove-Item -Recurse $listDir
    Write-Host "No device matches -Device $Device." -ForegroundColor Red
    exit 2
}
$DeviceName = $chosen[0].Name

if ($Results -eq "") {
    $tag = ($DeviceName -replace '[^A-Za-z0-9]+', '-').Trim('-')
    $Results = Join-Path $Root ("results\$tag-" + (Get-Date -Format "yyyyMMdd-HHmmss"))
}
New-Item -ItemType Directory -Force -Path $Results | Out-Null
$ResultsDir = (Resolve-Path $Results).Path
Move-Item (Join-Path $listDir "*.log") $ResultsDir
Remove-Item -Recurse $listDir
if ($vulkaninfo) {
    try {
        Start-Process -FilePath $vulkaninfo.Source -ArgumentList "--summary" -NoNewWindow -Wait `
            -RedirectStandardOutput (Join-Path $ResultsDir "vulkaninfo.txt") `
            -RedirectStandardError (Join-Path $ResultsDir "vulkaninfo-stderr.txt")
    } catch { }
}

Write-Host "`nDevice: $DeviceName (JB_VULKAN_DEVICE=$Device)"
Write-Host "Results: $ResultsDir`n"

# ---------------------------------------------------------------------------
# The steps

# When the steps began, for the driver resets (TDRs) logged since.
$RunStart = Get-Date
$RunJobs = $Jobs
$q = 1
if ($Quick) { $q = 4 }
function Seeds([int]$n) { return [Math]::Max(1, [int][Math]::Floor($n * $SeedScale / $q)) }
# FIRST and LAST of the next n fuzz seeds: each job its own, and none of
# the ones ctest plays on lavapipe.
$NextSeed = 20001
function Take([int]$n) {
    $first = $script:NextSeed
    $script:NextSeed += $n
    return @("$first", "$($first + $n - 1)")
}

# The software renderer alone, against the stored hashes: the Windows
# build gives the pixels every other build gives (docs/determinism.md).
$null = Step "soft-seed-sequence" "soft: every seed scene in sequence, the stored hashes and images" `
    $false "test_seed_replay.exe" (@("--sequence") + $Seeds)
$null = Step "soft-seed-sequence-1t" "soft: the same with one thread forced" `
    $false "test_seed_replay.exe" (@("--threads", "1", "--sequence") + $Seeds)
foreach ($s in 3, 4, 8) {
    if ($Quick -and $s -eq 8) { continue }
    $null = Step "soft-seed-scale$s" "soft: the sequence at ${s}x against tests/seed/scaled" `
        $false "test_seed_replay.exe" (@("--scale", "$s", $Scaled, "--sequence") + $Seeds)
}
$null = Step "soft-gpu-smoke" "soft: GP0 words at 1x and 2x, one thread and four" `
    $false "test_gpu_smoke.exe" @()
$null = Step "soft-checkpoint" "soft: drawing, transfers and resolves rolled back" `
    $false "test_checkpoint.exe" @()
$null = Step "soft-first-light" "soft: examples/first-light's runs against expected.txt, 4 threads" `
    $false "first-light-headless.exe" @("--threads", "4", "--expect", $Expected)
$null = Step "soft-first-light-depth" "soft: first-light's runs with their depths against expected-depth.txt" `
    $false "first-light-headless.exe" @("--threads", "4", "--expect", $ExpectedDepth)
$null = Step "soft-demo" "soft: examples/demo's runs against its expected.txt, 4 threads" `
    $false "demo-headless.exe" @("--threads", "4", "--expect", $DemoExpected)
$null = Step "soft-demo-inflight" "soft: the demo with frames in flight and depth export" `
    $false "demo-headless.exe" @("--threads", "4", "--inflight", "1", "--depth", "1", "--expect", $DemoExpected)
foreach ($sc in "friendly", "sprite", "draw3d") {
    $null = Step "soft-$sc-scene" "soft: the public API's ${sc}_scene against its stored hashes" `
        $false "test_${sc}_scene.exe" @("$Scenes/${sc}_scene.txt")
}
$null = Step "soft-api-golden" "soft: the seed scenes through the public API, at their scales" `
    $false "test_api_golden.exe" $Seeds
$null = Step "soft-api-golden-scale3" "soft: the same at 3x" `
    $false "test_api_golden.exe" (@("--scale", "3") + $Seeds)
$null = Step "soft-console-scene" "soft: the console scene against its stored hashes, 4 threads" `
    $false "test_console_scene.exe" @("--threads", "4", "--expect", "$Scenes/console_scene.txt")
$null = Step "soft-clut-cache" "soft: the CLUT cache with the queue and workers, 1x to 3x" `
    $false "test_clut_cache.exe" @()
$null = Step "soft-gpu-smoke-stub" "soft: gpu_smoke with a precise source that records nothing" `
    $false "test_gpu_smoke_stub.exe" @()
$null = Step "soft-seed-fixes" "soft: the seed's small defects, fixed" `
    $false "test_seed_fixes.exe" @()
$null = Step "soft-seed-rtt" "soft: a drawn 15-bit texture sampled above 1x" `
    $false "test_seed_rtt.exe" @()
$null = Step "soft-seed-multi" "soft: pairs of seed scenes on two contexts, interleaved and at once" `
    $false "test_seed_multi.exe" @("$Data/seed")
$null = Step "soft-bench-check" "soft: jb-bench's workloads against their stored hashes" `
    $false "jb-bench.exe" @("--check")
$null = Step "soft-bench-check-depth" "soft: the same with depth export" `
    $false "jb-bench.exe" @("--depth", "--check")
$null = Step "soft-bench-check-inflight" "soft: the same with depth export and frames in flight" `
    $false "jb-bench.exe" @("--inflight", "--depth", "--check")

# The Vulkan backend on its own.
$expectDevice = @()
if ($Device -notmatch '^[0-9]+$') { $expectDevice = @("--expect-device", $Device) }
$null = Step "vk-backend" "vk: the backend's operations against soft's, creation, faults, queues" `
    $true "test_vk_backend.exe" $expectDevice "(?m)^ok: "
$null = Step "vk-wide" "vk: wide.glsl's 64- and 128-bit maths on the device against wide.h" `
    $true "test_vk_wide.exe" @() "(?m)^ok: "
$null = Step "vk-gpu-smoke" "vk: gpu_smoke on Vulkan" $true "test_gpu_smoke.exe" @()
$null = Step "vk-checkpoint" "vk: checkpoint on Vulkan" $true "test_checkpoint.exe" @()
$null = Step "vk-clut-cache" "vk: clut_cache on Vulkan" $true "test_clut_cache.exe" @()
$null = Step "vk-gpu-smoke-stub" "vk: gpu_smoke_stub on Vulkan" $true "test_gpu_smoke_stub.exe" @()
$null = Step "vk-seed-fixes" "vk: seed_fixes on Vulkan" $true "test_seed_fixes.exe" @()
$null = Step "vk-seed-rtt" "vk: seed_rtt on Vulkan" $true "test_seed_rtt.exe" @()
$null = Step "vk-seed-multi" "vk: seed_multi on Vulkan, two contexts on the device" `
    $true "test_seed_multi.exe" @("$Data/seed")

# Parity fuzz: random streams on soft and on Vulkan, compared wherever the
# stream looks, at each scale with exact_1x on and off, on one thread and
# on four (queued): every feature (all at 1x; above it with vram, precise
# and preload too: the scaled plane, stale tiles, sub-pixel positions), and
# each scanout as jb_frame widens it in either frame alpha mode (alpha).
foreach ($s in 1, 2, 3, 4, 8) {
    if ($Quick -and $s -eq 8) { continue }
    $features = "all,vram,precise,preload,alpha"
    $n = Seeds 8
    if ($s -eq 1) { $features = "all,alpha"; $n = Seeds 16 }
    if ($s -eq 8) { $n = Seeds 4 }
    foreach ($t in 1, 4) {
        foreach ($e in 1, 0) {
            $a = @("--scale", "$s", "--exact-1x", "$e", "--threads", "$t")
            if ($t -gt 1) { $a += @("--require-threads", "$t") }
            $null = Step "vk-parity-fuzz-${s}x-exact$e-${t}t" `
                "vk: $n fuzz seeds of $features at ${s}x, exact_1x $e, $t thread(s)" `
                $true "test_parity.exe" ($a + @("fuzz") + (Take $n) + @("300", $features))
        }
    }
}
# The scaled pass's drawing alone: triangles, lines, rectangles, textures,
# sub-pixel positions and slivers, VRAM preloaded.
foreach ($s in 2, 3, 4, 8) {
    if ($Quick -and $s -eq 8) { continue }
    $n = Seeds 8
    if ($s -eq 8) { $n = Seeds 4 }
    foreach ($t in 1, 4) {
        $a = @("--scale", "$s", "--threads", "$t")
        if ($t -gt 1) { $a += @("--require-threads", "$t") }
        $null = Step "vk-parity-draw-${s}x-${t}t" "vk: $n drawing fuzz seeds at ${s}x, $t thread(s)" `
            $true "test_parity.exe" ($a + @("fuzz") + (Take $n) +
                @("300", "tri,line,rect,tex,cache,config,mask,precise,preload"))
    }
}
# Dense texturing and CLUT streams at 1x, and the scaled drawing with
# integer vertices alone (the narrow route).
$n = Seeds 8
$null = Step "vk-parity-tex-1x" "vk: $n texturing and CLUT cache fuzz seeds at 1x" `
    $true "test_parity.exe" (@("fuzz") + (Take $n) + @("300", "phase3,tex,cache"))
$n = Seeds 4
$null = Step "vk-parity-draw-3x-int" "vk: $n drawing fuzz seeds at 3x, integer vertices" `
    $true "test_parity.exe" (@("--scale", "3", "fuzz") + (Take $n) +
        @("300", "tri,line,rect,tex,cache,config,mask,preload"))
# Vulkan against itself: the scaled triangles all on the 128-bit route
# (vk-wide, the reference) against the backend's own choice of route, with
# sub-pixel and with integer vertices.
foreach ($s in 2, 3, 8) {
    if ($Quick -and $s -eq 8) { continue }
    $n = Seeds 2
    $r = Take $n
    $null = Step "vk-parity-wide-${s}x" "vk: $n fuzz seeds at ${s}x against vk-wide, sub-pixel vertices" `
        $true "test_parity.exe" (@("--reference", "vk-wide", "--scale", "$s", "fuzz") + $r +
            @("300", "tri,tex,cache,config,mask,precise,preload"))
    $null = Step "vk-parity-wide-${s}x-int" "vk: the same seeds with integer vertices" `
        $true "test_parity.exe" (@("--reference", "vk-wide", "--scale", "$s", "fuzz") + $r +
            @("300", "tri,tex,cache,config,mask,preload"))
}
# Depth export (jb_set_depth_export): the depth planes and every
# scanout's depths compared too, triangles and lines given depths of their
# own, some under a constant depth (as debug draw IDs are), with each
# scanout widened in either frame alpha mode; at 1x every feature (and the
# scale changed), above it the drawing with sub-pixel positions, stale
# tiles and VRAM preloaded. On a GPU the depths of a perspective-correct
# triangle share its W plane (DEPTH_SHARE): the persp steps give 1x's
# textured triangles sub-pixel positions, which makes them
# perspective-correct, and vk-no-depth-share replays the same seeds with
# the depths evaluated on their own.
$DepthSeeds = @{}
foreach ($s in 1, 2, 3, 4, 8) {
    if ($Quick -and $s -eq 8) { continue }
    $features = "phase4,checkpoint,stale,rescale,depth,precise,preload,alpha"
    $n = Seeds 4
    if ($s -eq 1) { $features = "all,depth,rescale,alpha"; $n = Seeds 8 }
    if ($s -eq 8) { $n = Seeds 2 }
    foreach ($t in 1, 4) {
        $a = @("--scale", "$s", "--threads", "$t")
        if ($t -gt 1) { $a += @("--require-threads", "$t") }
        $r = Take $n
        if ($t -eq 1) { $DepthSeeds["${s}x"] = @($n, $r, $features) }
        $null = Step "vk-parity-depth-${s}x-${t}t" "vk: $n depth fuzz seeds at ${s}x, $t thread(s)" `
            $true "test_parity.exe" ($a + @("fuzz") + $r + @("300", $features))
    }
}
foreach ($t in 1, 4) {
    $n = Seeds 8
    $a = @("--scale", "1", "--threads", "$t")
    if ($t -gt 1) { $a += @("--require-threads", "$t") }
    $r = Take $n
    if ($t -eq 1) { $DepthSeeds["persp-1x"] = @($n, $r, "all,depth,precise") }
    $null = Step "vk-parity-depth-persp-1x-${t}t" `
        "vk: $n depth fuzz seeds at 1x, perspective-correct triangles, $t thread(s)" `
        $true "test_parity.exe" ($a + @("fuzz") + $r + @("300", "all,depth,precise"))
}
foreach ($k in "1x", "persp-1x", "3x") {
    $n, $r, $features = $DepthSeeds[$k]
    $s = $k.Substring($k.Length - 2, 1)
    $null = Step "vk-no-depth-share-$k" "vk-no-depth-share: vk-parity-depth-$k-1t's $n seeds, no W-plane sharing" `
        $true "test_parity.exe" (@("--backend", "vk-no-depth-share", "--scale", $s, "fuzz") + $r +
            @("300", $features))
}
# Lines alone with depth export, semi-transparent and mask checked among
# them: at 1x with the scale changed, and in the scaled pass, where
# Intel's driver 101.2145 for the UHD Graphics 630 drew semi-transparent
# lines without their blend until the shaders checked the mask once
# (docs/determinism.md). After the steps above, whose seeds they leave as
# they were.
foreach ($s in 1, 2, 3, 8) {
    if ($Quick -and $s -eq 8) { continue }
    $features = "line,mask,depth,precise,preload"
    if ($s -eq 1) { $features = "line,mask,depth,rescale" }
    $n = Seeds 12
    $null = Step "vk-parity-depth-lines-${s}x" "vk: $n fuzz seeds of lines with depths at ${s}x" `
        $true "test_parity.exe" (@("--scale", "$s", "fuzz") + (Take $n) + @("100", $features))
}

# Parity over the seed traces and the conformance lists.
$null = Step "vk-parity-seed" "vk: the seed traces in sequence, soft against Vulkan" `
    $true "test_parity.exe" (@("seed") + $Seeds)
$null = Step "vk-parity-seed-alone-4t" "vk: each seed trace from its prelude, four threads" `
    $true "test_parity.exe" (@("--alone", "--threads", "4", "--require-threads", "4", "seed") + $Seeds)
foreach ($s in 3, 8) {
    if ($Quick -and $s -eq 8) { continue }
    $null = Step "vk-parity-seed-scale$s" "vk: the seed traces at ${s}x" `
        $true "test_parity.exe" (@("--scale", "$s", "seed") + $Seeds)
}
$null = Step "vk-parity-jbc" "vk: every conformance list at 1x through pass 8" `
    $true "test_parity.exe" (@("--passes", "8", "jbc") + $Lists)
$null = Step "vk-parity-jbc-4t" "vk: the conformance lists at 1x, four threads" `
    $true "test_parity.exe" (@("--passes", "8", "--threads", "4", "--require-threads", "4", "jbc") + $Lists)
$null = Step "vk-parity-jbc-2x-4t" "vk: the conformance lists at 2x, four threads" `
    $true "test_parity.exe" (@("--passes", "8", "--scale", "2", "--threads", "4", "jbc") + $Lists)

# The seed replays on Vulkan, against the stored hashes and images.
$null = Step "vk-seed-sequence" "vk: every seed scene in sequence at the recorded threads" `
    $true "test_seed_replay.exe" (@("--sequence") + $Seeds)
$null = Step "vk-seed-sequence-1t" "vk: the same with one thread forced" `
    $true "test_seed_replay.exe" (@("--threads", "1", "--sequence") + $Seeds)
$null = Step "vk-seed-sequence-8t" "vk: the same with eight threads forced" `
    $true "test_seed_replay.exe" (@("--threads", "8", "--sequence") + $Seeds)
foreach ($s in 3, 4, 8) {
    if ($Quick -and $s -eq 8) { continue }
    $null = Step "vk-seed-scale$s" "vk: the sequence at ${s}x against tests/seed/scaled" `
        $true "test_seed_replay.exe" (@("--scale", "$s", $Scaled, "--sequence") + $Seeds)
}

# An example through the public API, every context forced onto Vulkan.
foreach ($t in 1, 4) {
    $null = Step "vk-first-light-${t}t" `
        "vk: examples/first-light's runs against expected.txt, $t thread(s)" `
        $true "first-light-headless-vk.exe" @("--threads", "$t", "--expect", $Expected) `
        "jb_vk_force: [0-9]+ contexts? on Vulkan"
}
$Forced = "jb_vk_force: [0-9]+ contexts? on Vulkan"
foreach ($t in 1, 4) {
    $null = Step "vk-first-light-depth-${t}t" `
        "vk: first-light's runs with their depths against expected-depth.txt, $t thread(s)" `
        $true "first-light-headless-vk.exe" @("--threads", "$t", "--expect", $ExpectedDepth) $Forced
}
foreach ($t in 1, 4) {
    $null = Step "vk-demo-${t}t" "vk: examples/demo's runs (meshes; 1x set to 2x, 4x, 3x) against expected.txt, $t thread(s)" `
        $true "demo-headless-vk.exe" @("--threads", "$t", "--expect", $DemoExpected) $Forced
}
$null = Step "vk-demo-inflight" "vk: the demo with frames in flight (jb_frame_submit, jb_frame_get) and depth export" `
    $true "demo-headless-vk.exe" @("--threads", "1", "--inflight", "1", "--depth", "1", "--expect", $DemoExpected) `
    $Forced
# The public API's scenes on Vulkan, against the hashes the soft steps
# compare.
foreach ($sc in "friendly", "sprite", "draw3d") {
    $null = Step "vk-$sc-scene" "vk: the public API's ${sc}_scene against its stored hashes" `
        $true "test_${sc}_scene_vk.exe" @("$Scenes/${sc}_scene.txt") $Forced
}
$null = Step "vk-api-golden" "vk: the seed scenes through the public API, at their scales" `
    $true "test_api_golden_vk.exe" $Seeds $Forced
$null = Step "vk-api-golden-scale3" "vk: the same at 3x" `
    $true "test_api_golden_vk.exe" (@("--scale", "3") + $Seeds) $Forced
foreach ($t in 1, 4) {
    $null = Step "vk-console-scene-${t}t" "vk: the console scene against its stored hashes, $t thread(s)" `
        $true "test_console_scene_vk.exe" @("--threads", "$t", "--expect", "$Scenes/console_scene.txt") $Forced
}
# The public API's own tests on Vulkan (their checks their own): frames
# widened with alpha and by rows, depth export and jb_frame_depth, the
# projection, debug draw IDs, jb_frame_stats, frames in flight and PNGs;
# with -Quick in their short form, as ctest plays them on lavapipe.
$short = @()
if ($Quick) { $short = @("--short") }
$null = Step "vk-api-frame-alpha" "vk: jb_frame's alpha modes" $true "test_api_frame_alpha_vk.exe" @() $Forced
$null = Step "vk-frame-rows" "vk: jb_frame's bytes for large frames, 1x to 8x, 1, 4 and 16 threads" $true "test_frame_rows_vk.exe" @() $Forced
foreach ($api in "depth", "projection", "debug", "stats", "inflight", "png") {
    $null = Step "vk-api-$api" "vk: api_$api, the public API's own checks" `
        $true "test_api_${api}_vk.exe" $short $Forced
}

# jb-bench's workloads on Vulkan (jb_config.backend = jb_vulkan, as a
# program links jitterbug_vk) against the hashes soft-bench-check compares.
$null = Step "vk-bench-check" "vk: jb-bench's workloads against their stored hashes" `
    $true "jb-bench.exe" @("--backend", "vk", "--check")
$null = Step "vk-bench-check-depth" "vk: the same with depth export" `
    $true "jb-bench.exe" @("--backend", "vk", "--depth", "--check")
$null = Step "vk-bench-check-inflight" "vk: the same with depth export and frames in flight" `
    $true "jb-bench.exe" @("--backend", "vk", "--inflight", "--depth", "--check")

# ---------------------------------------------------------------------------
# jb-bench, soft and Vulkan: frame times at 1x, 2x, 4x and 8x. Timings are
# observations: a bench step fails only when the program does.

# Alone: nothing else may run beside a timing.
Wait-Steps 0
$Jobs = 1
$BenchLogs = @()
if (-not $NoBench -and -not $Quick) {
    $bench = @("--scales", "1,2,4,8", "--threads", "1,0", "--options", "off,on", "--frames", "60",
               "--warmup", "5", "--max-time", "2", "--markdown")
    foreach ($b in "soft", "vk") {
        if (Step "bench-$b" "jb-bench on $b (timings, not a test)" ($b -eq "vk") "jb-bench.exe" `
                (@("--backend", $b) + $bench)) {
            $BenchLogs += $Steps[$Steps.Count - 1]
        }
    }
}

# ---------------------------------------------------------------------------
# The summary

Wait-Steps 0
# Windows may hold the last program's files open for a moment after it ends.
foreach ($try in 1..50) {
    $left = @($Made | ForEach-Object { "$($_.Log).stdout"; "$($_.Log).stderr" } |
              Where-Object { Test-Path -LiteralPath $_ })
    if ($left.Count -eq 0) { break }
    if ($try -gt 1) { Start-Sleep -Milliseconds 100 }
    $left | ForEach-Object { Remove-Item -LiteralPath $_ -ErrorAction SilentlyContinue }
}
# Images a mismatch wrote are kept in out\; an empty directory is not.
foreach ($m in $Made) {
    if (-not (Get-ChildItem $m.Dir)) { Remove-Item $m.Dir -ErrorAction SilentlyContinue }
}
$Elapsed = ((Get-Date) - $RunStart).TotalSeconds

# -Only that picks nothing is a mistake, not a pass.
if ($Only -ne "" -and $Steps.Count -eq 0) {
    Write-Host "No step matches -Only '$Only'." -ForegroundColor Red
    exit 2
}

$pass = @($Steps | Where-Object { $_.Result -eq "PASS" }).Count
$fail = @($Steps | Where-Object { $_.Result -eq "FAIL" }).Count
$skip = @($Steps | Where-Object { $_.Result -eq "SKIP" }).Count
$os = $null; $cpu = $null; $gpus = @()
try {
    $os = Get-CimInstance Win32_OperatingSystem
    $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $gpus = @(Get-CimInstance Win32_VideoController)
} catch { }
# Windows' resets of a GPU that ran a submission past its TdrDelay (the
# System log's Display event 4101) during the run: each one a lost device
# for the step then running, which must have failed for it.
$tdrs = @()
$tdrNote = "Display 4101 events (GPU resets) not readable here"
try {
    $tdrs = @(Get-WinEvent -FilterHashtable @{ LogName = "System"; ProviderName = "Display";
                                              Id = 4101; StartTime = $RunStart } -ErrorAction Stop)
    $tdrNote = "$($tdrs.Count) Display 4101 events (GPU resets) since the steps began"
} catch {
    # None found is an error of its own id, in every language.
    if ($_.FullyQualifiedErrorId -like "NoMatchingEventsFound*") {
        $tdrNote = "0 Display 4101 events (GPU resets) since the steps began"
    }
}
$counts = "{0} passed, {1} failed, {2} skipped, of {3} steps in {4:N0} s" -f $pass, $fail, $skip,
          $Steps.Count, $Elapsed

$out = New-Object System.Collections.ArrayList
[void]$out.Add("jitterbug on Windows: the Vulkan backend on $DeviceName")
[void]$out.Add("")
[void]$out.Add("date:     $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')")
$info = Join-Path $Root "build-info.txt"
if (Test-Path $info) { foreach ($l in Get-Content $info) { [void]$out.Add("build:    $l") } }
if ($os) { [void]$out.Add("system:   $($os.Caption) $($os.Version)") }
if ($cpu) { [void]$out.Add("CPU:      $($cpu.Name.Trim()), $($cpu.NumberOfLogicalProcessors) logical") }
foreach ($g in $gpus) { [void]$out.Add("GPU:      $($g.Name), driver $($g.DriverVersion)") }
[void]$out.Add("device:   $DeviceName (JB_VULKAN_DEVICE=$Device)")
foreach ($d in $Devices) { [void]$out.Add(("devices:  {0}: {1} [{2}]" -f $d.Index, $d.Name, $d.Wide)) }
[void]$out.Add("options:  SeedScale $SeedScale, Quick $Quick, Validation $Validation, " +
              "KeepImplicitLayers $KeepImplicitLayers, Jobs $RunJobs, Only '$Only'")
[void]$out.Add("TDRs:     $tdrNote")
foreach ($e in $tdrs) { [void]$out.Add("TDR:      $($e.TimeCreated): $($e.Message)") }
[void]$out.Add("")
[void]$out.Add($counts)
[void]$out.Add("")
foreach ($s in $Steps) {
    $line = "{0,-4} {1,-30} {2,7:N1} s  {3}" -f $s.Result, $s.Name, $s.Seconds, $s.What
    if ($s.Why -ne "") { $line += "  [$($s.Why)]" }
    [void]$out.Add($line)
}
foreach ($b in $BenchLogs) {
    [void]$out.Add("")
    [void]$out.Add("---- $($b.Name) ($($b.Log)) ----")
    foreach ($l in Get-Content (Join-Path $ResultsDir $b.Log)) {
        if ($l -notmatch '^> ') { [void]$out.Add($l) }
    }
}
$summary = Join-Path $ResultsDir "summary.txt"
$out | Set-Content -Path $summary -Encoding ASCII
Write-Host ""
if ($tdrs.Count -gt 0) {
    Write-Host "$($tdrs.Count) Display 4101 events (GPU resets, TDRs) during the run" -ForegroundColor Red
}
Write-Host $counts
Write-Host "Summary: $summary"
if ($fail -gt 0) { exit 1 }
exit 0
