# Installs (or removes) LARR into any game that already has ReShade with full add-on support.
# Requires an NVIDIA RTX GPU and a user-supplied nvngx_latewarp.dll version 310.7 (not downloaded or bundled).
#   powershell -ExecutionPolicy Bypass -File tools\install.ps1 -Game "Expedition 33" -Latewarp "C:\path\to\nvngx_latewarp.dll"
#   powershell -ExecutionPolicy Bypass -File tools\install.ps1 -GameDir "D:\Games\Foo" -Latewarp "C:\path\to\310.7"
#   powershell -ExecutionPolicy Bypass -File tools\install.ps1 -Game "Expedition 33" -Uninstall
#   powershell -ExecutionPolicy Bypass -File tools\install.ps1 -UpdateAll                    # every older LARR found
# Every folder installed to is also listed in %LOCALAPPDATA%\LARR\installs.txt, so -UpdateAll finds
# non-Steam games too (besides the Steam libraries it scans).
# The files go next to ReShade (found by searching the folder). For Unreal Engine games the Streamline
# force-tagging cvar is added to the user Engine.ini; everything the installer changed is recorded in
# LARR\install.json so -Uninstall reverts exactly that.
param(
    [string]$Game,
    [string]$GameDir,
    [string]$EngineIni,   # override the detected Unreal Engine.ini
    [switch]$NoCvar,      # do not touch Engine.ini
    [string]$Latewarp,    # path to nvngx_latewarp.dll (or a folder containing it)
    [switch]$Uninstall,
    [switch]$Force,       # replace an existing LARR without asking
    [switch]$UpdateAll,   # update every LARR found that is older than this package
    [string]$SteamPath    # Steam's folder, when it is not where the registry says
)
$ErrorActionPreference = "Stop"
# Run from a release package (files next to this script) or from the source tree (build\Release).
$root = Split-Path -Parent $PSScriptRoot
$build = if (Test-Path (Join-Path $PSScriptRoot "LARR.addon64")) { $PSScriptRoot } else { Join-Path $root "build\Release" }
$cvar = "r.Streamline.ForceTagging=1"
# Pinned NVIDIA Latewarp 310.7 runtime requirement (matches src/presenter/latewarp/nvidia_hybrid.hpp).
$latewarpMinMajor = 310
$latewarpMinMinor = 7
$latewarp310_7Sha256 = "4CD075C1602458F731480DB39C8C84965FB15C36E77C5ECC3304A6C199A893D2"
# What it was called up to 2.5.0 (xPoiler's FrameWarp): an install of it is replaced, its settings and logs kept (Move-FrameWarp).
$oldAddon = "FrameWarp.addon64"
$reshadeNames = @("dxgi.dll", "d3d12.dll", "d3d11.dll", "dinput8.dll", "ReShade64.dll")

function Test-LatewarpDll([string]$path) {
    if (-not $path -or -not (Test-Path -PathType Leaf -LiteralPath $path)) {
        return [pscustomobject]@{ Ok = $false; Exists = $false; Is310_2 = $false; Path = $path; Version = ""; Sha256 = ""; Reason = "no nvngx_latewarp.dll at $path" }
    }
    $resolved = (Resolve-Path -LiteralPath $path).Path
    $vi = (Get-Item -LiteralPath $resolved).VersionInfo
    $maj = [int]$vi.FileMajorPart
    $min = [int]$vi.FileMinorPart
    $verStr = "$maj.$min.$($vi.FileBuildPart).$($vi.FilePrivatePart)"
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $resolved).Hash.ToUpperInvariant()
    $is310_2 = ($maj -eq 310 -and $min -eq 2)
    if ($is310_2) {
        return [pscustomobject]@{
            Ok = $false; Exists = $true; Is310_2 = $true; Path = $resolved; Version = $verStr; Sha256 = $hash
            Reason = "nvngx_latewarp.dll at $resolved is version $verStr (310.2), which is rejected. LARR requires NVIDIA Latewarp 310.7 (SHA-256 $latewarp310_7Sha256)."
        }
    }
    $verOk = ($maj -gt $latewarpMinMajor) -or ($maj -eq $latewarpMinMajor -and $min -ge $latewarpMinMinor)
    if (-not $verOk) {
        return [pscustomobject]@{
            Ok = $false; Exists = $true; Is310_2 = $false; Path = $resolved; Version = $verStr; Sha256 = $hash
            Reason = "nvngx_latewarp.dll at $resolved has version $verStr, below required $latewarpMinMajor.$latewarpMinMinor."
        }
    }
    if ($hash -ne $latewarp310_7Sha256) {
        return [pscustomobject]@{
            Ok = $false; Exists = $true; Is310_2 = $false; Path = $resolved; Version = $verStr; Sha256 = $hash
            Reason = "nvngx_latewarp.dll at $resolved SHA-256 mismatch: got $hash, expected $latewarp310_7Sha256."
        }
    }
    return [pscustomobject]@{ Ok = $true; Exists = $true; Is310_2 = $false; Path = $resolved; Version = $verStr; Sha256 = $hash; Reason = "verified" }
}

