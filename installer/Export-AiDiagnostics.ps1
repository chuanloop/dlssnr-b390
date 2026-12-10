# Generates a compact, privacy-safe, AI-ready troubleshooting report (Markdown)
# designed for everyday AI assistants (Doubao, DeepSeek, Kimi, ChatGPT, etc.)
# so users can drag-and-drop a single .md file for accurate diagnosis.

function Get-DiagFileInfo([string]$Path) {
    if (-not $Path -or -not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    $item = Get-Item -LiteralPath $Path -ErrorAction SilentlyContinue
    if (-not $item) { return $null }
    $ver = ''; $prod = ''; $desc = ''
    try {
        $vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
        $v = [version]::new($vi.FileMajorPart, $vi.FileMinorPart, $vi.FileBuildPart, $vi.FilePrivatePart)
        if ($v -gt ([version]::new(0, 0, 0, 0))) { $ver = $v.ToString() }
        if ($vi.ProductName) { $prod = $vi.ProductName.Trim() }
        if ($vi.FileDescription) { $desc = $vi.FileDescription.Trim() }
    } catch {}
    return [pscustomobject]@{
        Name = $item.Name
        Bytes = $item.Length
        Version = $ver
        Product = $prod
        Description = $desc
    }
}

function Extract-IniKeySummary([string]$IniPath) {
    $out = New-Object System.Collections.Generic.List[string]
    if (-not (Test-Path -LiteralPath $IniPath -PathType Leaf)) { return @() }
    $keepSections = @('Upscalers', 'FrameGen', 'DlssNr', 'Spoofing', 'Plugins', 'Log', 'XeFG', 'Menu')
    $cur = ''
    foreach ($raw in (Get-Content -LiteralPath $IniPath -Encoding UTF8 -ErrorAction SilentlyContinue)) {
        $line = $raw.Trim()
        if (-not $line -or $line.StartsWith(';') -or $line.StartsWith('#')) { continue }
        if ($line -match '^\[([^\]]+)\]$') {
            $cur = $Matches[1].Trim()
            if ($cur -in $keepSections) { $out.Add("[$cur]") }
            continue
        }
        if ($cur -in $keepSections -and $line -match '^([^=]+)=(.*)$') {
            $k = $Matches[1].Trim(); $v = $Matches[2].Trim()
            # Keep non-auto values and critical auto keys so summary stays tiny
            if ($v -ne 'auto' -or $k -in @('Dxgi', 'StreamlineSpoofing', 'Dx12Upscaler', 'Enabled', 'FGInput', 'FGOutput', 'RunBeforeSR', 'NrBackend', 'ShortcutKey', 'OverlayMenu')) {
                $out.Add("$k=$v")
            }
        }
    }
    return @($out.ToArray())
}

function Extract-LogHighlights([string]$LogPath, [int]$MaxLines = 35) {
    if (-not (Test-Path -LiteralPath $LogPath -PathType Leaf)) { return @() }
    $lines = @(Get-Content -LiteralPath $LogPath -Encoding UTF8 -ErrorAction SilentlyContinue)
    if ($lines.Count -eq 0) { return @() }
    $pat = '(?i)error|fail|crash|exception|denied|missing|invalid|timeout|bypass|stall|reject|spoof|dxgi|streamline|xefg|xell|dlssg|dlssnr|amdbridge|nrvk|zemodule|zeloader|ze_loader|createswapchain|activate|quirk|intel_nr|optiscaler|TemporalUpscaler|PDPerfPlugin|Backend is not loaded|reframework'
    $picked = New-Object System.Collections.Generic.List[string]
    $seen = New-Object 'System.Collections.Generic.HashSet[string]'
    foreach ($l in $lines) {
        if ($l -match $pat) {
            $t = $l.Trim()
            if ($t.Length -gt 220) { $t = $t.Substring(0, 217) + '...' }
            if ($seen.Add($t)) { $picked.Add($t) }
            if ($picked.Count -ge $MaxLines) { break }
        }
    }
    $tail = @($lines | Select-Object -Last 12)
    foreach ($l in $tail) {
        $t = $l.Trim()
        if ($t -and $seen.Add($t)) {
            if ($t.Length -gt 220) { $t = $t.Substring(0, 217) + '...' }
            $picked.Add('[TAIL] ' + $t)
        }
    }
    return @($picked.ToArray())
}

function Get-RecentAppCrashes([string]$ExeBase) {
    $out = New-Object System.Collections.Generic.List[object]
    if (-not $ExeBase) { return @() }
    $targetExe = "$ExeBase.exe"
    try {
        $since = (Get-Date).AddHours(-24)
        $events = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000; StartTime = $since } -MaxEvents 30 -ErrorAction SilentlyContinue)
        foreach ($ev in $events) {
            $props = $ev.Properties
            if (-not $props -or $props.Count -lt 8) { continue }
            $appName = [string]$props[0].Value
            if ($appName -ine $targetExe) { continue }
            $out.Add([pscustomobject]@{
                Time = $ev.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss')
                App = $appName
                Module = [string]$props[3].Value
                ModuleVer = [string]$props[4].Value
                Exception = [string]$props[6].Value
                Offset = [string]$props[7].Value
            })
            if ($out.Count -ge 5) { break }
        }
    } catch {}
    return @($out.ToArray())
}

