<#
    surFami ROM regression tests

    Runs the ROMs listed in tests\romtests.json with the headless test program (tests\surfamiTest.cpp, built here when
    its sources change) and compares video/audio hashes at every checkpoint with the recorded baseline.

    .\run_tests.ps1                      all the tests, compared with the baseline
    .\run_tests.ps1 -Count 5             only the first 5 tests of the list
    .\run_tests.ps1 -Filter zelda        only the tests whose name or ROM contains "zelda" (can be combined with -Count)
    .\run_tests.ps1 -Record              records the results as the new baseline (all, or the selected tests)
    .\run_tests.ps1 -List                shows the tests without running them
    .\run_tests.ps1 --full               also runs the "full" tests (every other ROM in the ROM directory; -Full works too)
    -Jobs n                              tests run in parallel (default: number of processors)

    Results: tests\results\<test>, report: tests\report.html (screenshots side by side for the differences).
    Exit code 1 if a test differs from its baseline or fails.
#>

[CmdletBinding(PositionalBinding = $false)]
param(
    [int]$Count = 0,
    [string]$Filter = "",
    [switch]$Record,
    [switch]$List,
    [switch]$Full,
    [int]$Jobs = [Environment]::ProcessorCount,
    [int]$TimeoutSeconds = 600,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Rest   # collects "--full"
)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$testsDir = Join-Path $root "tests"
$binDir = Join-Path $testsDir "bin"
$exe = Join-Path $binDir "surfamiTest.exe"
$resultsDir = Join-Path $testsDir "results"
$baselineDir = Join-Path $testsDir "baseline"
$workRoot = Join-Path $testsDir "work"
$ipl = Join-Path $root "roms\ipl.rom"
$dsp1 = Join-Path $root "roms\dsp1b.rom"   # DSP-1 program ROM: optional, needed by the DSP-1 games (Pilotwings, Super Mario Kart...)

# --- test selection
# a ROM inside an archive with more than one is written "archive.7z|entry" in romtests.json

$config = Get-Content -LiteralPath (Join-Path $testsDir "romtests.json") -Raw | ConvertFrom-Json
$tests = @($config.tests)
if (-not ($Full -or ($Rest -contains "--full"))) { $tests = @($tests | Where-Object { -not $_.full }) }
if ($Filter -ne "") { $tests = @($tests | Where-Object { ($_.name -like "*$Filter*") -or ($_.rom -like "*$Filter*") }) }
if ($Count -gt 0) { $tests = @($tests | Select-Object -First $Count) }

if ($tests.Count -eq 0) { Write-Host "No test selected."; exit 1 }

function Get-TestSetting($test, $name)
{
    if ($test.PSObject.Properties.Name -contains $name) { return $test.$name }
    return $config.defaults.$name
}

if ($List)
{
    foreach ($t in $tests) { "{0,-18} {1}  ({2})" -f $t.name, $t.rom, $t.note }
    exit 0
}

if (-not (Test-Path -LiteralPath $ipl)) { Write-Host "Missing $ipl (SPC700 boot ROM)."; exit 1 }

# --- build the test program when its sources are newer than the executable

$coreSources = @("apu.cpp", "cpu5a22.cpp", "mmu.cpp", "necdsp.cpp", "superfx.cpp", "sdd1.cpp", "sa1.cpp", "ppu.cpp", "romLoader.cpp", "romArchive.cpp", "logger.cpp", "saveState.cpp") | ForEach-Object { Join-Path $root $_ }
$cSources = @(Get-ChildItem -LiteralPath (Join-Path $root "thirdparty\lzma") -Filter *.c | ForEach-Object { $_.FullName }) + @(Join-Path $root "thirdparty\miniz\miniz.c")
$testSource = Join-Path $testsDir "surfamiTest.cpp"