# Bounded ancestor search matching find_permanent_latewarp_310_7_dir() in src/presenter/latewarp/nvidia_hybrid.hpp.
function Find-PermanentLatewarp310_7([string]$startDir) {
    if (-not $startDir) { return $null }
    $cur = $startDir
    try { if (Test-Path -LiteralPath $cur) { $cur = (Resolve-Path -LiteralPath $cur).Path } } catch {}
    for ($depth = 0; $depth -le 6 -and $cur; ++$depth) {
        $cand = Join-Path $cur "Data\dependencies\latewarp\310.7\nvngx_latewarp.dll"
        if (Test-Path -PathType Leaf -LiteralPath $cand) { return $cand }
        $parent = Split-Path -Parent $cur
        if (-not $parent -or $parent -eq $cur) { break }
        $cur = $parent
    }
    return $null
}

# Lookup order matching choose_latewarp() in src/presenter/latewarp/nvidia_hybrid.hpp:
#   1. Explicit -Latewarp argument (if supplied, it alone counts).
#   2. FW_LATEWARP_DIR environment variable (if set, it alone counts).
#   3. Beside the presenter/package/target (only if verified as 310.7; another version is passed over).
#   4. Bounded ancestor search for Data\dependencies\latewarp\310.7\nvngx_latewarp.dll.
function Resolve-LatewarpDll([string]$explicitPath, [string]$targetDir) {
    $help = "Supply NVIDIA Latewarp 310.7 (nvngx_latewarp.dll, SHA-256 $latewarp310_7Sha256) via -Latewarp <path>, FW_LATEWARP_DIR, or by placing it next to install.bat. NVIDIA's DLL is not downloaded or bundled."
    if ($explicitPath) {
        $p = if (Test-Path -PathType Container -LiteralPath $explicitPath) { Join-Path $explicitPath "nvngx_latewarp.dll" } else { $explicitPath }
        $res = Test-LatewarpDll $p
        if (-not $res.Ok) { throw "$($res.Reason) $help" }
        return $res
    }
    if ($env:FW_LATEWARP_DIR) {
        $p = Join-Path $env:FW_LATEWARP_DIR "nvngx_latewarp.dll"
        $res = Test-LatewarpDll $p
        if (-not $res.Ok) { throw "FW_LATEWARP_DIR: $($res.Reason) $help" }
        return $res
    }
    $rejected = $null
    $adjacentCandidates = @(
        (Join-Path $targetDir "nvngx_latewarp.dll"),
        (Join-Path (Split-Path $targetDir) "FrameWarp\nvngx_latewarp.dll"),  # (an installed FrameWarp's, which Move-FrameWarp takes along)
        (Join-Path $build "LARR\nvngx_latewarp.dll"),
        (Join-Path $build "nvngx_latewarp.dll"),
        (Join-Path $root "third_party\latewarp\nvngx_latewarp.dll")
    ) | Select-Object -Unique
    foreach ($cand in $adjacentCandidates) {
        $res = Test-LatewarpDll $cand
        if ($res.Ok) { return $res }
        if ($res.Exists -and -not $rejected) { $rejected = $res }
    }
    foreach ($start in @($targetDir, $build)) {
        $perm = Find-PermanentLatewarp310_7 $start
        if ($perm) {
            $res = Test-LatewarpDll $perm
            if ($res.Ok) { return $res }
            if ($res.Exists -and -not $rejected) { $rejected = $res }
        }
    }
    if ($rejected) { throw "$($rejected.Reason) $help" }
    throw "Required nvngx_latewarp.dll (version 310.7) not found. $help"
}
# Upscalers LARR takes its data from: DLSS (Streamline, or called directly) and FSR 2 / 3 / 4 (their DLLs).
$upscalerNames = @("sl.interposer.dll", "nvngx_dlss.dll", "amd_fidelityfx_dx12.dll", "amd_fidelityfx_loader_dx12.dll",
                   "amd_fidelityfx_upscaler_dx12.dll", "ffx_fsr3upscaler_x64.dll", "ffx_fsr2_api_x64.dll")

