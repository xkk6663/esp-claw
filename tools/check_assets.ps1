param(
    [string]$Root,
    [switch]$Strict,
    [switch]$SkipHash
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot

$expected = @{
    FullFont = @{
        Path = 'assets/fonts/esp-claw-cjk-regular.ttf'
        Size = 8645468
        Sha256 = '68CB99637342F422307DF2F0861F5FD8193BD948F60AE17CAFEAFA1E51E15D8D'
    }
    SubFont = @{
        Path = 'assets/fonts/NotoSansSC-Regular-sub.ttf'
        Size = 3326176
        Sha256 = 'DB3D77114BC78C30F534420F354FC36569DCD970E18939A6C9625186393B8D16'
    }
    EmojiTotalFiles = 223
    EmojiTotalBytes = 450584
    EmojiStates = @{
        angry = 16
        charge = 22
        coquettish = 24
        happy = 21
        idle = 5
        laugh = 23
        sad = 19
        sleepy = 41
        speaking = 16
        wait = 8
        wakeup = 28
    }
    Storage = @(
        @{ Path = 'skills/light_switch/SKILL.md'; Size = 5294 }
        @{ Path = 'skills/light_switch/scripts/gpio_light_switch.lua'; Size = 1708 }
        @{ Path = 'skills/light_switch/scripts/led_strip_switch.lua'; Size = 2787 }
        @{ Path = 'skills/plan_mode/SKILL.md'; Size = 5958 }
        @{ Path = 'skills/scheduled_task/SKILL.md'; Size = 6676 }
        @{ Path = 'skills/scheduled_task/scripts/add_scheduled_task.lua'; Size = 8063 }
        @{ Path = 'static/ESP-Claw.png'; Size = 1071 }
    )
    Camera = @(
        @{ Path = 'application/edge_agent/fatfs_image/system/skills/camera_vision/SKILL.md'; Size = 1887 }
        @{ Path = 'application/edge_agent/fatfs_image/system/skills/camera_vision/scripts/camera_snapshot.lua'; Size = 1466 }
    )
    CameraTarget = @(
        @{ Path = 'skills/camera_vision/SKILL.md'; Size = 1887 }
        @{ Path = 'skills/camera_vision/scripts/camera_snapshot.lua'; Size = 1466 }
    )
    Wifi = @(
        @{ Path = 'plugin_apps/wifi/launcher.json'; Size = 662 }
        @{ Path = 'plugin_apps/wifi/README.md'; Size = 1981 }
        @{ Path = 'plugin_apps/wifi/assets/icon.jpg'; Size = 1300 }
        @{ Path = 'plugin_apps/wifi/scripts/main.lua'; Size = 8344 }
    )
    WifiTarget = @(
        @{ Path = 'apps/wifi/launcher.json'; Size = 662 }
        @{ Path = 'apps/wifi/README.md'; Size = 1981 }
        @{ Path = 'apps/wifi/assets/icon.jpg'; Size = 1300 }
        @{ Path = 'apps/wifi/scripts/main.lua'; Size = 8344 }
    )
    Recovery = @(
        @{ Path = 'application/edge_agent/fatfs_image/system/.recovery/memory/identity.md'; Size = 316 }
        @{ Path = 'application/edge_agent/fatfs_image/system/.recovery/memory/soul.md'; Size = 589 }
        @{ Path = 'application/edge_agent/fatfs_image/system/.recovery/memory/user.md'; Size = 272 }
        @{ Path = 'application/edge_agent/fatfs_image/system/.recovery/router_rules/router_rules.json'; Size = 5305 }
        @{ Path = 'application/edge_agent/fatfs_image/system/.recovery/scheduler/schedules.json'; Size = 1305 }
    )
}

$results = [System.Collections.Generic.List[object]]::new()
$failed = $false

function Add-Result {
    param(
        [ValidateSet('OK', 'WARN', 'FAIL')]
        [string]$Status,
        [string]$Asset,
        [string]$Detail
    )

    $script:results.Add([pscustomobject]@{
        Status = $Status
        Asset = $Asset
        Detail = $Detail
    })
    if ($Status -eq 'FAIL') {
        $script:failed = $true
    }
}

function Get-PathSize {
    param([string]$Path)

    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return $null
    }
    return (Get-Item -LiteralPath $Path).Length
}