$newestSource = @(Get-ChildItem -LiteralPath $root -File | Where-Object { $_.Extension -in ".cpp", ".h" }) + @(Get-Item -LiteralPath $testSource) |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ((-not (Test-Path -LiteralPath $exe)) -or ((Get-Item -LiteralPath $exe).LastWriteTime -lt $newestSource.LastWriteTime))
{
    Write-Host "Building the test program..."
    New-Item -ItemType Directory -Force -Path (Join-Path $binDir "obj") | Out-Null
    $vsPath = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath
    $files = (@($testSource) + $coreSources + $cSources | ForEach-Object { "`"$_`"" }) -join " "
    $cmd = "`"$vsPath\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>nul && cl /nologo /O2 /EHsc /std:c++17 /MP /DZ7_PPMD_SUPPORT /DZ7_EXTRACT_ONLY " +
        "/I`"$root`" /Fo`"$binDir\obj\\`" /Fe`"$exe`" $files"
    $buildLog = cmd /c $cmd 2>&1
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $exe))
    {
        $buildLog | Where-Object { $_ -match "error" } | ForEach-Object { Write-Host $_ }
        Write-Host "Build failed."
        exit 1
    }
}

# --- run the tests in parallel, each one in a fresh directory (no SRAM from previous runs)

New-Item -ItemType Directory -Force -Path $resultsDir, $workRoot | Out-Null
$pending = New-Object System.Collections.Queue
foreach ($t in $tests) { $pending.Enqueue($t) }
$running = @{}
$exitCodes = @{}
$started = Get-Date