function Find-EngineCrashHints([string]$GameDir, [string]$ExeBase) {
    $hints = New-Object System.Collections.Generic.List[string]
    try {
        if ($env:LOCALAPPDATA) {
            $redQ = Join-Path $env:LOCALAPPDATA 'REDEngine\ReportQueue'
            if ($ExeBase -ieq 'Cyberpunk2077' -and (Test-Path -LiteralPath $redQ -PathType Container)) {
                $latest = Get-ChildItem -LiteralPath $redQ -Directory -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
                if ($latest) { $hints.Add("REDEngine ReportQueue 最新崩溃包: $($latest.Name) ($($latest.LastWriteTime.ToString('yyyy-MM-dd HH:mm')))") }
            }
            $dmpDir = Join-Path $env:LOCALAPPDATA 'CrashDumps'
            if ($ExeBase -and (Test-Path -LiteralPath $dmpDir -PathType Container)) {
                $dmps = @(Get-ChildItem -LiteralPath $dmpDir -Filter "$ExeBase*.dmp" -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 2)
                foreach ($d in $dmps) { $hints.Add("Windows CrashDump: $($d.Name) ($($d.LastWriteTime.ToString('yyyy-MM-dd HH:mm')))") }
            }
        }
        foreach ($cand in @((Join-Path $GameDir 'Saved\Crashes'), (Join-Path (Split-Path -Parent $GameDir) 'Saved\Crashes'))) {
            if ($cand -and (Test-Path -LiteralPath $cand -PathType Container)) {
                $latestUe = Get-ChildItem -LiteralPath $cand -Directory -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
                if ($latestUe) { $hints.Add("Unreal Saved\\Crashes 最新记录: $($latestUe.Name) ($($latestUe.LastWriteTime.ToString('yyyy-MM-dd HH:mm')))") }
            }
        }
    } catch {}
    return @($hints.ToArray())
}

