function Set-IniSectionKey([string]$IniText, [string]$Section, [string]$Key, [string]$Value) {
    $secEsc = [regex]::Escape($Section)
    $keyEsc = [regex]::Escape($Key)
    $secRx = "(?ims)(^\[$secEsc\][^\r\n]*(?:\r?\n|\z))(.*?)(?=^\[|\z)"
    $m = [regex]::Match($IniText, $secRx)
    if (-not $m.Success) {
        return ($IniText.TrimEnd() + "`r`n[$Section]`r`n$Key=$Value`r`n")
    }
    $header = $m.Groups[1].Value
    if (-not $header.EndsWith("`n")) { $header += "`r`n" }
    $body = $m.Groups[2].Value
    $keyRx = "(?im)^[^\S\r\n]*$keyEsc[^\S\r\n]*=[^\r\n]*"
    if ($body -match $keyRx) {
        $newBody = [regex]::Replace($body, $keyRx, "$Key=$Value")
    } else {
        $sep = if ($body -and -not $body.EndsWith("`n")) { "`r`n" } else { '' }
        $newBody = $body + $sep + "$Key=$Value`r`n"
    }
    return $IniText.Substring(0, $m.Index) + $header + $newBody + $IniText.Substring($m.Index + $m.Length)
}

function Load-CompatRules([string]$PackageRoot) {
    $path = Join-Path $PackageRoot 'config\game-compat.json'
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        return (Get-Content -Raw -LiteralPath $path -Encoding UTF8 | ConvertFrom-Json)
    }
    return [pscustomobject]@{
        docs = [pscustomobject]@{
            optiscaler_wiki = 'https://github.com/optiscaler/OptiScaler/wiki'
            optiscaler_compat = 'https://github.com/optiscaler/OptiScaler/wiki/Compatibility-List'
            optiscaler_compat_raw = 'https://raw.githubusercontent.com/wiki/optiscaler/OptiScaler/Compatibility-List.md'
            reshade_home = 'https://reshade.me/'
            reshade_official_compat = 'https://reshade.me/compatibility'
            reshade_compat = 'https://www.pcgamingwiki.com/wiki/ReShade'
            reshade_compat_api = 'https://www.pcgamingwiki.com/w/api.php?action=parse&page=ReShade&prop=wikitext&format=json'
        }
        anti_cheat_patterns = @('EasyAntiCheat', 'BattlEye', 'EAAntiCheat', 'SGuard', 'ACE-Base')
        upscaler_dlls = @()
        mod_residue_files = @('OptiScaler.ini', 'OptiScaler.dll', 'fakenvapi.dll', 'dlssg_to_fsr3_amd_is_better.dll', 'nrvk_bridge.dll', 'intel-nr-install.json', 'intel-nr-universal-install.txt', 'OptiReshadeFeeder.ini')
        mod_bundled_upscaler_dlls = @('nvngx_dlss.dll', 'libxess.dll', 'libxess_dx11.dll', 'libxess_fg.dll', 'igxess.dll', 'amd_fidelityfx_dx12.dll', 'amd_fidelityfx_vk.dll', 'amd_fidelityfx_upscaler_dx12.dll', 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_denoiser_dx12.dll', 'amd_fidelityfx_framegeneration_dx12.dll')
        skip_exe_patterns = @('unins', 'crash', 'prereq', 'redist', 'setup', 'updater', 'optihost')
        video_players = @('mpc-hc64.exe', 'mpc-hc.exe', 'mpc-hc-x64.exe', 'PotPlayerMini64.exe', 'PotPlayerMini.exe', 'mpv.exe')
        special_rules = @()
    }
}

function Get-DependencyImportScript([string]$PackageRoot) {
    $parent = Split-Path -Parent $PackageRoot
    if ((Split-Path -Leaf $PackageRoot) -eq 'Intel-NR-Suite' -and (Split-Path -Leaf $parent) -eq 'release') {
        # The checkout's cached runtime keeps its original deps tree byte-for-byte.
        $source = Join-Path (Split-Path -Parent $parent) 'source\deps'
        $script = Join-Path $source 'Import-Dependencies.ps1'
        if ((Test-Path -LiteralPath $script -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $source 'deps-sources.json') -PathType Leaf)) { return $script }
    }
    return (Join-Path $PackageRoot 'deps\Import-Dependencies.ps1')
}

function Read-DependencySources([string]$PackageRoot) {
    $directory = Split-Path -Parent (Get-DependencyImportScript $PackageRoot)
    Get-Content -Raw -LiteralPath (Join-Path $directory 'deps-sources.json') -Encoding UTF8 | ConvertFrom-Json
}

function Get-GameRuleByExe($CompatRules, [string]$ExeStem) {
    if (-not $ExeStem) { return $null }
    $leaf = $ExeStem + '.exe'
    $CompatRules.special_rules | Where-Object exe -EQ $leaf | Select-Object -First 1
}

function Resolve-ReEngineProfile([string]$ExeStem, $CompatRules) {
    $rule = Get-GameRuleByExe $CompatRules $ExeStem
    if ($rule.re_profile) { return ([string]$rule.re_profile).ToLowerInvariant() }
    switch ($ExeStem.ToLowerInvariant()) {
        { $_ -in 're2','re3','re4','re7','re8' } { return $_ }
        'devilmaycry5' { return 'dmc5' }
        default { return 'custom' }
    }
}

function Find-ReEnginePdPerf([string]$GameDir) {
    foreach ($relative in 'reframework\plugins\PDPerfPlugin.dll','PDPerfPlugin.dll') {
        $path = Join-Path $GameDir $relative
        if ((Test-Path -LiteralPath $path -PathType Leaf) -and (Get-PeInfo $path).Bits -eq 64) { return $path }
    }
}

function Normalize-GameKey([string]$Name) {
    if (-not $Name) { return '' }
    $s = $Name.ToLowerInvariant()
    $s = $s -replace '[\u2122\u00AE\u00A9]', ''
    $s = $s -replace '&amp;', 'and' -replace '&', 'and'
    $s = $s -replace '[^a-z0-9\u4e00-\u9fff]+', ''
    return $s
}

function Get-GameLookupKeys([string]$Name) {
    $keys = New-Object System.Collections.Generic.List[string]
    if (-not $Name) { return @() }
    if ($Name -match '(?i)\b(bonus content|soundtrack|artbook|sdk|modkit|dedicated server)\b') {
        return @()
    }
    $seen = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $addKey = {
        param([string]$raw)
        $k = Normalize-GameKey $raw
        if ($k -and $k.Length -ge 2 -and $seen.Add($k)) { $keys.Add($k) }
    }
    & $addKey $Name
    $stripped = $Name -replace '(?i)\s*[-—:]\s*(REDmod|Remastered|Definitive Edition|Complete Edition|Game of the Year Edition|GOTY Edition|GOTY|Enhanced Edition|Director''s Cut)$', ''
    $stripped = $stripped -replace '(?i)\s+(BIOHAZARD VILLAGE|Definitive Edition|Complete Edition|GOTY|Enhanced Edition|Demo)$', ''
    & $addKey $stripped
    $strippedNoColon = $stripped -replace '(?i):\s*Wild Hunt.*$', ''
    & $addKey $strippedNoColon
    return ,([string[]]$keys.ToArray())
}

function Clean-DocSnippet([string]$Text, [int]$MaxLen = 120) {
    if (-not $Text) { return '' }
    $s = $Text -replace '(?s)<ref[^>]*>.*?</ref>', '' -replace '<ref[^>]*/>', ''
    $s = $s -replace '\[([^\]]+)\]\([^)]+\)', '$1'
    $s = $s -replace '\[\[[^|\]]+\|([^\]]+)\]\]', '$1' -replace '\[\[([^\]]+)\]\]', '$1'
    $s = $s -replace '\{\{Code\|([^}]+)\}\}', '$1' -replace '\{\{File\|([^}]+)\}\}', '$1' -replace '\{\{[^}]+\}\}', ''
    $s = $s -replace '<[^>]+>', ' '
    $s = $s -replace '[`*_]', ''
    $s = ($s -replace '\s+', ' ').Trim()
    if ($s.Length -gt $MaxLen) { $s = $s.Substring(0, $MaxLen - 3) + '...' }
    return $s
}