Write-Host ("Running {0} test(s), {1} at a time..." -f $tests.Count, $Jobs)
while (($pending.Count -gt 0) -or ($running.Count -gt 0))
{
    while (($pending.Count -gt 0) -and ($running.Count -lt $Jobs))
    {
        $t = $pending.Dequeue()
        $work = Join-Path $workRoot $t.name
        $out = Join-Path $resultsDir $t.name
        foreach ($d in $work, $out) { if (Test-Path -LiteralPath $d) { Remove-Item -LiteralPath $d -Recurse -Force } }
        New-Item -ItemType Directory -Force -Path (Join-Path $work "roms"), $out | Out-Null
        Copy-Item -LiteralPath $ipl -Destination (Join-Path $work "roms")
        if (Test-Path -LiteralPath $dsp1) { Copy-Item -LiteralPath $dsp1 -Destination (Join-Path $work "roms") }

        $romPath = ($config.romDir.TrimEnd("/", "\") + "\" + $t.rom)   # not Join-Path: it would turn the "/" of an archive entry into "\"
        $checkpoints = (@(Get-TestSetting $t "checkpoints") | ForEach-Object { "$_" }) -join ","
        $joypad = Get-TestSetting $t "input"
        if ([string]::IsNullOrEmpty($joypad)) { $joypad = "-" }
        $arguments = "`"$romPath`" $(Get-TestSetting $t 'frames') $checkpoints `"$joypad`" `"$out`""

        $p = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory $work -NoNewWindow -PassThru `
            -RedirectStandardOutput (Join-Path $out "stdout.txt") -RedirectStandardError (Join-Path $out "stderr.txt")
        $running[$t.name] = @{ process = $p; start = Get-Date }
    }

    Start-Sleep -Milliseconds 200
    foreach ($name in @($running.Keys))
    {
        $r = $running[$name]
        if ($r.process.HasExited)
        {
            $exitCodes[$name] = $r.process.ExitCode
            $running.Remove($name)
        }
        elseif (((Get-Date) - $r.start).TotalSeconds -gt $TimeoutSeconds)
        {
            $r.process.Kill()
            $exitCodes[$name] = -1
            $running.Remove($name)
        }
    }
}

# --- compare with the baseline (or record it)

$fields = @("lines", "video", "audio", "samples", "nonZeroSamples", "clippedSamples", "firstSoundSample", "minSP", "spriteRangeOverLines", "spriteTimeOverLines")
$report = @()
$failures = 0

foreach ($t in $tests)
{
    $out = Join-Path $resultsDir $t.name
    $resultFile = Join-Path $out "result.json"
    $base = Join-Path $baselineDir $t.name
    $baseFile = Join-Path $base "result.json"
    $entry = @{ test = $t; status = ""; details = @(); checkpoints = @() }

    if (-not (Test-Path -LiteralPath $resultFile))
    {
        $entry.status = "ERROR"
        $msg = if ($exitCodes[$t.name] -eq -1) { "timeout" } else { (Get-Content -LiteralPath (Join-Path $out "stdout.txt") -Raw) }
        $entry.details += "no result ($msg)"
        $failures++
        $report += $entry
        continue
    }

    $result = Get-Content -LiteralPath $resultFile -Raw | ConvertFrom-Json

    # every checkpoint goes in the report; "differs"/"videoDiffers" are set by the comparison below
    foreach ($cp in $result.checkpoints) { $entry.checkpoints += @{ frame = $cp.frame; differs = $false; videoDiffers = $false } }

    if ($Record)
    {
        if (Test-Path -LiteralPath $base) { Remove-Item -LiteralPath $base -Recurse -Force }
        New-Item -ItemType Directory -Force -Path $baselineDir | Out-Null
        Copy-Item -LiteralPath $out -Destination $base -Recurse
        $entry.status = "RECORDED"
        if ($result.error -ne "") { $entry.details += "recorded with error: $($result.error)" }
    }
    elseif (-not (Test-Path -LiteralPath $baseFile))
    {
        $entry.status = "NEW"
        $entry.details += "no baseline: run with -Record"
    }
    else
    {
        $baseline = Get-Content -LiteralPath $baseFile -Raw | ConvertFrom-Json
        if ($result.error -ne $baseline.error) { $entry.details += "error: '$($baseline.error)' -> '$($result.error)'" }

        foreach ($cp in $baseline.checkpoints)
        {
            $actual = $result.checkpoints | Where-Object { $_.frame -eq $cp.frame }
            if ($null -eq $actual) { $entry.details += "frame $($cp.frame): missing"; continue }
            $diff = @($fields | Where-Object { "$($cp.$_)" -ne "$($actual.$_)" } | ForEach-Object { "$_ $($cp.$_) -> $($actual.$_)" })
            if ($diff.Count -gt 0)
            {
                $entry.details += "frame $($cp.frame): " + ($diff -join ", ")
                $c = $entry.checkpoints | Where-Object { $_.frame -eq $cp.frame }
                $c.differs = $true
                $c.videoDiffers = ("$($cp.video)" -ne "$($actual.video)") -or ("$($cp.lines)" -ne "$($actual.lines)")
            }
        }
        if ($entry.details.Count -eq 0) { $entry.status = "PASS" } else { $entry.status = "FAIL"; $failures++ }
    }
    $report += $entry
}

# --- console summary and HTML report

foreach ($e in $report)
{
    $color = switch ($e.status) { "PASS" { "Green" } "RECORDED" { "Cyan" } "NEW" { "Yellow" } default { "Red" } }
    Write-Host ("{0,-9} {1}" -f $e.status, $e.test.name) -ForegroundColor $color
    foreach ($d in $e.details) { Write-Host "          $d" }
}
Write-Host ("{0} test(s) in {1:N0}s, {2} failed." -f $tests.Count, ((Get-Date) - $started).TotalSeconds, $failures)

# difference image: the baseline darkened, the pixels that changed in red. Returns the number of changed pixels
Add-Type -AssemblyName System.Drawing
if (-not ("SurfamiImageDiff" -as [type]))
{
    Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @"
using System; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public static class SurfamiImageDiff {
    static int[] Pixels(Bitmap b) {
        var d = b.LockBits(new Rectangle(0, 0, b.Width, b.Height), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        var p = new int[b.Width * b.Height]; Marshal.Copy(d.Scan0, p, 0, p.Length); b.UnlockBits(d); return p;
    }
    public static int Diff(string basePath, string nowPath, string outPath) {
        using (var a = new Bitmap(basePath)) using (var b = new Bitmap(nowPath)) {
            int w = Math.Max(a.Width, b.Width), h = Math.Max(a.Height, b.Height), changed = 0;
            var pa = Pixels(a); var pb = Pixels(b); var po = new int[w * h];
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                int ca = (x < a.Width && y < a.Height) ? pa[y * a.Width + x] : 0;
                int cb = (x < b.Width && y < b.Height) ? pb[y * b.Width + x] : 0;
                if (ca != cb) { po[y * w + x] = unchecked((int)0xffff2020); changed++; }
                else { int r = ((ca >> 16) & 0xff) / 4, g = ((ca >> 8) & 0xff) / 4, bl = (ca & 0xff) / 4; po[y * w + x] = unchecked((int)0xff000000) | (r << 16) | (g << 8) | bl; }
            }
            using (var o = new Bitmap(w, h, PixelFormat.Format32bppArgb)) {
                var d = o.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
                Marshal.Copy(po, 0, d.Scan0, po.Length); o.UnlockBits(d); o.Save(outPath, ImageFormat.Png);
            }
            return changed / 4; // the hi-res frame has 2x2 output pixels per SNES pixel
        }
    }
}
"@
}

$html = New-Object System.Text.StringBuilder
[void]$html.Append("<html><head><meta charset='utf-8'><title>surFami ROM tests</title><style>" +
    "body{font-family:sans-serif;background:#222;color:#ddd} .PASS{color:#6c6}.FAIL,.ERROR{color:#f66}.NEW{color:#fc6}.RECORDED{color:#6cf}" +
    ".test{border-top:1px solid #444;padding:8px 0} .details{font-size:13px;color:#bbb;margin:4px 0 8px 0}" +
    ".cps{display:flex;flex-wrap:wrap;gap:12px} .cp{border:2px solid #333;padding:6px;background:#1a1a1a} .cp.diff{border-color:#e33}" +
    ".cp .title{font-size:13px;margin-bottom:4px} .imgs{display:flex;gap:6px} .imgs div{text-align:center;font-size:11px;color:#999}" +
    "img{width:256px;image-rendering:pixelated;display:block}</style></head><body>")
$passed = @($report | Where-Object { $_.status -eq "PASS" }).Count
[void]$html.Append("<h2>surFami ROM tests - $(Get-Date -Format 'yyyy-MM-dd HH:mm')</h2><p>$($report.Count) test(s): $passed passed, $failures failed.</p>")

foreach ($e in $report)
{
    $name = $e.test.name
    [void]$html.Append("<div class='test'><b>$name</b> - $([System.Net.WebUtility]::HtmlEncode($e.test.rom)) <span class='$($e.status)'><b>$($e.status)</b></span>")
    if ($e.test.note) { [void]$html.Append(" <i>($([System.Net.WebUtility]::HtmlEncode($e.test.note)))</i>") }
    $details = ($e.details | ForEach-Object { [System.Net.WebUtility]::HtmlEncode($_) }) -join "<br>"
    [void]$html.Append("<div class='details'>$details</div><div class='cps'>")

    foreach ($c in $e.checkpoints)
    {
        $f = $c.frame
        $baseShot = Join-Path $baselineDir "$name\frame$f.bmp"
        $nowShot = Join-Path $resultsDir "$name\frame$f.bmp"
        $hasBase = (-not $Record) -and (Test-Path -LiteralPath $baseShot)
        $title = "frame $f"
        if ($c.differs -and -not $c.videoDiffers) { $title += " - same image, audio/stats changed" }

        $imgs = ""
        if ($hasBase) { $imgs += "<div>baseline<img src='baseline/$name/frame$f.bmp'></div>" }
        $imgs += "<div>now<img src='results/$name/frame$f.bmp'></div>"
        if ($hasBase -and $c.videoDiffers -and (Test-Path -LiteralPath $nowShot))
        {
            $changed = [SurfamiImageDiff]::Diff($baseShot, $nowShot, (Join-Path $resultsDir "$name\diff$f.png"))
            $imgs += "<div>differences<img src='results/$name/diff$f.png'></div>"
            $title += " - $changed pixel(s) changed"
        }

        $cls = if ($c.differs) { "cp diff" } else { "cp" }
        [void]$html.Append("<div class='$cls'><div class='title'>$title</div><div class='imgs'>$imgs</div></div>")
    }
    [void]$html.Append("</div></div>")
}
[void]$html.Append("</body></html>")
Set-Content -LiteralPath (Join-Path $testsDir "report.html") -Value $html.ToString() -Encoding UTF8

if ($failures -gt 0) { exit 1 }
exit 0