function Build-AiDiagnosticReport([string]$GameDir, [string]$ExeBase, [string]$Bits, [string]$ManifestName) {
    $sb = New-Object System.Text.StringBuilder
    $findings = New-Object System.Collections.Generic.List[string]
    $addFinding = {
        param([string]$Level, [string]$Msg)
        $findings.Add("- **[$Level]** $Msg")
    }

    # 1. Hardware & OS prerequisites
    $gpus = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object {
        [pscustomobject]@{
            Name = [string]$_.Name
            PNP = [string]$_.PNPDeviceID
            Driver = [string]$_.DriverVersion
            Err = $_.ConfigManagerErrorCode
        }
    })
    $hasB390Gpu = [bool]($gpus | Where-Object { $_.Err -eq 0 -and $_.PNP -match '^PCI\\VEN_8086&DEV_B0[0-9A-F]{2}(?:&|$)' })
    $hasBmgGpu = [bool]($gpus | Where-Object { $_.Err -eq 0 -and $_.PNP -match '^PCI\\VEN_8086&DEV_E2[0-9A-F]{2}(?:&|$)' })
    $hasArcAGpu = [bool]($gpus | Where-Object { $_.Err -eq 0 -and $_.PNP -match '^PCI\\VEN_8086&DEV_56[0-9A-F]{2}(?:&|$)' })

    $zePath = Join-Path $env:WINDIR 'System32\ze_loader.dll'
    $hasZeLoader = Test-Path -LiteralPath $zePath -PathType Leaf
    if ($hasZeLoader) {
        & $addFinding 'OK' 'System32\ze_loader.dll 已就绪（Intel Level Zero 运行时存在）。'
    } else {
        & $addFinding 'FATAL' '缺少 System32\ze_loader.dll！请更新安装最新 Intel Arc 显卡驱动并重启电脑，否则 Intel NR 无法初始化。'
    }

    $vcReg = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64' -ErrorAction SilentlyContinue
    $vcVerStr = if ($vcReg -and $vcReg.Version) { [string]$vcReg.Version.TrimStart('v') } else { '' }
    $vcOk = $false
    if ($vcReg -and $vcReg.Installed -eq 1 -and $vcVerStr) {
        try { $vcOk = ([version]$vcVerStr -ge [version]'14.44.35207') } catch {}
    }
    if ($vcOk) {
        & $addFinding 'OK' "Microsoft VC++ x64 运行库已满足要求（v$vcVerStr）。"
    } else {
        & $addFinding 'FATAL' "Microsoft VC++ x64 运行库缺失或过旧（当前: $(if($vcVerStr){$vcVerStr}else{'未安装'})，需要 >= 14.44.35207）。请安装微软官方最新 vc_redist.x64.exe 后重启。"
    }

    if ($hasArcAGpu -and -not $hasBmgGpu -and -not $hasB390Gpu) {
        & $addFinding 'FATAL' '检测到 Intel Arc A 系列 (DG2 / 0x56xx) 显卡。当前主线 Level Zero ESIMD 后端仅支持 Arc B 系列 (BMG 0xE2xx) 与 Arc B390 (PTL 0xB0xx)，Arc A 硬件无 2D Block Load 且 DPAS 为 SIMD8，不能直接运行当前 zebin。'
    }

    # 2. Locate active runtime root (direct game dir vs Intel-NR-Suite subdir)
    $suiteSub = Join-Path $GameDir 'Intel-NR-Suite'
    $runtimeRoot = if (Test-Path -LiteralPath (Join-Path $GameDir 'nr-intel') -PathType Container) {
        $GameDir
    } elseif (Test-Path -LiteralPath (Join-Path $suiteSub 'nr-intel') -PathType Container) {
        $suiteSub
    } else {
        $GameDir
    }

    $installJsonPath = Join-Path $GameDir 'intel-nr-install.json'
    $installState = $null
    if (Test-Path -LiteralPath $installJsonPath -PathType Leaf) {
        try { $installState = Get-Content -Raw -LiteralPath $installJsonPath -Encoding UTF8 | ConvertFrom-Json } catch {}
    }

    # 3. Inspect NR backend & weights
    $fullDir = Join-Path $runtimeRoot 'nr-intel\full'
    $smallDir = Join-Path $runtimeRoot 'nr-intel\small'
    $fullHasPtl = Test-Path -LiteralPath (Join-Path $fullDir 'ptl.zebin') -PathType Leaf
    $fullHasSpv = Test-Path -LiteralPath (Join-Path $fullDir 'kernels.spv') -PathType Leaf
    $fullHasBmg = Test-Path -LiteralPath (Join-Path $fullDir 'bmg.zebin') -PathType Leaf
    $fullColdCount = if (Test-Path -LiteralPath (Join-Path $fullDir 'assets\cold') -PathType Container) { @(Get-ChildItem -LiteralPath (Join-Path $fullDir 'assets\cold') -Filter '*.bin' -File).Count } else { 0 }
    $smallColdCount = if (Test-Path -LiteralPath (Join-Path $smallDir 'assets\cold') -PathType Container) { @(Get-ChildItem -LiteralPath (Join-Path $smallDir 'assets\cold') -Filter '*.bin' -File).Count } else { 0 }

    if ($hasB390Gpu -and -not $fullHasPtl) {
        & $addFinding 'FATAL' '本机是 Arc B390 / Panther Lake (0xB0xx) 核显，但游戏目录里安装的是 BMG 后端（缺少 nr-intel\full\ptl.zebin）！请使用最新版安装器并确认后端选择 auto 或 b390 后重新安装。'
    } elseif ($hasB390Gpu -and $fullHasPtl -and -not $fullHasSpv) {
        & $addFinding 'WARN' 'B390 目录有 ptl.zebin 但缺少 kernels.spv 回退镜像；如果显卡驱动版本低于 32.0.101.9175 或步进不同，可能触发 zeModuleCreate(NATIVE) 失败。请升级最新套件或更新 Intel 显卡驱动。'
    } elseif ($hasB390Gpu -and $fullHasPtl -and $fullHasSpv) {
        & $addFinding 'OK' 'B390 后端完整（ptl.zebin + kernels.spv 回退镜像均就绪）。'
    } elseif ($hasBmgGpu -and $fullHasBmg) {
        & $addFinding 'OK' 'Arc B (BMG) 后端就绪（bmg.zebin 存在）。'
    }

    if ($fullColdCount -eq 150) {
        & $addFinding 'OK' "Full 模型冷权重完整（150/150）；Small 冷权重 $smallColdCount/70。"
    } elseif ($fullColdCount -eq 0 -and $smallColdCount -eq 0) {
        & $addFinding 'FATAL' '未检测到任何 NR 冷权重文件（Full 0/150，Small 0/70）！用户可能跳过了权重导入，请用安装器导入 nvngx_dlssnr.dll（310.9.16.0 同时解出 Full+Small，310.8.0.0 解出 Full）。'
    } else {
        & $addFinding 'WARN' "NR 冷权重数量异常（Full $fullColdCount/150，Small $smallColdCount/70），请重新解包并重装。"
    }

    # 4. Proxy DLL & OptiScaler variant check
    $proxyNames = @('dxgi.dll', 'winmm.dll', 'd3d12.dll', 'version.dll', 'winhttp.dll', 'dbghelp.dll', 'wininet.dll')
    $foundProxies = @()
    foreach ($pn in $proxyNames) {
        $info = Get-DiagFileInfo (Join-Path $runtimeRoot $pn)
        if ($info) { $foundProxies += $info }
    }
    $optiProxies = @($foundProxies | Where-Object { ($_.Product + ' ' + $_.Description) -match '(?i)OptiScaler' })
    if ($optiProxies.Count -eq 0) {
        & $addFinding 'WARN' '运行目录中未识别出带 OptiScaler 版本信息的代理 DLL（若为 Route 2 ReShade 或 Route 3 Capture 可忽略；若为 Route 1 原生 DX12，则 OptiScaler 未正确部署或被安全软件拦截）。'
    } elseif ($optiProxies.Count -gt 1) {
        & $addFinding 'FATAL' ("检测到多个 OptiScaler 代理 DLL 并存（" + (($optiProxies | ForEach-Object { $_.Name }) -join ', ') + "），极易冲突崩溃，请先卸载清理再重装。")
    }
    if ($installState -and $installState.PSObject.Properties['optiscaler_variant'] -and $installState.optiscaler_variant -eq 'official') {
        & $addFinding 'WARN' '当前导入的是官方原版 OptiScaler（official），官方版不包含 Intel NR (DLSS 5) 扩展！要启用 Intel NR 请切换为项目定制版 OptiScaler.dll（custom）。'
    }

    # 5. Key SDK DLL version checks (especially libxess.dll downgrade & fsr-original.dll pairing!)
    $sdkDlls = @('nrvk_bridge.dll', 'libxess.dll', 'libxess_fg.dll', 'libxell.dll', 'igxess.dll', 'nvngx_dlssg.dll', 'nvngx_dlss.dll', 'amd_fidelityfx_upscaler_dx12.dll', 'fsr-original.dll')
    $sdkInfos = @()
    foreach ($dn in $sdkDlls) {
        $info = Get-DiagFileInfo (Join-Path $runtimeRoot $dn)
        if ($info) { $sdkInfos += $info }
    }
    $pdPerfInfo = $null
    foreach ($relative in 'reframework\plugins\PDPerfPlugin.dll','PDPerfPlugin.dll','IntelNR_PDPerf.dll') {
        $info = Get-DiagFileInfo (Join-Path $GameDir $relative)
        if ($info) {
            $info.Name = $relative
            if (-not $pdPerfInfo) { $pdPerfInfo = $info }
            $sdkInfos += $info
        }
    }
    $isReEngine = ($installState.route -in 're-engine', 're-engine-presenter', 're-engine-reshade' -or $null -ne $pdPerfInfo)
    if ($isReEngine) {
        $reFrameworkInfo = Get-DiagFileInfo (Join-Path $GameDir 'dinput8.dll')
        if ($reFrameworkInfo) { $sdkInfos += $reFrameworkInfo }
    }
    $fsrMainInfo = $sdkInfos | Where-Object { $_.Name -ieq 'amd_fidelityfx_upscaler_dx12.dll' } | Select-Object -First 1
    $fsrOrigInfo = $sdkInfos | Where-Object { $_.Name -ieq 'fsr-original.dll' } | Select-Object -First 1
    if ($fsrMainInfo -and (-not $fsrOrigInfo) -and $fsrMainInfo.Version -eq '4.0.2.1') {
        & $addFinding 'WARN' '检测到 FSR4 Intel-XMX (amd_fidelityfx_upscaler_dx12.dll v4.0.2.1)，但同目录缺少 fsr-original.dll！FSR4 路径依赖 fsr-original.dll 才能正常工作，请一起导入或保留游戏原版 FSR DLL。'
    }
    $xessInfo = $sdkInfos | Where-Object { $_.Name -ieq 'libxess.dll' } | Select-Object -First 1
    $xefgInfo = $sdkInfos | Where-Object { $_.Name -ieq 'libxess_fg.dll' } | Select-Object -First 1
    $xellInfo = $sdkInfos | Where-Object { $_.Name -ieq 'libxell.dll' } | Select-Object -First 1
    if (($xefgInfo -and -not $xellInfo) -or ($xellInfo -and -not $xefgInfo)) {
        & $addFinding 'FATAL' '检测到 libxess_fg.dll 与 libxell.dll 缺失配对！Intel XeFG 帧生成要求两者必须成对存在且来自同一 SDK 版本，否则会在首帧 Present 崩溃或停用低延迟。'
    }
    if ($xessInfo -and $xessInfo.Version) {
        try {
            if ([version]$xessInfo.Version -lt [version]'1.2.0.0') {
                $missSplit = @('XeFX.dll', 'XeFX_Loader.dll', 'igxess.dll') | Where-Object { -not (Test-Path -LiteralPath (Join-Path $runtimeRoot $_) -PathType Leaf) }
                if ($missSplit.Count -gt 0) {
                    & $addFinding 'FATAL' "检测到残缺的旧版四件套 libxess.dll（v$($xessInfo.Version)），缺少配套文件：$($missSplit -join ', ')，启动游戏会直接弹出「找不到 XeFX.dll」！请导入新版单文件 XeSS 2.0+ 依赖包后重装（会自动自愈升级），或在 Steam/Epic 验证游戏文件。"
                }
            }
            if ([version]$xessInfo.Version -lt [version]'1.3.0.0' -and $ExeBase -ieq 'Cyberpunk2077') {
                & $addFinding 'FATAL' "Cyberpunk 2077 目录中的 libxess.dll 版本过旧（v$($xessInfo.Version)，$($xessInfo.Bytes) 字节），会触发注入即崩！请通过 Steam/Epic 验证游戏文件恢复游戏自带的新版 libxess.dll（2.0.1.41+），或用新版依赖包的单文件 v2.0.2.68 自动替换。"
            } elseif ([version]$xessInfo.Version -lt [version]'1.3.0.0') {
                & $addFinding 'WARN' "libxess.dll 版本较旧（v$($xessInfo.Version)），OptiScaler 里的 XeSS 超分将缺失 Native AA 和新档位；建议改用新版单文件 XeSS 2.0+ libxess.dll。"
            }
        } catch {}
    }

    # 5b. Enhanced ASI & recent Windows EventID 1000 crashes
    $asiPath = Join-Path $runtimeRoot 'plugins\AmdSpoofing.asi'
    $hasAsiPlugin = Test-Path -LiteralPath $asiPath -PathType Leaf
    if ($ExeBase -in @('yysls', 'wwm') -and -not $hasAsiPlugin) {
        & $addFinding 'WARN' "燕云十六声 ($ExeBase) 推荐启用 ASI 增强伪装（plugins\AmdSpoofing.asi），当前目录未检测到该插件；可在管理器依赖中心导入后点击【应用】热切换为 enhanced-asi。"
    }
    $recentCrashes = @(Get-RecentAppCrashes $ExeBase)
    $crashHints = @(Find-EngineCrashHints $GameDir $ExeBase)
    if ($recentCrashes.Count -gt 0) {
        $c0 = $recentCrashes[0]
        & $addFinding 'FATAL' "过去 24 小时 Windows 事件日志捕获到 $($recentCrashes.Count) 次崩溃！最近一次（$($c0.Time)）：故障模块 ``$($c0.Module)``（v$($c0.ModuleVer)），异常码 ``$($c0.Exception)``，偏移 ``$($c0.Offset)``。"
    }

    # 6. OptiScaler.ini inspection
    $iniPath = Join-Path $runtimeRoot 'OptiScaler.ini'
    $iniSummary = Extract-IniKeySummary $iniPath
    if ($isReEngine) {
        if ($reFrameworkInfo) { & $addFinding 'OK' 'RE 专用桥已检测到 dinput8.dll，请确认是对应游戏的 pd-upscaler DX12 构建。' }
        else { & $addFinding 'FATAL' 'RE 专用桥缺少 dinput8.dll。请导入对应游戏的 REFramework pd-upscaler DX12 构建。' }
        if (-not $pdPerfInfo) {
            & $addFinding 'FATAL' 'RE 专用桥缺少 PDPerfPlugin.dll。推荐导入 v1.1.2。'
        } elseif ($pdPerfInfo.Version -and [version]$pdPerfInfo.Version -ge [version]'1.2.0.0') {
            & $addFinding 'WARN' "RE 专用桥使用 PDPerfPlugin.dll v$($pdPerfInfo.Version)，建议换回 v1.1.2，避免 Backend is not loaded。"
        } else { & $addFinding 'OK' "RE 专用桥已检测到 $($pdPerfInfo.Name)。" }
        $reLog = Join-Path $GameDir 're2_framework_log.txt'
        if (Test-Path -LiteralPath $reLog -PathType Leaf) {
            $reLogText = Get-Content -LiteralPath $reLog -Raw -Encoding UTF8
            if ($reLogText -match 'NVSDK_NGX_D3D12_Init\s*=\s*0xbad00001' -and
                $reLogText -match '(?im)^.*\[error\] Module: .*PDPerfPlugin\.dll\s*$') {
                & $addFinding 'FATAL' 'PureDark 的 NVIDIA NGX 探测失败后在 PDPerfPlugin.dll 内崩溃。在 Intel Arc 上请重装 RE 专用路线并使用 XeSS。若还有独立安装的 nvngx_dlss.dll，请先备份并临时移开，再验证 XeSS。'
            }
        }
        $iniKeys = @{}
        $section = ''
        foreach ($line in $iniSummary) {
            if ($line -match '^\[([^\]]+)\]$') { $section = $Matches[1] }
            elseif ($line -match '^([^=]+)=(.*)$') { $iniKeys["$section/$($Matches[1])"] = ($Matches[2] -replace '\s+[;#].*$', '').Trim() }
        }
        if ($iniKeys['Spoofing/Dxgi'] -eq 'true') { & $addFinding 'FATAL' 'RE 专用桥发现 [Spoofing] Dxgi=true，需设为 Dxgi=false。' }
        if ($iniKeys['FrameGen/FGInput'] -eq 'upscaler' -or $iniKeys['FrameGen/FGOutput'] -eq 'xefg') {
            & $addFinding 'WARN' 'RE 专用桥仍在原游戏交换链启用帧生成链路。即使 Enabled=false，启动时仍可能加载相关钩子。若 REFramework 无法打开或游戏崩溃，请重装 RE 路线，使 FGInput 和 FGOutput 都使用 nofg。'
        }
        if ($iniKeys['Menu/ShortcutKey'] -ne '0x24') { & $addFinding 'WARN' 'RE 专用桥请将 [Menu] ShortcutKey=0x24（Home），给 REFramework 保留 Insert。' }
        foreach ($value in 'Menu/OverlayMenu','FrameGen/OverlayMenu') {
            if ($iniKeys[$value] -eq 'false') {
                & $addFinding 'WARN' 'OverlayMenu=false 会关闭 OptiScaler 帧生成 XeFG。'
                break
            }
        }
    } elseif ($iniSummary.Count -gt 0) {
        $dxgiLine = $iniSummary | Where-Object { $_ -match '^Dxgi=' } | Select-Object -First 1
        $slLine = $iniSummary | Where-Object { $_ -match '^StreamlineSpoofing=' } | Select-Object -First 1
        $nrLine = $iniSummary | Where-Object { $_ -match '^Enabled=' }
        if ($ExeBase -ieq 'Cyberpunk2077' -and $dxgiLine -eq 'Dxgi=true') {
            & $addFinding 'FATAL' 'Cyberpunk 2077 的 OptiScaler.ini 中 [Spoofing] Dxgi=true！与 StreamlineSpoofing=true / XeFG 同时开启会触发启动 7 秒 DEP 崩溃，请立刻改为 Dxgi=false（保留 StreamlineSpoofing=true）。'
        } elseif ($dxgiLine -eq 'Dxgi=true') {
            & $addFinding 'WARN' 'OptiScaler.ini 中 [Spoofing] Dxgi=true 会强制覆盖 OptiScaler 内置的 40+ 款游戏防崩规则，建议改为 Dxgi=auto（若仍启动崩溃则改为 Dxgi=false）。'
        }
    }

    # 7. status.json inspection
    $statusPath = Join-Path $runtimeRoot 'nr-intel\status.json'
    $statusObj = $null
    if (Test-Path -LiteralPath $statusPath -PathType Leaf) {
        try { $statusObj = Get-Content -Raw -LiteralPath $statusPath -Encoding UTF8 | ConvertFrom-Json } catch {}
    }
    if ($statusObj) {
        if ($statusObj.init_state -eq 3) {
            & $addFinding 'FATAL' "nr-intel/status.json 报告运行故障（init_state=3, last_status=$($statusObj.last_status), gpu_timeout=$($statusObj.gpu_timeout)）。请查看下方 OptiScaler.log 与 nr_stall.log 摘录。"
        } elseif ($statusObj.init_state -eq 2 -and $statusObj.processed_count -gt 0) {
            & $addFinding 'OK' "Intel NR 引擎已成功出帧（profile=$($statusObj.profile), processed=$($statusObj.processed_count), bypass=$($statusObj.bypass), chain=$($statusObj.gpu_ms.chain) ms）。"
        }
    } else {
        & $addFinding 'WARN' '未找到 nr-intel\status.json（说明游戏尚未运行到 NR 初始化阶段，或 OptiScaler 尚未加载 nrvk_bridge.dll）。'
    }

    # Assemble Markdown document
    $null = $sb.AppendLine('# Intel-NR AI 智能排障诊断单（可直接发送给豆包 / DeepSeek / ChatGPT）')
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('> **给 AI 助手的阅读说明**：本文件由 Intel-NR Suite 自动脱敏采集生成（不含存档与截图）。请**优先阅读第 1 节「自动体检结论」**与**第 6 节「排障决策树与红线」**，直接结合第 2–5 节的真实字段给出精确修复步骤，**不要猜测不存在的参数，也不要让用户手改整份 OptiScaler.ini**。')
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine("- 生成时间: $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')")
    $null = $sb.AppendLine("- 目标程序: ``$ExeBase`` (${Bits}-bit)")
    if ($installState) {
        $null = $sb.AppendLine("- 安装状态: route=``$($installState.route)``, nr_backend=``$($installState.nr_backend)``, proxy=``$($installState.proxy)`` ($($installState.proxy_source)), optiscaler=``$($installState.optiscaler_variant)``")
    }
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('## 1. 自动体检结论（先看这里的 FATAL / WARN）')
    $null = $sb.AppendLine('')
    foreach ($f in $findings) { $null = $sb.AppendLine($f) }

    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('## 2. 本机显卡与系统环境')
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('| 显卡名称 | PCI / PNP ID | 驱动版本 | 状态码 |')
    $null = $sb.AppendLine('| --- | --- | --- | --- |')
    foreach ($g in $gpus) {
        $null = $sb.AppendLine("| $($g.Name) | ``$($g.PNP)`` | ``$($g.Driver)`` | $($g.Err) |")
    }
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine("- ``System32\ze_loader.dll``: $hasZeLoader")
    $null = $sb.AppendLine("- ``VC++ x64 Runtime``: $(if($vcVerStr){"v$vcVerStr"}else{'Missing'}) (需要 >= 14.44.35207)")
    $null = $sb.AppendLine("- ``plugins\AmdSpoofing.asi``: $hasAsiPlugin")
    $null = $sb.AppendLine("- NR 后端镜像: Full(bmg=$fullHasBmg, ptl=$fullHasPtl, spv=$fullHasSpv, cold=$fullColdCount/150) | Small(cold=$smallColdCount/70)")

    if ($recentCrashes.Count -gt 0 -or $crashHints.Count -gt 0) {
        $null = $sb.AppendLine('')
        $null = $sb.AppendLine('### 近 24 小时系统崩溃事件 (EventID 1000) 与引擎崩溃目录')
        if ($recentCrashes.Count -gt 0) {
            $null = $sb.AppendLine('| 时间 | 故障模块 | 模块版本 | 异常码 | 偏移 |')
            $null = $sb.AppendLine('| --- | --- | --- | --- | --- |')
            foreach ($rc in $recentCrashes) {
                $null = $sb.AppendLine("| $($rc.Time) | ``$($rc.Module)`` | ``$($rc.ModuleVer)`` | ``$($rc.Exception)`` | ``$($rc.Offset)`` |")
            }
        }
        foreach ($ch in $crashHints) { $null = $sb.AppendLine("- $ch") }
    }

    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('## 3. 代理 DLL 与关键 SDK 文件版本')
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('| 文件名 | 字节数 | PE 版本 | 产品/描述 |')
    $null = $sb.AppendLine('| --- | ---: | --- | --- |')
    foreach ($item in (@($foundProxies) + @($sdkInfos))) {
        $null = $sb.AppendLine("| ``$($item.Name)`` | $($item.Bytes) | ``$($item.Version)`` | $($item.Product) $($item.Description) |")
    }

    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('## 4. OptiScaler.ini 核心键摘录与 NR 状态')
    $null = $sb.AppendLine('')
    if ($iniSummary.Count -gt 0) {
        $null = $sb.AppendLine('```ini')
        foreach ($l in $iniSummary) { $null = $sb.AppendLine($l) }
        $null = $sb.AppendLine('```')
    } else {
        $null = $sb.AppendLine('*(未找到 OptiScaler.ini)*')
    }
    if ($statusObj) {
        $null = $sb.AppendLine('')
        $null = $sb.AppendLine('**nr-intel/status.json**:')
        $null = $sb.AppendLine('```json')
        $null = $sb.AppendLine((Get-Content -Raw -LiteralPath $statusPath -Encoding UTF8).Trim())
        $null = $sb.AppendLine('```')
    }

    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('## 5. 日志关键行摘录')
    $null = $sb.AppendLine('')
    foreach ($logRel in @('OptiScaler.log', 'nr-intel\nr_stall.log', 'ReShade.log', 'OptiHost.log', 're2_framework_log.txt')) {
        $lp = Join-Path $runtimeRoot $logRel
        if (-not (Test-Path -LiteralPath $lp -PathType Leaf)) { $lp = Join-Path $GameDir $logRel }
        $hl = Extract-LogHighlights $lp 30
        if ($hl.Count -gt 0) {
            $null = $sb.AppendLine("### $logRel")
            $null = $sb.AppendLine('```text')
            foreach ($h in $hl) { $null = $sb.AppendLine($h) }
            $null = $sb.AppendLine('```')
        }
    }

    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('## 6. 给 AI 助手的排障决策树与红线规则')
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('| 故障现象 / 线索 | 常见根因 | 正确处理方式 |')
    $null = $sb.AppendLine('| --- | --- | --- |')
    if ($isReEngine) {
        $null = $sb.AppendLine('| RE Engine 出现 Backend is not loaded | 构建或桥接插件版本不匹配 | 核对对应游戏的 REFramework pd-upscaler DX12 构建，优先用 PDPerfPlugin.dll v1.1.2 |')
        $null = $sb.AppendLine('| 两个菜单都响应 Insert 或 ImGui 菜单冲突 | 两个叠加层共用快捷键或代理冲突 | REFramework 用 Insert，OptiScaler 用 Home。仍有冲突可换 version.dll 或 winmm.dll 代理。仅在放弃 XeFG 时才设 OverlayMenu=false |')
    }
    $null = $sb.AppendLine('| 启动 5–10 秒崩溃（尤其是赛博朋克 2077 / 燕云） | ``[Spoofing] Dxgi=true`` 与 ``StreamlineSpoofing=true`` 冲突触发 DEP 崩溃 | 将 ``OptiScaler.ini`` 中 ``Dxgi`` 改为 ``false``（或 ``auto``），保留 ``StreamlineSpoofing=true`` |')
    $null = $sb.AppendLine('| 注入瞬间即崩 + 日志停在 ``SetInitParameters`` | ``libxess.dll`` 被降级为旧版（如 1.1.0.21 覆盖了游戏自带 2.0.1.41） | 验证游戏文件恢复游戏自带新版 ``libxess.dll``，不要用旧版覆盖 |')
    $null = $sb.AppendLine('| Arc B390 / Panther Lake (`0xB0xx`) 报找不到设备或 ``zeModuleCreate`` 失败 | 误装成 BMG 后端，或驱动过旧且缺 ``kernels.spv`` 回退 | 确认 ``nr-intel/full`` 下有 ``ptl.zebin`` + ``kernels.spv``，安装器选 ``b390`` 后端，更新 Intel 驱动至 ``32.0.101.9175+`` |')
    $null = $sb.AppendLine('| 游戏内按 ``Insert`` 有菜单但没有 Intel NR / DLSS 5 | 导入了官方原版 ``OptiScaler.dll``（非项目定制 NR 版）或冷权重为 0 | 改导入项目定制 NR 版 ``OptiScaler.dll``，并用 ``intel_nr_extract.exe`` 从 ``nvngx_dlssnr.dll`` 解包冷权重 |')
    $null = $sb.AppendLine('| 反作弊/二游（如鸣潮、无限暖暖等）注入失败或闪退 | 反作弊拦截默认 ``dxgi.dll`` 代理，或禁止任何 DLL 注入 | 单机/非强反作弊可试在管理器切换代理 DLL（``winmm.dll`` / ``version.dll`` / ``d3d12.dll``）；强内核反作弊网游请改用零注入 ``capture`` 路线 |')
    $null = $sb.AppendLine('| 画面正常但帧生成掉帧或偶尔卡顿（``nr_stall.log`` 有记录） | 跨 API 同步节奏与当前游戏队列不匹配 | 无需重装，设置系统/启动环境变量 ``NR_V08_PACING=event-shared`` 或 ``late``（默认 ``event-slots``） |')
    $null = $sb.AppendLine('| 赛博朋克等游戏开 DLSS5 后自带 XeFG 失效 | 游戏原生 XeSS 超分与 DLSS5 互斥 | 游戏内**超分和帧生成均选 DLSS**，由 OptiScaler 用 ``FGInput=dlssg`` + ``FGOutput=xefg`` 转接成 XeFG |')
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('**单变量二分排查顺序（请引导用户每次只改 1 项并重启游戏验证）**：')
    $null = $sb.AppendLine('1. **先修第 1 节 `[FATAL]`**：优先处理缺失 `ze_loader.dll` / VC++、错装 BMG/B390 后端、旧版 `libxess.dll`、或 EventID 1000 明确指出的故障 DLL。')
    $null = $sb.AppendLine('2. **热切换显卡伪装档位（免重装）**：在管理器右侧栏切换伪装档位并点【应用】：`sl-only`（2077/防DEP） → `enhanced-asi`（燕云/通用推荐） → `full`（老游戏） → `off`（完全不伪装）。')
    $null = $sb.AppendLine('3. **换入口代理 DLL**：在管理器切换 `dxgi.dll` → `winmm.dll` / `version.dll` / `winhttp.dll` / `d3d12.dll` 后点【安装/更新】。')
    $null = $sb.AppendLine('4. **核对反作弊与节奏**：带内核反作弊的联机游戏直接卸载注入并改用零注入 `capture` 路线；画面正常但掉帧/卡顿则尝试环境变量 `NR_V08_PACING=event-shared` 或 `late`。')
    $null = $sb.AppendLine('')
    $null = $sb.AppendLine('**AI 助手严禁犯的错误（红线）**：')
    $null = $sb.AppendLine('1. 不要让用户把整份几百行的 ``OptiScaler.ini`` 删空或盲目手抄旧教程（尤其是旧版 ``Dxgi=true``）。')
    $null = $sb.AppendLine('2. 不要让用户覆盖或降级游戏自带的高版本 ``libxess.dll`` / ``libxess_fg.dll``。')
    $null = $sb.AppendLine('3. 遇到带内核反作弊（ACE / EAC / BattlEye / Vanguard / SGuard 等）的在线游戏，严禁建议用户绕过反作弊，应提示卸载注入并改用零注入 ``capture`` 路线。')

    return $sb.ToString()
}
