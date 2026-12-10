[CmdletBinding()]
param([string]$OutDir)
$ErrorActionPreference = 'Stop'
$base = $PSScriptRoot
$src = Join-Path $base 'src'
if (-not $OutDir) { $OutDir = Join-Path $base 'out' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$obj = Join-Path $OutDir 'obj'
New-Item -ItemType Directory -Force -Path $obj | Out-Null

$fw = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319'
$csc = Join-Path $fw 'csc.exe'
$wpf = Join-Path $fw 'WPF'
foreach ($need in @($csc, (Join-Path $wpf 'PresentationFramework.dll'))) {
    if (-not (Test-Path -LiteralPath $need)) { throw "Missing dependency: $need" }
}

$exe = Join-Path $OutDir 'IntelNR.Launcher.exe'
$csFiles = @(
    'Program.cs', 'Protocol.cs', 'WorkerClient.cs', 'GamePaths.cs',
    'DialogTheme.cs', 'FolderGameScanner.cs', 'ProxyRecommendations.cs',
    'LauncherTheme.cs', 'IniProfiles.cs', 'LocalArtwork.cs', 'MainWindow.cs'
) | ForEach-Object { Join-Path $src $_ }

$refs = @(
    (Join-Path $fw 'mscorlib.dll'),
    (Join-Path $fw 'System.dll'),
    (Join-Path $fw 'System.Core.dll'),
    (Join-Path $fw 'System.Runtime.Serialization.dll'),
    (Join-Path $fw 'System.Xaml.dll'),
    (Join-Path $wpf 'WindowsBase.dll'),
    (Join-Path $wpf 'PresentationCore.dll'),
    (Join-Path $wpf 'PresentationFramework.dll'),
    (Join-Path $fw 'System.Drawing.dll'),
    (Join-Path $fw 'System.Windows.Forms.dll'),
    (Join-Path $fw 'System.IO.Compression.dll'),
    (Join-Path $fw 'System.IO.Compression.FileSystem.dll')
)

$res = @(
    "/resource:`"$(Join-Path $src 'App.xaml')`",OptScalerNR.Launcher.App.xaml",
    "/resource:`"$(Join-Path $src 'MainWindow.xaml')`",OptScalerNR.Launcher.MainWindow.xaml",
    "/resource:`"$(Join-Path $src 'DialogTheme.xaml')`",OptScalerNR.Launcher.DialogTheme.xaml",
    "/resource:`"$(Join-Path $base 'assets\compatibility\proxy-profiles.json')`",OptScalerNR.Launcher.proxy-profiles.json"
)

$rsp = Join-Path $obj 'csc.rsp'
$lines = @(
    '/nologo',
    '/t:winexe',
    '/platform:x64',
    '/optimize+',
    '/debug:pdbonly',
    "/out:`"$exe`"",
    "/win32manifest:`"$(Join-Path $src 'app.manifest')`"",
    '/define:TRACE'
)
$lines += $refs | ForEach-Object { "/r:`"$_`"" }
$lines += $res
$lines += $csFiles | ForEach-Object { "`"$_`"" }
Set-Content -LiteralPath $rsp -Value $lines -Encoding ASCII

& $csc "@$rsp"
if ($LASTEXITCODE -ne 0) { throw "csc failed: $LASTEXITCODE" }
if (-not (Test-Path -LiteralPath $exe)) { throw 'IntelNR.Launcher.exe not produced' }

foreach ($script in @('intel-worker.ps1','library-scan.ps1','proxy-probe.ps1','xess-compat.ps1','Setup-Console.ps1','Setup.bat')) {
    Copy-Item -LiteralPath (Join-Path $base "scripts\$script") -Destination $OutDir -Force
}
New-Item -ItemType Directory -Force -Path (Join-Path $OutDir 'assets\plugins') | Out-Null
Copy-Item -LiteralPath (Join-Path $base 'assets\plugins\OptiPatcher.asi') -Destination (Join-Path $OutDir 'assets\plugins\OptiPatcher.asi') -Force
Write-Output ("BUILD_LAUNCHER_OK exe=$exe bytes=$((Get-Item -LiteralPath $exe).Length)")
