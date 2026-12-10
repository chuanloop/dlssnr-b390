# Route additions to the Universal installer; F/D/B/L helpers live in its entry point.
if ($Route -eq 'logs') {
    $work = Join-Path $env:TEMP ('intel-nr-logs-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $work | Out-Null
    try {
        foreach ($root in @($game, (Join-Path $game 'Intel-NR-Suite'))) {
            if (-not (Test-Path -LiteralPath $root -PathType Container)) { continue }
            foreach ($name in @($ManifestName, 'intel-nr-install.json', 'OptiScaler.log', 'OptiScaler.1.log', 'OptiScaler.ini', 'ReShade.log', 'ReShade.ini', 'ReShadePreset.ini', 'intel_nr_overlay.log', 'intel_nr_overlay.ini', 'OptiHost.log',
                                're2_framework_log.txt', 're2_fw_config.txt', 're3_fw_config.txt', 're4_fw_config.txt',
                                're7_fw_config.txt', 're8_fw_config.txt', 'dmc5_fw_config.txt')) {
                $path = Join-Path $root $name
                if (Test-Path -LiteralPath $path -PathType Leaf) { Copy-Item -LiteralPath $path -Destination (Join-Path $work ((Split-Path -Leaf $root) + '-' + $name)) }
            }
            foreach ($nrRel in @('nr-intel\status.json', 'nr-intel\nr_stall.log')) {
                $path = Join-Path $root $nrRel
                if (Test-Path -LiteralPath $path -PathType Leaf) { Copy-Item -LiteralPath $path -Destination (Join-Path $work ((Split-Path -Leaf $root) + '-' + ($nrRel.Replace('\', '_')))) }
            }
        }
        @("target: $game", "route: $Route", "bits: $bits") + @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object { "GPU: $($_.Name), pnp: $($_.PNPDeviceID), driver: $($_.DriverVersion)" }) |
            Set-Content -LiteralPath (Join-Path $work 'system.txt') -Encoding UTF8
        if (-not $LogOutput) { $LogOutput = Join-Path $game ('intel-nr-logs-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.zip') }
        $aiReportPath = [IO.Path]::ChangeExtension($LogOutput, '.md')
        $aiHelper = Join-Path $here 'Export-AiDiagnostics.ps1'
        if (Test-Path -LiteralPath $aiHelper -PathType Leaf) {
            . $aiHelper
            $aiMd = Build-AiDiagnosticReport -GameDir $game -ExeBase $exeBase -Bits ([string]$bits) -ManifestName $ManifestName
            [IO.File]::WriteAllText((Join-Path $work 'AI-DIAGNOSTIC-SUMMARY.md'), $aiMd, [Text.UTF8Encoding]::new($false))
            [IO.File]::WriteAllText($aiReportPath, $aiMd, [Text.UTF8Encoding]::new($false))
            Say "AI Diagnostic Report (drag into Doubao/DeepSeek): $aiReportPath"
        }
        Compress-Archive -Path (Join-Path $work '*') -DestinationPath $LogOutput -Force
        Say "Diagnostic ZIP: $LogOutput"
    } finally { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
    Finish 0
}
if (($exeBase -and (Get-Process -Name $exeBase -ErrorAction SilentlyContinue)) -or (Get-Process -Name 'OptiHost', 'OptiHostLauncher', 'intel_nr_presenter' -ErrorAction SilentlyContinue)) {
    Fail 'Exit the target application, OptiHost, and intel_nr_presenter normally before installing/removing.'
}
if ($Route -eq 'remove') { Remove-Installed; Finish 0 }
if ($Route -eq 'clean-legacy') { Remove-LegacyMods; Finish 0 }

function Remove-IniSectionKey([string]$IniText, [string]$Section, [string]$Key) {
    $secEsc = [regex]::Escape($Section)
    $keyEsc = [regex]::Escape($Key)
    $secRx = "(?ims)(^\[$secEsc\][^\r\n]*\r?\n)(.*?)(?=^\[|\z)"
    $m = [regex]::Match($IniText, $secRx)
    if (-not $m.Success) { return $IniText }
    $body = [regex]::Replace($m.Groups[2].Value, "(?im)^\s*$keyEsc\s*=[^\r\n]*\r?\n?", '')
    return $IniText.Substring(0, $m.Index) + $m.Groups[1].Value + $body + $IniText.Substring($m.Index + $m.Length)
}

function Apply-SpoofingSettingsToIni([string]$IniText, [string]$Mode, $GameRule) {
    $ruleDxgi = if ($GameRule -and $GameRule.PSObject.Properties['dxgi_spoofing'] -and $GameRule.dxgi_spoofing) { [string]$GameRule.dxgi_spoofing } else { $null }
    $hasSpoofing = ($IniText -match '(?im)^\[Spoofing\]')
    if (-not $hasSpoofing) {
        $nativeSpoofPath = Join-Path $here 'config\OptiScaler-Native-Spoofing.ini'
        if (Test-Path -LiteralPath $nativeSpoofPath -PathType Leaf) {
            $IniText = $IniText.TrimEnd() + "`r`n" + (Get-Content -Raw -LiteralPath $nativeSpoofPath)
        }
    }
    switch ($Mode) {
        'enhanced-asi' {
            $dxgiVal = if ($ruleDxgi) { $ruleDxgi } else { 'auto' }
            $vendorVal = if ($GameRule -and $GameRule.PSObject.Properties['asi_target_vendor'] -and $GameRule.asi_target_vendor) { [string]$GameRule.asi_target_vendor } else { '0x8086' }
            $regVal = if ($GameRule -and $GameRule.PSObject.Properties['asi_registry'] -and $GameRule.asi_registry) { 'true' } else { 'false' }
            $u32Val = if ($GameRule -and $GameRule.PSObject.Properties['asi_user32'] -and $GameRule.asi_user32) { 'true' } else { 'false' }
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Dxgi' $dxgiVal
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'StreamlineSpoofing' 'true'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'TargetVendorId' $vendorVal
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Registry' $regVal
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'User32' $u32Val
            $IniText = Set-IniSectionKey $IniText 'Plugins' 'LoadAsiPlugins' 'true'
        }
        'sl-only' {
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Dxgi' 'false'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'StreamlineSpoofing' 'true'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Registry' 'false'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'User32' 'false'
            $IniText = Remove-IniSectionKey $IniText 'Spoofing' 'TargetVendorId'
            $IniText = Set-IniSectionKey $IniText 'Plugins' 'LoadAsiPlugins' 'false'
        }
        'full' {
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Dxgi' 'true'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'StreamlineSpoofing' 'true'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Registry' 'false'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'User32' 'false'
            $IniText = Remove-IniSectionKey $IniText 'Spoofing' 'TargetVendorId'
            $IniText = Set-IniSectionKey $IniText 'Plugins' 'LoadAsiPlugins' 'false'
        }
        'off' {
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Dxgi' 'false'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'StreamlineSpoofing' 'false'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Registry' 'false'
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'User32' 'false'
            $IniText = Remove-IniSectionKey $IniText 'Spoofing' 'TargetVendorId'
            $IniText = Set-IniSectionKey $IniText 'Plugins' 'LoadAsiPlugins' 'false'
        }
        default {
            # 'auto' without ASI: safe native spoofing (Dxgi=auto or per-game override) + StreamlineSpoofing=true, ASI disabled
            $dxgiVal = if ($ruleDxgi) { $ruleDxgi } else { 'auto' }
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'Dxgi' $dxgiVal
            $IniText = Set-IniSectionKey $IniText 'Spoofing' 'StreamlineSpoofing' 'true'
            $IniText = Remove-IniSectionKey $IniText 'Spoofing' 'Registry'
            $IniText = Remove-IniSectionKey $IniText 'Spoofing' 'User32'
            $IniText = Remove-IniSectionKey $IniText 'Spoofing' 'TargetVendorId'
            $IniText = Set-IniSectionKey $IniText 'Plugins' 'LoadAsiPlugins' 'false'
        }
    }
    return $IniText
}

if ($Route -eq 'apply-spoofing') {
    . (Join-Path $here 'Game-Scanner.ps1')
    $compatRules = Load-CompatRules $here
    $gameRule = Get-GameRuleByExe $compatRules $exeBase
    $iniPath = Join-Path $game 'OptiScaler.ini'
    if (-not (Test-Path -LiteralPath $iniPath -PathType Leaf)) {
        $suiteIni = Join-Path $game 'Intel-NR-Suite\OptiScaler.ini'
        if (Test-Path -LiteralPath $suiteIni -PathType Leaf) { $iniPath = $suiteIni }
        else { Fail "未找到 OptiScaler.ini，请先安装游戏路线后再切换伪装档位。" }
    }
    $targetRoot = Split-Path -Parent $iniPath
    $statePath = Join-Path $game 'intel-nr-install.json'
    $stObj = $null
    if (Test-Path -LiteralPath $statePath -PathType Leaf) {
        try { $stObj = Get-Content -Raw -LiteralPath $statePath -Encoding UTF8 | ConvertFrom-Json } catch {}
    }
    $isReInstalled = ($stObj.route -eq 're-engine')
    $cachedAsi = Join-Path $here 'deps\amd-spoofing-asi\x64\AmdSpoofing.asi'
    $hasCachedAsi = Test-Path -LiteralPath $cachedAsi -PathType Leaf
    $ruleDisableAsiHot = ($gameRule -and $gameRule.PSObject.Properties['disable_asi'] -and $gameRule.disable_asi)
    $ruleRequireAsiHot = ($gameRule -and $gameRule.PSObject.Properties['asi_required'] -and $gameRule.asi_required)
    $effMode = if ($SpoofingMode -ne 'auto') { $SpoofingMode }
    elseif ($isReInstalled) { 'off' }
    elseif ($hasCachedAsi -and $ruleRequireAsiHot -and (-not $ruleDisableAsiHot)) { 'enhanced-asi' }
    else { 'auto' }
    $rawIni = [IO.File]::ReadAllText($iniPath)
    $newIni = Apply-SpoofingSettingsToIni $rawIni $effMode $gameRule
    if ($isReInstalled) { $newIni = Set-IniSectionKey $newIni 'Spoofing' 'Dxgi' 'false' }
    [IO.File]::WriteAllText($iniPath, $newIni, [Text.UTF8Encoding]::new($false))

    $asiRel = 'plugins\AmdSpoofing.asi'
    $asiDest = Join-Path $targetRoot $asiRel
    $asiActive = $false
    $hasManifest = Test-Path -LiteralPath $manifest -PathType Leaf
    $managedAsi = $isReInstalled -and $hasManifest -and ((Get-Content -LiteralPath $manifest -Encoding UTF8) -contains "F $asiRel")
    if ($effMode -eq 'enhanced-asi') {
        $plugPath = Join-Path $targetRoot 'plugins'
        $curIni = [IO.File]::ReadAllText($iniPath)
        $curIni = Set-IniSectionKey $curIni 'Plugins' 'Path' $plugPath
        [IO.File]::WriteAllText($iniPath, $curIni, [Text.UTF8Encoding]::new($false))
        if ($hasCachedAsi -and $isReInstalled -and $hasManifest) {
            if (-not $managedAsi -or -not (Test-Path -LiteralPath $asiDest -PathType Leaf)) {
                Put-File $cachedAsi $asiRel
            }
            $asiActive = $true
            Say 'Deployed or retained managed plugins\AmdSpoofing.asi for enhanced-asi spoofing.'
        } elseif ($hasCachedAsi -and -not $isReInstalled) {
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $asiDest) | Out-Null
            Copy-Item -LiteralPath $cachedAsi -Destination $asiDest -Force
            Unblock-File -LiteralPath $asiDest -ErrorAction SilentlyContinue
            $asiActive = $true
            Say "Deployed plugins\AmdSpoofing.asi for enhanced-asi spoofing."
        } elseif (-not $hasCachedAsi) {
            Say 'WARNING: enhanced-asi selected, but AmdSpoofing.asi is not cached in deps\amd-spoofing-asi\x64. Import it in Dependency Center.'
        }
    } elseif ((-not $isReInstalled -or $managedAsi) -and (Test-Path -LiteralPath $asiDest -PathType Leaf)) {
        Remove-Item -LiteralPath $asiDest -Force -ErrorAction SilentlyContinue
        Say "Removed plugins\AmdSpoofing.asi for spoofing mode $effMode."
    }

    if ($stObj) {
        try {
            if ($stObj.PSObject.Properties['spoofing_mode']) { $stObj.spoofing_mode = $effMode }
            else { $stObj | Add-Member -NotePropertyName 'spoofing_mode' -NotePropertyValue $effMode }
            if ($stObj.PSObject.Properties['amd_spoofing_asi']) { $stObj.amd_spoofing_asi = $asiActive }
            else { $stObj | Add-Member -NotePropertyName 'amd_spoofing_asi' -NotePropertyValue $asiActive }
            [IO.File]::WriteAllText($statePath, ($stObj | ConvertTo-Json -Depth 5), [Text.UTF8Encoding]::new($false))
        } catch {}
    }
    Say "Applied GPU spoofing mode [$effMode] to $iniPath (ASI=$asiActive)."
    Finish 0
}

# Prerequisite advisories (non-blocking so offline CI/packaging tests pass on any host)
if (-not (Test-Path -LiteralPath (Join-Path $env:WINDIR 'System32\ze_loader.dll') -PathType Leaf)) {
    Say 'WARNING: System32\ze_loader.dll not found. Install the latest Intel Arc graphics driver and reboot before running Intel NR.'
}
$vcKey = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64' -ErrorAction SilentlyContinue
$vcOk = $false
if ($vcKey -and $vcKey.Installed -eq 1 -and $vcKey.Version) {
    try { $vcOk = ([version]$vcKey.Version.TrimStart('v') -ge [version]'14.44.35207') } catch {}
}
if (-not $vcOk) {
    Say 'INFO: Microsoft Visual C++ x64 Runtime >= 14.44.35207 not detected. nrvk_bridge.dll uses static CRT (/MT), though some third-party upscaler DLLs (OptiScaler/FSR/XeSS) may still require an updated vc_redist.x64.exe.'
}

. (Join-Path $here 'Game-Scanner.ps1')
. (Get-DependencyImportScript $here)
$resolvedNrBackend = Resolve-NrBackendProfile $here $NrBackend
Say "NR backend profile: $resolvedNrBackend (requested: $NrBackend)"
$proxyRec = $null
$resolvedProxyName = 'dxgi.dll'
$isReShadeRe = ($Route -eq 're-engine-reshade')
$isRePresenter = ($Route -eq 're-engine-presenter' -or $isReShadeRe)
$isDirectOptiRoute = ($Route -in 'optiscaler', 're-engine')
if ($isDirectOptiRoute) {
    $compatRules = Load-CompatRules $here
    $officialCompat = Load-OfficialCompatCache $here
    $reqProxy = if ($ProxyDll) { $ProxyDll } else { 'auto' }
    $proxyRec = Resolve-OptiProxyRecommendation $exe $reqProxy $compatRules $officialCompat $exeBase
    $resolvedProxyName = $proxyRec.Proxy
    Say "OptiScaler proxy DLL: $resolvedProxyName (source: $($proxyRec.Source), requested: $reqProxy) - $($proxyRec.Reason)"
    if ($proxyRec.Conflicts -and ($proxyRec.Conflicts -contains $resolvedProxyName)) {
        Say "Notice: existing non-OptiScaler $resolvedProxyName will be backed up before deployment."
    }
}
if ($isRePresenter) {
    $resolvedProxyName = 'dinput8.dll'
    $compatRules = Load-CompatRules $here
}
$isVulkanRoute = ($Route -in 'vulkan', 'vulkan-legacy', 'dx9', 'dx9-legacy')
$isDx9Route = ($Route -in 'dx9', 'dx9-legacy')
$isShaderFeedRoute = ($isVulkanRoute -or $Route -in 'reshade', 'reshade-legacy')
$isNativeRoute = ($isRePresenter -or $Route -in 'reshade', 'vulkan', 'dx9')
$optiId = 'optiscaler-' + $OptiScalerVariant
$opti = if (-not $isNativeRoute) { Resolve-Dependency $optiId } else { $null }
$xess = Resolve-Dependency 'xess'
$xefg = Resolve-Dependency 'xefg'
$fsr = Resolve-Dependency 'fsr4-xmx'
$preGameRule = if ($isDirectOptiRoute) { Get-GameRuleByExe $compatRules $exeBase } else { $null }
$ruleDisableAsi = ($preGameRule -and $preGameRule.PSObject.Properties['disable_asi'] -and $preGameRule.disable_asi)
$ruleRequireAsi = ($preGameRule -and $preGameRule.PSObject.Properties['asi_required'] -and $preGameRule.asi_required)
$spoofAsi = $null
if ($isDirectOptiRoute -and (-not $ruleDisableAsi) -and ($SpoofingMode -eq 'enhanced-asi' -or ($Route -eq 'optiscaler' -and $SpoofingMode -eq 'auto' -and $ruleRequireAsi)) -and
    ($Skip -notcontains 'amd-spoofing-asi')) {
    $asiEntry = Get-Dependency 'amd-spoofing-asi'
    $asiCache = Join-Path $here 'deps\amd-spoofing-asi\x64'
    if ($imports.ContainsKey('amd-spoofing-asi') -or (Test-DependencyCache $asiEntry $asiCache 64)) {
        $spoofAsi = Resolve-Dependency 'amd-spoofing-asi'
    }
}
$effectiveSpoofing = if ($Route -eq 'optiscaler') {
    if ($SpoofingMode -eq 'auto') {
        if ($spoofAsi) { 'enhanced-asi' } else { 'auto' }
    } else {
        $SpoofingMode
    }
} elseif ($Route -eq 're-engine') {
    if ($SpoofingMode -eq 'auto') { 'off' } else { $SpoofingMode }
} else { 'none' }
$fakeNvapi = $null
if ($isDirectOptiRoute -and $effectiveSpoofing -ne 'off' -and ($Skip -notcontains 'fakenvapi')) {
    $nvEntry = Get-Dependency 'fakenvapi'
    $nvCache = Join-Path $here 'deps\fakenvapi\x64'
    if ($imports.ContainsKey('fakenvapi') -or (Test-DependencyCache $nvEntry $nvCache 64)) {
        $fakeNvapi = Resolve-Dependency 'fakenvapi'
    }
}
$reProfile = ''
$reFramework = $reUpscalerBase = $null
if ($Route -eq 're-engine' -or $isRePresenter) {
    $reProfile = Resolve-ReEngineProfile $exeBase $compatRules
    $reFwDepId = "reframework-$reProfile"
    $reFramework = Resolve-Dependency $reFwDepId
    if (-not $isRePresenter) { $reUpscalerBase = Resolve-Dependency 're-upscaler-base' }
}
$deployedAsi = $false
$models = if ($isNativeRoute) {
    & { $OptiScalerVariant = 'custom'; Resolve-Models }
} else { Resolve-Models }
if ($isRePresenter -and -not $reFramework) {
    throw "RE native Presenter requires the corresponding pd-upscaler build ($reFwDepId)."
}
$rs = $commonShaders = $feedShader = $motion = $rest = $toggler = $vk = $dxvk = $obs = $null
if ($isReShadeRe) {
    $rs = Resolve-Dependency 'reshade' 64
    if (-not $rs) { throw 'REFramework + ReShade requires the x64 Full Add-on ReShade runtime.' }
} elseif ($isShaderFeedRoute) {
    $rs = Resolve-Dependency 'reshade' $bits
    $commonShaders = Resolve-Dependency 'reshade-shaders' $bits
    $feedShader = Resolve-Dependency 'feed-shader' $bits
    if ($OpticalFlow -eq 'reshade' -or $imports.ContainsKey('vort-motion') -or
        (Test-DependencyCache (Get-Dependency 'vort-motion') (Join-Path $here 'deps\vort-motion') $bits)) {
        $motion = Resolve-Dependency 'vort-motion' $bits
    }
    $isPlayer = ($exeBase -in 'mpc-hc', 'mpc-hc64', 'mpc-hc-x64', 'PotPlayerMini', 'PotPlayerMini64', 'mpv')
    if ($EnableUiMask -and $Route -in 'reshade', 'reshade-legacy' -and $bits -eq 64 -and -not $isPlayer) {
        $rest = Resolve-Dependency 'rest' $bits
        if (-not $rest) { $toggler = Resolve-Dependency 'shader-toggler' $bits }
    }
    if ($isVulkanRoute) { $vk = Resolve-Dependency 'vulkan-loader' $bits }
    if ($isDx9Route) { $dxvk = Resolve-Dependency 'dxvk' $bits }
} elseif ($Route -eq 'capture-legacy' -and $Capture -eq 'obs') {
    $obs = Resolve-Dependency 'portable-obs'
    if (-not $obs) { Say 'Dedicated OBS import unavailable; WGC capture remains available.'; $Capture = 'wgc' }
}

function Put-Generated([string]$text, [string]$relative) {
    Save-Existing $relative
    $dst = Target-Path $relative
    Ensure-TargetParent $dst
    Record "F $relative"
    [IO.File]::WriteAllText($dst, $text, [Text.UTF8Encoding]::new($false))
}

function Get-PeFileVersion([string]$Path) {
    if (-not $Path -or -not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    try {
        $vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
        $ver = [version]::new($vi.FileMajorPart, $vi.FileMinorPart, $vi.FileBuildPart, $vi.FilePrivatePart)
        if ($ver -gt ([version]::new(0, 0, 0, 0))) { return $ver }
    } catch {}
    return $null
}

function Test-ShouldSkipOlderBundle([string]$root, [string]$relative, [string]$anchorDll) {
    if (-not $root -or -not $anchorDll) { return $false }
    $srcAnchor = Join-Path $root $anchorDll
    $dstAnchor = Target-Path (Join-Path $relative $anchorDll)
    if (-not (Test-Path -LiteralPath $srcAnchor -PathType Leaf) -or -not (Test-Path -LiteralPath $dstAnchor -PathType Leaf)) { return $false }
    $srcVer = Get-PeFileVersion $srcAnchor
    $dstVer = Get-PeFileVersion $dstAnchor
    if ($srcVer -and $dstVer -and $dstVer -ge $srcVer) {
        Say "Preserving existing $anchorDll ($dstVer >= cached $srcVer); skipping older cached bundle."
        return $true
    }
    return $false
}

function Put-CachedFiles([string]$root, [string]$relative, [string]$anchorDll = '', [switch]$AllowReplaceSameOrNewer) {
    if (-not $root) { return }
    if (-not $AllowReplaceSameOrNewer -and $anchorDll -and (Test-ShouldSkipOlderBundle $root $relative $anchorDll)) { return }
    foreach ($f in Get-ChildItem -LiteralPath $root -Recurse -File) {
        if ($f.Name -eq 'IMPORT.json') { continue }
        $rel = $f.FullName.Substring($root.Length + 1)
        $destRel = Join-Path $relative $rel
        $dstPath = Target-Path $destRel
        if (-not $AllowReplaceSameOrNewer -and $f.Extension -ieq '.dll' -and (Test-Path -LiteralPath $dstPath -PathType Leaf)) {
            $srcVer = Get-PeFileVersion $f.FullName
            $dstVer = Get-PeFileVersion $dstPath
            if ($srcVer -and $dstVer -and $dstVer -ge $srcVer) {
                Say "Preserving existing $($f.Name) ($dstVer >= cached $srcVer) to avoid downgrade."
                continue
            }
        }
        Put-File $f.FullName $destRel
    }
}

function Put-ProcessingRuntime([string]$relative, [string]$proxyName = 'dxgi.dll') {
    if ($opti) { Put-File (Join-Path $opti 'OptiScaler.dll') (Join-Path $relative $proxyName) }
    if ($resolvedNrBackend -eq 'b390') {
        Put-File (Join-Path $here 'nr-intel\b390\full\nrvk_bridge.dll') (Join-Path $relative 'nrvk_bridge.dll')
        Put-File (Join-Path $here 'runtime\nr_hdr_proxy.hlsl') (Join-Path $relative 'nr_hdr_proxy.hlsl')
        foreach ($profile in 'full', 'small') {
            $dest = Join-Path $relative "nr-intel\$profile"
            if ($models -and $models[$profile]) {
                Put-Tree (Join-Path $models.root $profile) $dest -Include 'manifest', 'assets'
            } else {
                Save-Existing $dest
            }
            Put-File (Join-Path $here "nr-intel\b390\$profile\ptl.zebin") (Join-Path $dest 'ptl.zebin')
            $spvSrc = Join-Path $here "nr-intel\b390\$profile\kernels.spv"
            if (Test-Path -LiteralPath $spvSrc -PathType Leaf) {
                Put-File $spvSrc (Join-Path $dest 'kernels.spv')
            }
            Put-File (Join-Path $here "nr-intel\b390\$profile\nrvk_bridge.dll") (Join-Path $dest 'nrvk_bridge.dll')
            $deltaSrc = Join-Path $here "nr-intel\b390\$profile\refit.delta"
            if (Test-Path -LiteralPath $deltaSrc -PathType Leaf) { Put-File $deltaSrc (Join-Path $dest 'refit.delta') }
        }
    } else {
        foreach ($name in @('nrvk_bridge.dll', 'nr_hdr_proxy.hlsl')) {
            Put-File (Join-Path $here "runtime\$name") (Join-Path $relative $name)
        }
        if ($models) {
            Put-Tree (Join-Path $models.root 'full') (Join-Path $relative 'nr-intel\full')
            if ($models.small) { Put-Tree (Join-Path $models.root 'small') (Join-Path $relative 'nr-intel\small') }
        }
    }
    # Route 1 protection + broken legacy XeSS auto-heal:
    # Never overwrite a healthy game-bundled libxess.dll (>= 1.2.x or when cache is legacy).
    # Auto-heal ONLY when target has a legacy (< 1.3.0.0) split libxess.dll (e.g. leftover 1.3.0.21
    # missing XeFX.dll/XeFX_Loader.dll/igxess.dll) and cache provides a standalone XeSS 1.2+/2.0+ DLL.
    $targetXessPath = Target-Path (Join-Path $relative 'libxess.dll')
    $targetHasXess = Test-Path -LiteralPath $targetXessPath -PathType Leaf
    if ($xess) {
        if ($isDirectOptiRoute -and $targetHasXess) {
            $cachedXessPath = Join-Path $xess 'libxess.dll'
            $cachedXessVer = Get-PeFileVersion $cachedXessPath
            $cachedIsStandalone = ($null -ne $cachedXessVer -and $cachedXessVer -ge ([version]'1.3.0.0') -and -not (Test-Path -LiteralPath (Join-Path $xess 'igxess.dll') -PathType Leaf))
            $targetXessVer = Get-PeFileVersion $targetXessPath
            $targetMissingSplit = (-not (Test-Path -LiteralPath (Target-Path (Join-Path $relative 'XeFX.dll')) -PathType Leaf)) -or
                                  (-not (Test-Path -LiteralPath (Target-Path (Join-Path $relative 'XeFX_Loader.dll')) -PathType Leaf)) -or
                                  (-not (Test-Path -LiteralPath (Target-Path (Join-Path $relative 'igxess.dll')) -PathType Leaf))
            if ($cachedIsStandalone -and $targetXessVer -and $targetXessVer -lt ([version]'1.3.0.0') -and $targetMissingSplit) {
                Say "Auto-healing broken legacy split libxess.dll (v$targetXessVer, missing XeFX/igxess) -> standalone v$cachedXessVer."
                Put-CachedFiles $xess $relative '' -AllowReplaceSameOrNewer
            } else {
                Say 'Preserving existing libxess.dll in target directory; skipping cached XeSS bundle.'
            }
        } else {
            Put-CachedFiles $xess $relative 'libxess.dll'
        }
    }
    # Atomic XeFG + XeLL pair: keep game pair intact if both exist and are same/newer; otherwise deploy both together.
    if ($xefg) {
        $tFg = Target-Path (Join-Path $relative 'libxess_fg.dll')
        $tLl = Target-Path (Join-Path $relative 'libxell.dll')
        $cFg = Join-Path $xefg 'libxess_fg.dll'
        $skipXeFgPair = $false
        if ($isDirectOptiRoute -and (Test-Path -LiteralPath $tFg -PathType Leaf) -and (Test-Path -LiteralPath $tLl -PathType Leaf)) {
            $tFgVer = Get-PeFileVersion $tFg
            $cFgVer = Get-PeFileVersion $cFg
            if ((-not $cFgVer) -or ($tFgVer -and $tFgVer -ge $cFgVer)) {
                Say 'Preserving existing paired libxess_fg.dll + libxell.dll in target directory.'
                $skipXeFgPair = $true
            }
        }
        if (-not $skipXeFgPair) {
            Put-CachedFiles $xefg $relative '' -AllowReplaceSameOrNewer
        }
    }
    if ($fsr) {
        # FSR4 Intel-XMX amd_fidelityfx_upscaler_dx12.dll chains to fsr-original.dll.
        # If the cached FSR4 bundle has no fsr-original.dll, preserve the game's existing
        # stock amd_fidelityfx_upscaler_dx12.dll as fsr-original.dll before replacing it.
        $cachedFsrOrig = Join-Path $fsr 'fsr-original.dll'
        $cachedFsrMain = Join-Path $fsr 'amd_fidelityfx_upscaler_dx12.dll'
        $targetFsrOrig = Target-Path (Join-Path $relative 'fsr-original.dll')
        $targetFsrMain = Target-Path (Join-Path $relative 'amd_fidelityfx_upscaler_dx12.dll')
        if (-not (Test-Path -LiteralPath $cachedFsrOrig -PathType Leaf) -and
            -not (Test-Path -LiteralPath $targetFsrOrig -PathType Leaf) -and
            (Test-Path -LiteralPath $targetFsrMain -PathType Leaf) -and
            (Test-Path -LiteralPath $cachedFsrMain -PathType Leaf)) {
            if ((Get-FileHash -LiteralPath $targetFsrMain -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $cachedFsrMain -Algorithm SHA256).Hash) {
                Put-File $targetFsrMain (Join-Path $relative 'fsr-original.dll')
                Say 'Preserved existing game amd_fidelityfx_upscaler_dx12.dll as fsr-original.dll for FSR4 XMX.'
            }
        }
        foreach ($f in Get-ChildItem -LiteralPath $fsr -Recurse -File) {
            if ($f.Name -eq 'IMPORT.json') { continue }
            $rel = $f.FullName.Substring($fsr.Length + 1)
            $destRel = Join-Path $relative $rel
            $dstPath = Target-Path $destRel
            # On Route 1 (game dir), never downgrade or replace an existing equal/newer game nvngx_dlss.dll.
            if ($Route -eq 're-engine' -and $f.Name -ieq 'nvngx_dlss.dll') {
                Say 'RE Engine: omitting the FSR bundle NVIDIA DLSS DLL to avoid the PureDark NGX probe on the XeSS path.'
                continue
            }
            if ($isDirectOptiRoute -and $f.Name -ieq 'nvngx_dlss.dll' -and (Test-Path -LiteralPath $dstPath -PathType Leaf)) {
                $srcVer = Get-PeFileVersion $f.FullName
                $dstVer = Get-PeFileVersion $dstPath
                if ($srcVer -and $dstVer -and $dstVer -ge $srcVer) {
                    Say "Preserving existing game nvngx_dlss.dll ($dstVer >= cached $srcVer)."
                    continue
                }
            }
            Put-File $f.FullName $destRel
        }
    }
    $hasTargetXeFg = Test-Path -LiteralPath (Target-Path (Join-Path $relative 'libxess_fg.dll')) -PathType Leaf
    $targetDlssRoot = Target-Path (Join-Path $relative 'nvngx_dlss.dll')
    if ($isDirectOptiRoute -and -not $fsr -and ($Skip -notcontains 'dlss')) {
        $dlssCacheCand = $null
        $fsrEntry = Get-Dependency 'fsr4-xmx'
        if ($fsrEntry) {
            $cand = Join-Path (Join-Path $here 'deps\fsr\x64') 'nvngx_dlss.dll'
            if (Test-Path -LiteralPath $cand -PathType Leaf) { $dlssCacheCand = $cand }
        }
        if ($dlssCacheCand) {
            $needDlss = $true
            if (Test-Path -LiteralPath $targetDlssRoot -PathType Leaf) {
                $srcVer = Get-PeFileVersion $dlssCacheCand
                $dstVer = Get-PeFileVersion $targetDlssRoot
                if ($srcVer -and $dstVer -and $dstVer -ge $srcVer) { $needDlss = $false }
            }
            if ($needDlss) {
                Put-File $dlssCacheCand (Join-Path $relative 'nvngx_dlss.dll')
                Say 'Deployed nvngx_dlss.dll independently of FSR4 XMX for DLSS/Streamline input.'
            }
        }
    }

    $reuseExistingIni = ($NrPreset -eq 'keep-ini' -and -not [string]::IsNullOrWhiteSpace($script:previousOptiIni))
    if ($reuseExistingIni) {
        $ini = $script:previousOptiIni
        Say 'Preserved existing user OptiScaler.ini per preset [keep-ini]; updating spoofing/plugin state only.'
    } else {
        $ini = Get-Content -Raw -LiteralPath (Join-Path $here 'config\OptiScaler.ini')
        $ini = $ini.Replace('NR_ENABLED', ([bool]($opti -and $models)).ToString().ToLowerInvariant())
        # Keep OptiScaler default 'auto' for Route 1 so FrameGen follows in-game DLSS-G toggle cleanly without colliding with native XeFG at boot.
        $fgVal = if ($Route -eq 'optiscaler') { 'auto' }
        elseif ($Route -eq 're-engine') { 'false' }
        elseif ($opti -and ($xefg -or $hasTargetXeFg)) { 'true' }
        else { 'false' }
        $ini = $ini.Replace('FG_ENABLED', $fgVal)
        if ($isDirectOptiRoute) {
            $gameRule = Get-GameRuleByExe $compatRules $exeBase
            $fgInput = if ($Route -eq 're-engine') { 'nofg' }
            elseif ($gameRule.fg_input) { [string]$gameRule.fg_input }
            else { 'dlssg' }
            $ini = $ini.Replace('FG_INPUT', $fgInput)
        } else {
            $ini = $ini.Replace('FG_INPUT', 'upscaler')
        }
        $ini = Set-IniSectionKey $ini 'Menu' 'Language' 'zh-CN'
        switch ($NrPreset) {
            'b390-smooth' {
                # intel-nr-b390-v1.0.2 掌机均衡推荐 (Small + 100%原生 + L3 + 同帧残差增强 1.65x + 人物细节全开 + 锐度 0.20)
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelNetworkModel' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOptLevel' '3'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelModelScale' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelBilateralRecover' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelMultiPass' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolationEnabled' 'true'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolation' '1.650000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelStructure' '1.150000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelCasStrength' '0.200000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOledMode' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelLiteMode' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelFrameReuse' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelVitReuse' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelEnvGI' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelEnvTex' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelCharLight' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelCharSkin' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelSkinEnabled' 'false'
            }
            'b390-cinema' {
                # intel-nr-b390-v1.0.2 同帧双遍真多层 (Small + 50% + L3 + 真2次推理 + 0延迟 + 立体光影最强)
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelNetworkModel' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOptLevel' '3'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelModelScale' '0.500000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelBilateralRecover' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelMultiPass' '2'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelPass2Strength' '0.750000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolationEnabled' 'false'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolation' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelStructure' '1.100000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelCasStrength' '0.180000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOledMode' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelLiteMode' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelFrameReuse' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelVitReuse' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelSkinEnabled' 'false'
            }
            'b390-maxfps' {
                # intel-nr-b390-v1.0.2 极限高帧 (Small + 60% + L3 + 同帧残差增强 1.55x + 0延迟)
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelNetworkModel' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOptLevel' '3'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelModelScale' '0.600000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelBilateralRecover' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelMultiPass' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolationEnabled' 'true'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolation' '1.550000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelStructure' '1.100000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelCasStrength' '0.220000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOledMode' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelFrameReuse' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelVitReuse' '0'
            }
            'quality-l0' {
                # intel-nr-b390-v1.0.2 完整原味 (Full 71层 + 100% 原生 + L1 无损权重)
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelNetworkModel' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOptLevel' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelModelScale' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelBilateralRecover' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelMultiPass' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolationEnabled' 'false'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolation' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelStructure' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelCasStrength' '0.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOledMode' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelFrameReuse' '0'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelVitReuse' '0'
            }
            default {
                # intel-nr-b390-v1.0.2 掌机均衡推荐 (100%原生)
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelNetworkModel' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOptLevel' '3'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelModelScale' '1.000000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelBilateralRecover' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelMultiPass' '1'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolationEnabled' 'true'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelExtrapolation' '1.650000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelStructure' '1.150000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelCasStrength' '0.200000'
                $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelOledMode' '0'
            }
        }
        if ($XeMfgUnlock -eq 'true') {
            $ini = Set-IniSectionKey $ini 'XeFG' 'UnlockMFG' 'true'
            $ini = Set-IniSectionKey $ini 'XeFG' 'MaxInterpolatedFrames' '5'
            $ini = Set-IniSectionKey $ini 'XeFG' 'ExtraPacing' 'true'
        } elseif ($XeMfgUnlock -eq 'false') {
            $ini = Set-IniSectionKey $ini 'XeFG' 'UnlockMFG' 'false'
        }
        if ($NrEncoding -eq 'sdr') {
            $ini = Set-IniSectionKey $ini 'DlssNr' 'IntelSourceEncoding' '1'
        }
    }

    if ($isDirectOptiRoute) {
        $gameRule = Get-GameRuleByExe $compatRules $exeBase
        if (-not $reuseExistingIni -and $ini -notmatch '(?im)^\[Spoofing\]') {
            $nativeSpoofing = Get-Content -Raw -LiteralPath (Join-Path $here 'config/OptiScaler-Native-Spoofing.ini')
            $ini = $ini.TrimEnd() + [Environment]::NewLine + $nativeSpoofing
        }
        if ($effectiveSpoofing -eq 'auto') {
            $ruleDxgi = if ($gameRule -and $gameRule.PSObject.Properties['dxgi_spoofing'] -and $gameRule.dxgi_spoofing) { [string]$gameRule.dxgi_spoofing } else { $null }
            if ($ruleDxgi) {
                $ini = Set-IniSectionKey $ini 'Spoofing' 'Dxgi' $ruleDxgi
                Say "Applied game-specific DXGI spoofing override for ${exeBase}: Dxgi=$ruleDxgi (StreamlineSpoofing retained)."
            }
            $ini = Set-IniSectionKey $ini 'Plugins' 'LoadAsiPlugins' 'false'
        } else {
            $ini = Apply-SpoofingSettingsToIni $ini $effectiveSpoofing $gameRule
            Say "Applied GPU spoofing tier [$effectiveSpoofing] for $exeBase."
        }
        if ($gameRule -and $gameRule.PSObject.Properties['use_ntdll_hooks'] -and $null -ne $gameRule.use_ntdll_hooks) {
            $ntVal = ([string]$gameRule.use_ntdll_hooks).ToLowerInvariant()
            $ini = Set-IniSectionKey $ini 'Hooks' 'UseNtdllHooks' $ntVal
            Say "Applied game-specific Hooks.UseNtdllHooks=$ntVal for $exeBase."
        }
        if ($gameRule -and $gameRule.PSObject.Properties['preserve_swapchain'] -and $null -ne $gameRule.preserve_swapchain) {
            $psVal = ([string]$gameRule.preserve_swapchain).ToLowerInvariant()
            $ini = Set-IniSectionKey $ini 'D3D12' 'PreserveSwapChain' $psVal
            Say "Applied game-specific D3D12.PreserveSwapChain=$psVal for $exeBase."
        }
        if ($Route -eq 're-engine') {
            $ini = Set-IniSectionKey $ini 'Spoofing' 'Dxgi' 'false'
            $ini = Set-IniSectionKey $ini 'Menu' 'ShortcutKey' '0x24'
            $ini = Set-IniSectionKey $ini 'FrameGen' 'FGOutput' 'nofg'
        }
        if ($effectiveSpoofing -eq 'enhanced-asi') {
            if ($spoofAsi -and (Test-Path -LiteralPath (Join-Path $spoofAsi 'AmdSpoofing.asi') -PathType Leaf)) {
                Put-File (Join-Path $spoofAsi 'AmdSpoofing.asi') (Join-Path $relative 'plugins\AmdSpoofing.asi')
                $script:deployedAsi = $true
                $absPlugDir = [IO.Path]::GetFullPath((Join-Path $game (Join-Path $relative 'plugins')))
                $ini = Set-IniSectionKey $ini 'Plugins' 'LoadAsiPlugins' 'true'
                $ini = Set-IniSectionKey $ini 'Plugins' 'Path' $absPlugDir
                Say 'Deployed plugins\AmdSpoofing.asi (Enhanced ASI spoofing).'
            } else {
                Say 'WARNING: enhanced-asi spoofing selected, but AmdSpoofing.asi is not cached; continuing with INI settings only.'
            }
        }
        if ($fakeNvapi -and (Test-Path -LiteralPath (Join-Path $fakeNvapi 'fakenvapi.dll') -PathType Leaf)) {
            Put-File (Join-Path $fakeNvapi 'fakenvapi.dll') (Join-Path $relative 'fakenvapi.dll')
            $nvIniSrc = Join-Path $fakeNvapi 'fakenvapi.ini'
            if (Test-Path -LiteralPath $nvIniSrc -PathType Leaf) {
                Put-File $nvIniSrc (Join-Path $relative 'fakenvapi.ini')
            } else {
                Put-Generated "[fakenvapi]`r`nenable_logs=0`r`nenable_trace_logs=0`r`nforce_latencyflex=0`r`nlatencyflex_mode=0`r`nforce_reflex=0`r`n" (Join-Path $relative 'fakenvapi.ini')
            }
            Record-Logs @((Join-Path $relative 'fakenvapi.log'))
            Say 'Deployed fakenvapi.dll + fakenvapi.ini (NVAPI/Reflex spoofing).'
        }
    } elseif (-not $reuseExistingIni) {
        # Route 2/3 run 1:1 native via OptiHost; bypass SR via direct CopyResource on custom
        # OptiScaler (official builds ignore this key and fall back to lightweight built-in FSR 2.1).
        $ini = Set-IniSectionKey $ini 'Upscalers' 'Dx12Upscaler' 'fsr21'
        $ini = Set-IniSectionKey $ini 'Upscalers' 'BypassNativeSR' 'true'
    }
    if ($ini -notmatch '(?im)^\s*Language\s*=') { $ini = Set-IniSectionKey $ini 'Menu' 'Language' 'zh-CN' }

    Put-Generated $ini (Join-Path $relative 'OptiScaler.ini')
    Record-Logs @((Join-Path $relative 'OptiScaler.log'), (Join-Path $relative 'OptiScaler.1.log'))
}

function Put-ReEngineBridge {
    $pluginDir = 'reframework\plugins'
    $pluginDll = 'PDPerfPlugin.dll'
    if ($reFramework) {
        Put-File (Join-Path $reFramework 'dinput8.dll') 'dinput8.dll'
    } elseif ($existingReFw) {
        Say 'Preserving existing game-dir dinput8.dll (user-supplied REFramework).'
    }
    if ($reUpscalerBase) {
        $pdPerf = Join-Path $reUpscalerBase $pluginDll
        Put-File $pdPerf (Join-Path $pluginDir $pluginDll)
        Put-File $pdPerf $pluginDll
        $dlss = Join-Path $reUpscalerBase 'nvngx_dlss.dll'
        if ((Get-ExeBits $dlss) -eq 64) {
            if (-not (Test-ShouldSkipOlderBundle $reUpscalerBase $pluginDir 'nvngx_dlss.dll')) {
                Put-File $dlss (Join-Path $pluginDir 'nvngx_dlss.dll')
            }
            if (-not (Test-Path -LiteralPath (Target-Path 'nvngx_dlss.dll'))) {
                Put-File $dlss 'nvngx_dlss.dll'
            }
        }
    } elseif ($existingPdPerf) {
        Say 'Preserving existing PDPerfPlugin.dll (user-supplied RE Engine bridge).'
    }
    if ($xess) { Put-CachedFiles $xess $pluginDir 'libxess.dll' }
    Record-Logs @('re2_framework_log.txt')
}

function Put-NativePresenterRuntime([string]$relative) {
    $presExe = Join-Path $here 'host\intel_nr_presenter.exe'
    if (-not (Test-Path -LiteralPath $presExe -PathType Leaf)) {
        throw "Required native presenter missing: $presExe"
    }
    Put-File $presExe (Join-Path $relative 'intel_nr_presenter.exe')
    if ($resolvedNrBackend -eq 'b390') {
        Put-File (Join-Path $here 'nr-intel\b390\full\nrvk_bridge.dll') (Join-Path $relative 'nrvk_bridge.dll')
        Put-File (Join-Path $here 'runtime\nr_hdr_proxy.hlsl') (Join-Path $relative 'nr_hdr_proxy.hlsl')
        foreach ($profile in 'full', 'small') {
            $dest = Join-Path $relative "nr-intel\$profile"
            if ($models -and $models[$profile]) {
                Put-Tree (Join-Path $models.root $profile) $dest -Include 'manifest', 'assets'
            } else {
                Save-Existing $dest
            }
            Put-File (Join-Path $here "nr-intel\b390\$profile\ptl.zebin") (Join-Path $dest 'ptl.zebin')
            $spvSrc = Join-Path $here "nr-intel\b390\$profile\kernels.spv"
            if (Test-Path -LiteralPath $spvSrc -PathType Leaf) {
                Put-File $spvSrc (Join-Path $dest 'kernels.spv')
            }
            Put-File (Join-Path $here "nr-intel\b390\$profile\nrvk_bridge.dll") (Join-Path $dest 'nrvk_bridge.dll')
            $deltaSrc = Join-Path $here "nr-intel\b390\$profile\refit.delta"
            if (Test-Path -LiteralPath $deltaSrc -PathType Leaf) { Put-File $deltaSrc (Join-Path $dest 'refit.delta') }
        }
    } else {
        foreach ($name in @('nrvk_bridge.dll', 'nr_hdr_proxy.hlsl')) {
            Put-File (Join-Path $here "runtime\$name") (Join-Path $relative $name)
        }
        if ($models) {
            Put-Tree (Join-Path $models.root 'full') (Join-Path $relative 'nr-intel\full')
            if ($models.small) { Put-Tree (Join-Path $models.root 'small') (Join-Path $relative 'nr-intel\small') }
        }
    }
    if ($xess) {
        Put-CachedFiles $xess $relative '' -AllowReplaceSameOrNewer
    }
    if ($fsr) {
        foreach ($f in Get-ChildItem -LiteralPath $fsr -Recurse -File) {
            if ($f.Name -eq 'IMPORT.json') { continue }
            $rel = $f.FullName.Substring($fsr.Length + 1)
            $destRel = Join-Path $relative $rel
            $dstPath = Target-Path $destRel
            # On Route 1 (game dir), never downgrade or replace an existing equal/newer game nvngx_dlss.dll.
            if ($Route -eq 'optiscaler' -and $f.Name -ieq 'nvngx_dlss.dll' -and (Test-Path -LiteralPath $dstPath -PathType Leaf)) {
                $srcVer = Get-PeFileVersion $f.FullName
                $dstVer = Get-PeFileVersion $dstPath
                if ($srcVer -and $dstVer -and $dstVer -ge $srcVer) {
                    Say "Preserving existing game nvngx_dlss.dll ($dstVer >= cached $srcVer)."
                    continue
                }
            }
            # Preserve game's own native FFX FG/Denoiser DLLs if already present next to the exe.
            if ($Route -eq 'optiscaler' -and ($f.Name -ieq 'amd_fidelityfx_framegeneration_dx12.dll' -or $f.Name -ieq 'amd_fidelityfx_denoiser_dx12.dll') -and (Test-Path -LiteralPath $dstPath -PathType Leaf)) {
                Say "Preserving existing game $($f.Name)."
                continue
            }
            Put-File $f.FullName $destRel
        }
    }
    if ($xefg) {
        Put-CachedFiles $xefg $relative '' -AllowReplaceSameOrNewer
    }
    if ($isShaderFeedRoute) {
        $mode = if ($OpticalFlow -eq 'reshade') { '2' } else { '1' }
        $ini = Set-IniSectionKey $previousPresenterIni 'IntelNR_Overlay' 'OpticalFlowMode' $mode
        Put-Generated $ini (Join-Path $relative 'intel_nr_overlay.ini')
    }
    Record-Logs @((Join-Path $relative 'intel_nr_overlay.log'))
}

function Put-ReShade([bool]$asLayer) {
    foreach ($item in Get-ChildItem -LiteralPath $game -File | Where-Object { $_.Extension -in '.addon', '.addon64', '.addon32' }) {
        if ($item.Name -notin 'intel_nr_overlay.addon64', 'intel_nr_overlay.addon32') {
            Save-Existing $item.Name
            Say "Moved conflicting ReShade addon aside: $($item.Name)"
        }
    }
    $dll = "ReShade$bits.dll"
    if ($asLayer) {
        Put-File (Join-Path $rs $dll) $dll
        $layer = @{
            file_format_version = '1.0.0'
            layer = @{
                name = 'VK_LAYER_reshade'
                type = 'GLOBAL'
                library_path = "..\$dll"
                api_version = '1.4.304'
                implementation_version = '1'
                description = 'User-imported ReShade Full Add-on'
                functions = @{
                    vkGetInstanceProcAddr = 'vkGetInstanceProcAddr'
                    vkGetDeviceProcAddr = 'vkGetDeviceProcAddr'
                }
                disable_environment = @{ DISABLE_RESHADE = '1' }
            }
        }
        Put-Generated ($layer | ConvertTo-Json -Depth 5) 'reshade-layer\ReShade.json'
        if ($exe) { Put-Generated ("Apps=$exe`r`n") 'ReShadeApps.ini' }
        if ($Skip -notcontains 'vk-registry') {
            $layerJsonPath = Target-Path 'reshade-layer\ReShade.json'
            $hklmKey = if ($bits -eq 32 -and [Environment]::Is64BitOperatingSystem) {
                'HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Khronos\Vulkan\ImplicitLayers'
            } else {
                'HKEY_LOCAL_MACHINE\SOFTWARE\Khronos\Vulkan\ImplicitLayers'
            }
            try {
                Put-RegValue $hklmKey $layerJsonPath 0
                Say "Registered Vulkan ImplicitLayer (${bits}-bit HKLM) for $exeBase via ReShadeApps.ini."
            } catch {
                Put-RegValue 'HKEY_CURRENT_USER\Software\Khronos\Vulkan\ImplicitLayers' $layerJsonPath 0
                Say "Registered Vulkan ImplicitLayer (${bits}-bit HKCU) for $exeBase via ReShadeApps.ini."
            }
        }
    } else { Put-File (Join-Path $rs $dll) 'dxgi.dll' }
    Put-File (Join-Path $here "reshade\intel_nr_overlay.addon$bits") "intel_nr_overlay.addon$bits"
    $hasFeed = [bool]($commonShaders -and $feedShader)
    $provider = if ($motion) { 2 } else { 0 }
    $flatDepth = [int]($exeBase -in 'mpc-hc', 'mpc-hc64', 'mpc-hc-x64', 'PotPlayerMini', 'PotPlayerMini64', 'mpv')
    $preUi = [int]([bool]($rest -or $toggler))
    $reshadeIni = Get-Content -Raw -LiteralPath (Join-Path $here 'config\ReShade.ini')
    $reshadeIni = $reshadeIni.Replace('DLSS5_MV_PROVIDER=0', "DLSS5_MV_PROVIDER=$provider")
    $startVort = ($OpticalFlow -eq 'reshade' -and $motion)
    $feedSettings = if ($isReShadeRe) {
        @('', '[IntelNR_Overlay]', 'ReFrameworkFeed=1', 'FallbackFeed=0', 'SyncBackpressure=1', 'EnableFG=0')
    } else {
        @('', '[IntelNR_Overlay]', 'FallbackFeed=1', 'SyncBackpressure=1', "FlatDepth=$flatDepth", "FeedPreUi=$preUi", 'FeedMask=1', "FeedMv=$([int]($OpticalFlow -eq 'reshade'))")
    }
    if ($isNativeRoute) { $feedSettings += 'NativePresenter=1' }
    if ($flatDepth) { $feedSettings += 'DepthInverted=0' }
    $reshadeIni += ($feedSettings -join [Environment]::NewLine) + [Environment]::NewLine
    Put-Generated $reshadeIni 'ReShade.ini'

    $vortTechnique = 'vort_MotionEffects@vort_Motion.fx'
    $feedTechnique = 'DLSS5_Feed@DLSS5_Feed.fx'
    $active = @(
        if ($startVort) { $vortTechnique }
        if ($hasFeed -and (-not $flatDepth -or $startVort)) { $feedTechnique }
    ) -join ','
    $sorting = @(
        if ($motion) { $vortTechnique }
        if ($hasFeed) { $feedTechnique }
    ) -join ','
    $preset = Get-Content -Raw -LiteralPath (Join-Path $here 'config\ReShadePreset.ini')
    $preset = $preset.Replace('DLSS5_MV_PROVIDER=0', "DLSS5_MV_PROVIDER=$provider").Replace('Techniques=', "Techniques=$active").Replace('TechniqueSorting=', "TechniqueSorting=$sorting")
    Put-Generated $preset 'ReShadePreset.ini'
    if ($commonShaders) { Put-CachedFiles $commonShaders 'reshade-shaders\Shaders' }
    if ($motion) { Put-CachedFiles $motion 'reshade-shaders\Shaders' }
    if ($hasFeed) { Put-CachedFiles $feedShader 'reshade-shaders\Shaders' }
    Put-CachedFiles $rest '.'
    Put-CachedFiles $toggler '.'
    $overlayConfig = Join-Path $here 'config\intel_nr_overlay.ini'
    if (Test-Path -LiteralPath $overlayConfig -PathType Leaf) { Put-File $overlayConfig 'intel_nr_overlay.ini' }
    Record-Logs @('ReShade.log', 'intel_nr_overlay.log')
}

$ready = if ($isNativeRoute) { $true } else { [bool]$opti }
if ($isShaderFeedRoute) { $ready = $ready -and [bool]$rs }
if ($isVulkanRoute) { $ready = $ready -and [bool]$vk }
if ($isDx9Route) { $ready = $ready -and [bool]$dxvk }
$state = [ordered]@{
    route = $Route; route_dependencies_present = $ready; runtime_tested = $false
    optical_flow = $OpticalFlow
    presenter = if ($isNativeRoute) { 'intel_nr_presenter' } elseif ($isDirectOptiRoute) { 'optiscaler' } else { 'optihost-legacy' }
    nr_backend = $resolvedNrBackend
    proxy = $resolvedProxyName
    proxy_source = if ($proxyRec) { $proxyRec.Source } else { 'host-default' }
    spoofing_mode = $effectiveSpoofing
    amd_spoofing_asi = $false
    nr_preset = $NrPreset
    xemfg_unlock = $XeMfgUnlock
    nr_encoding = $NrEncoding
    optiscaler_variant = if ($isNativeRoute) { 'none' } else { $OptiScalerVariant }
    nr_full = if ($isNativeRoute) { [bool]$models } else { [bool]($opti -and $models) }
    nr_small = if ($isNativeRoute) { [bool]($models -and $models.small) } else { [bool]($opti -and $models -and $models.small) }
    xess = [bool]$xess; fsr4_xmx_imported = [bool]$fsr; xefg = [bool]$xefg
    motion_shader = [bool]$motion; feed_shader = [bool]($feedShader -and $commonShaders); rest = [bool]$rest; shader_toggler = [bool]$toggler
    capture = $Capture; portable_obs = [bool]$obs
    re_profile = $reProfile; reframework = $false; reframework_source = ''; re_upscaler_base = $false
}
function Put-VulkanOrDx9Layer([bool]$isDx9) {
    Put-File (Join-Path $vk 'vulkan-1.dll') 'vulkan-1.dll'
    if ($isDx9) {
        foreach ($name in @('d3d9.dll', 'dxgi.dll')) { Put-File (Join-Path $dxvk $name) $name }
        Record-Logs @("${exeBase}_d3d9.log", "${exeBase}_dxgi.log")
    }
    Put-ReShade $true
    $targetLeaf = [IO.Path]::GetFileName($exe)
    $steamAppId = ''
    try {
        $cur = $game
        for ($up = 0; $up -lt 4 -and $cur; $up++) {
            $par = Split-Path -Parent $cur
            if ($par -and (Split-Path -Leaf $par) -ieq 'common') {
                $saDir = Split-Path -Parent $par
                $gameDirName = Split-Path -Leaf $cur
                foreach ($acf in Get-ChildItem -LiteralPath $saDir -Filter 'appmanifest_*.acf' -File -ErrorAction SilentlyContinue) {
                    $acfRaw = Get-Content -Raw -LiteralPath $acf.FullName -Encoding UTF8 -ErrorAction SilentlyContinue
                    if ($acfRaw -match '"installdir"\s+"([^"]+)"' -and $Matches[1] -ieq $gameDirName) {
                        if ($acfRaw -match '"appid"\s+"(\d+)"') { $steamAppId = $Matches[1]; break }
                    }
                }
                break
            }
            $cur = $par
        }
    } catch { }
    $cmdLines = @(
        '@echo off'
        'setlocal'
        'set "VK_ADD_LAYER_PATH=%~dp0reshade-layer"'
        'set "VK_LAYER_PATH=%~dp0reshade-layer"'
        'set "VK_INSTANCE_LAYERS=VK_LAYER_reshade"'
    )
    if ($steamAppId) {
        $cmdLines += "set `"SteamAppId=$steamAppId`""
        $cmdLines += "set `"SteamGameId=$steamAppId`""
    }
    $cmdLines += "start `"`" /d `"%~dp0`" `"%~dp0$targetLeaf`" %*"
    Put-Generated (($cmdLines -join "`r`n") + "`r`n") 'Start-With-ReShade.cmd'
}
try {
    $previousPresenterIni = ''
    if ($isNativeRoute -and $isShaderFeedRoute) {
        $iniPath = Target-Path 'Intel-NR-Suite\intel_nr_overlay.ini'
        if (Test-Path -LiteralPath $iniPath -PathType Leaf) {
            $previousPresenterIni = [IO.File]::ReadAllText($iniPath)
        }
    }
    $script:previousOptiIni = ''
    $prevOptiRel = if ($isDirectOptiRoute) { 'OptiScaler.ini' } else { 'Intel-NR-Suite\OptiScaler.ini' }
    $prevOptiPath = Target-Path $prevOptiRel
    if (Test-Path -LiteralPath $prevOptiPath -PathType Leaf) {
        try { $script:previousOptiIni = [IO.File]::ReadAllText($prevOptiPath) } catch {}
    }
    if (Test-Path -LiteralPath $manifest -PathType Leaf) { Say 'Restoring prior installation before reinstalling.'; Remove-Installed }
    if ($Route -eq 're-engine') {
        $existingReFw = (Get-ExeBits (Target-Path 'dinput8.dll')) -eq 64
        $existingPdPerf = [bool](Find-ReEnginePdPerf $game)
        $state.reframework = [bool]$reFramework -or $existingReFw
        $state.reframework_source = if ($reFramework) { $reFwDepId } elseif ($existingReFw) { 'existing-in-game' } else { 'missing' }
        $state.re_upscaler_base = [bool]$reUpscalerBase -or $existingPdPerf
        $ready = $ready -and $state.reframework -and $state.re_upscaler_base
        $state.route_dependencies_present = $ready
    }
    Set-Content -LiteralPath $manifest -Value "F $ManifestName" -Encoding UTF8
    if ($Route -eq 'optiscaler') {
        Put-ProcessingRuntime '.' $resolvedProxyName
    } elseif ($Route -eq 're-engine') {
        Put-ProcessingRuntime '.' $resolvedProxyName
        Put-ReEngineBridge
    } elseif ($isRePresenter) {
        Put-NativePresenterRuntime 'Intel-NR-Suite'
        Save-Existing 'reframework\plugins\PDPerfPlugin.dll'
        Put-File (Join-Path $reFramework 'dinput8.dll') 'dinput8.dll'
        Put-File (Join-Path $here 'reshade\intel_nr_overlay.addon64') 'PDPerfPlugin.dll'
        if ($isReShadeRe) { Put-ReShade $false }
        Record-Logs @('re2_framework_log.txt')
        $state.reframework = $true
        $state.reframework_source = $reFwDepId
    } elseif ($isNativeRoute) {
        Put-NativePresenterRuntime 'Intel-NR-Suite'
        if ($Route -eq 'reshade' -and $rs) {
            Put-ReShade $false
        } elseif ($isVulkanRoute -and $rs -and $vk -and (-not $isDx9Route -or $dxvk)) {
            Put-VulkanOrDx9Layer $isDx9Route
        }
    } else {
        foreach ($hostFile in Get-ChildItem -LiteralPath (Join-Path $here 'host') -File) {
            if ($hostFile.Name -ieq 'intel_nr_presenter.exe') { continue }
            Put-File $hostFile.FullName (Join-Path 'Intel-NR-Suite' $hostFile.Name)
        }
        Put-ProcessingRuntime 'Intel-NR-Suite'
        $preferObs = [int]($Capture -eq 'obs' -and $Route -eq 'capture-legacy')
        Put-Generated "[General]`r`nVSync=0`r`n`r`n[Capture]`r`nPreferOBS=$preferObs`r`nIntelVSR=0`r`n" 'Intel-NR-Suite\OptiHost.ini'
        $captureConfig = Join-Path $here 'config\capture_defaults.ini'
        if (Test-Path -LiteralPath $captureConfig -PathType Leaf) { Put-File $captureConfig 'Intel-NR-Suite\capture_defaults.ini' }
        if ($obs) { Put-Tree $obs 'Intel-NR-Suite\obs\runtime' }
        if ($Route -eq 'reshade-legacy' -and $rs) { Put-ReShade $false }
        elseif ($isVulkanRoute -and $rs -and $vk -and (-not $isDx9Route -or $dxvk)) {
            Put-VulkanOrDx9Layer $isDx9Route
        }
        if ($Route -eq 'capture-legacy') {
            $launch = "@echo off`r`nstart `"`" /d `"%~dp0Intel-NR-Suite`" `"%~dp0Intel-NR-Suite\OptiHostLauncher.exe`" %*`r`n"
            Put-Generated $launch 'Start-OptiHost.cmd'
        }
        Record-Logs @('Intel-NR-Suite\OptiHost.log')
    }
    $state.amd_spoofing_asi = [bool]$script:deployedAsi
    Put-Generated ($state | ConvertTo-Json -Depth 5) 'intel-nr-install.json'
} catch {
    Say "Installation failed; restoring recorded files: $($_.Exception.Message)"
    Remove-Installed
    throw
} finally {
    if ($temporaryCache -and (Test-Path -LiteralPath $temporaryCache -PathType Container)) { Remove-Item -LiteralPath $temporaryCache -Recurse -Force }
}
Say "Installed $Route into $game. See intel-nr-install.json for imported capabilities."
if ($isVulkanRoute -and $ready) { Say 'Start-With-ReShade.cmd configures the ReShade Vulkan layer for this target.' }
if (-not $ready) { Say 'A selected route dependency was skipped/missing; that route is not enabled. Other imported modules remain available.' }
if ($isReShadeRe) {
    Say 'Enable REFramework TemporalUpscaler with the Intel NR feed. Home opens ReShade; Ctrl+Insert opens Intel NR. ReShade receives the original scene inputs.'
} elseif ($Route -eq 're-engine') {
    Say 'RE Engine mode installed: disable in-game FSR and interlaced rendering. Press Insert for REFramework, enable TemporalUpscaler and select XeSS. Press Home for OptiScaler / Intel NR. Frame generation starts disabled.'
} elseif ($isRePresenter) {
    Say 'Use DirectX 12 and disable in-game FSR and interlaced rendering. Press Insert and enable REFramework TemporalUpscaler (Intel NR Presenter). The first native frame opens the independent window. Choose super resolution in its Intel NR settings.'
} elseif ($isNativeRoute) {
    Say 'Insert opens the native Intel NR + Super Resolution (VSR/XeSS/FSR4) + XeFG control panel (no OptiScaler). Home opens ReShade.'
} else {
    Say 'Insert opens the imported OptiScaler menu. Home opens ReShade when installed.'
}
Say 'Runtime/GPU and game acceptance remain separate from installation.'
Finish 0