function Extract-DocProxyHints([string]$Note) {
    $proxies = New-Object System.Collections.Generic.List[string]
    $exeHint = ''
    if ($Note) {
        $allowed = @('dxgi.dll', 'winmm.dll', 'd3d12.dll', 'version.dll', 'winhttp.dll', 'dbghelp.dll', 'wininet.dll')
        foreach ($m in [regex]::Matches($Note, '(?i)\b(dxgi|winmm|d3d12|version|winhttp|dbghelp|wininet)\.dll\b')) {
            $cand = $m.Value.ToLowerInvariant()
            if (($allowed -contains $cand) -and -not $proxies.Contains($cand)) {
                $proxies.Add($cand)
            }
        }
        $em = [regex]::Match($Note, '(?i)\b([A-Za-z0-9._-]+\.exe)\b')
        if ($em.Success) { $exeHint = $em.Groups[1].Value }
    }
    return [pscustomobject]@{
        Proxies = @($proxies.ToArray())
        ExeHint = $exeHint
    }
}

function Sync-OfficialCompatDocs([string]$PackageRoot) {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $compat = Load-CompatRules $PackageRoot
    $docs = $compat.docs
    $optiUrl = if ($docs.optiscaler_compat_raw) { [string]$docs.optiscaler_compat_raw } else { 'https://raw.githubusercontent.com/wiki/optiscaler/OptiScaler/Compatibility-List.md' }
    $rsUrl = if ($docs.reshade_compat_api) { [string]$docs.reshade_compat_api } else { 'https://www.pcgamingwiki.com/w/api.php?action=parse&page=ReShade&prop=wikitext&format=json' }

    $optiMap = New-Object 'System.Collections.Generic.Dictionary[string, object]' ([StringComparer]::OrdinalIgnoreCase)
    $optiUnique = 0
    $warnings = New-Object System.Collections.Generic.List[string]

    try {
        $optiMd = (Invoke-WebRequest -Uri $optiUrl -UseBasicParsing -TimeoutSec 20).Content
        $lines = $optiMd -split "`r?`n"
        foreach ($line in $lines) {
            if ($line -match '^##\s+(Upscaler mods support|Luma Unreal Engine)') { break }
            if ($line -notmatch '^\|') { continue }
            if ($line -match '^\|\s*(---|:---|\s*Game\b)') { continue }
            $cols = $line.Split('|')
            if ($cols.Count -lt 4) { continue }
            $rawGame = Clean-DocSnippet $cols[1] 140
            if (-not $rawGame -or $rawGame -ieq 'Game') { continue }
            $rawStatus = $cols[2].Trim()
            $status = if ($rawStatus -match ([char]0x274C)) { 'no' } elseif ($rawStatus -match '(\u2705|\uD83D\uDCA5|\u2714)') { 'ok' } else { '' }
            if (-not $status) {
                if ($rawStatus -match '(?i)not working') { $status = 'no' }
                elseif ($rawStatus -match '(?i)working') { $status = 'ok' }
                else { continue }
            }
            $inputs = Clean-DocSnippet $cols[3] 80
            $noteRaw = if ($cols.Count -ge 6) { $cols[5] } elseif ($cols.Count -ge 5) { $cols[4] } else { '' }
            $note = Clean-DocSnippet $noteRaw 160
            $docHints = Extract-DocProxyHints $noteRaw
            $hasAcDoc = ($status -eq 'no' -and $note -match '(?i)anti-?cheat|\bEAC\b|BattlEye|Vanguard|Ricochet|kernel') -or ($note -match '(?i)anti-?cheat blocks|EAC\.\s|BattlEye')
            $entry = [ordered]@{
                title = $rawGame
                status = $status
                inputs = $inputs
                note = $note
                has_ac = [bool]$hasAcDoc
                proxy_dlls = @($docHints.Proxies)
                exe_hint = $docHints.ExeHint
            }
            $keys = @(Get-GameLookupKeys $rawGame)
            if ($keys.Count -gt 0) {
                $optiUnique++
                $primary = [string]$keys[0]
                $optiMap[$primary] = $entry
                for ($ki = 1; $ki -lt $keys.Count; $ki++) {
                    $altKey = [string]$keys[$ki]
                    if (-not $optiMap.ContainsKey($altKey)) { $optiMap[$altKey] = $entry }
                }
            }
        }
    } catch {
        $warnings.Add("OptiScaler 官网同步失败: $($_.Exception.Message)")
    }

    $rsMap = New-Object 'System.Collections.Generic.Dictionary[string, object]' ([StringComparer]::OrdinalIgnoreCase)
    $rsUnique = 0
    try {
        $rsJson = (Invoke-WebRequest -Uri $rsUrl -UseBasicParsing -TimeoutSec 20).Content | ConvertFrom-Json
        $wt = [string]$rsJson.parse.wikitext.'*'
        $wtLines = $wt -split "`r?`n"
        $sec = ''
        $rowBuf = ''
        $flushRsRow = {
            param([string]$rb, [string]$section)
            if (-not $rb -or $section -notin 'avoid', 'compat') { return }
            $parts = $rb -split '\|\|'
            if ($parts.Count -lt 3) { return }
            $colGame = $parts[0]
            $colApi = Clean-DocSnippet $parts[1] 60
            $colStatus = Clean-DocSnippet $parts[2] 40
            $colNote = if ($parts.Count -ge 4) { Clean-DocSnippet $parts[3] 120 } else { '' }
            $avoid = ($section -eq 'avoid') -or ($colStatus -in 'Banned', 'Blocked', 'Caution')
            $wikiLinks = [regex]::Matches($colGame, '\[\[([^|\]]+)(?:\|([^\]]+))?\]\]')
            if ($wikiLinks.Count -eq 0) { return }
            foreach ($wl in $wikiLinks) {
                $targetTitle = $wl.Groups[1].Value.Trim()
                $dispTitle = if ($wl.Groups[2].Success -and $wl.Groups[2].Value.Trim()) { $wl.Groups[2].Value.Trim() } else { $targetTitle }
                $rsEntry = [ordered]@{
                    title = $dispTitle
                    api = $colApi
                    status = $colStatus
                    avoid = [bool]$avoid
                    note = $colNote
                }
                $added = $false
                foreach ($candTitle in @($dispTitle, $targetTitle)) {
                    foreach ($k in @(Get-GameLookupKeys $candTitle)) {
                        $rk = [string]$k
                        if (-not $rsMap.ContainsKey($rk)) {
                            $rsMap[$rk] = $rsEntry
                            $added = $true
                        }
                    }
                }
                if ($added) { $script:rsUniqueCount++ }
            }
        }
        $script:rsUniqueCount = 0
        foreach ($line in $wtLines) {
            if ($line -match '^===\s*Online games to avoid\s*===') { & $flushRsRow $rowBuf $sec; $rowBuf = ''; $sec = 'avoid'; continue }
            if ($line -match '^===\s*Compatibility list\s*===') { & $flushRsRow $rowBuf $sec; $rowBuf = ''; $sec = 'compat'; continue }
            if ($line -match '^==[^=]') { & $flushRsRow $rowBuf $sec; $rowBuf = ''; $sec = ''; continue }
            if ($sec -notin 'avoid', 'compat') { continue }
            if ($line -match '^\|-' -or $line -match '^\|\}') {
                & $flushRsRow $rowBuf $sec
                $rowBuf = ''
                continue
            }
            if ($line -match '^\{\|' -or $line -match '^!') { continue }
            if ($line.StartsWith('|')) {
                $frag = $line.Substring(1).Trim()
                if (-not $rowBuf) { $rowBuf = $frag } else { $rowBuf += ' || ' + $frag }
            } elseif ($rowBuf) {
                $rowBuf += ' ' + $line.Trim()
            }
        }
        & $flushRsRow $rowBuf $sec
        $rsUnique = $script:rsUniqueCount
    } catch {
        $warnings.Add("ReShade 官网(PCGamingWiki)同步失败: $($_.Exception.Message)")
    }

    if ($optiMap.Count -eq 0 -and $rsMap.Count -eq 0) {
        throw ($warnings -join '; ')
    }

    $cacheDir = Join-Path $PackageRoot 'config'
    New-Item -ItemType Directory -Force -Path $cacheDir | Out-Null
    $cachePath = Join-Path $cacheDir 'official-compat-cache.json'
    $cacheObj = [ordered]@{
        schema = 1
        updated_utc = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
        optiscaler_count = $optiUnique
        reshade_count = $rsUnique
        optiscaler = $optiMap
        reshade = $rsMap
    }
    $jsonText = $cacheObj | ConvertTo-Json -Depth 6
    [IO.File]::WriteAllText($cachePath, $jsonText, [Text.UTF8Encoding]::new($false))
    return [pscustomobject]@{
        Ok = $true
        OptiCount = $optiUnique
        ReShadeCount = $rsUnique
        UpdatedUtc = $cacheObj.updated_utc
        CachePath = $cachePath
        Warnings = @($warnings)
    }
}