function Test-RepoFile {
    param(
        [string]$BasePath = $repo,
        [string]$RelativePath,
        [long]$ExpectedSize,
        [string]$ExpectedSha256,
        [bool]$Required = $true
    )

    $full = Join-Path $BasePath $RelativePath
    $size = Get-PathSize $full
    if ($null -eq $size) {
        $status = if ($Required) { 'FAIL' } else { 'WARN' }
        Add-Result $status $RelativePath 'missing'
        return
    }
    if ($size -ne $ExpectedSize) {
        Add-Result 'FAIL' $RelativePath ("size {0}, expected {1}" -f $size, $ExpectedSize)
        return
    }
    if (-not $SkipHash -and $ExpectedSha256) {
        $hash = (Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash
        if ($hash -ne $ExpectedSha256) {
            Add-Result 'FAIL' $RelativePath 'sha256 mismatch'
            return
        }
    }
    Add-Result 'OK' $RelativePath ("{0:N0} bytes" -f $size)
}

function Test-EmojiTree {
    param(
        [string]$BasePath,
        [bool]$Required
    )

    if (-not (Test-Path -LiteralPath $BasePath -PathType Container)) {
        Add-Result ($(if ($Required) { 'FAIL' } else { 'WARN' })) 'emoji/' 'directory missing'
        return
    }

    $totalFiles = 0
    $totalBytes = 0
    foreach ($state in $expected.EmojiStates.Keys) {
        $dir = Join-Path $BasePath $state
        if (-not (Test-Path -LiteralPath $dir -PathType Container)) {
            Add-Result 'FAIL' ("emoji/{0}" -f $state) 'state directory missing'
            continue
        }
        $files = @(Get-ChildItem -LiteralPath $dir -File)
        $expectedCount = $expected.EmojiStates[$state]
        if ($files.Count -ne $expectedCount) {
            Add-Result 'FAIL' ("emoji/{0}" -f $state) ("{0} files, expected {1}" -f $files.Count, $expectedCount)
        } else {
            Add-Result 'OK' ("emoji/{0}" -f $state) ("{0} files" -f $files.Count)
        }
        $totalFiles += $files.Count
        $totalBytes += ($files | Measure-Object -Property Length -Sum).Sum
    }

    if ($totalFiles -ne $expected.EmojiTotalFiles) {
        Add-Result 'FAIL' 'emoji/' ("{0} files total, expected {1}" -f $totalFiles, $expected.EmojiTotalFiles)
    }
    if ($totalBytes -ne $expected.EmojiTotalBytes) {
        Add-Result 'FAIL' 'emoji/' ("{0} bytes total, expected {1}" -f $totalBytes, $expected.EmojiTotalBytes)
    }
}

function Test-SeedFiles {
    param(
        [string]$BasePath,
        [array]$ExpectedFiles,
        [string]$Label,
        [bool]$Required
    )

    foreach ($item in $ExpectedFiles) {
        $path = Join-Path $BasePath $item.Path
        $display = if ($Label) { "{0}/{1}" -f $Label, $item.Path } else { $item.Path }
        $size = Get-PathSize $path
        if ($null -eq $size) {
            Add-Result ($(if ($Required) { 'FAIL' } else { 'WARN' })) $display 'missing'
        } elseif ($size -ne $item.Size) {
            Add-Result 'FAIL' $display ("size {0}, expected {1}" -f $size, $item.Size)
        } else {
            Add-Result 'OK' $display ("{0:N0} bytes" -f $size)
        }
    }
}

if ($Root) {
    $target = (Resolve-Path -LiteralPath $Root).Path
    if (-not (Test-Path -LiteralPath $target -PathType Container)) {
        throw "Target is not a directory: $target"
    }

    Write-Host "Checking DATA root: $target"
    Test-RepoFile -BasePath $target -RelativePath 'fonts/esp-claw-cjk-regular.ttf' -ExpectedSize $expected.FullFont.Size -ExpectedSha256 $expected.FullFont.Sha256 -Required $true
    Test-RepoFile -BasePath $target -RelativePath 'fonts/NotoSansSC-Regular-sub.ttf' -ExpectedSize $expected.SubFont.Size -ExpectedSha256 $expected.SubFont.Sha256 -Required $Strict

    $emojiRequired = [bool]$Strict
    Test-EmojiTree -BasePath (Join-Path $target 'emoji') -Required $emojiRequired

    Test-SeedFiles -BasePath $target -ExpectedFiles $expected.Storage -Label 'storage' -Required $Strict
    Test-SeedFiles -BasePath $target -ExpectedFiles $expected.CameraTarget -Label '' -Required $Strict
    Test-SeedFiles -BasePath $target -ExpectedFiles $expected.WifiTarget -Label '' -Required $Strict

    $staticLogo = Join-Path $target 'static/ESP-Claw.png'
    $logoSize = Get-PathSize $staticLogo
    if ($null -eq $logoSize) {
        Add-Result ($(if ($Strict) { 'FAIL' } else { 'WARN' })) 'static/ESP-Claw.png' 'missing (SYSTEM fallback exists)'
    } elseif ($logoSize -ne 1071) {
        Add-Result 'FAIL' 'static/ESP-Claw.png' ("size {0}, expected 1071" -f $logoSize)
    } else {
        Add-Result 'OK' 'static/ESP-Claw.png' '1,071 bytes'
    }

    $persona = Join-Path $target 'persona.md'
    if (-not (Test-Path -LiteralPath $persona -PathType Leaf)) {
        Add-Result 'WARN' 'persona.md' 'optional; SYSTEM fallback exists'
    } else {
        Add-Result 'OK' 'persona.md' ("{0:N0} bytes" -f (Get-Item -LiteralPath $persona).Length)
    }
} else {
    Write-Host "Checking repository assets: $repo"

    Test-RepoFile -RelativePath $expected.FullFont.Path -ExpectedSize $expected.FullFont.Size -ExpectedSha256 $expected.FullFont.Sha256 -Required $true
    Test-RepoFile -RelativePath $expected.SubFont.Path -ExpectedSize $expected.SubFont.Size -ExpectedSha256 $expected.SubFont.Sha256 -Required $true
    $license = Join-Path $repo 'assets/fonts/LICENSE-OFL.txt'
    if (Test-Path -LiteralPath $license -PathType Leaf) {
        Add-Result 'OK' 'assets/fonts/LICENSE-OFL.txt' ("{0:N0} bytes" -f (Get-Item -LiteralPath $license).Length)
    } else {
        Add-Result 'FAIL' 'assets/fonts/LICENSE-OFL.txt' 'missing'
    }

    Test-EmojiTree -BasePath (Join-Path $repo 'assets/emoji') -Required $true

    Test-SeedFiles -BasePath (Join-Path $repo 'application/edge_agent/fatfs_image/storage') -ExpectedFiles $expected.Storage -Label 'storage' -Required $true
    Test-SeedFiles -BasePath $repo -ExpectedFiles $expected.Camera -Label 'repo' -Required $true
    Test-SeedFiles -BasePath $repo -ExpectedFiles $expected.Wifi -Label 'repo' -Required $true
    Test-SeedFiles -BasePath $repo -ExpectedFiles $expected.Recovery -Label 'repo' -Required $true

    $emojiReadme = Join-Path $repo 'assets/emoji/README.md'
    if (Test-Path -LiteralPath $emojiReadme -PathType Leaf) {
        Add-Result 'OK' 'assets/emoji/README.md' 'present'
    } else {
        Add-Result 'FAIL' 'assets/emoji/README.md' 'missing'
    }
    $appChecker = Join-Path $repo 'plugin_apps/tools/check_app_packages.py'
    if (Test-Path -LiteralPath $appChecker -PathType Leaf) {
        Add-Result 'OK' 'plugin_apps/tools/check_app_packages.py' 'present'
    } else {
        Add-Result 'FAIL' 'plugin_apps/tools/check_app_packages.py' 'missing'
    }

    $git = Get-Command git -ErrorAction SilentlyContinue
    if (-not $git) {
        Add-Result 'WARN' 'git tracking' 'git not found; clone completeness not checked'
    } else {
        $trackedPaths = @(
            'assets/fonts/esp-claw-cjk-regular.ttf'
            'assets/fonts/NotoSansSC-Regular-sub.ttf'
            'assets/fonts/LICENSE-OFL.txt'
            'assets/emoji/README.md'
            'plugin_apps/tools/check_app_packages.py'
        ) + @($expected.Storage | ForEach-Object { 'application/edge_agent/fatfs_image/storage/' + $_.Path }) +
          @($expected.Camera | ForEach-Object { $_.Path }) +
          @($expected.Wifi | ForEach-Object { $_.Path }) +
          @($expected.Recovery | ForEach-Object { $_.Path })

        $trackedOutput = @(& git -C $repo ls-files -- $trackedPaths)
        $trackedSet = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($item in $trackedOutput) {
            [void]$trackedSet.Add($item)
        }
        foreach ($path in $trackedPaths) {
            if ($trackedSet.Contains($path)) {
                Add-Result 'OK' ("tracked/{0}" -f $path) 'git tracked'
            } else {
                Add-Result 'FAIL' ("tracked/{0}" -f $path) 'not tracked by git; clone will miss it'
            }
        }

        $emojiTracked = @(& git -C $repo ls-files -- assets/emoji).Count
        if ($emojiTracked -eq $expected.EmojiTotalFiles + 1) {
            Add-Result 'OK' 'tracked/assets/emoji' ("{0} files" -f $emojiTracked)
        } else {
            Add-Result 'FAIL' 'tracked/assets/emoji' ("{0} files, expected {1}" -f $emojiTracked, ($expected.EmojiTotalFiles + 1))
        }
    }
}

$results | Format-Table -AutoSize -Wrap

if ($failed) {
    Write-Output ''
    Write-Output 'Asset check FAILED.'
    exit 1
}

Write-Output ''
Write-Output 'Asset check passed.'
exit 0