function Get-SteamGameDirs {
    $steam = if ($SteamPath) { $SteamPath } else { (Get-ItemProperty -ErrorAction SilentlyContinue "HKCU:\Software\Valve\Steam").SteamPath }
    if (-not $steam) { $steam = "${env:ProgramFiles(x86)}\Steam" }
    $vdf = Join-Path $steam "steamapps\libraryfolders.vdf"
    $libraries = @($steam)
    if (Test-Path $vdf) {
        foreach ($m in [regex]::Matches((Get-Content -Raw $vdf), '"path"\s+"([^"]+)"')) { $libraries += $m.Groups[1].Value -replace '\\\\', '\' }
    }
    foreach ($lib in ($libraries | Select-Object -Unique)) {
        $common = Join-Path $lib "steamapps\common"
        if (Test-Path $common) { Get-ChildItem -Directory $common }
    }
}

# Name and version of an add-on ("LARR 3.0.0", "FrameWarp 2.5.0"), read from the string it carries (every release does).
function Get-LARRVersion([string]$path) {
    if (-not $path -or -not (Test-Path -PathType Leaf $path)) { return $null }
    $text = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($path))
    $m = [regex]::Match($text, '(?:LARR|FrameWarp) \d+\.\d+\.\d+')
    if ($m.Success) { return $m.Value } else { return "unknown" }
}
$packageVersion = Get-LARRVersion (Join-Path $build "LARR.addon64")

function Test-ReShade([string]$path) {
    $info = (Get-Item $path).VersionInfo
    return ($info.ProductName -match "ReShade") -or ($info.FileDescription -match "ReShade")
}

# ReShade for Vulkan games is a system-wide Vulkan layer, not a DLL in the game folder: the game folder
# only gets ReShade.ini next to the game's executable, and ReShade loads add-ons from there.
function Test-VulkanReShadeLayer {
    foreach ($key in @("HKLM:\SOFTWARE\Khronos\Vulkan\ImplicitLayers", "HKCU:\SOFTWARE\Khronos\Vulkan\ImplicitLayers")) {
        $layers = Get-ItemProperty -ErrorAction SilentlyContinue $key
        if ($layers -and @($layers.PSObject.Properties | Where-Object { $_.Name -match "ReShade[^\\]*\.json$" }).Count -gt 0) { return $true }
    }
    return $false
}
$vulkanLayer = Test-VulkanReShadeLayer
# Folders with a ReShade.ini next to an executable (the Vulkan layer's per-game settings).
function Get-VulkanReShadeDirs([object[]]$files) {
    if (-not $vulkanLayer) { return @() }
    return @($files | Where-Object { $_.Name -eq "ReShade.ini" } | Select-Object -ExpandProperty DirectoryName -Unique |
             Where-Object { Get-ChildItem -File -Filter "*.exe" $_ -ErrorAction SilentlyContinue })
}

