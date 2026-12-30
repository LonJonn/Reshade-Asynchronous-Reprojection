# Builds the release package: dist\LARR-<version>\ and dist\LARR-<version>.zip.
#   powershell -ExecutionPolicy Bypass -File tools\package.ps1
# nvngx_latewarp.dll (NVIDIA Reflex 2 Frame Warp, version 310.7) is required at runtime, not redistributable,
# and never bundled in the package; users supply it when running install.ps1 / install.bat.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$version = [regex]::Match((Get-Content -Raw (Join-Path $root "CMakeLists.txt")), 'project\(LARR VERSION ([0-9.]+)').Groups[1].Value
if (-not $version) { throw "Version not found in CMakeLists.txt" }

$env:FW_RELEASE = "1"  # (the panel says the version alone: cmake\build_id.cmake)
try { cmake --build (Join-Path $root "build") --config Release } finally { $env:FW_RELEASE = $null }
if ($LASTEXITCODE) { throw "Build failed" }
$report = Join-Path $root "build/release-tests.xml"
ctest --test-dir (Join-Path $root "build") -C Release --output-on-failure --no-tests=error -j 8 --output-junit $report
if ($LASTEXITCODE) { throw "Tests failed" }
[xml]$results = Get-Content -LiteralPath $report -Raw
foreach ($test in $results.testsuite.testcase) {
    if ($null -ne $test.skipped -or $test.status -in @('notrun','disabled') -or
        $test.'system-out' -match 'SKIP: no NVIDIA|nothing warped here|SKIP input checks') {
        throw "Required test coverage missing in $($test.name)"
    }
}

$build = Join-Path $root "build\Release"
$name = "LARR-$version"
$dist = Join-Path $root "dist"
$out = Join-Path $dist $name
Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $out, "$out.zip"
New-Item -ItemType Directory -Force (Join-Path $out "LARR") | Out-Null
Copy-Item (Join-Path $build "LARR.addon64") $out
Copy-Item (Join-Path $build "LARR\LARRPresenter.exe") (Join-Path $out "LARR")
Copy-Item (Join-Path $root "shaders\LARR.addonfx") $out
Copy-Item (Join-Path $root "tools\install.ps1") $out
Copy-Item (Join-Path $root "tools\release\install.bat") $out
Copy-Item (Join-Path $root "tools\release\uninstall.bat") $out
Copy-Item (Join-Path $root "README.md") $out
Copy-Item (Join-Path $root "CHANGELOG.md") $out
Copy-Item (Join-Path $root "THIRD_PARTY_NOTICES.md") $out
if (Test-Path (Join-Path $root "LICENSE")) { Copy-Item (Join-Path $root "LICENSE") $out }
if (Get-ChildItem -Recurse -File -Filter "nvngx_latewarp.dll" $out -ErrorAction SilentlyContinue) {
    throw "Refusing to package nvngx_latewarp.dll (NVIDIA's file must not be bundled)."
}

# Windows' bsdtar writes standard zips (Compress-Archive in PowerShell 5.1 uses backslash separators).
& "$env:SystemRoot\System32\tar.exe" -a -c -f "$out.zip" -C $dist $name
if ($LASTEXITCODE) { throw "zip failed" }
$hash = (Get-FileHash -Algorithm SHA256 "$out.zip").Hash.ToLower()
"$hash  $name.zip" | Set-Content -Encoding ASCII (Join-Path $dist "$name.zip.sha256")
Get-ChildItem -Recurse $out | ForEach-Object { $_.FullName.Substring($out.Length + 1) }
Write-Host "Package: $out.zip"
Write-Host "SHA256:  $hash"
