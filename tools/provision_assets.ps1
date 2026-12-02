param(
    [Parameter(Mandatory = $true)]
    [Alias('SdRoot')]
    [string]$Root,

    [switch]$SkipAppCheck
)

$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path -LiteralPath $Root -PathType Container)) {
    New-Item -ItemType Directory -Force -Path $Root | Out-Null
}
$target = (Resolve-Path -LiteralPath $Root).Path
if (-not (Test-Path -LiteralPath $target -PathType Container)) {
    throw "Target is not a directory: $target"
}

if (-not $SkipAppCheck) {
    $checker = Join-Path $repo 'plugin_apps\tools\check_app_packages.py'
    python $checker
    if ($LASTEXITCODE -ne 0) {
        throw 'App package check failed; assets were not copied.'
    }
}

$copied = New-Object System.Collections.Generic.List[object]

function Copy-File {
    param([string]$Source, [string]$Destination, [switch]$Optional)

    if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) {
        if ($Optional) {
            Write-Output "skip optional asset: $Source"
            return
        }
        throw "Missing required asset: $Source"
    }

    $parent = Split-Path -Parent $Destination
    New-Item -ItemType Directory -Force -Path $parent | Out-Null
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
    $item = Get-Item -LiteralPath $Destination
    $copied.Add([pscustomobject]@{ Path = $Destination; Bytes = $item.Length })
}

function Copy-AssetTree {
    param([string]$Source, [string]$Destination)

    if (-not (Test-Path -LiteralPath $Source -PathType Container)) {
        throw "Missing source directory: $Source"
    }
    New-Item -ItemType Directory -Force -Path $Destination | Out-Null
    Get-ChildItem -LiteralPath $Source -Force | ForEach-Object {
        Copy-Item -LiteralPath $_.FullName -Destination $Destination -Recurse -Force
    }
    Get-ChildItem -LiteralPath $Source -Recurse -File | ForEach-Object {
        $copied.Add([pscustomobject]@{ Path = $_.FullName; Bytes = $_.Length })
    }
    Write-Output "copied tree $Source -> $Destination"
}

$fonts = Join-Path $target 'fonts'
New-Item -ItemType Directory -Force -Path $fonts | Out-Null

# Required: full CN/JP/KR font used by the native system UI.
# Keep the name in sync with SYSTEM_UI_DEFAULT_FONT_PATH.
Copy-File (Join-Path $repo 'assets\fonts\esp-claw-cjk-regular.ttf') `
          (Join-Path $fonts 'esp-claw-cjk-regular.ttf')

# Optional: legacy Simplified-Chinese name accepted by the fallback chain.
Copy-File (Join-Path $repo 'assets\fonts\NotoSansSC-CJK.ttf') `
          (Join-Path $fonts 'NotoSansSC-CJK.ttf') -Optional

# Optional: Lua/LVGL font with GB2312 and icon glyphs.
Copy-File (Join-Path $repo 'assets\fonts\NotoSansSC-Regular-sub.ttf') `
          (Join-Path $fonts 'NotoSansSC-Regular-sub.ttf') -Optional

Copy-AssetTree (Join-Path $repo 'assets\emoji') `
               (Join-Path $target 'emoji')
Copy-AssetTree (Join-Path $repo 'application\edge_agent\fatfs_image\system\skills\camera_vision') `
               (Join-Path $target 'skills\camera_vision')
Copy-AssetTree (Join-Path $repo 'plugin_apps\wifi') `
               (Join-Path $target 'apps\wifi')

# The flash storage partition carries these seeds, but that partition is not
# mounted when DATA lives on an SD card. Copy them to the DATA root so the same
# skills and logo exist on both layouts.
Copy-AssetTree (Join-Path $repo 'application\edge_agent\fatfs_image\storage') `
               $target

$total = ($copied | Measure-Object -Property Bytes -Sum).Sum
Write-Output ''
Write-Output "Assets ready under: $target"
Write-Output ('Copied files: {0}, total: {1:N0} bytes ({2:N1} MB)' -f `
    $copied.Count, $total, ($total / 1MB))
Write-Output 'Expected layout:'
Write-Output '  fonts\esp-claw-cjk-regular.ttf   (full CN/JP/KR, required)'
Write-Output '  fonts\NotoSansSC-CJK.ttf         (legacy SC-only, optional)'
Write-Output '  fonts\NotoSansSC-Regular-sub.ttf (Lua apps / icons, optional)'
Write-Output '  emoji\<state>\*.png'
Write-Output '  apps\wifi\launcher.json'
Write-Output '  skills\camera_vision\SKILL.md'
Write-Output '  skills\light_switch\SKILL.md'
Write-Output '  skills\plan_mode\SKILL.md'
Write-Output '  skills\scheduled_task\SKILL.md'
Write-Output '  static\ESP-Claw.png'