# Every Steam game folder, with whether it has ReShade and which LARR it has.
function Get-SteamGames {
    foreach ($dir in @(Get-SteamGameDirs | Sort-Object FullName -Unique)) {
        $found = @(Get-ChildItem -Recurse -Depth 8 -File -ErrorAction SilentlyContinue $dir.FullName -Include ($reshadeNames + $upscalerNames + "LARR.addon64" + $oldAddon + "ReShade.ini"))
        $hasReShade = [bool]($found | Where-Object { $reshadeNames -contains $_.Name } | Where-Object { Test-ReShade $_.FullName }) -or
                      ((Get-VulkanReShadeDirs $found).Count -gt 0)
        # The installed add-on (not a staged copy): the one closest to the game folder.
        $installedAddon = $found | Where-Object { $_.Name -in "LARR.addon64", $oldAddon } | Sort-Object { $_.FullName.Split('\').Count } | Select-Object -First 1
        [pscustomobject]@{ Name = $dir.Name; Path = $dir.FullName; ReShade = $hasReShade; LARR = [bool]$installedAddon
                           Version = $(if ($installedAddon) { Get-LARRVersion $installedAddon.FullName } else { $null }) }
    }
}

# The folders installed to before (non-Steam games too), one per line.
$installList = Join-Path $env:LOCALAPPDATA "LARR\installs.txt"
$oldInstallList = Join-Path $env:LOCALAPPDATA "FrameWarp\installs.txt"  # (only read)
function Get-RecordedInstalls { @(@($installList, $oldInstallList) | Where-Object { Test-Path $_ } | ForEach-Object { Get-Content $_ } | Where-Object { $_.Trim() } | Select-Object -Unique) }
function Set-RecordedInstall([string]$dir, [bool]$add) {
    $list = @(Get-RecordedInstalls | Where-Object { $_ -ne $dir })
    if ($add) { $list += $dir }
    try {
        New-Item -ItemType Directory -Force (Split-Path -Parent $installList) | Out-Null
        Set-Content -Encoding UTF8 $installList $list
    } catch { Write-Warning "Could not update $installList ($_)" }
}

# The number in "LARR 3.0.0" (0.0 for what came before: FrameWarp, an add-on without a version).
function Get-VersionNumber([string]$version) { if ($version -match '^LARR (\d+\.\d+\.\d+)$') { [version]$Matches[1] } else { [version]"0.0" } }

# Older than this package.
function Test-Older([string]$version) {
    if (-not $packageVersion -or $packageVersion -eq "unknown") { return $false }
    return (Get-VersionNumber $version) -lt (Get-VersionNumber $packageVersion)
}

# Every LARR found: in the Steam libraries and in the folders installed to before.
function Get-LARRInstalls([object[]]$steamGames) {
    $found = [System.Collections.Generic.List[object]]::new()
    foreach ($g in $steamGames) { if ($g.LARR) { $found.Add([pscustomobject]@{ Name = $g.Name; Path = $g.Path; Version = $g.Version }) } }
    foreach ($d in Get-RecordedInstalls) {
        if (-not (Test-Path -PathType Container $d)) { continue }
        # (one game counted once: a folder recorded inside a Steam game's folder, or the other way round)
        $same = $found | Where-Object { $a = $_.Path.TrimEnd('\') + '\'; $b = $d.TrimEnd('\') + '\'
                                        $a.StartsWith($b, [StringComparison]::OrdinalIgnoreCase) -or $b.StartsWith($a, [StringComparison]::OrdinalIgnoreCase) }
        if ($same) { continue }
        $addon = Get-ChildItem -Recurse -Depth 8 -File -ErrorAction SilentlyContinue $d -Include "LARR.addon64", $oldAddon |
                 Sort-Object { $_.FullName.Split('\').Count } | Select-Object -First 1
        if ($addon) { $found.Add([pscustomobject]@{ Name = (Split-Path -Leaf $d); Path = $d; Version = (Get-LARRVersion $addon.FullName) }) }
    }
    return $found
}

# Updates every LARR found that is older than this package, one game after the other; a game that
# can't be updated (running, no write access) is reported and the rest go on.
function Invoke-UpdateAll([object[]]$installs) {
    $older = @($installs | Where-Object { Test-Older $_.Version })
    $rest = @($installs | Where-Object { -not (Test-Older $_.Version) })
    foreach ($r in $rest) { Write-Host ("  {0}: {1}, left as it is" -f $r.Name, $r.Version) }
    if ($older.Count -eq 0) { Write-Host "Nothing older than $packageVersion was found. Nothing changed."; return }
    Write-Host "To update to ${packageVersion}:"
    foreach ($o in $older) { Write-Host ("  {0}   [{1}]   {2}" -f $o.Name, $o.Version, $o.Path) }
    if (-not $Force) {
        $answer = (Read-Host "Update these $($older.Count)? (Y/N)").Trim()
        if ($answer -notmatch '^[Yy]') { Write-Host "Nothing changed."; return }
    }
    $done = 0; $failed = @()
    foreach ($o in $older) {
        Write-Host ""
        Write-Host "== $($o.Name)"
        try {
            $passed = @{ GameDir = $o.Path; Force = $true }
            if ($Latewarp) { $passed.Latewarp = $Latewarp }
            if ($NoCvar) { $passed.NoCvar = $true }
            & $PSCommandPath @passed
            ++$done
        } catch { Write-Host "Not updated: $($_.Exception.Message)"; $failed += $o.Name }
    }
    Write-Host ""
    Write-Host "Updated $done of $($older.Count) to $packageVersion.$(if ($failed) { ' Not updated: ' + ($failed -join ', ') + '.' })"
}

if ($UpdateAll) {
    Write-Host "Looking for LARR in the Steam libraries and the folders installed to before..."
    Invoke-UpdateAll (Get-LARRInstalls @(Get-SteamGames))
    return
}

# Resolve the game folder.
if ($GameDir) {
    if (Test-Path -PathType Leaf $GameDir) { $GameDir = Split-Path -Parent $GameDir }
    if (-not (Test-Path $GameDir)) { throw "Folder not found: $GameDir" }
} elseif ($Game) {
    $all = @(Get-SteamGameDirs | Sort-Object FullName -Unique)
    $found = @($all | Where-Object { $_.Name -eq $Game })
    if (-not $found) { $found = @($all | Where-Object { $_.Name -like "$Game*" }) }
    if ($found.Count -eq 0) { throw "No Steam game folder matches '$Game'. Installed: $(($all | ForEach-Object Name) -join ', ')" }
    if ($found.Count -gt 1) { throw "'$Game' matches several games: $(($found | ForEach-Object Name) -join ', ')" }
    $GameDir = $found[0].FullName
} else {
    # No game given (double-clicked install.bat / uninstall.bat): list the Steam games that can be chosen.
    Write-Host "Scanning Steam libraries..."
    $steamGames = @(Get-SteamGames)
    $choices = @($steamGames | Where-Object { ($Uninstall -and $_.LARR) -or (-not $Uninstall -and $_.ReShade) })
    # (installing: every LARR found, for "update all" - non-Steam games installed to before too)
    $installs = if ($Uninstall) { @() } else { @(Get-LARRInstalls $steamGames) }
    $olderCount = @($installs | Where-Object { Test-Older $_.Version }).Count
    Write-Host ""
    if ($choices.Count -eq 0) {
        Write-Host $(if ($Uninstall) { "No Steam game with LARR installed was found." } else { "No Steam game with ReShade was found. Install ReShade (with full add-on support) for the game first." })
    } else {
        Write-Host $(if ($Uninstall) { "Games with LARR installed:" } else { "Games with ReShade:" })
        for ($i = 0; $i -lt $choices.Count; ++$i) {
            $c = $choices[$i]
            $notes = @()
            if (-not $Uninstall) {
                if ($c.LARR) { $notes += "$($c.Version) installed" }
            }
            if ($Uninstall -and $c.Version) { $notes += "$($c.Version)" }
            Write-Host ("  {0,2}) {1}{2}" -f ($i + 1), $c.Name, $(if ($notes) { "   [" + ($notes -join ", ") + "]" } else { "" }))
        }
    }
    if ($olderCount -gt 0) { Write-Host ("   A) Update every older LARR or FrameWarp found to {0} ({1} game{2})" -f $packageVersion, $olderCount, $(if ($olderCount -eq 1) { "" } else { "s" })) }
    Write-Host "   P) Enter a game folder by hand (non-Steam games)"
    Write-Host "   Q) Quit"
    while (-not $GameDir) {
        $answer = (Read-Host "Choose").Trim()
        if ($answer -match '^[Qq]$') { Write-Host "Nothing changed."; return }
        if ($answer -match '^[Aa]$' -and $olderCount -gt 0) { Write-Host ""; Invoke-UpdateAll $installs; return }
        if ($answer -match '^[Pp]$') {
            $typed = (Read-Host "Game folder (or the game's .exe)").Trim().Trim('"')
            if (Test-Path -PathType Leaf $typed) { $typed = Split-Path -Parent $typed }
            if ($typed -and (Test-Path -PathType Container $typed)) { $GameDir = $typed } else { Write-Host "Folder not found." }
            continue
        }
        $n = 0
        if ([int]::TryParse($answer, [ref]$n) -and $n -ge 1 -and $n -le $choices.Count) { $GameDir = $choices[$n - 1].Path }
        else { Write-Host "Type a number from the list$(if ($olderCount -gt 0) { ', A' }), P or Q." }
    }
    Write-Host ""
}

$GameDir = (Resolve-Path -LiteralPath $GameDir).Path.TrimEnd('\')

# ReShade's folder is where the add-on must go (it loads add-ons from its own directory).
# (not LARR's own copy, made for its picture: without another beside an .exe it was taken for the game's, and LARR went into LARR\LARR)
$reshade = @(Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Include $reshadeNames | Where-Object { (Split-Path -Leaf $_.DirectoryName) -notin "LARR", "FrameWarp" -and (Test-ReShade $_.FullName) })
$reshadeKind = if ($reshade.Count -gt 0) { $reshade[0].Name } else { $null }
if ($reshade.Count -eq 0 -and -not $Uninstall) {
    # Vulkan games: ReShade's layer, with the game's ReShade.ini next to its executable.
    $vkDirs = @(Get-VulkanReShadeDirs @(Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Filter "ReShade.ini"))
    if ($vkDirs.Count -gt 1) { throw "ReShade.ini found next to several executables: $($vkDirs -join ', '). Pass the right folder with -GameDir." }
    if ($vkDirs.Count -eq 1) {
        $reshade = @(Get-Item (Join-Path $vkDirs[0] "ReShade.ini"))
        $reshadeKind = "Vulkan layer"
    }
}
if ($reshade.Count -eq 0) {
    if ($Uninstall) { $installed = @(Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Include "LARR.addon64", $oldAddon) }
    if (-not $installed) {
        throw "ReShade not found under $GameDir (looked for $($reshadeNames -join ', ') made by ReShade, or, for Vulkan games, ReShade's Vulkan layer with a ReShade.ini next to the game's executable)."
    }
    $binDir = $installed[0].DirectoryName
} else {
    $dirs = @($reshade | Select-Object -ExpandProperty DirectoryName -Unique)
    if ($dirs.Count -gt 1) {
        # Mod managers keep backup copies (e.g. a _storage_ folder). The live ReShade sits next to the
        # game's executable; among those, take the one closest to the game folder.
        $withExe = @($dirs | Where-Object { Get-ChildItem -File -Filter "*.exe" $_ -ErrorAction SilentlyContinue })
        if ($withExe.Count -gt 0) { $dirs = $withExe }
        $depth = { param($d) ($d.TrimEnd('\') -split '\\').Count }
        $minDepth = ($dirs | ForEach-Object { & $depth $_ } | Measure-Object -Minimum).Minimum
        $dirs = @($dirs | Where-Object { (& $depth $_) -eq $minDepth })
        if ($dirs.Count -gt 1) {
            throw "ReShade found in several folders: $(($reshade | ForEach-Object FullName) -join ', '). Pass the right one with -GameDir."
        }
    }
    $binDir = $dirs[0]
    $reshade = @($reshade | Where-Object { $_.DirectoryName -eq $binDir })
}
$target = Join-Path $binDir "LARR"
$record = Join-Path $target "install.json"

# An existing LARR is only replaced after asking (or with -Force).
if (-not $Uninstall -and -not $Force) {
    $existing = Get-LARRVersion (Join-Path $binDir "LARR.addon64")
    if (-not $existing) { $existing = Get-LARRVersion (Join-Path $binDir $oldAddon) }
    if ($existing) {
        $question = "$existing is installed. Update it to ${packageVersion}?"
        if ($existing -eq $packageVersion) { $question = "$existing is already installed. Reinstall it?" }
        elseif ((Get-VersionNumber $existing) -gt (Get-VersionNumber $packageVersion)) { $question = "$existing is installed, which is NEWER than this package ($packageVersion). Replace it with the older version?" }
        $answer = (Read-Host "$question (Y/N)").Trim()
        if ($answer -notmatch '^[Yy]') { Write-Host "Nothing changed."; return }
    }
}

# The game must not be running (its exe lives in or below the game folder). A presenter left over from
# a crashed game session would lock its exe and break the update: stop it (it only serves the game).
$inGame = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($GameDir, [StringComparison]::OrdinalIgnoreCase) })
$running = @($inGame | Where-Object { $_.ProcessName -notin "LARRPresenter", "FrameWarpPresenter" })
if ($running) { throw "Close the game first ($(($running | ForEach-Object ProcessName | Select-Object -Unique) -join ', '))." }
$leftover = @($inGame | Where-Object { $_.ProcessName -in "LARRPresenter", "FrameWarpPresenter" })
if ($leftover) {
    $leftover | Stop-Process -Force -ErrorAction SilentlyContinue
    $leftover | ForEach-Object { $_.WaitForExit(5000) | Out-Null }
    Write-Host "Stopped a LARR presenter left running from an earlier game session."
}

# Unreal Engine layout: <Game>\<Project>\Binaries\Win64\<exe>. The user config lives in
# %LOCALAPPDATA%\<Project>\Saved\Config\Windows (UE5), WindowsNoEditor (UE4) or WinGDK (Game Pass).
function Find-EngineIni {
    if ((Split-Path -Leaf $binDir) -notmatch '^Win64$|^WinGDK$') { return $null }
    $project = Split-Path -Leaf (Split-Path -Parent (Split-Path -Parent $binDir))
    # Usually <Project>\Saved, but some games add a store level (Returnal: Returnal\Steam\Saved).
    foreach ($base in @((Join-Path $env:LOCALAPPDATA $project)) + @(Get-ChildItem -Directory -ErrorAction SilentlyContinue (Join-Path $env:LOCALAPPDATA $project) | ForEach-Object FullName)) {
        foreach ($platform in @("Windows", "WindowsNoEditor", "WinGDK")) {
            $dir = Join-Path $base "Saved\Config\$platform"
            if (Test-Path $dir) { return Join-Path $dir "Engine.ini" }
        }
    }
    return $null
}

function Set-Cvar([string]$ini, [bool]$enable) {
    if (-not (Test-Path $ini)) { if ($enable) { New-Item -ItemType File -Force $ini | Out-Null } else { return } }
    $backup = "$ini.larr-backup"
    if ($enable -and -not (Test-Path $backup) -and -not (Test-Path "$ini.framewarp-backup")) { Copy-Item $ini $backup }
    $lines = [System.Collections.Generic.List[string]](@(Get-Content $ini))
    $lines.RemoveAll({ param($l) $l.Trim() -eq $cvar }) | Out-Null
    if ($enable) {
        $i = $lines.FindIndex({ param($l) $l.Trim() -eq "[ConsoleVariables]" })
        if ($i -lt 0) { $lines.Add(""); $lines.Add("[ConsoleVariables]"); $lines.Add($cvar) } else { $lines.Insert($i + 1, $cvar) }
    }
    # Performance mods often mark Engine.ini read-only so the game cannot rewrite it; keep that.
    $item = Get-Item $ini
    $readOnly = $item.IsReadOnly
    if ($readOnly) { $item.IsReadOnly = $false }
    try { Set-Content -Path $ini -Value $lines -Encoding UTF8 }
    finally { if ($readOnly) { (Get-Item $ini).IsReadOnly = $true } }
}

# FrameWarp's files out of the game: both add-ons would load. Its folder (settings, logs, what was learned, install.json) and its section of
# ReShade.ini go on under the new name. -Uninstall runs it too, so what is removed after it is the same for both.
function Move-FrameWarp {
    $oldFolder = Join-Path $binDir "FrameWarp"
    $addons = @(Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Filter $oldAddon)
    if (-not $addons) { return }
    if ((Test-Path $oldFolder) -and -not (Test-Path $target)) { Rename-Item -LiteralPath $oldFolder (Split-Path -Leaf $target) }
    $addons | Remove-Item -Force
    Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $target "FrameWarpPresenter.exe"), (Join-Path $oldFolder "FrameWarpPresenter.exe"),
        (Join-Path $binDir "reshade-shaders\Shaders\XPAR.addonfx"), (Join-Path $binDir "reshade-shaders\Shaders\XPAR.fx")
    $settings = Join-Path $binDir "ReShade.ini"
    if (Test-Path $settings) {
        $bytes = [Text.Encoding]::GetEncoding(28591)  # (byte for byte)
        $text = [IO.File]::ReadAllText($settings, $bytes)
        if ($text -match '(?m)^\[FrameWarp\]' -and $text -notmatch '(?m)^\[LARR\]') {
            [IO.File]::WriteAllText($settings, ($text -replace '(?m)^\[FrameWarp\]', '[LARR]'), $bytes)
        }
    }
    Write-Host "FrameWarp was installed here: replaced. Its logs, what it learned and the settings any update keeps stay."
}

if ($Uninstall) {
    Move-FrameWarp
    $info = if (Test-Path $record) { Get-Content -Raw $record | ConvertFrom-Json } else { $null }
    Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $binDir "LARR.addon64")
    Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $binDir "reshade-shaders\Shaders\LARR.addonfx")
    # Some games copy their DLLs into a staging folder at launch (RE9: _storage_); remove those copies too.
    Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Filter "LARR.addon64" | Remove-Item -Force -ErrorAction SilentlyContinue
    $old = Join-Path $target "disabled\ReprojectionDiagnostics.addon64"
    if (Test-Path $old) { Move-Item -Force $old $binDir }
    if ($info -and $info.engine_ini) { Set-Cvar $info.engine_ini $false; Write-Host "Engine.ini: removed $cvar ($($info.engine_ini))" }
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $target
    Set-RecordedInstall $GameDir $false
    Write-Host "LARR removed from $binDir"
    return
}

foreach ($f in @("LARR.addon64", "LARR\LARRPresenter.exe")) {
    if (-not (Test-Path (Join-Path $build $f))) { throw "Missing $f in $build - build Release first." }
}
# NVIDIA Latewarp 310.7 is required (the only warp engine). nvngx_latewarp.dll is NVIDIA's and is not
# downloaded or bundled; verify the user-supplied DLL before changing anything in the game folder.
$latewarpInfo = Resolve-LatewarpDll $Latewarp $target
$latewarpDll = $latewarpInfo.Path
if (-not (Test-Path (Join-Path $env:SystemRoot "System32\msvcp140.dll"))) {
    Write-Warning "Microsoft Visual C++ 2015-2022 Redistributable (x64) not found: the presenter needs it (https://aka.ms/vs/17/release/vc_redist.x64.exe)."
}
Move-FrameWarp
$previous = if (Test-Path $record) { Get-Content -Raw $record | ConvertFrom-Json } else { $null }
# Some game folders (for example ones installed by the Rockstar Games Launcher) only let administrators
# write: say so plainly instead of failing halfway.
try {
    New-Item -ItemType Directory -Force $target -ErrorAction Stop | Out-Null
    $probe = Join-Path $target ".write-test"
    Set-Content -Path $probe -Value "" -ErrorAction Stop
    Remove-Item -Force $probe
} catch [System.UnauthorizedAccessException] {
    throw "Windows does not allow writing to $binDir without administrator rights. Right-click install.bat and choose 'Run as administrator'."
}
Copy-Item -Force (Join-Path $build "LARR.addon64") $binDir
# Some games copy their DLLs into a staging folder at launch and load them from there (RE9: _storage_);
# replace those copies too, so an update never depends on the game refreshing them.
Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Filter "LARR.addon64" |
    Where-Object { $_.DirectoryName -ne $binDir } |
    ForEach-Object { Copy-Item -Force (Join-Path $build "LARR.addon64") $_.FullName; Write-Host "Updated staged copy: $($_.FullName)" }
Copy-Item -Force (Join-Path $build "LARR\LARRPresenter.exe") $target
# LARR.addonfx (depth from ReShade, for games without DLSS or FSR) goes where ReShade keeps
# its effects; without that folder ReShade has no ReShade.fxh for it either, so it is left out.
$feed = @((Join-Path $build "LARR.addonfx"), (Join-Path $root "shaders\LARR.addonfx")) | Where-Object { Test-Path -PathType Leaf $_ } | Select-Object -First 1
$shaderDir = Join-Path $binDir "reshade-shaders\Shaders"
$feedInstalled = $false
if ($feed -and (Test-Path -PathType Container $shaderDir)) {
    Copy-Item -Force $feed $shaderDir; $feedInstalled = $true
}
$latewarpTarget = Join-Path $target "nvngx_latewarp.dll"
if (-not (Test-Path -LiteralPath $latewarpDll)) { $latewarpDll = $latewarpTarget }  # (it was in FrameWarp's folder, now LARR's)
if ($latewarpDll -and ((Resolve-Path -LiteralPath $latewarpDll).Path -ine $latewarpTarget)) { Copy-Item -Force -LiteralPath $latewarpDll -Destination $latewarpTarget }
# The previous prototype's add-on captures every frame through an effect; park it (reversible).
$old = Join-Path $binDir "ReprojectionDiagnostics.addon64"
if (Test-Path $old) {
    New-Item -ItemType Directory -Force (Join-Path $target "disabled") | Out-Null
    Move-Item -Force $old (Join-Path $target "disabled")
}
Write-Host "Installed to $binDir (ReShade: $reshadeKind)"
if ($feedInstalled) { Write-Host "LARR.addonfx: installed in $shaderDir (games without DLSS or FSR: the add-on picks ReShade's depth buffer itself)" }
Write-Host "NVIDIA Latewarp 310.7: verified ($($latewarpInfo.Version)) and installed at $latewarpTarget"

# LARR takes its data from DLSS (through Streamline: camera, depth, motion and HUD tags; or called
# directly: depth and motion vectors, the presenter works out the camera) or from FSR (its DLLs).
$streamline = Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Filter "sl.interposer.dll" | Select-Object -First 1
$dlss = Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Filter "nvngx_dlss.dll" | Select-Object -First 1
$fsr = @(Get-ChildItem -Recurse -File -ErrorAction SilentlyContinue $GameDir -Include ($upscalerNames | Where-Object { $_ -match "fidelityfx|ffx_" })) | Select-Object -First 1
if ($streamline) { Write-Host "Streamline: $($streamline.FullName)" }
elseif ($dlss) { Write-Host "DLSS without Streamline: $($dlss.FullName) (the camera is worked out from DLSS's motion vectors)" }
if ($fsr) { Write-Host "FSR: $($fsr.FullName)" }
if (-not $streamline -and -not $dlss -and -not $fsr) {
    Write-Host "No DLSS or FSR found: LARR takes the depth from ReShade and works out the motion itself (DirectX 11, DirectX 12 and Vulkan)."
}

$ini = $null
if (-not $NoCvar) {
    $ini = if ($EngineIni) { $EngineIni } elseif ($previous -and $previous.engine_ini) { $previous.engine_ini } else { Find-EngineIni }
    if ($ini) {
        Set-Cvar $ini $true
        Write-Host "Engine.ini: $cvar under [ConsoleVariables] ($ini, backup: $ini.larr-backup)"
    } elseif ((Split-Path -Leaf $binDir) -match '^Win64$|^WinGDK$') {
        Write-Warning "Looks like Unreal Engine but no user config folder was found (run the game once, or pass -EngineIni)."
    }
    if ($streamline -and ($ini -or (Split-Path -Leaf $binDir) -match '^Win64$|^WinGDK$')) {
        Write-Host "Unreal Engine + Streamline: add launch options  -slforcetagging -slviewextension"
    }
}
@{ game_dir = $GameDir; bin_dir = $binDir; engine_ini = $ini; installed = (Get-Date -Format s) } | ConvertTo-Json | Set-Content -Encoding UTF8 $record
Set-RecordedInstall $GameDir $true
