param([string]$Configuration = "Debug", [string[]]$Projects = @("GameTests", "ProtocolTests", "UITests", "SmokeTests", "CoreTests", "LicenseTests"))

$msbuild = "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe"
$root = "C:\Users\Oka\Desktop\Project\Zephyr"

Write-Host "=== Building the app ($Configuration) ==="
& $msbuild "$root\Zephyr.sln" -property:Configuration=$Configuration -property:Platform=x64 -maxcpucount:4 -verbosity:minimal 2>&1 |
    Select-String -Pattern "error C|error LNK" | ForEach-Object { Write-Host "  $_" }

foreach ($p in $Projects) {
    & $msbuild "$root\vs\$p.vcxproj" -property:Configuration=Debug -property:Platform=x64 -maxcpucount:4 -verbosity:minimal 2>&1 |
        Select-String -Pattern "error C|error LNK" | ForEach-Object { Write-Host "  $p : $_" }
}

$bin = "$root\build-vs\x64\Debug"
$failed = 0
foreach ($s in $Projects) {
    $exe = "$bin\$s.exe"
    if (-not (Test-Path $exe)) { Write-Host "$s : MISSING"; $failed++; continue }
    $out = & $exe 2>&1
    $summary = $out | Select-String -Pattern "passed, .* failed" | Select-Object -Last 1
    Write-Host "$s : $summary"
    if ($LASTEXITCODE -ne 0) {
        $failed++
        $out | Select-String -Pattern "FAIL" | Select-Object -First 15 | ForEach-Object { Write-Host "    $_" }
    }
}
if ($failed -eq 0) { Write-Host "`nALL SUITES PASSED" } else { Write-Host "`n$failed SUITE(S) FAILED" }