function Load-OfficialCompatCache([string]$PackageRoot) {
    $cachePath = Join-Path $PackageRoot 'config\official-compat-cache.json'
    if (-not (Test-Path -LiteralPath $cachePath -PathType Leaf)) { return $null }
    try {
        $raw = Get-Content -Raw -LiteralPath $cachePath -Encoding UTF8 | ConvertFrom-Json
        $opti = @{}
        if ($raw.optiscaler) {
            foreach ($p in $raw.optiscaler.PSObject.Properties) { $opti[$p.Name] = $p.Value }
        }
        $rs = @{}
        if ($raw.reshade) {
            foreach ($p in $raw.reshade.PSObject.Properties) { $rs[$p.Name] = $p.Value }
        }
        return [pscustomobject]@{
            UpdatedUtc = [string]$raw.updated_utc
            OptiCount = [int]$raw.optiscaler_count
            ReShadeCount = [int]$raw.reshade_count
            OptiScaler = $opti
            ReShade = $rs
        }
    } catch {
        return $null
    }
}

function Get-PeInfo([string]$ExePath) {
    $res = [pscustomobject]@{ Bits = 0; Imports = @(); DelayImports = @() }
    if (-not (Test-Path -LiteralPath $ExePath -PathType Leaf)) { return $res }
    try {
        $fs = [IO.File]::Open($ExePath, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
        try {
            $len = $fs.Length
            if ($len -lt 256) { return $res }
            $br = New-Object IO.BinaryReader($fs)
            if ($br.ReadUInt16() -ne 0x5A4D) { return $res }
            $fs.Position = 0x3C
            $peOff = $br.ReadInt32()
            if ($peOff -lt 64 -or ($peOff + 260) -gt $len) { return $res }
            $fs.Position = $peOff
            if ($br.ReadUInt32() -ne 0x00004550) { return $res }
            $machine = $br.ReadUInt16()
            $numSec = $br.ReadUInt16()
            $fs.Position += 12
            $optSize = $br.ReadUInt16()
            $fs.Position += 2
            $optOff = $fs.Position
            if ($optSize -lt 96 -or ($optOff + $optSize) -gt $len) { return $res }
            $magic = $br.ReadUInt16()
            $bits = if ($machine -eq 0x8664 -or $magic -eq 0x020B) { 64 } elseif ($machine -eq 0x014C -or $magic -eq 0x010B) { 32 } else { 0 }
            $ddRel = if ($magic -eq 0x020B) { 112 } else { 96 }
            $impRva = [uint32]0
            $delayRva = [uint32]0
            if ($optSize -ge ($ddRel + 16)) {
                $fs.Position = $optOff + $ddRel + 8
                $impRva = $br.ReadUInt32()
            }
            if ($optSize -ge ($ddRel + 14 * 8)) {
                $fs.Position = $optOff + $ddRel + 13 * 8
                $delayRva = $br.ReadUInt32()
            }
            $imports = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
            $delayImports = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
            if (($impRva -gt 0 -or $delayRva -gt 0) -and $numSec -gt 0 -and $numSec -le 96) {
                $secOff = $optOff + $optSize
                if (($secOff + $numSec * 40) -le $len) {
                    $secs = @()
                    $fs.Position = $secOff
                    for ($i = 0; $i -lt $numSec; $i++) {
                        $fs.Position += 8
                        $vs = $br.ReadUInt32()
                        $va = $br.ReadUInt32()
                        $rs = $br.ReadUInt32()
                        $raw = $br.ReadUInt32()
                        $fs.Position += 16
                        $span = [Math]::Max($vs, $rs)
                        $secs += [pscustomobject]@{ va = [uint64]$va; end = [uint64]$va + [uint64]$span; raw = [uint64]$raw }
                    }
                    $rvaToOff = {
                        param([uint64]$rva)
                        foreach ($s in $secs) {
                            if ($rva -ge $s.va -and $rva -lt $s.end) {
                                return [int64]($rva - $s.va + $s.raw)
                            }
                        }
                        return -1
                    }
                    $readAsciiAt = {
                        param([int64]$nOff)
                        if ($nOff -le 0 -or $nOff -ge $len) { return '' }
                        $fs.Position = $nOff
                        $bytes = New-Object System.Collections.Generic.List[byte]
                        for ($c = 0; $c -lt 128 -and $fs.Position -lt $len; $c++) {
                            $b = $br.ReadByte()
                            if ($b -eq 0) { break }
                            $bytes.Add($b)
                        }
                        if ($bytes.Count -gt 0) { return [Text.Encoding]::ASCII.GetString($bytes.ToArray()) }
                        return ''
                    }
                    if ($impRva -gt 0) {
                        $impOff = & $rvaToOff $impRva
                        if ($impOff -gt 0 -and ($impOff + 20) -le $len) {
                            for ($k = 0; $k -lt 256; $k++) {
                                $descOff = $impOff + $k * 20
                                if (($descOff + 20) -gt $len) { break }
                                $fs.Position = $descOff
                                $origFirstThunk = $br.ReadUInt32()
                                $fs.Position += 8
                                $nameRva = $br.ReadUInt32()
                                $firstThunk = $br.ReadUInt32()
                                if ($origFirstThunk -eq 0 -and $nameRva -eq 0 -and $firstThunk -eq 0) { break }
                                if ($nameRva -gt 0) {
                                    $dll = & $readAsciiAt (& $rvaToOff $nameRva)
                                    if ($dll) { $null = $imports.Add($dll) }
                                }
                            }
                        }
                    }
                    if ($delayRva -gt 0) {
                        $delayOff = & $rvaToOff $delayRva
                        if ($delayOff -gt 0 -and ($delayOff + 32) -le $len) {
                            for ($k = 0; $k -lt 128; $k++) {
                                $descOff = $delayOff + $k * 32
                                if (($descOff + 32) -gt $len) { break }
                                $fs.Position = $descOff
                                $attr = $br.ReadUInt32()
                                $nameRva = $br.ReadUInt32()
                                if ($attr -eq 0 -and $nameRva -eq 0) { break }
                                if ($nameRva -gt 0) {
                                    $dll = & $readAsciiAt (& $rvaToOff $nameRva)
                                    if ($dll) { $null = $delayImports.Add($dll) }
                                }
                            }
                        }
                    }
                }
            }
            return [pscustomobject]@{ Bits = $bits; Imports = @($imports); DelayImports = @($delayImports) }
        } finally {
            $fs.Dispose()
        }
    } catch {
        return $res
    }
}

function Resolve-OptiProxyRecommendation([string]$ExePath, [string]$RequestedProxy = 'auto', $Compat = $null, $OfficialCache = $null, [string]$DisplayName = '') {
    $allowed = @('dxgi.dll', 'winmm.dll', 'd3d12.dll', 'winhttp.dll', 'wininet.dll', 'dbghelp.dll', 'version.dll')
    $req = if ($RequestedProxy) { $RequestedProxy.Trim().ToLowerInvariant() } else { 'auto' }
    if ($req -ne 'auto' -and ($allowed -notcontains $req)) {
        throw "Unsupported OptiScaler proxy DLL: $RequestedProxy"
    }
    $exeDir = if ($ExePath -and (Test-Path -LiteralPath $ExePath -PathType Leaf)) { Split-Path -Parent $ExePath } elseif ($ExePath -and (Test-Path -LiteralPath $ExePath -PathType Container)) { $ExePath } else { '' }
    $exeLeaf = if ($ExePath -and (Test-Path -LiteralPath $ExePath -PathType Leaf)) { [IO.Path]::GetFileName($ExePath) } else { '' }
    $exeStem = if ($exeLeaf) { [IO.Path]::GetFileNameWithoutExtension($exeLeaf) } else { '' }

    $owned = New-Object System.Collections.Generic.List[string]
    $conflicts = New-Object System.Collections.Generic.List[string]
    if ($exeDir) {
        foreach ($name in $allowed) {
            $p = Join-Path $exeDir $name
            if (Test-Path -LiteralPath $p -PathType Leaf) {
                $isOpti = $false
                try {
                    $vi = (Get-Item -LiteralPath $p).VersionInfo
                    $isOpti = (($vi.ProductName + ' ' + $vi.FileDescription) -match 'OptiScaler')
                } catch { }
                if ($isOpti) { $owned.Add($name) } else { $conflicts.Add($name) }
            }
        }
    }

    if ($req -ne 'auto') {
        $hasConflict = $conflicts.Contains($req)
        $reason = if ($hasConflict) { "用户指定 $req（目录已有同名非 OptiScaler 文件，安装时将自动备份）" } else { "用户指定 $req" }
        return [pscustomobject]@{
            Proxy = $req
            Source = 'explicit'
            Reason = $reason
            Candidates = @($req)
            Conflicts = @($conflicts.ToArray())
            WikiNote = ''
        }
    }

    if ($owned.Count -eq 1) {
        return [pscustomobject]@{
            Proxy = $owned[0]
            Source = 'existing'
            Reason = "沿用目录已安装的 OptiScaler 代理 $($owned[0])"
            Candidates = @($owned[0])
            Conflicts = @($conflicts.ToArray())
            WikiNote = ''
        }
    }

    if ($Compat -and $Compat.special_rules -and $exeLeaf) {
        foreach ($sr in $Compat.special_rules) {
            if ($sr.exe -ieq $exeLeaf -and $sr.PSObject.Properties['proxy'] -and $sr.proxy) {
                $sp = ([string]$sr.proxy).Trim().ToLowerInvariant()
                if ($allowed -contains $sp) {
                    return [pscustomobject]@{
                        Proxy = $sp
                        Source = 'special-rule'
                        Reason = "内置规则指定 $sp"
                        Candidates = @($sp)
                        Conflicts = @($conflicts.ToArray())
                        WikiNote = [string]$sr.note
                    }
                }
            }
        }
    }

    $wikiEntry = $null
    if ($OfficialCache -and $OfficialCache.OptiScaler) {
        $keys = New-Object System.Collections.Generic.List[string]
        foreach ($srcName in @($DisplayName, $exeStem)) {
            if (-not $srcName) { continue }
            foreach ($k in @(Get-GameLookupKeys $srcName)) {
                $ks = [string]$k
                if ($ks -and -not $keys.Contains($ks)) { $keys.Add($ks) }
            }
        }
        foreach ($k in $keys) {
            if ($OfficialCache.OptiScaler.ContainsKey($k)) { $wikiEntry = $OfficialCache.OptiScaler[$k]; break }
        }
    }

    $wikiProxies = @()
    $wikiNote = ''
    if ($wikiEntry) {
        $wikiNote = if ($wikiEntry.note) { [string]$wikiEntry.note } else { '' }
        if ($wikiEntry.PSObject.Properties['proxy_dlls'] -and $wikiEntry.proxy_dlls) {
            $wikiProxies = @($wikiEntry.proxy_dlls | ForEach-Object { ([string]$_).ToLowerInvariant() } | Where-Object { $allowed -contains $_ })
        } elseif ($wikiNote) {
            $wikiProxies = @((Extract-DocProxyHints $wikiNote).Proxies)
        }
    }

    # Bounded static PE import walk (direct + delay + local sibling DLLs, never LoadLibrary)
    $directImp = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $delayImp = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $localDepImp = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    if ($ExePath -and (Test-Path -LiteralPath $ExePath -PathType Leaf)) {
        $sw = [Diagnostics.Stopwatch]::StartNew()
        $visited = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
        $queue = New-Object System.Collections.Generic.Queue[object]
        $queue.Enqueue([pscustomobject]@{ Path = $ExePath; Depth = 0 })
        $filesRead = 0
        while ($queue.Count -gt 0 -and $filesRead -lt 32 -and $sw.ElapsedMilliseconds -lt 2000) {
            $cur = $queue.Dequeue()
            if (-not $visited.Add($cur.Path)) { continue }
            try {
                $fi = Get-Item -LiteralPath $cur.Path -Force -ErrorAction Stop
                if ($fi.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
                if ($fi.Length -gt 8MB) { continue }
            } catch { continue }
            $filesRead++
            $pe = Get-PeInfo $cur.Path
            foreach ($imp in $pe.Imports) {
                $il = $imp.ToLowerInvariant()
                if ($cur.Depth -eq 0) { $null = $directImp.Add($il) } else { $null = $localDepImp.Add($il) }
            }
            foreach ($imp in $pe.DelayImports) {
                $il = $imp.ToLowerInvariant()
                if ($cur.Depth -eq 0) { $null = $delayImp.Add($il) } else { $null = $localDepImp.Add($il) }
            }
            if ($cur.Depth -lt 4 -and $exeDir) {
                foreach ($imp in ($pe.Imports + $pe.DelayImports)) {
                    if ($imp -notmatch '\.dll$') { continue }
                    $sib = Join-Path $exeDir $imp
                    if ((Test-Path -LiteralPath $sib -PathType Leaf) -and -not $visited.Contains($sib)) {
                        $queue.Enqueue([pscustomobject]@{ Path = $sib; Depth = $cur.Depth + 1 })
                    }
                }
            }
        }
    }

    $ranked = New-Object System.Collections.Generic.List[string]
    $addRank = {
        param([string]$nm)
        if ($nm -and ($allowed -contains $nm) -and -not $ranked.Contains($nm)) { $ranked.Add($nm) }
    }
    foreach ($n in $wikiProxies) { if (-not $conflicts.Contains($n)) { & $addRank $n } }
    foreach ($n in $allowed) { if (-not $conflicts.Contains($n) -and $directImp.Contains($n)) { & $addRank $n } }
    foreach ($n in $allowed) { if (-not $conflicts.Contains($n) -and $delayImp.Contains($n)) { & $addRank $n } }
    foreach ($n in $allowed) { if (-not $conflicts.Contains($n) -and $localDepImp.Contains($n)) { & $addRank $n } }
    foreach ($n in $wikiProxies) { & $addRank $n }
    foreach ($n in $allowed) { if ($directImp.Contains($n) -or $delayImp.Contains($n) -or $localDepImp.Contains($n)) { & $addRank $n } }

    if ($wikiProxies.Count -gt 0) {
        $nonDxgi = @($wikiProxies | Where-Object { $_ -ne 'dxgi.dll' -and -not $conflicts.Contains($_) })
        $pick = if ($nonDxgi.Count -gt 0 -and ($wikiProxies -notcontains 'dxgi.dll' -or $conflicts.Contains('dxgi.dll'))) {
            $nonDxgi[0]
        } else {
            $cleanWiki = @($wikiProxies | Where-Object { -not $conflicts.Contains($_) })
            if ($cleanWiki.Count -gt 0) { $cleanWiki[0] } else { $wikiProxies[0] }
        }
        return [pscustomobject]@{
            Proxy = $pick
            Source = 'official-wiki'
            Reason = "OptiScaler 官方兼容表推荐 $pick（可选：$($wikiProxies -join '/')）"
            Candidates = @($ranked.ToArray())
            Conflicts = @($conflicts.ToArray())
            WikiNote = $wikiNote
        }
    }

    if ($ranked.Count -gt 0) {
        $pick = $ranked[0]
        $confNote = if ($conflicts.Count -gt 0) { "（已避开同目录冲突：$($conflicts -join ',')）" } else { '' }
        return [pscustomobject]@{
            Proxy = $pick
            Source = 'pe-probe'
            Reason = "PE 导入探测推荐 $pick$confNote"
            Candidates = @($ranked.ToArray())
            Conflicts = @($conflicts.ToArray())
            WikiNote = $wikiNote
        }
    }

    return [pscustomobject]@{
        Proxy = 'dxgi.dll'
        Source = 'default'
        Reason = '默认 dxgi.dll（若加载失败可改选 winmm.dll / version.dll / d3d12.dll）'
        Candidates = @('dxgi.dll')
        Conflicts = @($conflicts.ToArray())
        WikiNote = $wikiNote
    }
}

function Test-SkipExe([string]$Name, $Compat) {
    $lower = $Name.ToLowerInvariant()
    foreach ($pat in $Compat.skip_exe_patterns) {
        if ($lower.Contains($pat.ToLowerInvariant())) { return $true }
    }
    return $false
}

function Find-GameMainExe([string]$RootDir, [string]$PreferredRel, $Compat) {
    if (-not (Test-Path -LiteralPath $RootDir -PathType Container)) { return $null }
    if ($PreferredRel) {
        $cand = Join-Path $RootDir $PreferredRel
        if ((Test-Path -LiteralPath $cand -PathType Leaf) -and -not (Test-SkipExe ([IO.Path]::GetFileName($cand)) $Compat)) {
            return (Resolve-Path -LiteralPath $cand).Path
        }
    }
    $exes = @(Get-ChildItem -LiteralPath $RootDir -Filter '*.exe' -File -Depth 4 -ErrorAction SilentlyContinue |
        Where-Object {
            $_.FullName -notmatch '\\(_CommonRedist|__Installer|DirectX|Redist|EasyAntiCheat|BattlEye|CrashReport|Intel-NR-Suite|intel-nr-universal-backup)\\' -and
            -not (Test-SkipExe $_.Name $Compat)
        })
    if (-not $exes.Count) { return $null }
    $shipping = @($exes | Where-Object { $_.Name -match '-(Win64|WinGDK)-Shipping\.exe$' } | Sort-Object Length -Descending)
    if ($shipping.Count) { return $shipping[0].FullName }
    $top = @($exes | Sort-Object @{ Expression = { $_.DirectoryName.Length }; Ascending = $true }, @{ Expression = { $_.Length }; Descending = $true })
    return $top[0].FullName
}

function Resolve-GameCoverArt([string]$Source, [string]$GameRoot, [string]$ExeDir, [string]$SteamRoot = '', [string]$SteamAppId = '', [string]$GogId = '') {
    try {
        # 1. Steam local librarycache (2:3 vertical posters first, then capsule/header)
        if ($SteamRoot -and $SteamAppId) {
            $lc = Join-Path $SteamRoot 'appcache\librarycache'
            if (Test-Path -LiteralPath $lc -PathType Container) {
                $steamCands = @(
                    (Join-Path $lc "${SteamAppId}_library_600x900_2x.jpg"),
                    (Join-Path $lc "${SteamAppId}_library_600x900.jpg"),
                    (Join-Path $lc "${SteamAppId}_library_capsule.jpg"),
                    (Join-Path $lc "$SteamAppId\library_600x900_2x.jpg"),
                    (Join-Path $lc "$SteamAppId\library_600x900.jpg"),
                    (Join-Path $lc "$SteamAppId\library_capsule.jpg"),
                    (Join-Path $lc "${SteamAppId}_header.jpg"),
                    (Join-Path $lc "$SteamAppId\header.jpg"),
                    (Join-Path $lc "${SteamAppId}_library_hero.jpg"),
                    (Join-Path $lc "$SteamAppId\library_hero.jpg")
                )
                foreach ($c in $steamCands) {
                    if (Test-Path -LiteralPath $c -PathType Leaf) { return $c }
                }
                # Steam 2025+ nested hash subfolders under librarycache/<appid>/<hash>/library_capsule.jpg
                $appSub = Join-Path $lc $SteamAppId
                if (Test-Path -LiteralPath $appSub -PathType Container) {
                    $nested = @(Get-ChildItem -LiteralPath $appSub -Recurse -File -ErrorAction SilentlyContinue |
                        Where-Object { $_.Name -match '^(library_600x900|library_capsule|header)\.(jpg|png)$' } |
                        Sort-Object { if ($_.Name -like 'library_600x900*') { 0 } elseif ($_.Name -like 'library_capsule*') { 1 } else { 2 } } |
                        Select-Object -First 1)
                    if ($nested.Count -gt 0) { return $nested[0].FullName }
                }
            }
        }
        # 2. GOG Galaxy local webcache
        if ($GogId -and $env:ProgramData) {
            $gogCache = Join-Path $env:ProgramData "GOG.com\Galaxy\webcache\$GogId"
            if (Test-Path -LiteralPath $gogCache -PathType Container) {
                $gImg = Get-ChildItem -LiteralPath $gogCache -Recurse -File -ErrorAction SilentlyContinue |
                    Where-Object { $_.Extension -in '.jpg', '.jpeg', '.png' -and $_.Length -ge 8192 } |
                    Sort-Object Length -Descending | Select-Object -First 1
                if ($gImg) { return $gImg.FullName }
            }
        }
        # 3. Xbox / Store AppxManifest.xml logo or local Splash/Cover image in game root
        foreach ($root in @($GameRoot, $ExeDir)) {
            if (-not $root -or -not (Test-Path -LiteralPath $root -PathType Container)) { continue }
            $appx = Join-Path $root 'AppxManifest.xml'
            if (Test-Path -LiteralPath $appx -PathType Leaf) {
                $xmlRaw = Get-Content -Raw -LiteralPath $appx -Encoding UTF8 -ErrorAction SilentlyContinue
                foreach ($rx in @('Square150x150Logo="([^"]+)"', 'Square44x44Logo="([^"]+)"', '<Logo>([^<]+)</Logo>', 'SplashScreen\s+Image="([^"]+)"')) {
                    if ($xmlRaw -match $rx) {
                        $logoPath = Join-Path $root ($Matches[1].Replace('/', '\'))
                        if (Test-Path -LiteralPath $logoPath -PathType Leaf) { return $logoPath }
                    }
                }
            }
            foreach ($rel in @('cover.jpg', 'cover.png', 'poster.jpg', 'poster.png', 'Splash.bmp', 'Content\Splash\Splash.bmp', 'Content\Splash\Splash.png', 'Engine\Content\Splash\Splash.bmp')) {
                $cand = Join-Path $root $rel
                if (Test-Path -LiteralPath $cand -PathType Leaf) { return $cand }
            }
        }
    } catch {}
    return ''
}

function Read-CurrentSpoofingMode([string]$ExeDir) {
    if (-not $ExeDir) { return 'auto' }
    $hasAsi = Test-Path -LiteralPath (Join-Path $ExeDir 'plugins\AmdSpoofing.asi') -PathType Leaf
    $statePath = Join-Path $ExeDir 'intel-nr-install.json'
    if (Test-Path -LiteralPath $statePath -PathType Leaf) {
        try {
            $st = Get-Content -Raw -LiteralPath $statePath -Encoding UTF8 | ConvertFrom-Json
            if ($st.PSObject.Properties['spoofing_mode'] -and $st.spoofing_mode -in @('auto', 'enhanced-asi', 'sl-only', 'full', 'off')) {
                return [string]$st.spoofing_mode
            }
        } catch {}
    }
    $iniPath = Join-Path $ExeDir 'OptiScaler.ini'
    if (Test-Path -LiteralPath $iniPath -PathType Leaf) {
        try {
            $raw = [IO.File]::ReadAllText($iniPath)
            $sec = [regex]::Match($raw, '(?ims)^\[Spoofing\][^\r\n]*\r?\n(.*?)(?=^\[|\z)')
            if ($sec.Success) {
                $b = $sec.Groups[1].Value
                $dxgi = if ($b -match '(?im)^\s*Dxgi\s*=\s*([^\s;#]+)') { $Matches[1].ToLowerInvariant() } else { 'auto' }
                $sl = if ($b -match '(?im)^\s*StreamlineSpoofing\s*=\s*([^\s;#]+)') { $Matches[1].ToLowerInvariant() } else { 'true' }
                $reg = if ($b -match '(?im)^\s*Registry\s*=\s*([^\s;#]+)') { $Matches[1].ToLowerInvariant() } else { 'false' }
                if ($hasAsi -or $reg -eq 'true') { return 'enhanced-asi' }
                if ($dxgi -eq 'false' -and $sl -eq 'false') { return 'off' }
                if ($dxgi -eq 'false' -and $sl -eq 'true') { return 'sl-only' }
                if ($dxgi -eq 'true') { return 'full' }
                return 'auto'
            }
        } catch {}
    }
    return 'auto'
}

function Analyze-TargetProgram([string]$ExePath, [string]$DisplayName, [string]$Source, $Compat, [string]$RootOverride = '', $OfficialCache = $null, [string]$SteamRoot = '', [string]$SteamAppId = '', [string]$GogId = '') {
    $fullExe = (Resolve-Path -LiteralPath $ExePath).Path
    $exeDir = Split-Path -Parent $fullExe
    $scanRoot = if ($RootOverride -and (Test-Path -LiteralPath $RootOverride -PathType Container)) { $RootOverride } else { $exeDir }
    $exeLeaf = [IO.Path]::GetFileName($fullExe)
    $pe = Get-PeInfo $fullExe
    $bits = if ($pe.Bits) { $pe.Bits } else { 64 }

    $nearFiles = @(Get-ChildItem -LiteralPath $exeDir -Depth 2 -File -ErrorAction SilentlyContinue |
        Where-Object {
            $_.Extension -in '.dll', '.exe', '.json', '.cfg' -and
            $_.FullName -notmatch '\\(intel-nr-backups|intel-nr-universal-backup|intel-nr-legacy-cleanup-backup[^\\]*|D3D12_Optiscaler|nr-intel|reshade-shaders|Licenses|_backup_[^\\]*)\\'
        })
    $rootQuick = if ($scanRoot -ne $exeDir) {
        @(Get-ChildItem -LiteralPath $scanRoot -Depth 1 -ErrorAction SilentlyContinue)
    } else { @() }

    $modResidueFiles = if ($Compat.mod_residue_files) { @($Compat.mod_residue_files) } else { @('OptiScaler.ini', 'OptiScaler.dll', 'fakenvapi.dll', 'dlssg_to_fsr3_amd_is_better.dll', 'nrvk_bridge.dll', 'intel-nr-install.json', 'intel-nr-universal-install.txt', 'OptiReshadeFeeder.ini') }
    $hasModResidue = $false
    foreach ($mf in $modResidueFiles) {
        if ($mf -and (Test-Path -LiteralPath (Join-Path $exeDir $mf) -PathType Leaf)) {
            $hasModResidue = $true
            break
        }
    }

    $modBundledSet = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $modBundledList = if ($Compat.mod_bundled_upscaler_dlls) { @($Compat.mod_bundled_upscaler_dlls) } else { @('nvngx_dlss.dll', 'libxess.dll', 'libxess_dx11.dll', 'libxess_fg.dll', 'igxess.dll', 'amd_fidelityfx_dx12.dll', 'amd_fidelityfx_vk.dll', 'amd_fidelityfx_upscaler_dx12.dll', 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_denoiser_dx12.dll', 'amd_fidelityfx_framegeneration_dx12.dll') }
    foreach ($mb in $modBundledList) {
        if ($mb) { $null = $modBundledSet.Add($mb) }
    }

    $allDllNames = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $nativeUpscalerDlls = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    foreach ($imp in $pe.Imports) {
        $null = $allDllNames.Add($imp)
        $null = $nativeUpscalerDlls.Add($imp)
    }
    foreach ($f in $nearFiles) {
        if ($f.Extension -eq '.dll' -and $f.Name -notmatch '^(dxgi|d3d9|ReShade(32|64)|vulkan-1)\.dll$') {
            $null = $allDllNames.Add($f.Name)
            $inSubdir = -not $f.DirectoryName.Equals($exeDir, [StringComparison]::OrdinalIgnoreCase)
            if (-not $hasModResidue -or $inSubdir -or -not $modBundledSet.Contains($f.Name)) {
                $null = $nativeUpscalerDlls.Add($f.Name)
            }
        }
    }

    # Detect graphics APIs via PE imports + dynamic DX12/Vulkan runtime markers
    $apis = New-Object System.Collections.Generic.List[string]
    $impSet = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    foreach ($imp in $pe.Imports) { $null = $impSet.Add($imp) }

    $hasDynamicDx12Marker = $allDllNames.Contains('d3d12.dll') -or $allDllNames.Contains('D3D12Core.dll') -or
        $nativeUpscalerDlls.Contains('amd_fidelityfx_dx12.dll') -or
        $nativeUpscalerDlls.Contains('amd_fidelityfx_upscaler_dx12.dll') -or
        $nativeUpscalerDlls.Contains('amd_fidelityfx_framegeneration_dx12.dll') -or
        $nativeUpscalerDlls.Contains('sl.interposer.dll') -or
        $nativeUpscalerDlls.Contains('libxess_fg.dll') -or
        $nativeUpscalerDlls.Contains('nvngx_dlssg.dll')
    if ($impSet.Contains('d3d12.dll') -or $impSet.Contains('d3d12core.dll') -or $hasDynamicDx12Marker) { $apis.Add('DX12') }
    if ($impSet.Contains('vulkan-1.dll')) { $apis.Add('Vulkan') }
    if ($impSet.Contains('d3d11.dll')) { $apis.Add('DX11') }
    if ($impSet.Contains('d3d10.dll') -or $impSet.Contains('d3d10_1.dll')) { $apis.Add('DX10') }
    if ($impSet.Contains('d3d9.dll')) { $apis.Add('DX9') }
    if ($impSet.Contains('opengl32.dll')) { $apis.Add('OpenGL') }
    if (-not $apis.Contains('Vulkan') -and $nativeUpscalerDlls.Contains('amd_fidelityfx_vk.dll')) { $apis.Add('Vulkan') }
    if (-not $apis.Count -and $impSet.Contains('dxgi.dll')) { $apis.Add('DX11/DX12') }
    $apiText = if ($apis.Count) { ($apis -join '/') + " (${bits}位)" } else { "未知 (${bits}位)" }

    # Detect native upscalers (for OptiScaler Route 1 compatibility)
    $upscalers = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    foreach ($u in $Compat.upscaler_dlls) {
        if ($nativeUpscalerDlls.Contains($u.pattern)) { $null = $upscalers.Add($u.label) }
    }
    $upscalerText = if ($upscalers.Count) { ($upscalers -join '+') } else { '无' }

    # Detect anti-cheat
    $acHits = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    foreach ($item in ($nearFiles + $rootQuick)) {
        foreach ($pat in $Compat.anti_cheat_patterns) {
            if ($item.Name -like "*$pat*") { $null = $acHits.Add($pat) }
        }
    }
    $hasAc = ($acHits.Count -gt 0)
    $acText = if ($hasAc) { ($acHits -join ', ') } else { '未检出' }

    $isVideo = $false
    foreach ($vp in $Compat.video_players) {
        if ($exeLeaf -ieq $vp) { $isVideo = $true; break }
    }

    # Check current install status
    $installState = '未安装'
    $installedRoute = ''
    $manifest = Join-Path $exeDir 'intel-nr-universal-install.txt'
    $stateFile = Join-Path $exeDir 'intel-nr-install.json'
    $isManualNr = $false
    if (Test-Path -LiteralPath $manifest -PathType Leaf) {
        $installState = '已安装'
        if (Test-Path -LiteralPath $stateFile -PathType Leaf) {
            try {
                $st = Get-Content -Raw -LiteralPath $stateFile | ConvertFrom-Json
                if ($st.route) {
                    $installedRoute = [string]$st.route
                    if ($installedRoute -in 'reshade-native', 'vulkan-native', 'dx9-native') {
                        $installedRoute = $installedRoute -replace '-native$', ''
                    } elseif ($installedRoute -in 'reshade', 'vulkan', 'dx9' -and
                        ($st.presenter -eq 'optihost-legacy' -or
                         (Test-Path -LiteralPath (Join-Path $exeDir 'Intel-NR-Suite\OptiHost.exe') -PathType Leaf))) {
                        $installedRoute += '-legacy'
                    }
                    $installState = "已安装 ($installedRoute)"
                }
            } catch { }
        }
    } elseif ($hasModResidue) {
        $hasManualBridge = (Test-Path -LiteralPath (Join-Path $exeDir 'nrvk_bridge.dll') -PathType Leaf) -and
            ((Test-Path -LiteralPath (Join-Path $exeDir 'nr-intel\full\ptl.zebin') -PathType Leaf) -or
             (Test-Path -LiteralPath (Join-Path $exeDir 'OptiScaler\nr-intel\full\ptl.zebin') -PathType Leaf))
        if ($hasManualBridge) {
            $isManualNr = $true
            $installState = '手动部署 NR'
        } else {
            $installState = '含外部/旧Mod'
        }
    }

    $matchedRule = Get-GameRuleByExe $Compat ([IO.Path]::GetFileNameWithoutExtension($fullExe))
    $genericSubdirs = @('bin', 'binaries', 'x64', 'x86', 'win64', 'win64r', 'win64rh', 'win32', 'x64_dx12', 'shipping', 'retail', 'engine')
    $name = $DisplayName
    if ($matchedRule -and $matchedRule.PSObject.Properties['display_name'] -and $matchedRule.display_name) {
        $name = [string]$matchedRule.display_name
    } elseif (-not $name -or ($genericSubdirs -contains $name.ToLowerInvariant())) {
        $curDir = $exeDir
        $picked = ''
        for ($up = 0; $up -lt 5 -and $curDir; $up++) {
            $leaf = Split-Path -Leaf $curDir
            if ($leaf -and ($genericSubdirs -notcontains $leaf.ToLowerInvariant()) -and ($leaf -notmatch '^[A-Za-z]:\\?$')) {
                $picked = $leaf
                break
            }
            $curDir = Split-Path -Parent $curDir
        }
        $name = if ($picked) { $picked } else { [IO.Path]::GetFileNameWithoutExtension($fullExe) }
    }
    $exeStem = [IO.Path]::GetFileNameWithoutExtension($fullExe)
    $lookupKeys = New-Object System.Collections.Generic.List[string]
    foreach ($k in @(Get-GameLookupKeys $name)) { $lookupKeys.Add([string]$k) }
    if ($name -notmatch '(?i)\b(bonus content|soundtrack|artbook|sdk|modkit|dedicated server)\b') {
        foreach ($k in @(Get-GameLookupKeys $exeStem)) {
            $sk = [string]$k
            if ($lookupKeys -notcontains $sk) { $lookupKeys.Add($sk) }
        }
    }

    $optiEntry = $null
    $rsEntry = $null
    if ($OfficialCache) {
        foreach ($k in $lookupKeys) {
            if (-not $optiEntry -and $OfficialCache.OptiScaler.ContainsKey($k)) { $optiEntry = $OfficialCache.OptiScaler[$k] }
            if (-not $rsEntry -and $OfficialCache.ReShade.ContainsKey($k)) { $rsEntry = $OfficialCache.ReShade[$k] }
        }
    }

    if ($rsEntry -and $rsEntry.avoid) {
        $null = $acHits.Add("ReShade官网:$($rsEntry.status)")
    }
    if ($optiEntry -and $optiEntry.has_ac) {
        $null = $acHits.Add('OptiScaler官网:反作弊拦截')
    }
    $hasAc = ($acHits.Count -gt 0)
    $acText = if ($hasAc) { ($acHits -join ', ') } else { '未检出' }

    # Apply OptiScaler & ReShade official docs + anti-residue local detection
    $recRoute = 'reshade'
    $reason = '默认 ReShade 转发至统一 DX12 Presenter'
    $apiSuggestedRoute = 'capture'
    if ($apis.Contains('Vulkan') -and -not $apis.Contains('DX12')) { $apiSuggestedRoute = 'vulkan' }
    elseif ($apis.Contains('DX9') -and -not $apis.Contains('DX12') -and -not $apis.Contains('DX11') -and -not $apis.Contains('DX10')) { $apiSuggestedRoute = 'dx9' }
    elseif ($apis.Contains('DX12') -or $apis.Contains('DX11') -or $apis.Contains('DX10') -or $apis.Contains('DX11/DX12')) { $apiSuggestedRoute = 'reshade' }
    elseif ($rsEntry -and $rsEntry.api) {
        if ($rsEntry.api -match 'Direct3D 9') { $apiSuggestedRoute = 'dx9' }
        elseif ($rsEntry.api -match 'Vulkan') { $apiSuggestedRoute = 'vulkan' }
        elseif ($rsEntry.api -match 'Direct3D 10|Direct3D 11|Direct3D 12') { $apiSuggestedRoute = 'reshade' }
    }

    if ($hasAc) {
        $recRoute = 'capture'
        $reason = "高风险 ($acText)！推荐外部捕获（零注入防封；可手动改路线强装）"
    } elseif ($isVideo) {
        $recRoute = 'reshade'
        $reason = '视频播放器首选 ReShade（1:1 节奏 + HDR10 PQ）'
    } elseif ($optiEntry -and $optiEntry.status -eq 'ok' -and $bits -eq 64) {
        $recRoute = 'optiscaler'
        if ($optiEntry.inputs) {
            if ($upscalerText -eq '无') { $upscalerText = "$($optiEntry.inputs) (官网)" }
            $reason = "[OptiScaler官网 ✅] 原生支持 $($optiEntry.inputs)"
        } else {
            $reason = '[OptiScaler官网 ✅] 已收录兼容'
        }
        if ($optiEntry.note) { $reason += " | $($optiEntry.note)" }
    } elseif ($optiEntry -and $optiEntry.status -eq 'no') {
        if ($rsEntry -and -not $rsEntry.avoid -and $rsEntry.status -in 'Perfect', 'Good') {
            $recRoute = $apiSuggestedRoute
            $reason = "[OptiScaler官网 ❌ -> ReShade官网 $($rsEntry.status)] $($optiEntry.note)"
        } else {
            $recRoute = 'capture'
            $reason = "[OptiScaler官网 ❌] $($optiEntry.note)"
        }
    } elseif ($bits -eq 64 -and ($apis.Contains('DX12') -or $apis.Contains('DX11/DX12')) -and $upscalers.Count -gt 0) {
        $recRoute = 'optiscaler'
        $reason = "[官网未收录·本地原生检测] 64位 DX12 自带 $upscalerText，兼容原生 OptiScaler"
    } elseif ($rsEntry) {
        if ($rsEntry.status -in 'Bad', 'Unplayable') {
            $recRoute = 'capture'
            $reason = "[ReShade官网: $($rsEntry.status)] 推荐外部捕获（OBS/WGC）"
        } else {
            $recRoute = $apiSuggestedRoute
            $reason = "[ReShade官网: $($rsEntry.status) / $($rsEntry.api)] 推荐 $recRoute"
        }
        if ($rsEntry.note) { $reason += " | $($rsEntry.note)" }
    } elseif ($apis.Contains('Vulkan') -and -not $apis.Contains('DX12')) {
        $recRoute = 'vulkan'
        $reason = '[OptiScaler未收录·ReShade官方API规则] 原生 Vulkan，推荐 ReShade Vulkan Layer'
    } elseif ($apis.Contains('DX9') -and -not $apis.Contains('DX12') -and -not $apis.Contains('DX11') -and -not $apis.Contains('DX10')) {
        $recRoute = 'dx9'
        $reason = "[OptiScaler未收录·ReShade官方API规则] DX9 (${bits}位)，推荐 DXVK + Vulkan Layer"
    } elseif ($apis.Contains('DX12') -or $apis.Contains('DX11') -or $apis.Contains('DX10') -or $apis.Contains('DX11/DX12')) {
        $recRoute = 'reshade'
        $prefix = if ($OfficialCache) { '[OptiScaler未收录·ReShade官方API规则]' } else { '[本地防残留检测·未同步官网库]' }
        $reason = "$prefix 无原生超分，推荐 ReShade (${bits}位) 与统一 DX12 Presenter"
    } elseif ($apis.Contains('OpenGL')) {
        $recRoute = 'capture'
        $reason = '[ReShade官方API规则] OpenGL 推荐外部捕获（OBS/WGC + 统一 DX12 Presenter）'
    } else {
        $recRoute = 'capture'
        $reason = '未明确图形接口，推荐外部捕获免注入试跑'
    }

    if (-not $hasAc) {
        foreach ($sr in $Compat.special_rules) {
            if ($exeLeaf -ieq $sr.exe) {
                $recRoute = $sr.route
                $reason = $sr.note
                break
            }
        }
    }

    $proxyRec = Resolve-OptiProxyRecommendation $fullExe 'auto' $Compat $OfficialCache $name
    $coverPath = Resolve-GameCoverArt -Source $Source -GameRoot $scanRoot -ExeDir $exeDir -SteamRoot $SteamRoot -SteamAppId $SteamAppId -GogId $GogId
    $curSpoof = Read-CurrentSpoofingMode $exeDir
    $hasAsi = Test-Path -LiteralPath (Join-Path $exeDir 'plugins\AmdSpoofing.asi') -PathType Leaf

    return [pscustomobject]@{
        Name = $name
        Source = $Source
        Bits = $bits
        ApiText = $apiText
        UpscalerText = $upscalerText
        AntiCheatText = $acText
        HasAntiCheat = $hasAc
        IsVideo = $isVideo
        RecommendedRoute = $recRoute
        ReProfile = Resolve-ReEngineProfile ([IO.Path]::GetFileNameWithoutExtension($fullExe)) $Compat
        RecommendReason = $reason
        RecommendedProxy = $proxyRec.Proxy
        ProxySource = $proxyRec.Source
        ProxyReason = $proxyRec.Reason
        ProxyConflicts = @($proxyRec.Conflicts)
        InstallState = $installState
        InstalledRoute = $installedRoute
        IsManualNr = $isManualNr
        CurrentSpoofingMode = $curSpoof
        HasAsiInstalled = $hasAsi
        CoverPath = $coverPath
        SteamAppId = $SteamAppId
        ExePath = $fullExe
        GameDir = $exeDir
    }
}

function Get-SteamLibraryFolders([string]$SteamRoot) {
    $libs = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    $sa = Join-Path $SteamRoot 'steamapps'
    if (Test-Path -LiteralPath $sa -PathType Container) { $null = $libs.Add($sa) }
    $vdf = Join-Path $sa 'libraryfolders.vdf'
    if (Test-Path -LiteralPath $vdf -PathType Leaf) {
        foreach ($line in Get-Content -LiteralPath $vdf -Encoding UTF8 -ErrorAction SilentlyContinue) {
            if ($line -match '^\s*"(?:path|\d+)"\s+"([^"]+)"\s*$') {
                $p = $Matches[1].Replace('\\', '\')
                $libSa = Join-Path $p 'steamapps'
                if (Test-Path -LiteralPath $libSa -PathType Container) { $null = $libs.Add($libSa) }
            }
        }
    }
    return @($libs)
}

function Scan-InstalledTargets([string]$PackageRoot, [string[]]$CustomPaths = @()) {
    $compat = Load-CompatRules $PackageRoot
    $officialCache = Load-OfficialCompatCache $PackageRoot
    $results = New-Object System.Collections.Generic.List[object]
    $seenExe = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)

    $addCandidate = {
        param([string]$exe, [string]$title, [string]$src, [string]$rootDir, [string]$stRoot = '', [string]$stAppId = '', [string]$gogId = '')
        if (-not $exe -or -not (Test-Path -LiteralPath $exe -PathType Leaf)) { return }
        $norm = (Resolve-Path -LiteralPath $exe).Path
        if (-not $seenExe.Add($norm)) { return }
        $results.Add((Analyze-TargetProgram -ExePath $norm -DisplayName $title -Source $src -Compat $compat -RootOverride $rootDir -OfficialCache $officialCache -SteamRoot $stRoot -SteamAppId $stAppId -GogId $gogId))
    }

    # 1. Steam libraries
    $steamRoots = New-Object System.Collections.Generic.HashSet[string]([StringComparer]::OrdinalIgnoreCase)
    foreach ($regPath in @(
        'Registry::HKEY_CURRENT_USER\Software\Valve\Steam',
        'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Valve\Steam',
        'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\Valve\Steam'
    )) {
        try {
            $props = Get-ItemProperty -LiteralPath $regPath -ErrorAction Stop
            foreach ($propName in @('SteamPath', 'InstallPath')) {
                $val = $props.$propName
                if ($val -and (Test-Path -LiteralPath $val -PathType Container)) { $null = $steamRoots.Add($val.Replace('/', '\')) }
            }
        } catch { }
    }
    foreach ($sr in $steamRoots) {
        foreach ($lib in Get-SteamLibraryFolders $sr) {
            foreach ($acf in Get-ChildItem -LiteralPath $lib -Filter 'appmanifest_*.acf' -File -ErrorAction SilentlyContinue) {
                $raw = Get-Content -Raw -LiteralPath $acf.FullName -Encoding UTF8 -ErrorAction SilentlyContinue
                if (-not $raw) { continue }
                $appid = if ($raw -match '"appid"\s+"(\d+)"') { $Matches[1] } else { '' }
                if ($appid -in @('228980', '1070560', '1391110', '1493710', '1628350', '1826330')) { continue } # Steamworks Common Redist / Proton
                $name = if ($raw -match '"name"\s+"([^"]+)"') { $Matches[1] } else { '' }
                $dir = if ($raw -match '"installdir"\s+"([^"]+)"') { $Matches[1] } else { '' }
                if (-not $dir) { continue }
                $gameRoot = Join-Path $lib (Join-Path 'common' $dir)
                $exe = Find-GameMainExe -RootDir $gameRoot -PreferredRel '' -Compat $compat
                if ($exe) { & $addCandidate $exe $name 'Steam' $gameRoot $sr $appid '' }
            }
        }
    }

    # 2. Epic Games manifests
    if ($env:ProgramData) {
        $epicDir = Join-Path $env:ProgramData 'Epic\EpicGamesLauncher\Data\Manifests'
        if (Test-Path -LiteralPath $epicDir -PathType Container) {
            foreach ($item in Get-ChildItem -LiteralPath $epicDir -Filter '*.item' -File -ErrorAction SilentlyContinue) {
                try {
                    $m = Get-Content -Raw -LiteralPath $item.FullName -Encoding UTF8 | ConvertFrom-Json
                    if ($m.InstallLocation -and (Test-Path -LiteralPath $m.InstallLocation -PathType Container)) {
                        $exe = Find-GameMainExe -RootDir $m.InstallLocation -PreferredRel $m.LaunchExecutable -Compat $compat
                        if ($exe) { & $addCandidate $exe $m.DisplayName 'Epic' $m.InstallLocation }
                    }
                } catch { }
            }
        }
    }

    # 3. GOG Galaxy registry entries
    try {
        $gogRoot = 'Registry::HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\GOG.com\Games'
        if (Test-Path -LiteralPath $gogRoot) {
            foreach ($k in Get-ChildItem -LiteralPath $gogRoot -ErrorAction SilentlyContinue) {
                $p = Get-ItemProperty -LiteralPath $k.PSPath -ErrorAction SilentlyContinue
                if ($p.path -and (Test-Path -LiteralPath $p.path -PathType Container)) {
                    $exe = if ($p.exe -and (Test-Path -LiteralPath $p.exe -PathType Leaf)) { $p.exe } else { Find-GameMainExe -RootDir $p.path -PreferredRel '' -Compat $compat }
                    if ($exe) { & $addCandidate $exe $p.gameName 'GOG' $p.path '' '' ([string]$k.PSChildName) }
                }
            }
        }
    } catch { }

    # 4. Known local video players (ReShade Route 2 preferred)
    $playerCandidates = New-Object System.Collections.Generic.List[string]
    foreach ($base in @($env:ProgramFiles, ${env:ProgramFiles(x86)}, $env:LOCALAPPDATA)) {
        if (-not $base) { continue }
        foreach ($rel in @(
            'MPC-HC\mpc-hc64.exe', 'MPC-HC\mpc-hc.exe',
            'DAUM\PotPlayer\PotPlayerMini64.exe', 'DAUM\PotPlayer\PotPlayerMini.exe',
            'PotPlayer\PotPlayerMini64.exe', 'mpv\mpv.exe'
        )) {
            $playerCandidates.Add((Join-Path $base $rel))
        }
    }
    foreach ($pname in $compat.video_players) {
        foreach ($hive in @('HKEY_LOCAL_MACHINE', 'HKEY_CURRENT_USER')) {
            $appKey = "Registry::$hive\SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\$pname"
            try {
                if (Test-Path -LiteralPath $appKey) {
                    $val = (Get-ItemProperty -LiteralPath $appKey -ErrorAction Stop).'(default)'
                    if ($val) {
                        $rawPath = [string]$val
                        if ($rawPath -match '^\s*"([^"]+)"') { $rawPath = $Matches[1] }
                        else { $rawPath = $rawPath.Trim().Trim('"').Trim() }
                        if (-not [string]::IsNullOrWhiteSpace($rawPath)) { $playerCandidates.Add($rawPath) }
                    }
                }
            } catch { }
        }
    }
    foreach ($pc in $playerCandidates) {
        try {
            if (Test-Path -LiteralPath $pc -PathType Leaf) {
                $label = [IO.Path]::GetFileNameWithoutExtension($pc)
                & $addCandidate $pc "$label (播放器)" '本地播放器' (Split-Path -Parent $pc)
            }
        } catch { }
    }

    # 5. User-added custom paths
    foreach ($cp in $CustomPaths) {
        if (-not $cp) { continue }
        if (Test-Path -LiteralPath $cp -PathType Leaf) {
            & $addCandidate $cp '' '手动添加' (Split-Path -Parent $cp)
        } elseif (Test-Path -LiteralPath $cp -PathType Container) {
            $exe = Find-GameMainExe -RootDir $cp -PreferredRel '' -Compat $compat
            if ($exe) { & $addCandidate $exe (Split-Path -Leaf $cp) '手动添加' $cp }
        }
    }

    return @($results | Sort-Object @{ Expression = { $_.InstallState -like '已安装*' }; Descending = $true }, Source, Name)
}


function Resolve-NrBackendProfile(
    [string]$PackageRoot,
    [ValidateSet('auto', 'default', 'b390')][string]$Preference = 'auto',
    [object[]]$Adapters
) {
    if ($Preference -eq 'default') { return 'default' }
    foreach ($profile in 'full', 'small') {
        foreach ($name in 'ptl.zebin', 'nrvk_bridge.dll') {
            if (-not (Test-Path -LiteralPath (Join-Path $PackageRoot "nr-intel\b390\$profile\$name") -PathType Leaf)) {
                if ($Preference -eq 'b390') { Write-Warning 'B390 payload is incomplete. Using the standard NR backend.' }
                return 'default'
            }
        }
    }
    if ($Preference -eq 'b390') { return 'b390' }
    if (-not $PSBoundParameters.ContainsKey('Adapters')) {
        try { $Adapters = @(Get-CimInstance Win32_VideoController -ErrorAction Stop) }
        catch { return 'default' }
    }
    $intel = @($Adapters | Where-Object { $_.ConfigManagerErrorCode -eq 0 -and $_.PNPDeviceID -match '^PCI\\VEN_8086&DEV_' })
    $b390Id = '^PCI\\VEN_8086&DEV_B0[0-9A-F]{2}(?:&|$)'
    # Match the entire Panther Lake (0xB0xx) family used by the B390 C++ runtime;
    # fall back to default only when mixed with non-B0xx Intel PCI GPUs (e.g. BMG eGPU).
    if (($intel.PNPDeviceID -match $b390Id) -and -not ($intel.PNPDeviceID -notmatch $b390Id)) { return 'b390' }
    return 'default'
}
