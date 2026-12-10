param(
    [string]$Target = '',
    [string]$Route = '',
    [string]$Dll = '',
    [string]$ImportsJson = '',
    [string[]]$Skip = @(),
    [ValidateSet('official', 'custom')][string]$OptiScalerVariant = 'official',
    [ValidateSet('amd', 'reshade')][string]$OpticalFlow = 'amd',
    [ValidateSet('obs', 'wgc')][string]$Capture = 'obs',
    [ValidateSet('auto', 'default', 'b390')][string]$NrBackend = 'auto',
    [ValidateSet('auto', 'dxgi.dll', 'winmm.dll', 'd3d12.dll', 'version.dll', 'winhttp.dll', 'dbghelp.dll', 'wininet.dll')][string]$ProxyDll = 'auto',
    [ValidateSet('auto', 'enhanced-asi', 'sl-only', 'full', 'off')][string]$SpoofingMode = 'auto',
    [ValidateSet('b390-smooth', 'b390-cinema', 'b390-recommended', 'b390-maxfps', 'quality-l0', 'keep-ini')][string]$NrPreset = 'b390-smooth',
    [ValidateSet('auto', 'true', 'false')][string]$XeMfgUnlock = 'true',
    [ValidateSet('auto', 'sdr')][string]$NrEncoding = 'auto',
    [switch]$EnableUiMask,
    [switch]$NonInteractive,
    [string]$LogOutput = '',
    [switch]$Pause
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$ManifestName = 'intel-nr-universal-install.txt'
$BackupName = 'intel-nr-universal-backup'
$Skip = @($Skip | ForEach-Object { $_ -split ',' })

function Say([string]$text) { Write-Host $text }
function Finish([int]$code) {
    if ($Pause -and -not $NonInteractive) {
        Write-Host ''
        Read-Host '按 Enter 退出 / Press Enter to close' | Out-Null
    }
    exit $code
}
function Fail([string]$text) {
    Write-Host $text -ForegroundColor Red
    Finish 1
}

function Get-ExeBits([string]$path) {
    try {
        $b = [System.IO.File]::ReadAllBytes($path)
        if ($b.Length -lt 64 -or $b[0] -ne 0x4d -or $b[1] -ne 0x5a) { return 0 }
        $pe = [BitConverter]::ToInt32($b, 0x3C)
        if ($pe -lt 0 -or ($pe + 6) -gt $b.Length -or [BitConverter]::ToUInt32($b, $pe) -ne 0x4550) { return 0 }
        switch ([BitConverter]::ToUInt16($b, $pe + 4)) {
            0x8664 { return 64 }
            0x014C { return 32 }
        }
    } catch { }
    return 0
}

# ---- 1. Choose game/player EXE -----------------------------------------------------------------
if (-not $Target) {
    if ($NonInteractive) { Fail '-Target is required with -NonInteractive.' }
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.OpenFileDialog
    $dialog.Title = '选择游戏或播放器的主程序 EXE（勿选外层启动器）'
    $dialog.Filter = 'Executable (*.exe)|*.exe'
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { Fail '未选择目标程序。' }
    $Target = $dialog.FileName
}
$Target = $Target.Trim('"')
if (Test-Path -LiteralPath $Target -PathType Leaf) {
    $exe = (Resolve-Path -LiteralPath $Target).Path
    $game = Split-Path -Parent $exe
} elseif (Test-Path -LiteralPath $Target -PathType Container) {
    $game = (Resolve-Path -LiteralPath $Target).Path
    $cands = @(Get-ChildItem -LiteralPath $game -Filter '*.exe' -File | Where-Object { $_.Name -notin 'OptiHost.exe', 'OptiHostLauncher.exe', 'intel_nr_presenter.exe' })
    if ($cands.Count -eq 1) {
        $exe = $cands[0].FullName
    } else {
        $exe = $cands | Select-Object -First 1 -ExpandProperty FullName
    }
} else {
    Fail "路径不存在: $Target"
}
$exeBase = if ($exe) { [System.IO.Path]::GetFileNameWithoutExtension($exe) } else { '' }
if ($exeBase -ieq 'witcher3' -and (Split-Path -Leaf $game) -ieq 'x64') {
    $w3Dx12Dir = Join-Path (Split-Path -Parent $game) 'x64_dx12'
    $w3Dx12Exe = Join-Path $w3Dx12Dir 'witcher3.exe'
    if (Test-Path -LiteralPath $w3Dx12Exe -PathType Leaf) {
        $exe = (Resolve-Path -LiteralPath $w3Dx12Exe).Path
        $game = $w3Dx12Dir
        Say "Redirected Witcher 3 target to DX12 executable: $exe"
    }
}
$bits = if ($exe) { Get-ExeBits $exe } else { 64 }
$manifest = Join-Path $game $ManifestName
$backup = Join-Path $game $BackupName

# ---- 2. Choose route ---------------------------------------------------------------------------
if (-not $Route) {
    if ($NonInteractive) { Fail '-Route is required with -NonInteractive.' }
    Say ''
    Say "目标程序: $exe ($bits-bit)"
    Say "目标目录: $game"
    Say ''
    Say '请选择安装/操作模式:'
    Say '  1) 原生 DX12 (OptiScaler)'
    Say '  2) RE 引擎原生增强 (统一 DX12 管线)'
    Say '  3) RE 引擎 + ReShade 滤镜 (统一 DX12 管线)'
    Say '  4) DX10 / DX11 / DX12 (统一 DX12 管线)'
    Say '  5) Vulkan (统一 DX12 管线)'
    Say '  6) DX9 / DXVK (统一 DX12 管线)'
    Say '  7) 卸载还原'
    Say '  8) 收集日志'
    Say '  9) [实验/旧版] RE-Opti'
    Say ' 10) [实验/旧版] ReShade'
    Say ' 11) [实验/旧版] Vulkan'
    Say ' 12) [实验/旧版] DX9'
    Say ' 13) [实验/旧版] OptiHost 外部捕获'
    $pick = Read-Host '请输入 1-13'
    switch ($pick.Trim()) {
        '1' { $Route = 'optiscaler' }
        '2' { $Route = 're-engine-presenter' }
        '3' { $Route = 're-engine-reshade' }
        '4' { $Route = 'reshade' }
        '5' { $Route = 'vulkan' }
        '6' { $Route = 'dx9' }
        '7' { $Route = 'remove' }
        '8' { $Route = 'logs' }
        '9' { $Route = 're-engine' }
        '10' { $Route = 'reshade-legacy' }
        '11' { $Route = 'vulkan-legacy' }
        '12' { $Route = 'dx9-legacy' }
        '13' { $Route = 'capture-legacy' }
        default { Fail "无效选项: $pick" }
    }
}
$Route = $Route.ToLowerInvariant()
if ($Route -in 'dx10', 'dx11', 'dx12') { $Route = 'reshade' }
if ($Route -in 'reshade-native', 'vulkan-native', 'dx9-native') { $Route = $Route -replace '-native$', '' }
if ($Route -eq 'capture') {
    Say 'CLI capture is a legacy compatibility alias. Use the Manager capture page for Intel NR Presenter.'
    $Route = 'capture-legacy'
}
if ('optiscaler', 're-engine', 're-engine-presenter', 're-engine-reshade', 'reshade', 'reshade-legacy', 'vulkan', 'vulkan-legacy', 'dx9', 'dx9-legacy', 'capture-legacy', 'remove', 'clean-legacy', 'logs', 'apply-spoofing' -notcontains $Route) {
    Fail "未知模式: $Route"
}
if ($Route -notin 'capture-legacy', 'remove', 'clean-legacy', 'logs', 'apply-spoofing' -and (-not $exe -or $bits -eq 0)) { Fail 'Select a valid x86/x64 PE target EXE.' }
if ($Route -in 'optiscaler', 're-engine', 're-engine-presenter', 're-engine-reshade' -and $bits -ne 64) { Fail 'The native OptiScaler / RE Engine route requires a 64-bit target.' }
if ($ImportsJson) { $ImportsJson = (Resolve-Path -LiteralPath $ImportsJson).Path }
if ($Dll -and (Test-Path -LiteralPath $Dll -PathType Leaf)) { $Dll = (Resolve-Path -LiteralPath $Dll).Path }

if (-not $NonInteractive -and $Route -in 'optiscaler', 're-engine', 'reshade-legacy', 'vulkan-legacy', 'dx9-legacy', 'capture-legacy' -and
    -not $PSBoundParameters.ContainsKey('OptiScalerVariant')) {
    Say ''
    Say '请选择 OptiScaler 版本'
    Say '  1) custom   Intel NR 定制版，支持 Intel NR + SR + FG（推荐）'
    Say '  2) official 官方版，仅 SR + FG'
    $variant = Read-Host 'OptiScaler 版本 [1]'
    switch ($variant.Trim()) {
        '' { $OptiScalerVariant = 'custom' }
        '1' { $OptiScalerVariant = 'custom' }
        '2' { $OptiScalerVariant = 'official' }
        default { Fail "无效的 OptiScaler 版本: $variant" }
    }
}

# ---- 3. Elevation for write-protected folders (e.g. Program Files) -----------------------------
if ($Route -ne 'logs') {
    $probe = Join-Path $game ('intel-nr-write-test-' + [guid]::NewGuid().ToString('N'))
    try {
        [System.IO.File]::WriteAllText($probe, '')
        Remove-Item -LiteralPath $probe -Force
    } catch {
        $me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
        if ($me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
            Fail "无法写入目录: $game"
        }
        Say '目标目录需要管理员权限，正在请求提权...'
        $elevTarget = if ($exe) { $exe } else { $game }
        $elevated = "-NoProfile -ExecutionPolicy Bypass -STA -File `"$PSCommandPath`" -Target `"$elevTarget`" -Route $Route"
        if ($Pause -and -not $NonInteractive) { $elevated += ' -Pause' }
        if ($Dll) { $elevated += " -Dll `"$Dll`"" }
        if ($ImportsJson) { $elevated += " -ImportsJson `"$ImportsJson`"" }
        if ($Skip.Count) { $elevated += " -Skip `"$($Skip -join ',')`"" }
        $elevated += " -OptiScalerVariant $OptiScalerVariant -OpticalFlow $OpticalFlow -Capture $Capture -NrBackend $NrBackend -ProxyDll $ProxyDll -SpoofingMode $SpoofingMode -NrPreset $NrPreset -XeMfgUnlock $XeMfgUnlock -NrEncoding $NrEncoding"
        if ($EnableUiMask) { $elevated += ' -EnableUiMask' }
        if ($NonInteractive) { $elevated += ' -NonInteractive' }
        if ($LogOutput) { $elevated += " -LogOutput `"$LogOutput`"" }
        $launch = @{ Verb = 'RunAs'; ArgumentList = $elevated; PassThru = $true; Wait = $true }
        if ($NonInteractive) { $launch.WindowStyle = 'Hidden' }
        $p = Start-Process powershell.exe @launch
        exit $p.ExitCode
    }
}

# ---- 4. Manifest & Backup helpers (AMD-style F/D/B/L) ------------------------------------------
function Record([string]$line) { Add-Content -LiteralPath $manifest -Value $line -Encoding UTF8 }
function Target-Path([string]$rel) {
    $path = [IO.Path]::GetFullPath((Join-Path $game $rel))
    $root = $game.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    if (-not $path.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { throw "Path escaped target: $rel" }
    return $path
}
function Ensure-TargetParent([string]$dst) {
    $parent = Split-Path -Parent $dst
    if (-not (Test-Path -LiteralPath $parent -PathType Container)) {
        $top = $parent
        while ((Split-Path -Parent $top) -ne $game -and -not (Test-Path -LiteralPath (Split-Path -Parent $top))) { $top = Split-Path -Parent $top }
        Record ('D ' + $top.Substring($game.Length + 1))
        New-Item -ItemType Directory -Force -Path $parent | Out-Null
    }
}

function Save-Existing([string]$rel) {
    $dst = Target-Path $rel
    if (-not (Test-Path -LiteralPath $dst)) { return }
    $keep = Join-Path $backup $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $keep) | Out-Null
    Move-Item -LiteralPath $dst -Destination $keep -Force
    Record "B $rel"
}

function Put-File([string]$src, [string]$rel) {
    if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { throw "缺失文件: $src" }
    Save-Existing $rel
    $dst = Target-Path $rel
    Ensure-TargetParent $dst
    Record "F $rel"
    Copy-Item -LiteralPath $src -Destination $dst -Force
    Unblock-File -LiteralPath $dst -ErrorAction SilentlyContinue
}

function Put-Tree([string]$src, [string]$rel, [string[]]$Include) {
    if (-not (Test-Path -LiteralPath $src -PathType Container)) { throw "缺失目录: $src" }
    Save-Existing $rel
    $dst = Target-Path $rel
    Ensure-TargetParent $dst
    New-Item -ItemType Directory -Force -Path $dst | Out-Null
    Record "D $rel"
    foreach ($item in Get-ChildItem -LiteralPath $src -Force) {
        if ($Include -and $item.Name -notin $Include) { continue }
        Copy-Item -LiteralPath $item.FullName -Destination $dst -Recurse -Force
    }
    Get-ChildItem -LiteralPath $dst -Recurse -File | Unblock-File -ErrorAction SilentlyContinue
}

function Record-Logs([string[]]$names) {
    foreach ($n in $names) { Save-Existing $n; Record "L $n" }
}

function Put-RegValue([string]$regPath, [string]$name, [int]$value = 0) {
    [Microsoft.Win32.Registry]::SetValue($regPath, $name, $value, [Microsoft.Win32.RegistryValueKind]::DWord)
    Record "R $regPath|$name"
}

function Remove-RegValueBySpec([string]$regPath, [string]$name) {
    $sep = $regPath.IndexOf('\')
    if ($sep -le 0 -or -not $name) { return }
    $hiveName = $regPath.Substring(0, $sep)
    $subKey = $regPath.Substring($sep + 1)
    $hive = switch ($hiveName) {
        'HKEY_LOCAL_MACHINE' { [Microsoft.Win32.RegistryHive]::LocalMachine }
        'HKEY_CURRENT_USER' { [Microsoft.Win32.RegistryHive]::CurrentUser }
        default { $null }
    }
    if ($null -eq $hive) { return }
    $view = if ([Environment]::Is64BitOperatingSystem) { [Microsoft.Win32.RegistryView]::Registry64 } else { [Microsoft.Win32.RegistryView]::Default }
    $baseKey = [Microsoft.Win32.RegistryKey]::OpenBaseKey($hive, $view)
    try {
        $sub = $baseKey.OpenSubKey($subKey, $true)
        if ($sub) {
            try { $sub.DeleteValue($name, $false) } finally { $sub.Dispose() }
        }
    } finally { $baseKey.Dispose() }
}

function Remove-Installed {
    if (-not (Test-Path -LiteralPath $manifest -PathType Leaf)) {
        Say '未检测到安装记录 (intel-nr-universal-install.txt)，跳过卸载。'
        return
    }
    $lines = @(Get-Content -LiteralPath $manifest -Encoding UTF8)
    [array]::Reverse($lines)
    foreach ($line in $lines) {
        $line = $line.TrimStart([char]0xFEFF)
        if ($line.Length -lt 3) { continue }
        $kind = $line.Substring(0, 1)
        $rel = $line.Substring(2)
        if ($kind -eq 'R') {
            $pipeIdx = $rel.IndexOf('|')
            if ($pipeIdx -gt 0) {
                $rp = $rel.Substring(0, $pipeIdx)
                $vn = $rel.Substring($pipeIdx + 1)
                if ($rp -like 'Registry::*') { $rp = $rp.Substring(10) }
                try { Remove-RegValueBySpec $rp $vn } catch { }
            }
            continue
        }
        if ($rel -match '(^|[\\/])\.\.([\\/]|$)' -or [System.IO.Path]::IsPathRooted($rel)) {
            Say "跳过异常路径: $rel"
            continue
        }
        $path = Target-Path $rel
        switch ($kind) {
            { $_ -in 'F', 'D', 'L' } {
                if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
            }
            'B' {
                $keep = Join-Path $backup $rel
                if (Test-Path -LiteralPath $keep) {
                    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
                    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $path) | Out-Null
                    Move-Item -LiteralPath $keep -Destination $path -Force
                }
            }
        }
    }
    if (Test-Path -LiteralPath $manifest) { Remove-Item -LiteralPath $manifest -Force }
    if (Test-Path -LiteralPath $backup) {
        if (@(Get-ChildItem -LiteralPath $backup -Recurse -File).Count -eq 0) {
            Remove-Item -LiteralPath $backup -Recurse -Force
        } else {
            Say "注意: $backup 中尚有未自动还原的备份文件，请手工检查。"
        }
    }
    Say "已卸载并还原目录: $game"
}

function Remove-LegacyMods {
    if (Test-Path -LiteralPath $manifest -PathType Leaf) {
        Remove-Installed
    }

    $quarantine = Join-Path $game ('intel-nr-legacy-cleanup-backup-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
    $script:legacyMovedCount = 0
    $movedSet = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)

    $moveToQuarantine = {
        param([string]$rel)
        if (-not $rel) { return }
        $cleanRel = $rel.Trim().Replace('/', '\').TrimStart('\')
        if (-not $cleanRel -or $cleanRel -match '(^|[\\/])\.\.([\\/]|$)' -or [System.IO.Path]::IsPathRooted($cleanRel)) { return }
        if ($cleanRel -like 'intel-nr-legacy-cleanup-backup-*') { return }
        if (-not $movedSet.Add($cleanRel)) { return }
        $src = Target-Path $cleanRel
        if (-not (Test-Path -LiteralPath $src)) { return }
        $dst = Join-Path $quarantine $cleanRel
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
        Move-Item -LiteralPath $src -Destination $dst -Force
        $script:legacyMovedCount++
        Say "已移入备份: $cleanRel"
    }

    $hasNativeUpscaler = Test-Path -LiteralPath (Join-Path $game 'sl.interposer.dll') -PathType Leaf
    $peImports = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $scannerPath = Join-Path $here 'Game-Scanner.ps1'
    if ($exe -and (Test-Path -LiteralPath $exe -PathType Leaf) -and (Test-Path -LiteralPath $scannerPath -PathType Leaf)) {
        try {
            . $scannerPath
            $pe = Get-PeInfo $exe
            foreach ($imp in $pe.Imports) {
                $null = $peImports.Add($imp)
                if ($imp -in 'sl.interposer.dll', 'libxess.dll', 'libxess_fg.dll', 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_dx12.dll', 'nvngx_dlss.dll', 'ffx_fsr2_api_x64.dll', 'ffx_fsr3upscaler_x64.dll') {
                    $hasNativeUpscaler = $true
                }
            }
        } catch { }
    }

    $indicators = @(
        'OptiScaler.ini', 'OptiScaler.dll', 'ReShade.ini', 'ReShade2.ini',
        'fakenvapi.dll', 'dlssg_to_fsr3_amd_is_better.dll', 'nrvk_bridge.dll',
        'intel-nr-install.json', 'OptiReshadeFeeder.ini', 'intel_nr_opti_feeder.addon64',
        'port_network_bridge_backend.dll', 'D3D12_Optiscaler'
    )
    $hasIndicators = $false
    foreach ($ind in $indicators) {
        if (Test-Path -LiteralPath (Join-Path $game $ind)) {
            $hasIndicators = $true
            break
        }
    }

    $legacyJsonProxy = ''
    $legacyJsonPath = Join-Path $game 'intel-nr-install.json'
    if (Test-Path -LiteralPath $legacyJsonPath -PathType Leaf) {
        try {
            $lj = Get-Content -Raw -LiteralPath $legacyJsonPath -Encoding UTF8 | ConvertFrom-Json
            if ($lj.proxy) { $legacyJsonProxy = [string]$lj.proxy }
            if ($lj.files) {
                foreach ($entry in @($lj.files)) {
                    if ($entry.existed -eq $false -and $entry.path) {
                        & $moveToQuarantine ([string]$entry.path)
                    }
                }
            }
        } catch { }
    }

    $explicitModFiles = @(
        'OptiScaler.dll', 'OptiScaler.ini', 'OptiScaler.log', 'OptiScaler.1.log', 'OptiScaler.2.log',
        'ReShade.ini', 'ReShade2.ini', 'ReShadePreset.ini', 'ReShadeApps.ini', 'ReShade.log', 'ReShade.log1', 'ReShade.log2',
        'ReShade64.dll', 'ReShade32.dll', 'ReShade-OptiScaler-Guide.txt',
        'OptiReshadeFeeder.ini', 'intel_nr_opti_feeder.addon64', 'intel_nr_opti_feeder.addon32',
        'ReShadeToolboxFeeder.addon64', 'ReShadeToolboxFeeder.addon64.bak',
        'intel_nr_overlay.addon64', 'intel_nr_overlay.addon32', 'intel_nr_overlay.ini',
        'fakenvapi.dll', 'fakenvapi.ini', 'fakenvapi.log',
        'dlssg_to_fsr3_amd_is_better.dll', 'dlssg_to_fsr3.log',
        'nrvk_bridge.dll', 'port_network_bridge_backend.dll', 'nr_hdr_proxy.hlsl',
        'AmdSpoofing.log', 'amd_bridge.log', 'intel-nr-install.json'
    )
    foreach ($mf in $explicitModFiles) {
        if (Test-Path -LiteralPath (Join-Path $game $mf) -PathType Leaf) {
            & $moveToQuarantine $mf
        }
    }
    # Protect fsr-original.dll: if paired with an XMX wrapper in a game with native upscalers,
    # restore fsr-original.dll back to amd_fidelityfx_upscaler_dx12.dll instead of stranding the wrapper.
    $legacyFsrOrig = Join-Path $game 'fsr-original.dll'
    $legacyFsrMain = Join-Path $game 'amd_fidelityfx_upscaler_dx12.dll'
    if (Test-Path -LiteralPath $legacyFsrOrig -PathType Leaf) {
        if ($hasNativeUpscaler -and (Test-Path -LiteralPath $legacyFsrMain -PathType Leaf)) {
            & $moveToQuarantine 'amd_fidelityfx_upscaler_dx12.dll'
            Copy-Item -LiteralPath $legacyFsrOrig -Destination $legacyFsrMain -Force
            & $moveToQuarantine 'fsr-original.dll'
            Say 'Restored fsr-original.dll back to amd_fidelityfx_upscaler_dx12.dll during legacy cleanup.'
        } elseif (-not $hasNativeUpscaler) {
            & $moveToQuarantine 'fsr-original.dll'
        }
    }

    if ($hasIndicators) {
        foreach ($px in @('dxgi.dll', 'winmm.dll', 'version.dll', 'd3d12.dll', 'winhttp.dll', 'dbghelp.dll')) {
            $pxPath = Join-Path $game $px
            if (-not (Test-Path -LiteralPath $pxPath -PathType Leaf)) { continue }
            $item = Get-Item -LiteralPath $pxPath
            $verStr = ''
            try {
                $vi = $item.VersionInfo
                $verStr = "$($vi.ProductName) $($vi.FileDescription) $($vi.OriginalFilename)"
            } catch { }
            if ($item.Length -ge 1000000 -or ($px -ieq $legacyJsonProxy) -or ($verStr -match '(?i)ReShade|OptiScaler|DXVK|nvngx|Ultimate ASI')) {
                & $moveToQuarantine $px
            }
        }

        if (-not $hasNativeUpscaler) {
            foreach ($comp in @(
                'nvngx_dlss.dll', 'libxess.dll', 'libxess_dx11.dll', 'libxess_fg.dll', 'igxess.dll',
                'XeFX.dll', 'XeFX_Loader.dll', 'libxell.dll',
                'amd_fidelityfx_dx12.dll', 'amd_fidelityfx_vk.dll', 'amd_fidelityfx_loader_dx12.dll',
                'amd_fidelityfx_upscaler_dx12.dll', 'amd_fidelityfx_framegeneration_dx12.dll', 'amd_fidelityfx_denoiser_dx12.dll'
            )) {
                if (Test-Path -LiteralPath (Join-Path $game $comp) -PathType Leaf) {
                    & $moveToQuarantine $comp
                }
            }
        }
    }

    foreach ($modDir in @('D3D12_Optiscaler', 'nr-intel', 'reshade-shaders', 'intel-nr-backups', 'reshade-layer')) {
        if (Test-Path -LiteralPath (Join-Path $game $modDir) -PathType Container) {
            & $moveToQuarantine $modDir
        }
    }
    $legacySpoofAsi = Join-Path $game 'plugins\AmdSpoofing.asi'
    if (Test-Path -LiteralPath $legacySpoofAsi -PathType Leaf) {
        try {
            $asiHash = (Get-FileHash -LiteralPath $legacySpoofAsi -Algorithm SHA256).Hash
            if ($asiHash -ieq '3EDBA77B3E7A9BC650765D492EF72B9515B6CD540F9092B962E934BC7FFF7A92') {
                & $moveToQuarantine 'plugins\AmdSpoofing.asi'
            }
        } catch {}
    }
    $legacyLayerJson = Target-Path 'reshade-layer\ReShade.json'
    foreach ($vkReg in @(
        'HKEY_LOCAL_MACHINE\SOFTWARE\Khronos\Vulkan\ImplicitLayers',
        'HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Khronos\Vulkan\ImplicitLayers',
        'HKEY_CURRENT_USER\Software\Khronos\Vulkan\ImplicitLayers'
    )) {
        try { Remove-RegValueBySpec $vkReg $legacyLayerJson } catch { }
    }
    if (Test-Path -LiteralPath (Join-Path $game 'Licenses\OptiScaler_LICENSE.txt') -PathType Leaf) {
        & $moveToQuarantine 'Licenses'
    }

    if ($script:legacyMovedCount -gt 0) {
        Say "清理完成：共将 $script:legacyMovedCount 项外部/旧版 Mod 残留移入安全备份：$quarantine"
    } else {
        Say '未发现需要清理的外部/旧版 Mod 残留。'
    }
}

. (Join-Path $here 'Install-Routes.ps1')
