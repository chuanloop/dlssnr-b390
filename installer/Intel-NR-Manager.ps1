param(
    [switch]$SelfTestXaml,
    [string]$SelfTestBundle = '',
    [switch]$SelfTestPlayerSetup
)

$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot

Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase, System.Windows.Forms, System.Drawing

if (-not $SelfTestXaml -and (-not (Test-Path -LiteralPath (Join-Path $here 'deps\model-files.json') -PathType Leaf) -or -not (Test-Path -LiteralPath (Join-Path $here 'host') -PathType Container))) {
    $relCmd = Join-Path (Split-Path -Parent $here) 'release\Intel-NR-Suite\Intel-NR-Manager.cmd'
    $hint = if (Test-Path -LiteralPath $relCmd -PathType Leaf) { "`n`n请改为启动已打包目录：`n$relCmd" } else { "`n`n请先运行打包脚本生成 release 目录，或解压发布包后启动。" }
    [System.Windows.MessageBox]::Show("当前打开的是源码模板目录（缺少 deps\model-files.json 或 host 运行时），无法直接导入依赖或安装游戏。$hint", '启动目录错误', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Warning) | Out-Null
    exit 1
}

try {
. (Join-Path $here 'Game-Scanner.ps1')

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

function Get-LocalPeVersion([string]$path) {
    if (-not $path -or -not (Test-Path -LiteralPath $path -PathType Leaf)) { return $null }
    try {
        $vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($path)
        $ver = [version]::new($vi.FileMajorPart, $vi.FileMinorPart, $vi.FileBuildPart, $vi.FilePrivatePart)
        if ($ver -gt ([version]::new(0, 0, 0, 0))) { return $ver }
    } catch {}
    return $null
}

$script:coverCache = @{}
$script:iconCache = @{}

function Load-CoverBitmap([string]$path) {
    if (-not $path -or -not (Test-Path -LiteralPath $path -PathType Leaf)) { return $null }
    if ($script:coverCache.ContainsKey($path)) { return $script:coverCache[$path] }
    try {
        $bi = New-Object System.Windows.Media.Imaging.BitmapImage
        $bi.BeginInit()
        $bi.UriSource = New-Object System.Uri($path, [System.UriKind]::Absolute)
        $bi.DecodePixelWidth = 260
        $bi.CacheOption = [System.Windows.Media.Imaging.BitmapCacheOption]::OnLoad
        $bi.EndInit()
        $bi.Freeze()
        $script:coverCache[$path] = $bi
        return $bi
    } catch {
        $script:coverCache[$path] = $null
        return $null
    }
}

function Load-ExeIconBitmap([string]$exePath) {
    if (-not $exePath -or -not (Test-Path -LiteralPath $exePath -PathType Leaf)) { return $null }
    if ($script:iconCache.ContainsKey($exePath)) { return $script:iconCache[$exePath] }
    try {
        $ico = [System.Drawing.Icon]::ExtractAssociatedIcon($exePath)
        if ($ico) {
            try {
                $src = [System.Windows.Interop.Imaging]::CreateBitmapSourceFromHIcon(
                    $ico.Handle,
                    [System.Windows.Int32Rect]::Empty,
                    [System.Windows.Media.Imaging.BitmapSizeOptions]::FromEmptyOptions()
                )
                $src.Freeze()
                $script:iconCache[$exePath] = $src
                return $src
            } finally {
                $ico.Dispose()
            }
        }
    } catch {}
    $script:iconCache[$exePath] = $null
    return $null
}

$xaml = @'
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        Title="Intel Arc B390 神经渲染套件 (intel-nr-b390-v1.0.2)"
        Width="1220" Height="780" MinWidth="1020" MinHeight="640"
        WindowStartupLocation="CenterScreen"
        Background="#0C0F14" Foreground="#E6ECF5"
        FontFamily="Microsoft YaHei UI, Segoe UI">
    <Window.Resources>
        <Style TargetType="Button">
            <Setter Property="Background" Value="#1A2130"/>
            <Setter Property="Foreground" Value="#DCE4F0"/>
            <Setter Property="BorderBrush" Value="#2A3548"/>
            <Setter Property="BorderThickness" Value="1"/>
            <Setter Property="Padding" Value="10,5"/>
            <Setter Property="FontSize" Value="12"/>
            <Setter Property="Cursor" Value="Hand"/>
            <Setter Property="Template">
                <Setter.Value>
                    <ControlTemplate TargetType="Button">
                        <Border x:Name="bd" Background="{TemplateBinding Background}" BorderBrush="{TemplateBinding BorderBrush}"
                                BorderThickness="{TemplateBinding BorderThickness}" CornerRadius="6" Padding="{TemplateBinding Padding}">
                            <ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center"/>
                        </Border>
                        <ControlTemplate.Triggers>
                            <Trigger Property="IsMouseOver" Value="True">
                                <Setter TargetName="bd" Property="Background" Value="#253046"/>
                                <Setter TargetName="bd" Property="BorderBrush" Value="#3D4E6B"/>
                            </Trigger>
                            <Trigger Property="IsEnabled" Value="False">
                                <Setter Property="Opacity" Value="0.4"/>
                            </Trigger>
                        </ControlTemplate.Triggers>
                    </ControlTemplate>
                </Setter.Value>
            </Setter>
        </Style>
        <Style x:Key="AccentBtn" TargetType="Button" BasedOn="{StaticResource {x:Type Button}}">
            <Setter Property="Background" Value="#0A84FF"/>
            <Setter Property="BorderBrush" Value="#389BFF"/>
            <Setter Property="Foreground" Value="#FFFFFF"/>
            <Setter Property="FontWeight" Value="SemiBold"/>
            <Setter Property="Template">
                <Setter.Value>
                    <ControlTemplate TargetType="Button">
                        <Border x:Name="bd" Background="{TemplateBinding Background}" BorderBrush="{TemplateBinding BorderBrush}"
                                BorderThickness="{TemplateBinding BorderThickness}" CornerRadius="6" Padding="{TemplateBinding Padding}">
                            <ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center"/>
                        </Border>
                        <ControlTemplate.Triggers>
                            <Trigger Property="IsMouseOver" Value="True">
                                <Setter TargetName="bd" Property="Background" Value="#2693FF"/>
                            </Trigger>
                            <Trigger Property="IsEnabled" Value="False">
                                <Setter Property="Opacity" Value="0.4"/>
                            </Trigger>
                        </ControlTemplate.Triggers>
                    </ControlTemplate>
                </Setter.Value>
            </Setter>
        </Style>
        <Style x:Key="DangerBtn" TargetType="Button" BasedOn="{StaticResource {x:Type Button}}">
            <Setter Property="Background" Value="#3A1B22"/>
            <Setter Property="BorderBrush" Value="#692E3A"/>
            <Setter Property="Foreground" Value="#FCA5A5"/>
        </Style>
        <Style x:Key="RailBtn" TargetType="Button">
            <Setter Property="Background" Value="Transparent"/>
            <Setter Property="Foreground" Value="#8E9BB0"/>
            <Setter Property="BorderThickness" Value="0"/>
            <Setter Property="Width" Value="56"/>
            <Setter Property="Height" Value="52"/>
            <Setter Property="Margin" Value="0,4"/>
            <Setter Property="Cursor" Value="Hand"/>
            <Setter Property="Template">
                <Setter.Value>
                    <ControlTemplate TargetType="Button">
                        <Border x:Name="bd" Background="{TemplateBinding Background}" CornerRadius="10" Padding="4">
                            <ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center"/>
                        </Border>
                        <ControlTemplate.Triggers>
                            <Trigger Property="IsMouseOver" Value="True">
                                <Setter TargetName="bd" Property="Background" Value="#192130"/>
                                <Setter Property="Foreground" Value="#FFFFFF"/>
                            </Trigger>
                        </ControlTemplate.Triggers>
                    </ControlTemplate>
                </Setter.Value>
            </Setter>
        </Style>
        <Style x:Key="FilterPill" TargetType="Button" BasedOn="{StaticResource {x:Type Button}}">
            <Setter Property="Background" Value="#141A24"/>
            <Setter Property="BorderBrush" Value="#232D3F"/>
            <Setter Property="Foreground" Value="#9AA8BE"/>
            <Setter Property="Padding" Value="10,4"/>
            <Setter Property="Margin" Value="0,0,6,0"/>
        </Style>
        <Style TargetType="TextBox">
            <Setter Property="Background" Value="#131924"/>
            <Setter Property="Foreground" Value="#E6ECF5"/>
            <Setter Property="BorderBrush" Value="#273245"/>
            <Setter Property="BorderThickness" Value="1"/>
            <Setter Property="Padding" Value="8,5"/>
            <Setter Property="CaretBrush" Value="#E6ECF5"/>
        </Style>
        <Style TargetType="CheckBox">
            <Setter Property="Foreground" Value="#CBD5E1"/>
            <Setter Property="FontSize" Value="12"/>
            <Setter Property="VerticalContentAlignment" Value="Center"/>
        </Style>
        <Style TargetType="ComboBox">
            <Setter Property="Background" Value="#141B27"/>
            <Setter Property="Foreground" Value="#E6ECF5"/>
            <Setter Property="BorderBrush" Value="#2A364B"/>
            <Setter Property="BorderThickness" Value="1"/>
            <Setter Property="Padding" Value="8,4"/>
            <Setter Property="FontSize" Value="12"/>
            <Setter Property="Template">
                <Setter.Value>
                    <ControlTemplate TargetType="ComboBox">
                        <Grid>
                            <ToggleButton x:Name="ToggleButton" Focusable="False" ClickMode="Press"
                                          IsChecked="{Binding IsDropDownOpen, Mode=TwoWay, RelativeSource={RelativeSource TemplatedParent}}"
                                          Background="{TemplateBinding Background}" BorderBrush="{TemplateBinding BorderBrush}" BorderThickness="1">
                                <ToggleButton.Template>
                                    <ControlTemplate TargetType="ToggleButton">
                                        <Border x:Name="tbd" Background="{TemplateBinding Background}" BorderBrush="{TemplateBinding BorderBrush}"
                                                BorderThickness="{TemplateBinding BorderThickness}" CornerRadius="5">
                                            <Grid>
                                                <Grid.ColumnDefinitions>
                                                    <ColumnDefinition Width="*"/>
                                                    <ColumnDefinition Width="22"/>
                                                </Grid.ColumnDefinitions>
                                                <Path Grid.Column="1" HorizontalAlignment="Center" VerticalAlignment="Center"
                                                      Fill="#8FA1BC" Data="M 0 0 L 4 4 L 8 0 Z"/>
                                            </Grid>
                                        </Border>
                                        <ControlTemplate.Triggers>
                                            <Trigger Property="IsMouseOver" Value="True">
                                                <Setter TargetName="tbd" Property="BorderBrush" Value="#4B6285"/>
                                            </Trigger>
                                        </ControlTemplate.Triggers>
                                    </ControlTemplate>
                                </ToggleButton.Template>
                            </ToggleButton>
                            <ContentPresenter x:Name="ContentSite" IsHitTestVisible="False" Content="{TemplateBinding SelectionBoxItem}"
                                              ContentTemplate="{TemplateBinding SelectionBoxItemTemplate}"
                                              Margin="8,4,24,4" VerticalAlignment="Center" HorizontalAlignment="Left"/>
                            <Popup x:Name="Popup" Placement="Bottom" IsOpen="{TemplateBinding IsDropDownOpen}" AllowsTransparency="True" Focusable="False" PopupAnimation="Slide">
                                <Border Background="#151C29" BorderBrush="#344561" BorderThickness="1" CornerRadius="6" Margin="0,2,0,0"
                                        MinWidth="{TemplateBinding ActualWidth}" MaxHeight="{TemplateBinding MaxDropDownHeight}">
                                    <ScrollViewer Margin="2" SnapsToDevicePixels="True">
                                        <StackPanel IsItemsHost="True" KeyboardNavigation.DirectionalNavigation="Contained"/>
                                    </ScrollViewer>
                                </Border>
                            </Popup>
                        </Grid>
                        <ControlTemplate.Triggers>
                            <Trigger Property="IsEnabled" Value="False">
                                <Setter Property="Opacity" Value="0.45"/>
                            </Trigger>
                        </ControlTemplate.Triggers>
                    </ControlTemplate>
                </Setter.Value>
            </Setter>
            <Setter Property="ItemContainerStyle">
                <Setter.Value>
                    <Style TargetType="ComboBoxItem">
                        <Setter Property="Background" Value="Transparent"/>
                        <Setter Property="Foreground" Value="#DCE4F0"/>
                        <Setter Property="Padding" Value="8,5"/>
                        <Setter Property="Template">
                            <Setter.Value>
                                <ControlTemplate TargetType="ComboBoxItem">
                                    <Border x:Name="ibd" Background="{TemplateBinding Background}" Padding="{TemplateBinding Padding}" CornerRadius="4">
                                        <ContentPresenter/>
                                    </Border>
                                    <ControlTemplate.Triggers>
                                        <Trigger Property="IsHighlighted" Value="True">
                                            <Setter TargetName="ibd" Property="Background" Value="#253854"/>
                                            <Setter Property="Foreground" Value="#FFFFFF"/>
                                        </Trigger>
                                        <Trigger Property="IsSelected" Value="True">
                                            <Setter TargetName="ibd" Property="Background" Value="#0A84FF"/>
                                            <Setter Property="Foreground" Value="#FFFFFF"/>
                                        </Trigger>
                                    </ControlTemplate.Triggers>
                                </ControlTemplate>
                            </Setter.Value>
                        </Setter>
                    </Style>
                </Setter.Value>
            </Setter>
        </Style>
        <Style TargetType="DataGrid">
            <Setter Property="Background" Value="#10151F"/>
            <Setter Property="Foreground" Value="#E6ECF5"/>
            <Setter Property="BorderBrush" Value="#222C3D"/>
            <Setter Property="RowBackground" Value="#131924"/>
            <Setter Property="AlternatingRowBackground" Value="#161D2A"/>
            <Setter Property="GridLinesVisibility" Value="Horizontal"/>
            <Setter Property="HorizontalGridLinesBrush" Value="#1F2838"/>
            <Setter Property="HeadersVisibility" Value="Column"/>
            <Setter Property="AutoGenerateColumns" Value="False"/>
            <Setter Property="IsReadOnly" Value="True"/>
            <Setter Property="SelectionMode" Value="Single"/>
            <Setter Property="CanUserAddRows" Value="False"/>
        </Style>
        <Style TargetType="DataGridColumnHeader">
            <Setter Property="Background" Value="#171F2E"/>
            <Setter Property="Foreground" Value="#9FB0C9"/>
            <Setter Property="Padding" Value="10,7"/>
            <Setter Property="BorderBrush" Value="#253145"/>
            <Setter Property="BorderThickness" Value="0,0,1,1"/>
            <Setter Property="FontWeight" Value="SemiBold"/>
            <Setter Property="FontSize" Value="12"/>
        </Style>
        <Style TargetType="DataGridRow">
            <Setter Property="Padding" Value="2"/>
            <Style.Triggers>
                <Trigger Property="IsSelected" Value="True">
                    <Setter Property="Background" Value="#183A63"/>
                    <Setter Property="Foreground" Value="#FFFFFF"/>
                </Trigger>
            </Style.Triggers>
        </Style>
    </Window.Resources>

    <Grid>
        <Grid.ColumnDefinitions>
            <ColumnDefinition Width="72"/>
            <ColumnDefinition Width="*"/>
        </Grid.ColumnDefinitions>

        <!-- Left Icon Rail -->
        <Border Grid.Column="0" Background="#0F141D" BorderBrush="#1D2636" BorderThickness="0,0,1,0">
            <DockPanel LastChildFill="False" Margin="0,12,0,10">
                <StackPanel DockPanel.Dock="Top" HorizontalAlignment="Center">
                    <Border Width="38" Height="38" CornerRadius="10" Background="#0A84FF" Margin="0,0,0,14" ToolTip="Intel NR Suite">
                        <TextBlock Text="NR" FontWeight="Bold" FontSize="15" Foreground="#FFFFFF" HorizontalAlignment="Center" VerticalAlignment="Center"/>
                    </Border>
                    <Button x:Name="BtnNavGames" Style="{StaticResource RailBtn}" ToolTip="游戏库与部署">
                        <StackPanel HorizontalAlignment="Center">
                            <TextBlock Text="&#x25A6;" FontSize="18" HorizontalAlignment="Center"/>
                            <TextBlock Text="游戏" FontSize="11" Margin="0,2,0,0" HorizontalAlignment="Center"/>
                        </StackPanel>
                    </Button>
                    <Button x:Name="BtnNavDeps" Style="{StaticResource RailBtn}" ToolTip="依赖缓存中心">
                        <StackPanel HorizontalAlignment="Center">
                            <TextBlock Text="&#x25C8;" FontSize="18" HorizontalAlignment="Center"/>
                            <TextBlock Text="依赖" FontSize="11" Margin="0,2,0,0" HorizontalAlignment="Center"/>
                        </StackPanel>
                    </Button>
                    <Button x:Name="BtnNavCapture" Style="{StaticResource RailBtn}" ToolTip="外部捕获与默认设置">
                        <StackPanel HorizontalAlignment="Center">
                            <TextBlock Text="&#x25CE;" FontSize="18" HorizontalAlignment="Center"/>
                            <TextBlock Text="捕获" FontSize="11" Margin="0,2,0,0" HorizontalAlignment="Center"/>
                        </StackPanel>
                    </Button>
                    <Button x:Name="BtnNavControl" Style="{StaticResource RailBtn}" ToolTip="Presenter 控制面板">
                        <StackPanel HorizontalAlignment="Center">
                            <TextBlock Text="&#x2699;" FontSize="18" HorizontalAlignment="Center"/>
                            <TextBlock Text="控制" FontSize="11" Margin="0,2,0,0" HorizontalAlignment="Center"/>
                        </StackPanel>
                    </Button>
                    <Button x:Name="BtnLaunchVideoPlayer" Style="{StaticResource RailBtn}" ToolTip="一键拉起增强视频播放器 (MPC-HC)">
                        <StackPanel HorizontalAlignment="Center">
                            <TextBlock Text="&#x25B6;" FontSize="16" HorizontalAlignment="Center"/>
                            <TextBlock Text="视频" FontSize="11" Margin="0,2,0,0" HorizontalAlignment="Center"/>
                        </StackPanel>
                    </Button>
                </StackPanel>
                <StackPanel DockPanel.Dock="Bottom" HorizontalAlignment="Center">
                    <Button x:Name="BtnOptiWiki" Style="{StaticResource RailBtn}" Height="40" ToolTip="OptiScaler 官方兼容表">
                        <TextBlock Text="Wiki" FontSize="11" FontWeight="SemiBold"/>
                    </Button>
                    <Button x:Name="BtnReShadeDocs" Style="{StaticResource RailBtn}" Height="40" ToolTip="ReShade 兼容说明">
                        <TextBlock Text="RS" FontSize="11" FontWeight="SemiBold"/>
                    </Button>
                    <Button x:Name="BtnOpenPkg" Style="{StaticResource RailBtn}" Height="40" ToolTip="打开套件根目录">
                        <TextBlock Text="目录" FontSize="11"/>
                    </Button>
                </StackPanel>
            </DockPanel>
        </Border>

        <!-- Main Workspace -->
        <Grid Grid.Column="1">
            <Grid.RowDefinitions>
                <RowDefinition Height="52"/>
                <RowDefinition Height="*"/>
                <RowDefinition x:Name="RowLogBar" Height="28"/>
            </Grid.RowDefinitions>

            <!-- Compact Top Bar -->
            <Border Grid.Row="0" Background="#10151F" BorderBrush="#1D2636" BorderThickness="0,0,0,1" Padding="14,0">
                <Grid>
                    <Grid.ColumnDefinitions>
                        <ColumnDefinition Width="*"/>
                        <ColumnDefinition Width="Auto"/>
                    </Grid.ColumnDefinitions>
                    <StackPanel Grid.Column="0" Orientation="Horizontal" VerticalAlignment="Center">
                        <Border Background="#151D2B" BorderBrush="#263348" BorderThickness="1" CornerRadius="12" Padding="10,3" Margin="0,0,8,0">
                            <TextBlock x:Name="TxtGpuInfo" Text="探测显卡中..." Foreground="#7CC0FF" FontSize="11.5"/>
                        </Border>
                        <Border Background="#13221D" BorderBrush="#214235" BorderThickness="1" CornerRadius="12" Padding="10,3">
                            <TextBlock x:Name="TxtCacheSummary" Text="检查缓存..." Foreground="#7FE3B5" FontSize="11.5"/>
                        </Border>
                    </StackPanel>
                    <StackPanel Grid.Column="1" Orientation="Horizontal" VerticalAlignment="Center">
                        <TextBox x:Name="TxtSearch" Width="175" Margin="0,0,8,0" VerticalContentAlignment="Center" ToolTip="搜索游戏名称 / 路径 / API"/>
                        <Button x:Name="BtnAddExe" Content="+ EXE" Margin="0,0,6,0" ToolTip="手动添加游戏主程序 EXE"/>
                        <Button x:Name="BtnAddDir" Content="+ 目录" Margin="0,0,6,0" ToolTip="手动添加游戏文件夹"/>
                        <Button x:Name="BtnSyncCompat" Content="同步库" Margin="0,0,6,0" ToolTip="从 OptiScaler Wiki / PCGamingWiki 同步最新兼容列表"/>
                        <Button x:Name="BtnScan" Content="扫描" Style="{StaticResource AccentBtn}" ToolTip="重新扫描本机 Steam / Epic / GOG / 播放器"/>
                    </StackPanel>
                </Grid>
            </Border>

            <!-- Page 1: Cover Gallery + Minimalist Right Inspector -->
            <Grid x:Name="PageGames" Grid.Row="1" Visibility="Visible">
                <Grid.ColumnDefinitions>
                    <ColumnDefinition Width="*"/>
                    <ColumnDefinition Width="312"/>
                </Grid.ColumnDefinitions>

                <!-- Poster Cover Gallery -->
                <Grid Grid.Column="0" Margin="14,10,10,10">
                    <Grid.RowDefinitions>
                        <RowDefinition Height="Auto"/>
                        <RowDefinition Height="*"/>
                    </Grid.RowDefinitions>
                    <DockPanel Grid.Row="0" Margin="0,0,0,10">
                        <StackPanel DockPanel.Dock="Left" Orientation="Horizontal">
                            <Button x:Name="BtnFilterAll" Content="全部" Style="{StaticResource FilterPill}"/>
                            <Button x:Name="BtnFilterInstalled" Content="已安装" Style="{StaticResource FilterPill}"/>
                            <Button x:Name="BtnFilterNative" Content="原生 DX12" Style="{StaticResource FilterPill}"/>
                            <Button x:Name="BtnFilterCapture" Content="外部捕获" Style="{StaticResource FilterPill}"/>
                        </StackPanel>
                        <TextBlock x:Name="TxtGameCount" DockPanel.Dock="Right" Text="0 项" Foreground="#6D7C93" FontSize="12" VerticalAlignment="Center"/>
                    </DockPanel>

                    <ListBox x:Name="GridGames" Grid.Row="1" Background="Transparent" BorderThickness="0"
                             ScrollViewer.HorizontalScrollBarVisibility="Disabled"
                             ScrollViewer.VerticalScrollBarVisibility="Auto">
                        <ListBox.ItemsPanel>
                            <ItemsPanelTemplate>
                                <WrapPanel Orientation="Horizontal"/>
                            </ItemsPanelTemplate>
                        </ListBox.ItemsPanel>
                        <ListBox.ItemContainerStyle>
                            <Style TargetType="ListBoxItem">
                                <Setter Property="Padding" Value="0"/>
                                <Setter Property="Margin" Value="0,0,12,12"/>
                                <Setter Property="Background" Value="Transparent"/>
                                <Setter Property="BorderThickness" Value="0"/>
                                <Setter Property="Cursor" Value="Hand"/>
                                <Setter Property="Template">
                                    <Setter.Value>
                                        <ControlTemplate TargetType="ListBoxItem">
                                            <Border x:Name="card" Width="146" Height="218" CornerRadius="10" Background="#141A25"
                                                    BorderBrush="#222D40" BorderThickness="1.5" ClipToBounds="True">
                                                <ContentPresenter/>
                                            </Border>
                                            <ControlTemplate.Triggers>
                                                <Trigger Property="IsMouseOver" Value="True">
                                                    <Setter TargetName="card" Property="BorderBrush" Value="#4D6891"/>
                                                </Trigger>
                                                <Trigger Property="IsSelected" Value="True">
                                                    <Setter TargetName="card" Property="BorderBrush" Value="#0A84FF"/>
                                                    <Setter TargetName="card" Property="BorderThickness" Value="2"/>
                                                </Trigger>
                                            </ControlTemplate.Triggers>
                                        </ControlTemplate>
                                    </Setter.Value>
                                </Setter>
                            </Style>
                        </ListBox.ItemContainerStyle>
                        <ListBox.ItemTemplate>
                            <DataTemplate>
                                <Grid>
                                    <!-- Fallback Gradient + EXE Icon -->
                                    <Border>
                                        <Border.Background>
                                            <LinearGradientBrush StartPoint="0,0" EndPoint="1,1">
                                                <GradientStop Color="#1C2638" Offset="0"/>
                                                <GradientStop Color="#0F141E" Offset="1"/>
                                            </LinearGradientBrush>
                                        </Border.Background>
                                        <Image Source="{Binding IconBitmap}" Width="44" Height="44" Margin="0,0,0,34"
                                               HorizontalAlignment="Center" VerticalAlignment="Center" RenderOptions.BitmapScalingMode="HighQuality"/>
                                    </Border>
                                    <!-- Local Cover Art (overlays gradient when available) -->
                                    <Image Source="{Binding CoverBitmap}" Stretch="UniformToFill" RenderOptions.BitmapScalingMode="HighQuality"/>
                                    <!-- Bottom Scrim -->
                                    <Border VerticalAlignment="Bottom" Height="82">
                                        <Border.Background>
                                            <LinearGradientBrush StartPoint="0,0" EndPoint="0,1">
                                                <GradientStop Color="#000C0F14" Offset="0"/>
                                                <GradientStop Color="#D80C0F14" Offset="0.55"/>
                                                <GradientStop Color="#FA0C0F14" Offset="1"/>
                                            </LinearGradientBrush>
                                        </Border.Background>
                                    </Border>
                                    <!-- Top-Right Status Badge -->
                                    <Border HorizontalAlignment="Right" VerticalAlignment="Top" Margin="7" CornerRadius="5" Padding="6,2"
                                            Background="{Binding BadgeBg}">
                                        <TextBlock Text="{Binding BadgeText}" Foreground="{Binding BadgeFg}" FontSize="10" FontWeight="SemiBold"/>
                                    </Border>
                                    <!-- Title & Compact Tag -->
                                    <StackPanel VerticalAlignment="Bottom" Margin="9,0,9,8">
                                        <TextBlock Text="{Binding Name}" Foreground="#FFFFFF" FontSize="12.5" FontWeight="SemiBold"
                                                   TextTrimming="CharacterEllipsis" MaxHeight="34" TextWrapping="Wrap"/>
                                        <TextBlock Text="{Binding CardSubText}" Foreground="#97A8C2" FontSize="10.5" Margin="0,3,0,0" TextTrimming="CharacterEllipsis"/>
                                    </StackPanel>
                                </Grid>
                            </DataTemplate>
                        </ListBox.ItemTemplate>
                    </ListBox>
                </Grid>

                <!-- Minimalist Right Inspector -->
                <Border Grid.Column="1" Background="#111722" BorderBrush="#1E2838" BorderThickness="1,0,0,0" Padding="14">
                    <DockPanel LastChildFill="True">
                        <!-- Action Buttons Docked Bottom -->
                        <StackPanel DockPanel.Dock="Bottom" Margin="0,10,0,0">
                            <Button x:Name="BtnInstall" Content="安装 / 更新" Style="{StaticResource AccentBtn}" Height="36" FontSize="13" Margin="0,0,0,8"/>
                            <Grid Margin="0,0,0,6">
                                <Grid.ColumnDefinitions>
                                    <ColumnDefinition Width="*"/>
                                    <ColumnDefinition Width="6"/>
                                    <ColumnDefinition Width="*"/>
                                </Grid.ColumnDefinitions>
                                <Button x:Name="BtnLaunchTarget" Grid.Column="0" Content="启动" Height="30"/>
                                <Button x:Name="BtnOpenDir" Grid.Column="2" Content="目录" Height="30"/>
                            </Grid>
                            <Grid Margin="0,0,0,6">
                                <Grid.ColumnDefinitions>
                                    <ColumnDefinition Width="*"/>
                                    <ColumnDefinition Width="6"/>
                                    <ColumnDefinition Width="*"/>
                                </Grid.ColumnDefinitions>
                                <Button x:Name="BtnCollectLogs" Grid.Column="0" Content="AI 排障单" Height="30" ToolTip="生成脱敏排障单 .md + 日志包，可一键复制发给豆包/DeepSeek"/>
                                <Button x:Name="BtnUninstall" Grid.Column="2" Content="卸载还原" Style="{StaticResource DangerBtn}" Height="30"/>
                            </Grid>
                            <Button x:Name="BtnCleanLegacy" Content="清理旧 Mod 残留" Height="27" Background="#151B27" BorderBrush="#263144" Foreground="#9FB0C9" FontSize="11.5"
                                    ToolTip="将旧版 OptiScaler / ReShade 残留安全移入时间戳备份目录（不删游戏原文件）"/>
                        </StackPanel>

                        <!-- Top Target Header & 5 Compact Setting Rows -->
                        <ScrollViewer VerticalScrollBarVisibility="Auto">
                            <StackPanel>
                                <!-- Selected Target Summary -->
                                <Grid Margin="0,0,0,10">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="44"/>
                                        <ColumnDefinition Width="*"/>
                                    </Grid.ColumnDefinitions>
                                    <Border Grid.Column="0" Width="40" Height="40" CornerRadius="8" Background="#1A2232" BorderBrush="#2A364B" BorderThickness="1" VerticalAlignment="Top">
                                        <Image x:Name="ImgSelectedIcon" Width="28" Height="28" RenderOptions.BitmapScalingMode="HighQuality"/>
                                    </Border>
                                    <StackPanel Grid.Column="1" Margin="8,0,0,0">
                                        <TextBlock x:Name="TxtSelectedTitle" Text="选择左侧游戏" FontSize="14.5" FontWeight="Bold" Foreground="#FFFFFF" TextTrimming="CharacterEllipsis"/>
                                        <TextBlock x:Name="TxtSelectedTarget" Text="点击海报或右上角 + EXE" FontSize="11" Foreground="#7E90AA" TextTrimming="CharacterEllipsis" Margin="0,3,0,0"/>
                                    </StackPanel>
                                </Grid>

                                <!-- Compact Spec Chips -->
                                <WrapPanel Margin="0,0,0,10">
                                    <Border Background="#182131" CornerRadius="4" Padding="6,2" Margin="0,0,5,5">
                                        <TextBlock x:Name="TxtChipApi" Text="--" FontSize="11" Foreground="#A5B8D4"/>
                                    </Border>
                                    <Border Background="#182131" CornerRadius="4" Padding="6,2" Margin="0,0,5,5">
                                        <TextBlock x:Name="TxtChipUpscaler" Text="--" FontSize="11" Foreground="#7CC0FF"/>
                                    </Border>
                                    <Border Background="#182131" CornerRadius="4" Padding="6,2" Margin="0,0,5,5">
                                        <TextBlock x:Name="TxtChipState" Text="未安装" FontSize="11" Foreground="#7FE3B5"/>
                                    </Border>
                                </WrapPanel>

                                <!-- Compact Anti-Cheat Warning Pill (only when detected) -->
                                <Border x:Name="BannerAntiCheat" Background="#3B1820" BorderBrush="#9B2C3E" BorderThickness="1" CornerRadius="6" Padding="8,5" Margin="0,0,0,8" Visibility="Collapsed">
                                    <TextBlock x:Name="TxtAntiCheatWarn" Foreground="#FCA5A5" FontSize="11.5" FontWeight="SemiBold" TextWrapping="Wrap"/>
                                </Border>

                                <!-- Game Rule / Recommendation Summary Pill -->
                                <Border x:Name="BannerGameNote" Background="#10223A" BorderBrush="#244772" BorderThickness="1" CornerRadius="6" Padding="8,6" Margin="0,0,0,10" Visibility="Collapsed">
                                    <TextBlock x:Name="TxtGameNote" Foreground="#BBD6FA" FontSize="11" TextWrapping="Wrap"/>
                                </Border>

                                <Border Height="1" Background="#1E2838" Margin="0,0,0,12"/>

                                <!-- 1. Route -->
                                <Grid Margin="0,0,0,9">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="52"/>
                                        <ColumnDefinition Width="*"/>
                                    </Grid.ColumnDefinitions>
                                    <TextBlock Grid.Column="0" Text="路线" Foreground="#8FA1BC" FontSize="12" VerticalAlignment="Center" ToolTip="原生 DX12 优先 optiscaler；无原生超分选 reshade；反作弊联机选 capture"/>
                                    <ComboBox x:Name="CmbRoute" Grid.Column="1" SelectedIndex="0">
                                        <ComboBoxItem Tag="optiscaler" Content="原生 DX12 (OptiScaler)"/>
                                        <ComboBoxItem Tag="re-engine-presenter" Content="RE 引擎原生增强 (统一 DX12 管线)"/>
                                        <ComboBoxItem Tag="re-engine-reshade" Content="RE 引擎 + ReShade 滤镜 (统一 DX12 管线)"/>
                                        <ComboBoxItem Tag="reshade" Content="DX10 / DX11 / DX12 (统一 DX12 管线)"/>
                                        <ComboBoxItem Tag="vulkan" Content="Vulkan (统一 DX12 管线)"/>
                                        <ComboBoxItem Tag="dx9" Content="DX9 / DXVK (统一 DX12 管线)"/>
                                        <ComboBoxItem Tag="capture" Content="零注入外部捕获 (请用左侧外部捕获页)"/>
                                        <ComboBoxItem Tag="re-engine" Content="[实验/旧版] RE-Opti" Visibility="Collapsed"/>
                                        <ComboBoxItem Tag="reshade-legacy" Content="[实验/旧版] ReShade + OptiHost" Visibility="Collapsed"/>
                                        <ComboBoxItem Tag="vulkan-legacy" Content="[实验/旧版] Vulkan + OptiHost" Visibility="Collapsed"/>
                                        <ComboBoxItem Tag="dx9-legacy" Content="[实验/旧版] DX9 + OptiHost" Visibility="Collapsed"/>
                                    </ComboBox>
                                </Grid>

                                <Grid x:Name="RowOpticalFlow" Margin="0,0,0,9">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="52"/>
                                        <ColumnDefinition Width="*"/>
                                    </Grid.ColumnDefinitions>
                                    <TextBlock Text="默认光流" Foreground="#8FA1BC" FontSize="12" VerticalAlignment="Center"/>
                                    <ComboBox x:Name="CmbOpticalFlow" Grid.Column="1" SelectedIndex="0">
                                        <ComboBoxItem Tag="amd" Content="AMD 光流 (默认，可热切换)"/>
                                        <ComboBoxItem Tag="reshade" Content="ReShade 光流 (vort_Motion.fx，可热切换)"/>
                                    </ComboBox>
                                </Grid>

                                <!-- 2. Proxy DLL -->
                                <Grid Margin="0,0,0,9">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="52"/>
                                        <ColumnDefinition Width="*"/>
                                    </Grid.ColumnDefinitions>
                                    <TextBlock Grid.Column="0" Text="代理" Foreground="#8FA1BC" FontSize="12" VerticalAlignment="Center" ToolTip="适用于 optiscaler 和 re-engine；自动根据游戏规则与 PE 导入探测选择入口 DLL"/>
                                    <ComboBox x:Name="CmbProxyDll" Grid.Column="1" SelectedIndex="0">
                                        <ComboBoxItem x:Name="CmbProxyAutoItem" Tag="auto" Content="自动推荐"/>
                                        <ComboBoxItem Tag="dxgi.dll" Content="dxgi.dll"/>
                                        <ComboBoxItem Tag="winmm.dll" Content="winmm.dll"/>
                                        <ComboBoxItem Tag="d3d12.dll" Content="d3d12.dll"/>
                                        <ComboBoxItem Tag="version.dll" Content="version.dll"/>
                                        <ComboBoxItem Tag="winhttp.dll" Content="winhttp.dll"/>
                                        <ComboBoxItem Tag="dbghelp.dll" Content="dbghelp.dll"/>
                                        <ComboBoxItem Tag="wininet.dll" Content="wininet.dll"/>
                                    </ComboBox>
                                </Grid>

                                <!-- 3. GPU Spoofing + Hot-Apply -->
                                <Grid Margin="0,0,0,9">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="52"/>
                                        <ColumnDefinition Width="*"/>
                                        <ColumnDefinition Width="6"/>
                                        <ColumnDefinition Width="52"/>
                                    </Grid.ColumnDefinitions>
                                    <TextBlock Grid.Column="0" Text="伪装" Foreground="#8FA1BC" FontSize="12" VerticalAlignment="Center"
                                               ToolTip="显卡伪装档位（免重装热切换）：自动使用安全原生伪装，不默认注入 AmdSpoofing.asi（避免游戏闪退）；仅燕云十六声等白名单游戏自动用 ASI"/>
                                    <ComboBox x:Name="CmbSpoofingMode" Grid.Column="1" SelectedIndex="0">
                                        <ComboBoxItem Tag="auto" Content="自动 (安全原生·按需ASI)"/>
                                        <ComboBoxItem Tag="enhanced-asi" Content="ASI 增强"/>
                                        <ComboBoxItem Tag="sl-only" Content="仅 Streamline"/>
                                        <ComboBoxItem Tag="full" Content="全开 DXGI+SL"/>
                                        <ComboBoxItem Tag="off" Content="关闭伪装"/>
                                    </ComboBox>
                                    <Button x:Name="BtnApplySpoofing" Grid.Column="3" Content="应用" Padding="6,4" ToolTip="不重装游戏，直接热切换当前游戏的 OptiScaler.ini 伪装与 ASI 插件"/>
                                </Grid>

                                <!-- 4. Variant + Backend -->
                                <Grid Margin="0,0,0,9">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="52"/>
                                        <ColumnDefinition Width="*"/>
                                        <ColumnDefinition Width="6"/>
                                        <ColumnDefinition Width="110"/>
                                    </Grid.ColumnDefinitions>
                                    <TextBlock Grid.Column="0" Text="内核" Foreground="#8FA1BC" FontSize="12" VerticalAlignment="Center" ToolTip="左：OptiScaler 版本（定制版支持 Intel NR）；右：Arc B390 专属后端"/>
                                    <ComboBox x:Name="CmbVariant" Grid.Column="1" SelectedIndex="0">
                                        <ComboBoxItem Tag="custom" Content="定制 NR 版"/>
                                        <ComboBoxItem Tag="official" Content="官方 SR/FG"/>
                                    </ComboBox>
                                    <ComboBox x:Name="CmbNrBackend" Grid.Column="3" SelectedIndex="0">
                                        <ComboBoxItem Tag="auto" Content="B390 (自动)"/>
                                        <ComboBoxItem Tag="b390" Content="B390 (强制)"/>
                                    </ComboBox>
                                </Grid>

                                <!-- 4b. v0.9.9 NR Preset -->
                                <Grid x:Name="RowNrPreset" Margin="0,0,0,9">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="52"/>
                                        <ColumnDefinition Width="*"/>
                                    </Grid.ColumnDefinitions>
                                    <TextBlock Grid.Column="0" Text="预设" Foreground="#8FA1BC" FontSize="12" VerticalAlignment="Center" ToolTip="选择写入 OptiScaler.ini 的 Intel NR 与语言默认档位"/>
                                    <ComboBox x:Name="CmbNrPreset" Grid.Column="1" SelectedIndex="0">
                                        <ComboBoxItem Tag="b390-smooth" Content="掌机均衡推荐 (Small+100%原生+同帧残差增强 · 0延迟)"/>
                                        <ComboBoxItem Tag="b390-cinema" Content="双遍真多层 (Small+50%+真2次推理 · 0延迟最强光影)"/>
                                        <ComboBoxItem Tag="b390-recommended" Content="掌机均衡增强 (Small+100%原生+同帧残差增强 1.65x)"/>
                                        <ComboBoxItem Tag="b390-maxfps" Content="极限高帧 (Small+60%+同帧残差增强 · 高负载首选)"/>
                                        <ComboBoxItem Tag="quality-l0" Content="完整原味 (Full 71层 + 100%原生 + L1无损权重)"/>
                                        <ComboBoxItem Tag="keep-ini" Content="保留已有 OptiScaler.ini (仅升级组件)"/>
                                    </ComboBox>
                                </Grid>

                                <!-- 5. Opt-in Switches -->
                                <Grid Margin="0,4,0,6">
                                    <Grid.ColumnDefinitions>
                                        <ColumnDefinition Width="52"/>
                                        <ColumnDefinition Width="*"/>
                                    </Grid.ColumnDefinitions>
                                    <TextBlock Grid.Column="0" Text="选项" Foreground="#8FA1BC" FontSize="12" VerticalAlignment="Center"/>
                                    <WrapPanel Grid.Column="1">
                                        <CheckBox x:Name="ChkUnlockXeMfg" Content="XeFG 6X 解锁" IsChecked="True" Margin="0,0,12,4"
                                                  ToolTip="默认开启 B390 双模块 XeMFG 解锁（支持 2X~6X 帧生成；帧生成开关跟随游戏内设置）"/>
                                        <CheckBox x:Name="ChkSdrEncoding" Content="XeSS/FSR SDR兼容" IsChecked="False" Margin="0,0,12,4"
                                                  ToolTip="若游戏无法开启 DLSS 只能使用 XeSS/FSR 输入且 NR 报错 ambiguous encoding，勾选此项固定 SDR 编码"/>
                                        <CheckBox x:Name="ChkDeployFsr4Xmx" Content="FSR4 XMX" IsChecked="True" Margin="0,0,12,4"
                                                  ToolTip="默认勾选：随安装自动部署内置签名版 FSR4 / FidelityFX DLL（不覆盖游戏原版 amd_fidelityfx_dx12.dll），确保 FSR 3.X / FSR4 开箱即用。"/>
                                        <CheckBox x:Name="ChkEnableUiMask" Content="REST 遮罩" IsChecked="False" Margin="0,0,0,4"
                                                  ToolTip="仅对 64 位 ReShade 路线启用 REST UI 遮罩"/>
                                    </WrapPanel>
                                </Grid>
                                <Expander Header="实验 / 旧版选项 (OptiHost &amp; RE-Opti)" Foreground="#B8C7DE">
                                    <CheckBox x:Name="ChkShowExperimentalOpti" Content="在路线列表中显示旧版 Opti 路线" IsChecked="False" Margin="0,6,0,0"/>
                                </Expander>
                            </StackPanel>
                        </ScrollViewer>
                    </DockPanel>
                </Border>
            </Grid>

            <!-- Page 2: Dependency Center -->
            <Grid x:Name="PageDeps" Grid.Row="1" Margin="14,12" Visibility="Collapsed">
                <Grid.RowDefinitions>
                    <RowDefinition Height="*"/>
                    <RowDefinition Height="Auto"/>
                </Grid.RowDefinitions>
                <DataGrid x:Name="GridDeps" Grid.Row="0" Margin="0,0,0,10">
                    <DataGrid.Columns>
                        <DataGridTextColumn Header="组件 ID" Binding="{Binding IdDisplay}" Width="160"/>
                        <DataGridTextColumn Header="名称" Binding="{Binding Label}" Width="220"/>
                        <DataGridTextColumn Header="架构" Binding="{Binding ArchText}" Width="58"/>
                        <DataGridTextColumn Header="状态" Binding="{Binding StatusText}" Width="160"/>
                        <DataGridTextColumn Header="说明" Binding="{Binding Purpose}" Width="*"/>
                    </DataGrid.Columns>
                </DataGrid>
                <DockPanel Grid.Row="1" LastChildFill="False">
                    <StackPanel DockPanel.Dock="Left" Orientation="Horizontal">
                        <Button x:Name="BtnImportBundleArchive" Content="一键导入合集包 (.zip / .7z)" Style="{StaticResource AccentBtn}" Margin="0,0,8,0"/>
                        <Button x:Name="BtnImportBundleFolder" Content="目录批量导入" Margin="0,0,12,0"/>
                        <Button x:Name="BtnImportDep" Content="导入选中项" Margin="0,0,6,0"/>
                        <Button x:Name="BtnOpenDepUrl" Content="下载页" Margin="0,0,6,0"/>
                        <Button x:Name="BtnRefreshDeps" Content="刷新"/>
                    </StackPanel>
                    <TextBlock x:Name="TxtDepHint" DockPanel.Dock="Right" VerticalAlignment="Center" Foreground="#7E90AA" FontSize="11.5" Text="支持 XeSS 2.0+、AmdSpoofing.asi、REFramework pd-upscaler 和 PDPerfPlugin v1.1.2 导入"/>
                </DockPanel>
            </Grid>

            <ScrollViewer x:Name="PageCapture" Grid.Row="1" Margin="16,14" Visibility="Collapsed" VerticalScrollBarVisibility="Auto">
              <StackPanel>
                <Border Background="#121824" BorderBrush="#222D40" BorderThickness="1" CornerRadius="8" Padding="18">
                    <StackPanel>
                        <TextBlock Text="目标窗口" Foreground="#9FB0C9" Margin="0,0,0,5"/>
                        <DockPanel Margin="0,0,0,14">
                            <Button x:Name="BtnRefreshCaptureWindows" DockPanel.Dock="Right" Content="刷新" Margin="8,0,0,0"/>
                            <ComboBox x:Name="CmbCaptureWindow" DisplayMemberPath="Label" MinWidth="240"/>
                        </DockPanel>
                        <TextBlock Text="捕获源" Foreground="#9FB0C9" Margin="0,0,0,5"/>
                        <ComboBox x:Name="CmbCaptureMode" SelectedIndex="0" HorizontalAlignment="Left" MinWidth="310" Margin="0,0,0,12">
                            <ComboBoxItem Tag="wgc" Content="WGC 原生捕获（默认、免安装秒开）"/>
                            <ComboBoxItem Tag="obs" Content="OBS 便携桥接（失败自动退 WGC）"/>
                        </ComboBox>
                        <DockPanel Margin="0,0,0,14" HorizontalAlignment="Left">
                            <TextBlock DockPanel.Dock="Left" Text="NR 后端" Foreground="#9FB0C9" VerticalAlignment="Center" Margin="0,0,12,0"/>
                            <ComboBox x:Name="CmbCaptureBackend" SelectedIndex="0" MinWidth="165">
                                <ComboBoxItem Tag="auto" Content="自动"/>
                                <ComboBoxItem Tag="b390" Content="B390"/>
                            </ComboBox>
                        </DockPanel>
                        <WrapPanel>
                            <Button x:Name="BtnStartCapture" Content="开始增强" Style="{StaticResource AccentBtn}" IsEnabled="False" Margin="0,0,8,0"/>
                            <Button x:Name="BtnStopCapture" Content="停止增强" IsEnabled="False" Margin="0,0,8,0"/>
                            <Button x:Name="BtnOpenCapturePanel" Content="打开增强面板" Margin="0,0,8,0"/>
                            <Button x:Name="BtnCaptureForeground" Content="3 秒后捕获前台窗口"/>
                        </WrapPanel>
                        <TextBlock x:Name="TxtCaptureStatus" Foreground="#9FB0C9" TextWrapping="Wrap" Margin="0,12,0,0"/>
                        <Expander x:Name="ExpCaptureHotkeys" Header="快捷键设置" Foreground="#B8C7DE" Margin="0,14,0,0">
                            <StackPanel Margin="0,8,0,0">
                                <TextBlock x:Name="TxtCaptureHotkeyHelp" Foreground="#9FB0C9" TextWrapping="Wrap" Margin="0,0,0,8"
                                           Text="点击键位框后按键录制，Esc 取消，Backspace 或 Delete 禁用。"/>
                                <UniformGrid Columns="2">
                                    <DockPanel Margin="0,0,12,6">
                                        <TextBlock DockPanel.Dock="Left" Width="120" VerticalAlignment="Center" Text="控制面板"/>
                                        <TextBox x:Name="HotkeyPanel" IsReadOnly="True"/>
                                    </DockPanel>
                                    <DockPanel Margin="0,0,0,6">
                                        <TextBlock DockPanel.Dock="Left" Width="120" VerticalAlignment="Center" Text="全屏 / 独立窗切换"/>
                                        <TextBox x:Name="HotkeyFullscreen" IsReadOnly="True"/>
                                    </DockPanel>
                                    <DockPanel Margin="0,0,12,6">
                                        <TextBlock DockPanel.Dock="Left" Width="120" VerticalAlignment="Center" Text="高清拍照"/>
                                        <TextBox x:Name="HotkeyScreenshot" IsReadOnly="True"/>
                                    </DockPanel>
                                    <DockPanel Margin="0,0,0,6">
                                        <TextBlock DockPanel.Dock="Left" Width="120" VerticalAlignment="Center" Text="叠加层开关"/>
                                        <TextBox x:Name="HotkeyOverlay" IsReadOnly="True"/>
                                    </DockPanel>
                                    <DockPanel Margin="0,0,12,6">
                                        <TextBlock DockPanel.Dock="Left" Width="120" VerticalAlignment="Center" Text="NR 开关"/>
                                        <TextBox x:Name="HotkeyNr" IsReadOnly="True"/>
                                    </DockPanel>
                                    <DockPanel Margin="0,0,0,6">
                                        <TextBlock DockPanel.Dock="Left" Width="120" VerticalAlignment="Center" Text="分屏对比"/>
                                        <TextBox x:Name="HotkeySplit" IsReadOnly="True"/>
                                    </DockPanel>
                                    <DockPanel Margin="0,0,12,6">
                                        <TextBlock DockPanel.Dock="Left" Width="120" VerticalAlignment="Center" Text="停止捕获"/>
                                        <TextBox x:Name="HotkeyStopCapture" IsReadOnly="True"/>
                                    </DockPanel>
                                </UniformGrid>
                                <WrapPanel Margin="0,4,0,0">
                                    <CheckBox x:Name="ChkCaptureHotkeyBlock" Content="拦截快捷键防止串键进游戏"
                                              VerticalAlignment="Center" Margin="0,0,12,0"/>
                                    <Button x:Name="BtnResetCaptureHotkeys" Content="恢复默认"/>
                                </WrapPanel>
                            </StackPanel>
                        </Expander>
                    </StackPanel>
                </Border>
                <Expander Header="实验与旧版兼容 (OptiHost)" Foreground="#B8C7DE" Margin="0,14,0,0">
                  <StackPanel>
                    <Button x:Name="BtnOpenCaptureLauncher" Content="启动旧版 OptiHost 窗口选择器" HorizontalAlignment="Left" Margin="0,8,0,0"/>
                    <Border Margin="0,8,0,0" Background="#121824" BorderBrush="#222D40" BorderThickness="1" CornerRadius="8" Padding="16">
                    <Grid>
                        <Grid.ColumnDefinitions>
                            <ColumnDefinition Width="155"/>
                            <ColumnDefinition Width="230"/>
                            <ColumnDefinition Width="36"/>
                            <ColumnDefinition Width="155"/>
                            <ColumnDefinition Width="230"/>
                        </Grid.ColumnDefinitions>
                        <Grid.RowDefinitions>
                            <RowDefinition Height="36"/>
                            <RowDefinition Height="36"/>
                            <RowDefinition Height="36"/>
                            <RowDefinition Height="36"/>
                            <RowDefinition Height="36"/>
                            <RowDefinition Height="Auto"/>
                        </Grid.RowDefinitions>
                        <TextBlock Grid.Row="0" Grid.Column="0" Text="源类型" Foreground="#9FB0C9" VerticalAlignment="Center"/>
                        <ComboBox x:Name="CmbCapSourceKind" Grid.Row="0" Grid.Column="1" VerticalAlignment="Center">
                            <ComboBoxItem Tag="window" Content="window (游戏/窗口)"/>
                            <ComboBoxItem Tag="video" Content="video (低分视频源)"/>
                        </ComboBox>
                        <TextBlock Grid.Row="0" Grid.Column="3" Text="视频缩回高度" Foreground="#9FB0C9" VerticalAlignment="Center"/>
                        <ComboBox x:Name="CmbCapInputHeight" Grid.Row="0" Grid.Column="4" VerticalAlignment="Center">
                            <ComboBoxItem Tag="0" Content="0 (1:1 原尺寸)"/>
                            <ComboBoxItem Tag="720" Content="720"/>
                            <ComboBoxItem Tag="1080" Content="1080"/>
                        </ComboBox>
                        <TextBlock Grid.Row="1" Grid.Column="0" Text="跟随源帧率" Foreground="#9FB0C9" VerticalAlignment="Center"/>
                        <CheckBox x:Name="ChkFollowSource" Grid.Row="1" Grid.Column="1" VerticalAlignment="Center" Content="事件驱动跟随源节奏"/>
                        <TextBlock Grid.Row="1" Grid.Column="3" Text="自定义基帧率" Foreground="#9FB0C9" VerticalAlignment="Center"/>
                        <TextBox x:Name="TxtFrameRate" Grid.Row="1" Grid.Column="4" VerticalAlignment="Center"/>
                        <TextBlock Grid.Row="2" Grid.Column="0" Text="节拍模式" Foreground="#9FB0C9" VerticalAlignment="Center"/>
                        <ComboBox x:Name="CmbPacing" Grid.Row="2" Grid.Column="1" VerticalAlignment="Center">
                            <ComboBoxItem Tag="0" Content="0 - Front Edge"/>
                            <ComboBoxItem Tag="1" Content="1 - Async"/>
                        </ComboBox>
                        <TextBlock Grid.Row="2" Grid.Column="3" Text="重复帧检测" Foreground="#9FB0C9" VerticalAlignment="Center"/>
                        <ComboBox x:Name="CmbDuplicate" Grid.Row="2" Grid.Column="4" VerticalAlignment="Center">
                            <ComboBoxItem Tag="0" Content="0 - Never"/>
                            <ComboBoxItem Tag="1" Content="1 - Dynamic"/>
                            <ComboBoxItem Tag="2" Content="2 - Always"/>
                        </ComboBox>
                        <TextBlock Grid.Row="3" Grid.Column="0" Text="空闲重绘" Foreground="#9FB0C9" VerticalAlignment="Center"/>
                        <CheckBox x:Name="ChkIdleRedraw" Grid.Row="3" Grid.Column="1" VerticalAlignment="Center" Content="静止超 0.5s 重绘终帧"/>
                        <TextBlock Grid.Row="3" Grid.Column="3" Text="空闲重绘帧率" Foreground="#9FB0C9" VerticalAlignment="Center"/>
                        <TextBox x:Name="TxtIdleRate" Grid.Row="3" Grid.Column="4" VerticalAlignment="Center"/>
                        <CheckBox x:Name="ChkXellPacing" Grid.Row="4" Grid.Column="0" Grid.ColumnSpan="2" VerticalAlignment="Center" Content="XeLL 接管限帧时让出宿主节奏"/>
                        <CheckBox x:Name="ChkRtssSync" Grid.Row="4" Grid.Column="3" Grid.ColumnSpan="2" VerticalAlignment="Center" Content="自定义基帧率时联动 RTSS 同步"/>
                        <Button x:Name="BtnSaveCapture" Grid.Row="5" Grid.Column="0" Grid.ColumnSpan="2" Content="保存配置" Style="{StaticResource AccentBtn}" HorizontalAlignment="Left" Margin="0,12,0,0" Width="120"/>
                    </Grid>
                    </Border>
                  </StackPanel>
                </Expander>
              </StackPanel>
            </ScrollViewer>

            <DockPanel x:Name="PageControl" Grid.Row="1" Margin="16,14" Visibility="Collapsed">
                <StackPanel DockPanel.Dock="Top" Margin="0,0,0,12">
                    <TextBlock Text="Presenter 会话与配置" Foreground="#9FB0C9" Margin="0,0,0,5"/>
                    <DockPanel>
                        <Button x:Name="BtnControlOpenIni" DockPanel.Dock="Right" Content="打开 INI" Margin="8,0,0,0"/>
                        <Button x:Name="BtnControlOpenOverlayPanel" DockPanel.Dock="Right" Content="呼出游戏内面板" Margin="8,0,0,0"/>
                        <Button x:Name="BtnControlRefresh" DockPanel.Dock="Right" Content="刷新" Margin="8,0,0,0"/>
                        <ComboBox x:Name="CmbControlTarget" DisplayMemberPath="Label"/>
                    </DockPanel>
                </StackPanel>
                <StackPanel DockPanel.Dock="Bottom" Orientation="Horizontal" Margin="0,12,0,0">
                    <Button x:Name="BtnControlApply" Content="应用并热生效" Style="{StaticResource AccentBtn}" Margin="0,0,8,0"/>
                    <Button x:Name="BtnControlReset" Content="恢复默认"/>
                </StackPanel>
                <ScrollViewer VerticalScrollBarVisibility="Auto">
                    <Grid>
                        <Grid.ColumnDefinitions>
                            <ColumnDefinition Width="*"/>
                            <ColumnDefinition Width="12"/>
                            <ColumnDefinition Width="*"/>
                        </Grid.ColumnDefinitions>
                        <StackPanel x:Name="ControlNrFields"/>
                        <StackPanel x:Name="ControlOtherFields" Grid.Column="2"/>
                    </Grid>
                </ScrollViewer>
            </DockPanel>

            <!-- Collapsible Bottom Status & Log Strip -->
            <Border Grid.Row="2" Background="#0A0D12" BorderBrush="#1D2636" BorderThickness="0,1,0,0">
                <Grid>
                    <Grid.RowDefinitions>
                        <RowDefinition Height="28"/>
                        <RowDefinition Height="*"/>
                    </Grid.RowDefinitions>
                    <DockPanel Grid.Row="0" Margin="12,0,8,0">
                        <Button x:Name="BtnToggleLog" DockPanel.Dock="Right" Content="日志 &#x25B4;" Padding="8,2" Height="22" FontSize="11" Background="Transparent" BorderThickness="0" Foreground="#8FA1BC"/>
                        <TextBlock x:Name="TxtStatusLine" Text="就绪" Foreground="#7E90AA" FontSize="11.5" VerticalAlignment="Center" TextTrimming="CharacterEllipsis"/>
                    </DockPanel>
                    <TextBox x:Name="TxtLog" Grid.Row="1" IsReadOnly="True" VerticalScrollBarVisibility="Auto" HorizontalScrollBarVisibility="Auto"
                             TextWrapping="Wrap" BorderThickness="0" Background="#080B10" Foreground="#A9B8CF"
                             FontFamily="Consolas, Microsoft YaHei UI" FontSize="11.5" Padding="10,4" Visibility="Collapsed"/>
                </Grid>
            </Border>
        </Grid>
    </Grid>
</Window>
'@

$reader = New-Object System.Xml.XmlNodeReader ([xml]$xaml)
$window = [System.Windows.Markup.XamlReader]::Load($reader)

$controls = @{}
foreach ($n in @(
    'BtnNavGames','BtnNavDeps','BtnNavCapture','BtnNavControl','BtnLaunchVideoPlayer','BtnOptiWiki','BtnReShadeDocs','BtnOpenPkg',
    'TxtGpuInfo','TxtCacheSummary','TxtSearch','BtnAddExe','BtnAddDir','BtnSyncCompat','BtnScan',
    'PageGames','PageDeps','PageCapture','PageControl','RowLogBar',
    'BtnFilterAll','BtnFilterInstalled','BtnFilterNative','BtnFilterCapture','TxtGameCount','GridGames',
    'ImgSelectedIcon','TxtSelectedTitle','TxtSelectedTarget','TxtChipApi','TxtChipUpscaler','TxtChipState',
    'BannerAntiCheat','TxtAntiCheatWarn','BannerGameNote','TxtGameNote','CmbRoute','RowOpticalFlow','CmbProxyDll','CmbProxyAutoItem','CmbSpoofingMode','BtnApplySpoofing',
    'CmbVariant','CmbNrBackend','RowNrPreset','CmbNrPreset','ChkUnlockXeMfg','ChkSdrEncoding','ChkDeployFsr4Xmx','ChkEnableUiMask','CmbOpticalFlow','ChkShowExperimentalOpti',
    'BtnInstall','BtnUninstall','BtnCleanLegacy','BtnLaunchTarget','BtnOpenDir','BtnCollectLogs',
    'GridDeps','BtnImportBundleArchive','BtnImportBundleFolder','BtnImportDep','BtnOpenDepUrl','BtnRefreshDeps','TxtDepHint',
    'CmbCaptureWindow','BtnRefreshCaptureWindows','CmbCaptureMode','CmbCaptureBackend',
    'BtnStartCapture','BtnStopCapture','BtnOpenCapturePanel','BtnCaptureForeground','TxtCaptureStatus',
    'ExpCaptureHotkeys','TxtCaptureHotkeyHelp','ChkCaptureHotkeyBlock','BtnResetCaptureHotkeys',
    'HotkeyPanel','HotkeyFullscreen','HotkeyScreenshot','HotkeyOverlay','HotkeyNr','HotkeySplit','HotkeyStopCapture',
    'BtnOpenCaptureLauncher','CmbCapSourceKind','CmbCapInputHeight','ChkFollowSource','TxtFrameRate',
    'CmbPacing','CmbDuplicate','ChkIdleRedraw','TxtIdleRate','ChkXellPacing','ChkRtssSync','BtnSaveCapture',
    'CmbControlTarget','BtnControlRefresh','BtnControlApply','BtnControlReset','BtnControlOpenOverlayPanel','BtnControlOpenIni',
    'ControlNrFields','ControlOtherFields','BtnToggleLog','TxtStatusLine','TxtLog'
)) {
    $ctrl = $window.FindName($n)
    if (-not $ctrl) { throw "Missing WPF control: $n" }
    $controls[$n] = $ctrl
}

$customTargetsFile = Join-Path $here 'config\manager-custom-targets.json'
$script:customTargets = @()
if (Test-Path -LiteralPath $customTargetsFile -PathType Leaf) {
    try {
        $loaded = Get-Content -Raw -LiteralPath $customTargetsFile -Encoding UTF8 | ConvertFrom-Json
        $script:customTargets = @($loaded)
    } catch { }
}
$script:allTargets = @()
$script:activeFilter = 'all'
$script:logExpanded = $false

function Append-Log([string]$msg) {
    $stamp = Get-Date -Format 'HH:mm:ss'
    $controls['TxtLog'].AppendText("[$stamp] $msg`r`n")
    $controls['TxtLog'].ScrollToEnd()
    $controls['TxtStatusLine'].Text = "[$stamp] $msg"
}

function Set-ActivePage([string]$page) {
    $controls['PageGames'].Visibility = if ($page -eq 'games') { 'Visible' } else { 'Collapsed' }
    $controls['PageDeps'].Visibility = if ($page -eq 'deps') { 'Visible' } else { 'Collapsed' }
    $controls['PageCapture'].Visibility = if ($page -eq 'capture') { 'Visible' } else { 'Collapsed' }
    $controls['PageControl'].Visibility = if ($page -eq 'control') { 'Visible' } else { 'Collapsed' }
    $accentBg = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#182A45')
    $transBg = [System.Windows.Media.Brushes]::Transparent
    $accentFg = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#64B5FF')
    $mutedFg = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#8E9BB0')
    foreach ($pair in @(@('BtnNavGames', 'games'), @('BtnNavDeps', 'deps'), @('BtnNavCapture', 'capture'), @('BtnNavControl', 'control'))) {
        $b = $controls[$pair[0]]
        $isSel = ($page -eq $pair[1])
        $b.Background = if ($isSel) { $accentBg } else { $transBg }
        $b.Foreground = if ($isSel) { $accentFg } else { $mutedFg }
    }
}

$controls['BtnNavGames'].Add_Click({ Set-ActivePage 'games' })
$controls['BtnNavDeps'].Add_Click({ Set-ActivePage 'deps'; Refresh-DepsGrid })
$controls['BtnNavCapture'].Add_Click({
    Set-ActivePage 'capture'
    Load-CaptureHotkeys
    Refresh-CaptureWindows
})
$controls['BtnToggleLog'].Add_Click({
    $script:logExpanded = -not $script:logExpanded
    if ($script:logExpanded) {
        $controls['RowLogBar'].Height = [System.Windows.GridLength]::new(158)
        $controls['TxtLog'].Visibility = 'Visible'
        $controls['BtnToggleLog'].Content = "日志 $([char]0x25BE)"
    } else {
        $controls['RowLogBar'].Height = [System.Windows.GridLength]::new(28)
        $controls['TxtLog'].Visibility = 'Collapsed'
        $controls['BtnToggleLog'].Content = "日志 $([char]0x25B4)"
    }
})

function Test-LocalDepReady([string]$id, [int]$arch = 64) {
    $sources = Read-DependencySources $here
    $entry = @($sources.dependencies | Where-Object { $_.id -eq $id })
    if ($entry.Count -ne 1) { return $false }
    $e = $entry[0]
    if (-not $e.cache) { return $false }
    $rel = $e.cache.Replace('{bits}', [string]$arch)
    $root = Join-Path $here $rel
    if (-not (Test-Path -LiteralPath $root -PathType Container)) { return $false }
    if ($e.kind -eq 'xess') {
        $mainDll = Join-Path $root 'libxess.dll'
        if (-not (Test-Path -LiteralPath $mainDll -PathType Leaf) -or (Get-ExeBits $mainDll) -ne 64) { return $false }
        $ver = Get-LocalPeVersion $mainDll
        $isStandalone = ($null -ne $ver -and $ver -ge ([version]'4.0.2.0'))
        $hasSplit = Test-Path -LiteralPath (Join-Path $root 'igxess.dll') -PathType Leaf
        if (-not $isStandalone -or $hasSplit) {
            foreach ($file in $e.files) {
                $p = Join-Path $root $file.name
                if (-not (Test-Path -LiteralPath $p -PathType Leaf) -or (Get-ExeBits $p) -ne 64) { return $false }
            }
        }
        return $true
    }
    foreach ($file in $e.files) {
        $name = $file.name.Replace('{bits}', [string]$arch)
        $path = Join-Path $root $name
        if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
        $needBits = if ($file.bits -eq 'target') { $arch } else { [int]$file.bits }
        if ($needBits -and (Get-ExeBits $path) -ne $needBits) { return $false }
    }
    return $true
}

function Test-LocalNrReady {
    $nrDir = Join-Path $here 'nr-intel'
    $fullCold = Join-Path $nrDir 'full\assets\cold'
    $smallCold = Join-Path $nrDir 'small\assets\cold'
    $fullReady = (Test-Path -LiteralPath $fullCold -PathType Container) -and (@(Get-ChildItem -LiteralPath $fullCold -File -ErrorAction SilentlyContinue).Count -ge 150)
    $smallReady = (Test-Path -LiteralPath $smallCold -PathType Container) -and (@(Get-ChildItem -LiteralPath $smallCold -File -ErrorAction SilentlyContinue).Count -ge 70)
    return [pscustomobject]@{ Full = $fullReady; Small = $smallReady }
}

function Refresh-HeaderGpuAndCache {
    $gpus = @()
    $gpuLabel = 'GPU 自动探测'
    try {
        $gpus = @(Get-CimInstance Win32_VideoController -ErrorAction Stop)
        $intel = @($gpus | Where-Object { $_.PNPDeviceID -match 'VEN_8086' -or $_.Name -match 'Intel' })
        if ($intel.Count) {
            $gpuLabel = "$($intel[0].Name)"
        } elseif ($gpus.Count) {
            $gpuLabel = "$($gpus[0].Name)"
        }
    } catch {}
    $preference = if ($controls['CmbNrBackend'].SelectedItem) { [string]$controls['CmbNrBackend'].SelectedItem.Tag } else { 'auto' }
    $profile = Resolve-NrBackendProfile $here $preference -Adapters $gpus -WarningAction SilentlyContinue
    $backendTag = if ($profile -eq 'b390') { 'B390' } else { 'BMG' }
    $controls['TxtGpuInfo'].Text = "$gpuLabel  ·  $backendTag"

    $nr = Test-LocalNrReady
    $parts = New-Object System.Collections.Generic.List[string]
    if (Test-LocalDepReady 'optiscaler-custom' 64) { $parts.Add('Opti NR') }
    elseif (Test-LocalDepReady 'optiscaler-official' 64) { $parts.Add('Opti 官方') }
    else { $parts.Add('缺 Opti') }
    if ($nr.Full -and $nr.Small) { $parts.Add('Full+Small') }
    elseif ($nr.Full) { $parts.Add('Full') }
    else { $parts.Add('缺权重') }
    if (Test-LocalDepReady 'amd-spoofing-asi' 64) { $parts.Add('ASI') }
    if (Test-LocalDepReady 'fakenvapi' 64) { $parts.Add('NVAPI') }
    if (Test-LocalDepReady 're-upscaler-base' 64) { $parts.Add('RE桥') }
    if (Test-LocalDepReady 'reshade' 64) { $parts.Add('RS64') }
    $controls['TxtCacheSummary'].Text = ($parts -join ' · ')
}

function Refresh-DepsGrid {
    $sources = Read-DependencySources $here
    $rows = New-Object System.Collections.ObjectModel.ObservableCollection[object]
    $nr = Test-LocalNrReady
    foreach ($d in $sources.dependencies) {
        if ($d.id -eq 'vc-runtime') {
            $rows.Add([pscustomobject]@{
                Id = $d.id; IdDisplay = $d.id; Label = $d.label; Arch = 0; ArchText = '系统'
                StatusText = '系统运行库'; Purpose = $d.purpose; Url = $d.url; SuppUrl = $d.supplementary_url
            })
            continue
        }
        if ($d.id -eq 'nr-weights') {
            $st = if ($nr.Full -and $nr.Small) { '就绪 (Full+Small)' } elseif ($nr.Full) { '就绪 (Full)' } else { '未导入' }
            $rows.Add([pscustomobject]@{
                Id = $d.id; IdDisplay = $d.id; Label = $d.label; Arch = 0; ArchText = '权重'
                StatusText = $st; Purpose = $d.purpose; Url = $d.url; SuppUrl = $d.supplementary_url
            })
            continue
        }
        $arches = if ($d.cache -and $d.cache.Contains('{bits}')) { @(64, 32) } else { @(64) }
        foreach ($arch in $arches) {
            $ok = Test-LocalDepReady $d.id $arch
            $statusExtra = ''
            if ($ok -and $d.id -in 'xess', 'xefg', 'fsr4-xmx', 're-upscaler-base') {
                $dllName = switch ($d.id) {
                    'xess' { 'libxess.dll' }
                    'xefg' { 'libxess_fg.dll' }
                    'fsr4-xmx' { 'amd_fidelityfx_upscaler_dx12.dll' }
                    're-upscaler-base' { 'PDPerfPlugin.dll' }
                }
                $ver = Get-LocalPeVersion (Join-Path $here ($d.cache.Replace('{bits}', [string]$arch) + '\' + $dllName))
                if ($ver) {
                    $statusExtra = if ($d.id -eq 're-upscaler-base' -and $ver -ge [version]'4.0.2.0') { " (v$ver · 建议换1.1.2)" }
                    else { " (v$ver)" }
                }
            }
            $archLabel = if ($d.cache -and $d.cache.Contains('{bits}')) { "${arch}位" } elseif ($d.id -in 'reshade-shaders','vort-motion','feed-shader') { '通用' } else { '64位' }
            $rows.Add([pscustomobject]@{
                Id = $d.id
                IdDisplay = if ($arches.Count -gt 1) { "$($d.id) (x$arch)" } else { $d.id }
                Label = $d.label
                Arch = $arch
                ArchText = $archLabel
                StatusText = if ($ok) { "就绪$statusExtra" } else { '未导入' }
                Purpose = if ($d.url) { $d.purpose } elseif ($d.source_note) { "$($d.purpose) [$($d.source_note)]" } else { $d.purpose }
                Url = $d.url
                SuppUrl = $d.supplementary_url
            })
        }
    }
    $controls['GridDeps'].ItemsSource = $rows
    Refresh-HeaderGpuAndCache
}

function Convert-TargetToCard($t) {
    $badgeText = '未装'
    $badgeBg = '#8818202E'
    $badgeFg = '#9FB0C9'
    if ($t.HasAntiCheat) {
        $badgeText = '反作弊'
        $badgeBg = '#CC7F1D1D'
        $badgeFg = '#FECACA'
    } elseif ($t.InstallState -like '已安装*') {
        $badgeText = '已装'
        $badgeBg = '#CC14532D'
        $badgeFg = '#86EFAC'
    } elseif ($t.PSObject.Properties['IsManualNr'] -and $t.IsManualNr) {
        $badgeText = '手动NR'
        $badgeBg = '#CC1E3A5F'
        $badgeFg = '#93C5FD'
    } elseif ($t.InstallState -like '*旧Mod*') {
        $badgeText = '旧Mod'
        $badgeBg = '#CC78350F'
        $badgeFg = '#FDE68A'
    }
    $routeShort = switch ($t.RecommendedRoute) {
        'optiscaler' { '原生DX12' }
        're-engine' { 'RE专用桥' }
        're-engine-presenter' { 'RE原生增强' }
        're-engine-reshade' { 'RE + ReShade' }
        'reshade' { 'ReShade' }
        'reshade-native' { '原生DX12窗' }
        'vulkan' { 'Vulkan' }
        'vulkan-native' { 'Vulkan原生' }
        'dx9' { 'DX9' }
        'dx9-native' { 'DX9原生' }
        'capture' { '外捕' }
        default { $t.RecommendedRoute }
    }
    $coverBmp = if ($t.CoverPath) { Load-CoverBitmap $t.CoverPath } else { $null }
    $iconBmp = Load-ExeIconBitmap $t.ExePath
    $t | Add-Member -NotePropertyName 'CoverBitmap' -NotePropertyValue $coverBmp -Force
    $t | Add-Member -NotePropertyName 'IconBitmap' -NotePropertyValue $iconBmp -Force
    $t | Add-Member -NotePropertyName 'BadgeText' -NotePropertyValue $badgeText -Force
    $t | Add-Member -NotePropertyName 'BadgeBg' -NotePropertyValue $badgeBg -Force
    $t | Add-Member -NotePropertyName 'BadgeFg' -NotePropertyValue $badgeFg -Force
    $t | Add-Member -NotePropertyName 'CardSubText' -NotePropertyValue "$($t.Source) · $routeShort" -Force
    return $t
}

function Update-FilterPills {
    $selBg = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#0A84FF')
    $defBg = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#141A24')
    $selFg = [System.Windows.Media.Brushes]::White
    $defFg = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#9AA8BE')
    foreach ($pair in @(@('BtnFilterAll', 'all'), @('BtnFilterInstalled', 'installed'), @('BtnFilterNative', 'optiscaler'), @('BtnFilterCapture', 'capture'))) {
        $b = $controls[$pair[0]]
        $on = ($script:activeFilter -eq $pair[1])
        $b.Background = if ($on) { $selBg } else { $defBg }
        $b.Foreground = if ($on) { $selFg } else { $defFg }
    }
}

function Apply-GamesFilter {
    $prevExe = if ($controls['GridGames'].SelectedItem) { $controls['GridGames'].SelectedItem.ExePath } else { '' }
    $q = $controls['TxtSearch'].Text.Trim()
    $col = New-Object System.Collections.ObjectModel.ObservableCollection[object]
    foreach ($t in @($script:allTargets)) {
        if ($null -eq $t) { continue }
        if ($script:activeFilter -eq 'installed' -and $t.InstallState -notlike '已安装*') { continue }
        if ($script:activeFilter -eq 'optiscaler' -and $t.RecommendedRoute -notin 'optiscaler', 're-engine', 're-engine-presenter', 're-engine-reshade') { continue }
        if ($script:activeFilter -eq 'capture' -and $t.RecommendedRoute -ne 'capture') { continue }
        if (-not $q -or ($t.Name -like "*$q*" -or $t.ExePath -like "*$q*" -or $t.ApiText -like "*$q*" -or $t.RecommendedRoute -like "*$q*")) {
            $col.Add($t)
        }
    }
    $controls['GridGames'].ItemsSource = $col
    $controls['TxtGameCount'].Text = "$($col.Count) 项"
    Update-FilterPills
    if ($prevExe) {
        foreach ($item in $col) {
            if ($item.ExePath -ieq $prevExe) { $controls['GridGames'].SelectedItem = $item; break }
        }
    } elseif ($col.Count -gt 0) {
        $controls['GridGames'].SelectedIndex = 0
    }
}

$controls['BtnFilterAll'].Add_Click({ $script:activeFilter = 'all'; Apply-GamesFilter })
$controls['BtnFilterInstalled'].Add_Click({ $script:activeFilter = 'installed'; Apply-GamesFilter })
$controls['BtnFilterNative'].Add_Click({ $script:activeFilter = 'optiscaler'; Apply-GamesFilter })
$controls['BtnFilterCapture'].Add_Click({ $script:activeFilter = 'capture'; Apply-GamesFilter })

function Run-Scan {
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        $raw = @(Scan-InstalledTargets -PackageRoot $here -CustomPaths $script:customTargets)
        $script:allTargets = @($raw | ForEach-Object { Convert-TargetToCard $_ })
        Apply-GamesFilter
        $covers = @($script:allTargets | Where-Object { $_.CoverPath }).Count
        Append-Log "扫描完成：$($script:allTargets.Count) 个目标（匹配本地封面 $covers 项）。"
    } finally {
        $window.Cursor = $null
    }
}

function Invoke-ChildPs([string[]]$ArgList) {
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $out = & powershell.exe @ArgList 2>&1 | Out-String
        $code = $LASTEXITCODE
        return [pscustomobject]@{ Output = $out; ExitCode = $code }
    } finally {
        $ErrorActionPreference = $prevEap
    }
}

function Invoke-SingleImport([string]$id, [int]$arch, [string]$filePath) {
    $tempRunner = Join-Path $env:TEMP ('nrgui-imp-' + [guid]::NewGuid().ToString('N').Substring(0, 8) + '.ps1')
    try {
        $scriptLines = @(
            '$ErrorActionPreference = "Stop"'
            ('$here = ' + "'" + $here.Replace("'", "''") + "'")
            '$Dll = ""; $ImportsJson = ""; $Skip = @(); $OptiScalerVariant = "custom"; $NonInteractive = $true; $Route = "capture"'
            'function Say([string]$t) { Write-Output $t }'
            'function Get-ExeBits([string]$path) { try { $b = [IO.File]::ReadAllBytes($path); if ($b.Length -lt 64 -or $b[0] -ne 0x4d -or $b[1] -ne 0x5a) { return 0 }; $pe = [BitConverter]::ToInt32($b, 0x3C); if ($pe -lt 0 -or ($pe + 6) -gt $b.Length -or [BitConverter]::ToUInt32($b, $pe) -ne 0x4550) { return 0 }; switch ([BitConverter]::ToUInt16($b, $pe + 4)) { 0x8664 { return 64 } 0x014C { return 32 } } } catch { }; return 0 }'
            ('. ' + "'" + (Get-DependencyImportScript $here).Replace("'", "''") + "'")
            ('$entry = Get-Dependency ' + "'" + $id.Replace("'", "''") + "'")
            '$Route = $entry.routes[0]'
            ('$imports["' + $id.Replace('"', '') + '"] = ' + "'" + $filePath.Replace("'", "''") + "'")
            ('if ("' + $id + '" -eq "nr-weights") { $null = Resolve-Models } else { $null = Resolve-Dependency "' + $id + '" ' + $arch + ' }')
        )
        [IO.File]::WriteAllText($tempRunner, ($scriptLines -join "`r`n"), [Text.UTF8Encoding]::new($true))
        $res = Invoke-ChildPs @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-STA', '-File', $tempRunner)
        foreach ($line in ($res.Output -split "`r?`n")) {
            if ($line.Trim()) { Append-Log $line.Trim() }
        }
        return $res
    } finally {
        Remove-Item -LiteralPath $tempRunner -Force -ErrorAction SilentlyContinue
    }
}

function Expand-BundleArchiveTo([string]$archivePath, [string]$destDir) {
    New-Item -ItemType Directory -Force -Path $destDir | Out-Null
    if ($archivePath -like '*.zip') {
        Expand-Archive -LiteralPath $archivePath -DestinationPath $destDir -Force
        return
    }
    $tar = Join-Path $env:SystemRoot 'System32\tar.exe'
    if (-not (Test-Path -LiteralPath $tar -PathType Leaf)) { throw 'System tar.exe unavailable to extract archive.' }
    & $tar -xf $archivePath -C $destDir 2>$null | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "tar.exe exited $LASTEXITCODE extracting $([IO.Path]::GetFileName($archivePath))." }
}

function Invoke-BundleImport([string]$SourcePath, [switch]$Quiet) {
    if (-not (Test-Path -LiteralPath $SourcePath)) { throw "未找到路径: $SourcePath" }
    $bundleWork = Join-Path $env:TEMP ('nrbundle-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Force -Path $bundleWork | Out-Null
    try {
        $scanRoot = $SourcePath
        if (Test-Path -LiteralPath $SourcePath -PathType Leaf) {
            Append-Log "正在解包依赖合集: $([IO.Path]::GetFileName($SourcePath)) ..."
            $scanRoot = Join-Path $bundleWork 'root'
            Expand-BundleArchiveTo $SourcePath $scanRoot
        }
        $subArchives = @(Get-ChildItem -LiteralPath $scanRoot -Recurse -File -ErrorAction SilentlyContinue | Where-Object {
            $_.Name -like '*.zip' -or $_.Name -like '*.7z' -or $_.Name -like '*.tar.gz'
        })
        if ($subArchives.Count -gt 0) {
            $subRoot = Join-Path $bundleWork 'sub'
            $scanRootCopy = Join-Path $bundleWork 'merged'
            Copy-Item -LiteralPath $scanRoot -Destination $scanRootCopy -Recurse -Force
            $idx = 0
            foreach ($sa in $subArchives) {
                $idx++
                $subDest = Join-Path $subRoot ("$idx-" + [IO.Path]::GetFileNameWithoutExtension($sa.Name))
                try { Expand-BundleArchiveTo $sa.FullName $subDest } catch { Append-Log "跳过无法解包的子归档 $($sa.Name): $($_.Exception.Message)" }
            }
            if (Test-Path -LiteralPath $subRoot) { Copy-Item -LiteralPath $subRoot -Destination (Join-Path $scanRootCopy '_sub') -Recurse -Force }
            $scanRoot = $scanRootCopy
        }

        $allFiles = @(Get-ChildItem -LiteralPath $scanRoot -Recurse -File -ErrorAction SilentlyContinue)
        $stageDir = Join-Path $bundleWork 'stage'
        New-Item -ItemType Directory -Force -Path $stageDir | Out-Null
        $tasks = New-Object System.Collections.Generic.List[object]

        # 1. NR weights (prefer 310.9.16.0 over 310.8.0.0)
        $sourcesCfg = Read-DependencySources $here
        $nrEntry = @($sourcesCfg.dependencies | Where-Object { $_.id -eq 'nr-weights' })[0]
        $nrCands = @($allFiles | Where-Object { $_.Name -ieq 'nvngx_dlssnr.dll' })
        $pickedNr = $null
        foreach ($c in $nrCands) {
            $h = (Get-FileHash -LiteralPath $c.FullName -Algorithm SHA256).Hash
            $m = @($nrEntry.models | Where-Object { $_.sha256 -ieq $h })
            if ($m.Count -eq 1) {
                if (-not $pickedNr -or $m[0].profile -eq 'both') { $pickedNr = $c.FullName }
            }
        }
        if ($pickedNr) { $tasks.Add([pscustomobject]@{ id = 'nr-weights'; arch = 64; file = $pickedNr }) }

        # 2. OptiScaler
        $optiCands = @($allFiles | Where-Object { $_.Name -ieq 'OptiScaler.dll' -and (Get-ExeBits $_.FullName) -eq 64 })
        $optiOfficial = @($optiCands | Where-Object { $_.FullName -match 'optiscaler[-_\\/\s]*official' } | Select-Object -First 1)
        $optiCustom = @($optiCands | Where-Object { $_.FullName -notmatch 'optiscaler[-_\\/\s]*official' } | Sort-Object { $_.FullName -match 'custom' } -Descending | Select-Object -First 1)
        if ($optiCustom.Count) { $tasks.Add([pscustomobject]@{ id = 'optiscaler-custom'; arch = 64; file = $optiCustom[0].FullName }) }
        if ($optiOfficial.Count) { $tasks.Add([pscustomobject]@{ id = 'optiscaler-official'; arch = 64; file = $optiOfficial[0].FullName }) }

        # 3. Companion matcher
        $findWithSiblings = {
            param([string]$anchor, [string[]]$companions, [int]$bitsReq)
            $hits = @($allFiles | Where-Object { $_.Name -ieq $anchor -and (-not $bitsReq -or (Get-ExeBits $_.FullName) -eq $bitsReq) })
            foreach ($hit in $hits) {
                $parent = $hit.DirectoryName
                $ok = $true
                foreach ($comp in $companions) {
                    $cp = Join-Path $parent $comp
                    if (-not (Test-Path -LiteralPath $cp -PathType Leaf)) { $ok = $false; break }
                    if ($bitsReq -and $cp -like '*.dll' -and (Get-ExeBits $cp) -ne $bitsReq) { $ok = $false; break }
                }
                if ($ok) { return $hit.FullName }
            }
            return $null
        }

        # Enhanced ASI (AmdSpoofing.asi)
        $asiFile = & $findWithSiblings 'AmdSpoofing.asi' @() 64
        if ($asiFile) { $tasks.Add([pscustomobject]@{ id = 'amd-spoofing-asi'; arch = 64; file = $asiFile }) }

        # FakeNVAPI (fakenvapi.dll)
        $fakeNvapiFile = & $findWithSiblings 'fakenvapi.dll' @() 64
        if ($fakeNvapiFile) { $tasks.Add([pscustomobject]@{ id = 'fakenvapi'; arch = 64; file = $fakeNvapiFile }) }

        $pdPerf = & $findWithSiblings 'PDPerfPlugin.dll' @() 64
        if ($pdPerf) { $tasks.Add([pscustomobject]@{ id = 're-upscaler-base'; arch = 64; file = $pdPerf }) }
        $reFrameworkByGame = @{}
        $bundleName = Split-Path -Leaf $SourcePath.TrimEnd('\', '/')
        $profilePattern = '(?i)(?:^|[^a-z0-9])(re[23478]|dmc5|devilmaycry5)(?![0-9])'
        $bundleProfiles = @([regex]::Matches($bundleName, $profilePattern) |
            ForEach-Object { $_.Groups[1].Value.ToLowerInvariant() } | Select-Object -Unique)
        foreach ($file in $allFiles | Where-Object { $_.Name -ieq 'dinput8.dll' -and (Get-ExeBits $_.FullName) -eq 64 }) {
            $componentPath = $file.FullName.Substring($scanRoot.Length).TrimStart('\', '/')
            $label = "$bundleName/$componentPath"
            if ($componentPath -match $profilePattern) {
                $profile = $Matches[1].ToLowerInvariant()
            } elseif ($bundleProfiles.Count -eq 1) { $profile = $bundleProfiles[0] }
            elseif ($label -match '(?i)reframework|pd[-_ ]upscaler') { $profile = 'custom' }
            else { continue }
            if ($profile -eq 'devilmaycry5') { $profile = 'dmc5' }
            $legacy = $label -match '(?i)tdb(?:49|66|67)(?![0-9])'
            if (-not $reFrameworkByGame.ContainsKey($profile) -or ($reFrameworkByGame[$profile].legacy -and -not $legacy)) {
                $reFrameworkByGame[$profile] = [pscustomobject]@{
                    id = "reframework-$profile"; arch = 64; file = $file.FullName; legacy = $legacy
                }
            }
        }
        foreach ($profile in $reFrameworkByGame.Keys | Sort-Object) { $tasks.Add($reFrameworkByGame[$profile]) }

        # XeSS: prefer newest standalone 2.0+ single-file libxess.dll, fallback to complete 4-file split XeSS
        $xessStandalone = @($allFiles | Where-Object { $_.Name -ieq 'libxess.dll' -and (Get-ExeBits $_.FullName) -eq 64 } |
            ForEach-Object { $v = Get-LocalPeVersion $_.FullName; if ($v -and $v -ge ([version]'4.0.2.0') -and -not (Test-Path -LiteralPath (Join-Path $_.DirectoryName 'igxess.dll') -PathType Leaf)) { [pscustomobject]@{ File = $_.FullName; Ver = $v } } } |
            Sort-Object Ver -Descending | Select-Object -First 1)
        $xessFile = if ($xessStandalone.Count) { $xessStandalone[0].File } else { & $findWithSiblings 'libxess.dll' @('igxess.dll','XeFX.dll','XeFX_Loader.dll') 64 }
        if ($xessFile) { $tasks.Add([pscustomobject]@{ id = 'xess'; arch = 64; file = $xessFile }) }

        $xefgFile = & $findWithSiblings 'libxess_fg.dll' @('libxell.dll') 64
        if ($xefgFile) { $tasks.Add([pscustomobject]@{ id = 'xefg'; arch = 64; file = $xefgFile }) }

        $fsrFile = & $findWithSiblings 'amd_fidelityfx_upscaler_dx12.dll' @() 64
        if ($fsrFile) { $tasks.Add([pscustomobject]@{ id = 'fsr4-xmx'; arch = 64; file = $fsrFile }) }

        foreach ($b in @(64, 32)) {
            $rsF = & $findWithSiblings "ReShade$b.dll" @() $b
            if ($rsF) { $tasks.Add([pscustomobject]@{ id = 'reshade'; arch = $b; file = $rsF }) }
            $vkF = & $findWithSiblings 'vulkan-1.dll' @() $b
            if ($vkF) { $tasks.Add([pscustomobject]@{ id = 'vulkan-loader'; arch = $b; file = $vkF }) }
            $dxvkF = & $findWithSiblings 'd3d9.dll' @('dxgi.dll') $b
            if ($dxvkF) { $tasks.Add([pscustomobject]@{ id = 'dxvk'; arch = $b; file = $dxvkF }) }
            $restF = & $findWithSiblings 'ReshadeEffectShaderToggler.addon' @() $b
            if ($restF) { $tasks.Add([pscustomobject]@{ id = 'rest'; arch = $b; file = $restF }) }
            $stF = & $findWithSiblings "ShaderToggler.addon$b" @() $b
            if ($stF) { $tasks.Add([pscustomobject]@{ id = 'shader-toggler'; arch = $b; file = $stF }) }
        }

        $rsShadersF = & $findWithSiblings 'ReShade.fxh' @('ReShadeUI.fxh') 0
        if ($rsShadersF) { $tasks.Add([pscustomobject]@{ id = 'reshade-shaders'; arch = 64; file = $rsShadersF }) }

        $vortF = & $findWithSiblings 'vort_Motion.fx' @('Includes\vort_Defs.fxh','Includes\vort_MotionUtils.fxh') 0
        if ($vortF) { $tasks.Add([pscustomobject]@{ id = 'vort-motion'; arch = 64; file = $vortF }) }

        $feedF = & $findWithSiblings 'DLSS5_Feed.fx' @() 0
        if ($feedF) { $tasks.Add([pscustomobject]@{ id = 'feed-shader'; arch = 64; file = $feedF }) }

        $obsCands = @($allFiles | Where-Object { $_.Name -ieq 'obs64.exe' })
        foreach ($oc in $obsCands) {
            $rt = Split-Path -Parent (Split-Path -Parent $oc.DirectoryName)
            if ((Test-Path -LiteralPath (Join-Path $rt 'obs-plugins\64bit\xess-obs-bridge.dll') -PathType Leaf) -and
                (Test-Path -LiteralPath (Join-Path $rt 'data') -PathType Container)) {
                $obsZip = Join-Path $stageDir 'portable-obs.zip'
                Compress-Archive -LiteralPath $rt -DestinationPath $obsZip -Force
                $tasks.Add([pscustomobject]@{ id = 'portable-obs'; arch = 64; file = $obsZip })
                break
            }
        }

        $playerExe = @($allFiles | Where-Object { $_.Name -ieq 'mpc-hc64.exe' -and (Get-ExeBits $_.FullName) -eq 64 } | Select-Object -First 1)
        if ($playerExe.Count) {
            $tasks.Add([pscustomobject]@{ id = 'video-player'; arch = 64; file = $playerExe[0].FullName })
        }

        $importedCount = 0
        $summary = New-Object System.Collections.Generic.List[string]
        $failed = New-Object System.Collections.Generic.List[string]
        foreach ($t in $tasks) {
            Append-Log "合集匹配 [$($t.id) x$($t.arch)] <- $($t.file)"
            $impRes = Invoke-SingleImport -id $t.id -arch $t.arch -filePath $t.file
            $ok = if ($t.id -eq 'nr-weights') { (Test-LocalNrReady).Full } else { Test-LocalDepReady $t.id $t.arch }
            if ($ok) {
                $importedCount++
                $summary.Add("$($t.id) (x$($t.arch))")
            } else {
                $errLine = (($impRes.Output -split "`r?`n") | Where-Object { $_.Trim() } | Select-Object -First 1)
                if ($errLine) { $failed.Add("$($t.id) (x$($t.arch)): $($errLine.Trim())") }
                else { $failed.Add("$($t.id) (x$($t.arch))") }
            }
        }
        Refresh-DepsGrid
        $msg = if ($tasks.Count -eq 0) {
            '未在所选包/目录中识别到可导入的依赖组件（请核对文件名及架构）。'
        } else {
            $parts = New-Object System.Collections.Generic.List[string]
            $parts.Add("合集扫描匹配 $($tasks.Count) 项，当前就绪 $importedCount 项：")
            if ($summary.Count -gt 0) { $parts.Add(" - " + ($summary -join "`n - ")) }
            if ($failed.Count -gt 0) {
                $shown = @($failed | Select-Object -First 5)
                $more = if ($failed.Count -gt 5) { "`n   ... 其余 $($failed.Count - 5) 项详见右下角日志" } else { '' }
                $parts.Add("`n未就绪 $($failed.Count) 项：`n ! " + ($shown -join "`n ! ") + $more)
            }
            $parts -join "`n"
        }
        Append-Log ($msg -replace "`n", ' ')
        if (-not $Quiet) {
            [System.Windows.MessageBox]::Show($msg, '合集一键导入完成') | Out-Null
        }
        return $importedCount
    } finally {
        Remove-Item -LiteralPath $bundleWork -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Load-CaptureDefaultsToUi {
    $ini = Join-Path $here 'config\capture_defaults.ini'
    if (-not (Test-Path -LiteralPath $ini -PathType Leaf)) { return }
    $raw = Get-Content -LiteralPath $ini -Encoding UTF8
    $vals = @{}
    foreach ($l in $raw) {
        $t = $l.Trim()
        if (-not $t -or $t.StartsWith(';') -or $t.StartsWith('[')) { continue }
        $idx = $t.IndexOf('=')
        if ($idx -gt 0) {
            $vals[$t.Substring(0, $idx).Trim()] = $t.Substring($idx + 1).Trim()
        }
    }
    $sk = if ($vals['SourceKind'] -ieq 'video') { 'video' } else { 'window' }
    $controls['CmbCapSourceKind'].SelectedIndex = if ($sk -eq 'video') { 1 } else { 0 }
    $ih = $vals['InputHeight']
    $controls['CmbCapInputHeight'].SelectedIndex = if ($ih -eq '720' -and $sk -eq 'video') { 1 } elseif ($ih -eq '1080' -and $sk -eq 'video') { 2 } else { 0 }
    $controls['CmbCapInputHeight'].IsEnabled = ($sk -eq 'video')
    $controls['ChkFollowSource'].IsChecked = ($vals['FollowSource'] -ne '0')
    $controls['TxtFrameRate'].Text = if ($vals['FrameRate']) { $vals['FrameRate'] } else { '60' }
    $controls['CmbPacing'].SelectedIndex = if ($vals['Pacing'] -eq '1') { 1 } else { 0 }
    $dup = [int]($vals['DuplicateDetection'] -as [int])
    $controls['CmbDuplicate'].SelectedIndex = if ($dup -eq 1) { 1 } elseif ($dup -eq 2) { 2 } else { 0 }
    $controls['ChkIdleRedraw'].IsChecked = ($vals['IdleRedraw'] -ne '0')
    $controls['TxtIdleRate'].Text = if ($vals['IdleRate']) { $vals['IdleRate'] } else { '30' }
    $controls['ChkXellPacing'].IsChecked = ($vals['XeLLOwnsPacing'] -eq '1')
    $controls['ChkRtssSync'].IsChecked = ($vals['RTSSSync'] -eq '1')
}

function Invoke-EnhancedVideoPlayer([switch]$SetupOnly) {
    if (-not (Test-LocalDepReady 'video-player' 64)) {
        if ($SetupOnly) { throw 'video-player is not cached.' }
        $ans = [System.Windows.MessageBox]::Show(
            "尚未导入便携视频播放器 (video-player / mpc-hc64.exe)。`n`n点击【是】前往依赖缓存导入。",
            '未导入视频播放器',
            [System.Windows.MessageBoxButton]::YesNo,
            [System.Windows.MessageBoxImage]::Information
        )
        if ($ans -eq [System.Windows.MessageBoxResult]::Yes) { Set-ActivePage 'deps'; Refresh-DepsGrid }
        return
    }
    $playerCache = Join-Path $here 'deps\video-player'
    $playerRuntime = Join-Path $here 'player-runtime'
    $playerExe = Join-Path $playerRuntime 'mpc-hc64.exe'
    $manifest = Join-Path $playerRuntime 'intel-nr-universal-install.txt'
    $suite = Join-Path $playerRuntime 'Intel-NR-Suite'
    $playerPresenter = Join-Path $suite 'intel_nr_presenter.exe'
    if (-not (Test-Path -LiteralPath $playerExe -PathType Leaf)) {
        New-Item -ItemType Directory -Force -Path $playerRuntime | Out-Null
        foreach ($item in Get-ChildItem -LiteralPath $playerCache -Force) {
            if ($item.Name -eq 'IMPORT.json') { continue }
            Copy-Item -LiteralPath $item.FullName -Destination $playerRuntime -Recurse -Force
        }
        Append-Log "已准备便携播放器运行目录: $playerRuntime"
    }
    $legacyHost = Join-Path $suite 'OptiHost.exe'
    if (-not (Test-Path -LiteralPath $manifest -PathType Leaf) -or
        -not (Test-Path -LiteralPath $playerPresenter -PathType Leaf) -or
        (Test-Path -LiteralPath $legacyHost -PathType Leaf)) {
        $nrBackend = if ($controls['CmbNrBackend'].SelectedItem) { [string]$controls['CmbNrBackend'].SelectedItem.Tag } else { 'auto' }
        Append-Log "正在为内置 MPC-HC 部署统一 DX12 Presenter 和 AMD 光流 ($nrBackend)..."
        $res = Invoke-ChildPs @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-STA', '-File', (Join-Path $here 'Install-IntelNR.ps1'), '-Target', $playerExe, '-Route', 'reshade', '-OpticalFlow', 'amd', '-NrBackend', $nrBackend, '-NonInteractive')
        foreach ($l in ($res.Output -split "`r?`n")) { if ($l.Trim()) { Append-Log $l.Trim() } }
        if ($res.ExitCode -ne 0) { throw "MPC-HC 增强部署失败，退出码 $($res.ExitCode)" }
    } elseif (-not (Get-Process -Name 'intel_nr_presenter', 'mpc-hc64' -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -in $playerPresenter, $playerExe })) {
        foreach ($file in @(@('host\intel_nr_presenter.exe', $playerPresenter),
                            @('reshade\intel_nr_overlay.addon64', (Join-Path $playerRuntime 'intel_nr_overlay.addon64')))) {
            $src = Join-Path $here $file[0]
            $dst = $file[1]
            if ((Test-Path -LiteralPath $dst -PathType Leaf) -and
                (Get-FileHash -LiteralPath $src).Hash -ne (Get-FileHash -LiteralPath $dst).Hash) {
                Copy-Item -LiteralPath $src -Destination $dst -Force
                Append-Log "已更新内置播放器中的 $([IO.Path]::GetFileName($dst))。"
            }
        }
    }
    if (-not $SetupOnly) {
        Append-Log "已启动增强视频播放器: $playerExe"
        Start-Process $playerExe -WorkingDirectory $playerRuntime
    }
}

$controls['BtnLaunchVideoPlayer'].Add_Click({
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        Invoke-EnhancedVideoPlayer
    } catch {
        Append-Log "拉起视频播放器失败: $($_.Exception.Message)"
        if (-not $SelfTestPlayerSetup) {
            [System.Windows.MessageBox]::Show("拉起视频播放器失败：`n$($_.Exception.Message)", '错误', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Error) | Out-Null
        }
    } finally {
        $window.Cursor = $null
    }
})

$compatDocs = (Load-CompatRules $here).docs
$controls['BtnOptiWiki'].Add_Click({ if ($compatDocs.optiscaler_compat) { Start-Process $compatDocs.optiscaler_compat } })
$controls['BtnReShadeDocs'].Add_Click({ if ($compatDocs.reshade_compat) { Start-Process $compatDocs.reshade_compat } })
$controls['BtnOpenPkg'].Add_Click({ Start-Process explorer.exe $here })

$controls['BtnScan'].Add_Click({ Run-Scan })
$controls['BtnSyncCompat'].Add_Click({
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        Append-Log '正在同步 OptiScaler / ReShade 官方兼容库...'
        $res = Sync-OfficialCompatDocs -PackageRoot $here
        foreach ($w in $res.Warnings) { Append-Log "警告: $w" }
        Append-Log "同步完成：OptiScaler $($res.OptiCount) / ReShade $($res.ReShadeCount)"
        Run-Scan
    } catch {
        Append-Log "同步失败: $($_.Exception.Message)"
        [System.Windows.MessageBox]::Show("同步官网兼容库失败：`n$($_.Exception.Message)", '同步失败', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Warning) | Out-Null
    } finally {
        $window.Cursor = $null
    }
})
$controls['TxtSearch'].Add_TextChanged({ Apply-GamesFilter })

$controls['BtnAddExe'].Add_Click({
    $d = New-Object System.Windows.Forms.OpenFileDialog
    $d.Title = '选择游戏或播放器主程序 EXE'
    $d.Filter = 'Executable (*.exe)|*.exe'
    if ($d.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
        $p = (Resolve-Path -LiteralPath $d.FileName).Path
        if ($script:customTargets -notcontains $p) {
            $script:customTargets += $p
            $script:customTargets | ConvertTo-Json | Set-Content -LiteralPath $customTargetsFile -Encoding UTF8
        }
        Run-Scan
    }
})

$controls['BtnAddDir'].Add_Click({
    $d = New-Object System.Windows.Forms.FolderBrowserDialog
    $d.Description = '选择游戏或播放器所在文件夹'
    if ($d.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
        $p = (Resolve-Path -LiteralPath $d.SelectedPath).Path
        if ($script:customTargets -notcontains $p) {
            $script:customTargets += $p
            $script:customTargets | ConvertTo-Json | Set-Content -LiteralPath $customTargetsFile -Encoding UTF8
        }
        Run-Scan
    }
})

$legacyGameRoutes = @('re-engine', 'reshade-legacy', 'vulkan-legacy', 'dx9-legacy')
$shaderGameRoutes = @('reshade', 'vulkan', 'dx9', 'reshade-legacy', 'vulkan-legacy', 'dx9-legacy')
function Update-RouteOptionControls {
    $row = $controls['GridGames'].SelectedItem
    $combo = $controls['CmbRoute']
    foreach ($item in $combo.Items | Where-Object { $_.Tag -in $legacyGameRoutes }) {
        $visible = $controls['ChkShowExperimentalOpti'].IsChecked -or ($row -and $row.InstalledRoute -eq $item.Tag)
        $item.Visibility = if ($visible) { 'Visible' } else { 'Collapsed' }
    }
    if ($combo.SelectedItem.Visibility -eq 'Collapsed') { $combo.SelectedIndex = 0 }
    $route = [string]$combo.SelectedItem.Tag
    $isOpti = $route -in 'optiscaler', 're-engine'
    foreach ($name in 'CmbProxyDll', 'CmbSpoofingMode', 'BtnApplySpoofing') {
        $controls[$name].IsEnabled = $isOpti
    }
    $controls['ChkDeployFsr4Xmx'].IsEnabled = $route -and $route -ne 'capture'
    $controls['CmbVariant'].IsEnabled = $route -eq 'optiscaler' -or $route -in $legacyGameRoutes
    $isShader = ($route -in $shaderGameRoutes)
    $controls['RowOpticalFlow'].Visibility = if ($isShader) { 'Visible' } else { 'Collapsed' }
    $controls['CmbOpticalFlow'].IsEnabled = $isShader
    $controls['ChkEnableUiMask'].IsEnabled = $isShader
    $controls['ChkEnableUiMask'].Visibility = if ($isShader) { 'Visible' } else { 'Collapsed' }
    $usesOptiIni = ($route -eq 'optiscaler' -or $route -eq 're-engine' -or $route -in $legacyGameRoutes)
    $controls['RowNrPreset'].Visibility = if ($usesOptiIni) { 'Visible' } else { 'Collapsed' }
    $presetTag = if ($controls['CmbNrPreset'].SelectedItem) { [string]$controls['CmbNrPreset'].SelectedItem.Tag } else { 'b390-smooth' }
    $editIniSwitches = $usesOptiIni -and ($presetTag -ne 'keep-ini')
    $controls['ChkUnlockXeMfg'].Visibility = if ($usesOptiIni) { 'Visible' } else { 'Collapsed' }
    $controls['ChkUnlockXeMfg'].IsEnabled = $editIniSwitches
    $controls['ChkSdrEncoding'].Visibility = if ($usesOptiIni) { 'Visible' } else { 'Collapsed' }
    $controls['ChkSdrEncoding'].IsEnabled = $editIniSwitches
}
$controls['CmbRoute'].Add_SelectionChanged({ Update-RouteOptionControls })
$controls['CmbNrPreset'].Add_SelectionChanged({ Update-RouteOptionControls })
$controls['ChkShowExperimentalOpti'].Add_Checked({ Update-RouteOptionControls })
$controls['ChkShowExperimentalOpti'].Add_Unchecked({ Update-RouteOptionControls })

$controls['GridGames'].Add_SelectionChanged({
    $row = $controls['GridGames'].SelectedItem
    if (-not $row) {
        $controls['BannerAntiCheat'].Visibility = 'Collapsed'
        $controls['BannerGameNote'].Visibility = 'Collapsed'
        $controls['CmbProxyAutoItem'].Content = '自动推荐'
        Update-RouteOptionControls
        return
    }
    $controls['ImgSelectedIcon'].Source = $row.IconBitmap
    $controls['TxtSelectedTitle'].Text = $row.Name
    $controls['TxtSelectedTarget'].Text = $row.ExePath
    $controls['TxtSelectedTarget'].ToolTip = "$($row.ExePath)`n推荐代理: $($row.RecommendedProxy) ($($row.ProxyReason))`n判定: $($row.RecommendReason)"
    $controls['TxtChipApi'].Text = $row.ApiText
    $controls['TxtChipUpscaler'].Text = if ($row.UpscalerText -and $row.UpscalerText -ne '无') { $row.UpscalerText } else { '无原生超分' }
    $controls['TxtChipState'].Text = $row.InstallState
    $controls['CmbProxyAutoItem'].Content = if ($row.RecommendedProxy) { "自动推荐 (→ $($row.RecommendedProxy))" } else { '自动推荐' }
    if ($row.HasAntiCheat) {
        $controls['TxtAntiCheatWarn'].Text = "反作弊: $($row.AntiCheatText)（推荐 capture 零注入）"
        $controls['BannerAntiCheat'].Visibility = 'Visible'
    } else {
        $controls['BannerAntiCheat'].Visibility = 'Collapsed'
    }
    if ($row.RecommendReason) {
        $controls['TxtGameNote'].Text = "规则提示: $($row.RecommendReason)"
        $controls['BannerGameNote'].Visibility = 'Visible'
    } else {
        $controls['BannerGameNote'].Visibility = 'Collapsed'
    }
    $targetRoute = if ($row.InstalledRoute) { $row.InstalledRoute } else { $row.RecommendedRoute }
    foreach ($item in $controls['CmbRoute'].Items) {
        if ($item.Tag -eq $targetRoute) { $controls['CmbRoute'].SelectedItem = $item; break }
    }
    $controls['CmbProxyDll'].SelectedIndex = 0
    Update-RouteOptionControls

    $wantSpoof = if ($row.CurrentSpoofingMode) { [string]$row.CurrentSpoofingMode } else { 'auto' }
    foreach ($si in $controls['CmbSpoofingMode'].Items) {
        if ($si.Tag -eq $wantSpoof) { $controls['CmbSpoofingMode'].SelectedItem = $si; break }
    }
})

$controls['BtnApplySpoofing'].Add_Click({
    $row = $controls['GridGames'].SelectedItem
    if (-not $row) { return }
    $spoofMode = if ($controls['CmbSpoofingMode'].SelectedItem) { [string]$controls['CmbSpoofingMode'].SelectedItem.Tag } else { 'auto' }
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        Append-Log "热切换伪装档位 [$spoofMode] -> $($row.Name)..."
        $res = Invoke-ChildPs @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-STA', '-File', (Join-Path $here 'Install-IntelNR.ps1'), '-Target', $row.ExePath, '-Route', 'apply-spoofing', '-SpoofingMode', $spoofMode, '-NonInteractive')
        $out = $res.Output
        $code = $res.ExitCode
        foreach ($l in ($out -split "`r?`n")) { if ($l.Trim()) { Append-Log $l.Trim() } }
        if ($code -ne 0) {
            [System.Windows.MessageBox]::Show("伪装切换失败（请先安装后再热切换）：`n$out", '提示', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Warning) | Out-Null
        } else {
            Run-Scan
        }
    } catch {
        Append-Log "伪装切换异常: $($_.Exception.Message)"
        [System.Windows.MessageBox]::Show("伪装切换失败：`n$($_.Exception.Message)", '错误', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Error) | Out-Null
    } finally {
        $window.Cursor = $null
    }
})

$controls['BtnInstall'].Add_Click({
    $row = $controls['GridGames'].SelectedItem
    if (-not $row) {
        [System.Windows.MessageBox]::Show('请先选择左侧游戏。', '提示') | Out-Null
        return
    }
    $route = [string]$controls['CmbRoute'].SelectedItem.Tag
    $variant = [string]$controls['CmbVariant'].SelectedItem.Tag
    $opticalFlow = [string]$controls['CmbOpticalFlow'].SelectedItem.Tag
    $bits = if ($row.Bits -eq 32) { 32 } else { 64 }
    if ($route -eq 'capture') {
        Set-ActivePage 'capture'
        Load-CaptureHotkeys
        Refresh-CaptureWindows
        return
    }

    if ($row.HasAntiCheat -and $route -ne 'capture') {
        $warnAns = [System.Windows.MessageBox]::Show(
            "[$($row.Name)] 检测到反作弊：$($row.AntiCheatText)`n推荐改用 [capture] 外部捕获（零注入）。`n确定仍要强行安装注入路线 [$route] 吗？",
            '反作弊确认',
            [System.Windows.MessageBoxButton]::YesNo,
            [System.Windows.MessageBoxImage]::Warning
        )
        if ($warnAns -ne [System.Windows.MessageBoxResult]::Yes) { return }
    }

    $isRePresenter = ($route -in 're-engine-presenter', 're-engine-reshade')
    $isNativeRoute = ($isRePresenter -or $route -in 'reshade', 'vulkan', 'dx9')
    $missingCore = New-Object System.Collections.Generic.List[string]
    if (-not $isNativeRoute -and -not (Test-LocalDepReady "optiscaler-$variant" 64)) { $missingCore.Add("optiscaler-$variant") }
    if ($route -eq 're-engine' -or $isRePresenter) {
        $profile = if ($row.ReProfile) { $row.ReProfile } else {
            Resolve-ReEngineProfile ([IO.Path]::GetFileNameWithoutExtension($row.ExePath)) (Load-CompatRules $here)
        }
        $reFwId = "reframework-$profile"
        if (-not (Test-LocalDepReady $reFwId) -and ($isRePresenter -or (Get-ExeBits (Join-Path $row.GameDir 'dinput8.dll')) -ne 64)) {
            $missingCore.Add("$reFwId (对应游戏 pd-upscaler 版 dinput8.dll)")
        }
        if (-not $isRePresenter -and -not (Test-LocalDepReady 're-upscaler-base') -and -not (Find-ReEnginePdPerf $row.GameDir)) {
            $missingCore.Add('re-upscaler-base (PDPerfPlugin.dll v1.1.2)')
        }
        if (-not $isRePresenter -and -not (Test-LocalDepReady 'xess')) {
            $missingCore.Add('xess (libxess.dll，供 REFramework 选 XeSS 输入免伪装)')
        }
    }
    if (($route -eq 're-engine-reshade' -or $route -in $shaderGameRoutes) -and -not (Test-LocalDepReady 'reshade' $bits)) { $missingCore.Add("reshade (x$bits)") }
    if ($route -in $shaderGameRoutes -and $opticalFlow -eq 'reshade' -and -not (Test-LocalDepReady 'vort-motion' $bits)) { $missingCore.Add('vort-motion (ReShade 光流)') }
    if ($route -in 'vulkan', 'vulkan-legacy', 'dx9', 'dx9-legacy' -and -not (Test-LocalDepReady 'vulkan-loader' $bits)) { $missingCore.Add("vulkan-loader (x$bits)") }
    if ($route -in 'dx9', 'dx9-legacy' -and -not (Test-LocalDepReady 'dxvk' $bits)) { $missingCore.Add("dxvk (x$bits)") }

    if ($missingCore.Count -gt 0) {
        $missingText = $missingCore -join "`n - "
        if ($isRePresenter) {
            $ans = [System.Windows.MessageBox]::Show(
                "缺少以下启动依赖：`n - $missingText`n`n前往依赖页导入？",
                '缺少依赖', [System.Windows.MessageBoxButton]::YesNo, [System.Windows.MessageBoxImage]::Question)
            if ($ans -eq [System.Windows.MessageBoxResult]::Yes) { Set-ActivePage 'deps'; Refresh-DepsGrid }
            return
        }
        $ans = [System.Windows.MessageBox]::Show(
            "缺少以下依赖：`n - $missingText`n`n【是】前往依赖缓存导入；【否】仅部署骨架。",
            '缺少依赖',
            [System.Windows.MessageBoxButton]::YesNoCancel,
            [System.Windows.MessageBoxImage]::Question
        )
        if ($ans -eq [System.Windows.MessageBoxResult]::Yes) { Set-ActivePage 'deps'; Refresh-DepsGrid; return }
        if ($ans -eq [System.Windows.MessageBoxResult]::Cancel) { return }
    }

    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        $nrBackend = if ($controls['CmbNrBackend'].SelectedItem) { [string]$controls['CmbNrBackend'].SelectedItem.Tag } else { 'auto' }
        $proxyDll = if ($controls['CmbProxyDll'].SelectedItem) { [string]$controls['CmbProxyDll'].SelectedItem.Tag } else { 'auto' }
        $spoofMode = if ($controls['CmbSpoofingMode'].SelectedItem) { [string]$controls['CmbSpoofingMode'].SelectedItem.Tag } else { 'auto' }
        $nrPreset = if ($controls['CmbNrPreset'].SelectedItem) { [string]$controls['CmbNrPreset'].SelectedItem.Tag } else { 'b390-smooth' }
        $xemfgUnlock = if ($controls['ChkUnlockXeMfg'].IsChecked) { 'true' } else { 'false' }
        $nrEncoding = if ($controls['ChkSdrEncoding'].IsChecked) { 'sdr' } else { 'auto' }
        Append-Log "安装 [$route / $variant / $nrBackend / proxy=$proxyDll / spoof=$spoofMode / preset=$nrPreset] -> $($row.Name)..."
        $instArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-STA', '-File', (Join-Path $here 'Install-IntelNR.ps1'), '-Target', $row.ExePath, '-Route', $route, '-OpticalFlow', $opticalFlow, '-OptiScalerVariant', $variant, '-NrBackend', $nrBackend, '-ProxyDll', $proxyDll, '-SpoofingMode', $spoofMode, '-NrPreset', $nrPreset, '-XeMfgUnlock', $xemfgUnlock, '-NrEncoding', $nrEncoding, '-NonInteractive')
        if (-not $controls['ChkDeployFsr4Xmx'].IsChecked) { $instArgs += @('-Skip', 'fsr4-xmx') }
        if ($controls['ChkEnableUiMask'].IsEnabled -and $controls['ChkEnableUiMask'].IsChecked) { $instArgs += '-EnableUiMask' }
        $res = Invoke-ChildPs $instArgs
        $out = $res.Output
        $code = $res.ExitCode
        foreach ($l in ($out -split "`r?`n")) { if ($l.Trim()) { Append-Log $l.Trim() } }
        Append-Log "安装结束，退出码: $code"
        if ($code -ne 0) {
            [System.Windows.MessageBox]::Show("安装失败（退出码 $code）：`n$out", '安装失败', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Warning) | Out-Null
        } elseif ($route -eq 're-engine') {
            Append-Log 'RE 专用桥已部署。进游戏关闭自带 FSR 和交错渲染，按 Insert 在 REFramework 的 TemporalUpscaler 中启用 XeSS。按 Home 打开 OptiScaler / Intel NR 面板。帧生成默认关闭。'
        } elseif ($isRePresenter) {
            Append-Log 'RE 原生增强已部署。用 DX12 启动并关闭游戏自带 FSR 和交错渲染。游戏内按 Insert，在 TemporalUpscaler 中启用 Intel NR Presenter。独立增强窗口随首帧打开，超分在增强窗口的 Intel NR 设置中选择。'
        }
        Run-Scan
    } catch {
        Append-Log "安装异常: $($_.Exception.Message)"
        [System.Windows.MessageBox]::Show("安装异常：`n$($_.Exception.Message)", '安装失败', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Error) | Out-Null
    } finally {
        $window.Cursor = $null
    }
})

$controls['BtnUninstall'].Add_Click({
    $row = $controls['GridGames'].SelectedItem
    if (-not $row) { return }
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        Append-Log "卸载还原 $($row.Name)..."
        $res = Invoke-ChildPs @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-STA', '-File', (Join-Path $here 'Install-IntelNR.ps1'), '-Target', $row.ExePath, '-Route', 'remove', '-NonInteractive')
        foreach ($l in ($res.Output -split "`r?`n")) { if ($l.Trim()) { Append-Log $l.Trim() } }
        if ($res.ExitCode -ne 0) {
            [System.Windows.MessageBox]::Show("卸载失败（退出码 $($res.ExitCode)）：`n$($res.Output)", '卸载失败', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Warning) | Out-Null
        }
        Run-Scan
    } catch {
        Append-Log "卸载异常: $($_.Exception.Message)"
        [System.Windows.MessageBox]::Show("卸载异常：`n$($_.Exception.Message)", '卸载失败', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Error) | Out-Null
    } finally {
        $window.Cursor = $null
    }
})

$controls['BtnCleanLegacy'].Add_Click({
    $row = $controls['GridGames'].SelectedItem
    if (-not $row) { return }
    $ans = [System.Windows.MessageBox]::Show(
        "将 [$($row.Name)] 目录残留的旧 Mod 文件移入备份目录（不删游戏原文件），确认继续？",
        '清理旧 Mod',
        [System.Windows.MessageBoxButton]::YesNo,
        [System.Windows.MessageBoxImage]::Question
    )
    if ($ans -ne [System.Windows.MessageBoxResult]::Yes) { return }
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        $res = Invoke-ChildPs @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-STA', '-File', (Join-Path $here 'Install-IntelNR.ps1'), '-Target', $row.ExePath, '-Route', 'clean-legacy', '-NonInteractive')
        foreach ($l in ($res.Output -split "`r?`n")) { if ($l.Trim()) { Append-Log $l.Trim() } }
        if ($res.ExitCode -ne 0) {
            [System.Windows.MessageBox]::Show("清理失败（退出码 $($res.ExitCode)）：`n$($res.Output)", '清理失败', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Warning) | Out-Null
        }
        Run-Scan
    } catch {
        Append-Log "清理异常: $($_.Exception.Message)"
        [System.Windows.MessageBox]::Show("清理异常：`n$($_.Exception.Message)", '清理失败', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Error) | Out-Null
    } finally {
        $window.Cursor = $null
    }
})

$controls['BtnLaunchTarget'].Add_Click({
    $row = $controls['GridGames'].SelectedItem
    if (-not $row) { return }
    $rsCmd = Join-Path $row.GameDir 'Start-With-ReShade.cmd'
    $capCmd = Join-Path $row.GameDir 'Start-OptiHost.cmd'
    if (Test-Path -LiteralPath $rsCmd -PathType Leaf) { Start-Process $rsCmd -WorkingDirectory $row.GameDir }
    elseif (Test-Path -LiteralPath $capCmd -PathType Leaf) { Start-Process $capCmd -WorkingDirectory $row.GameDir }
    else { Start-Process $row.ExePath -WorkingDirectory $row.GameDir }
})

$controls['BtnOpenDir'].Add_Click({
    $row = $controls['GridGames'].SelectedItem
    if ($row -and (Test-Path -LiteralPath $row.GameDir -PathType Container)) { Start-Process explorer.exe $row.GameDir }
})

$controls['BtnCollectLogs'].Add_Click({
    $row = $controls['GridGames'].SelectedItem
    if (-not $row) { return }
    $res = Invoke-ChildPs @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-STA', '-File', (Join-Path $here 'Install-IntelNR.ps1'), '-Target', $row.ExePath, '-Route', 'logs', '-NonInteractive')
    $out = $res.Output
    $aiFile = ''
    foreach ($l in ($out -split "`r?`n")) {
        $t = $l.Trim()
        if ($t) {
            Append-Log $t
            if ($t -match '^AI Diagnostic Report.*:\s*(.+)$') { $aiFile = $Matches[1].Trim() }
        }
    }
    if ($aiFile -and (Test-Path -LiteralPath $aiFile -PathType Leaf)) {
        try { [System.Windows.Clipboard]::SetText((Get-Content -Raw -LiteralPath $aiFile -Encoding UTF8)) } catch {}
        $ans = [System.Windows.MessageBox]::Show(
            "AI 排障单已生成并自动复制到剪贴板（直接粘贴或拖入豆包 / DeepSeek）：`n$aiFile`n`n是否打开文件所在目录？",
            'AI 排障单就绪',
            [System.Windows.MessageBoxButton]::YesNo,
            [System.Windows.MessageBoxImage]::Information
        )
        if ($ans -eq [System.Windows.MessageBoxResult]::Yes) {
            Start-Process explorer.exe "/select,`"$aiFile`""
        }
    }
})

$controls['BtnRefreshDeps'].Add_Click({ Refresh-DepsGrid; Append-Log '已刷新依赖缓存状态。' })

$controls['BtnImportBundleArchive'].Add_Click({
    $d = New-Object System.Windows.Forms.OpenFileDialog
    $d.Title = '选择依赖合集压缩包（.zip / .7z / .tar.gz）'
    $d.Filter = '合集归档 (*.zip;*.7z;*.tar.gz)|*.zip;*.7z;*.tar.gz|All Files (*.*)|*.*'
    if ($d.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { return }
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        $null = Invoke-BundleImport -SourcePath $d.FileName
    } catch {
        Append-Log "合集导入失败: $($_.Exception.Message)"
        [System.Windows.MessageBox]::Show("合集导入失败：`n$($_.Exception.Message)", '错误', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Error) | Out-Null
    } finally {
        $window.Cursor = $null
    }
})

$controls['BtnImportBundleFolder'].Add_Click({
    $d = New-Object System.Windows.Forms.FolderBrowserDialog
    $d.Description = '选择包含第三方依赖文件的文件夹'
    if ($d.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { return }
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        $null = Invoke-BundleImport -SourcePath $d.SelectedPath
    } catch {
        Append-Log "目录批量导入失败: $($_.Exception.Message)"
        [System.Windows.MessageBox]::Show("目录批量导入失败：`n$($_.Exception.Message)", '错误', [System.Windows.MessageBoxButton]::OK, [System.Windows.MessageBoxImage]::Error) | Out-Null
    } finally {
        $window.Cursor = $null
    }
})

$controls['BtnOpenDepUrl'].Add_Click({
    $dep = $controls['GridDeps'].SelectedItem
    if (-not $dep) { return }
    $u = if ($dep.Url) { $dep.Url } elseif ($dep.SuppUrl) { $dep.SuppUrl } else { $null }
    if ($u) { Start-Process $u }
    else { [System.Windows.MessageBox]::Show("组件 $($dep.Id) 无固定公开链接，请直接点击【导入选中项】导入本地文件。", '提示') | Out-Null }
})

$controls['BtnImportDep'].Add_Click({
    $dep = $controls['GridDeps'].SelectedItem
    if (-not $dep) { [System.Windows.MessageBox]::Show('请先在表格中选择一行组件。', '提示') | Out-Null; return }
    if ($dep.Id -eq 'vc-runtime') { if ($dep.Url) { Start-Process $dep.Url }; return }
    $d = New-Object System.Windows.Forms.OpenFileDialog
    $d.Title = "导入 $($dep.Label)"
    $patterns = '*.dll;*.asi;*.zip;*.7z;*.tar.gz;*.fx;*.fxh;*.addon;*.addon64;*.addon32'
    $d.Filter = "支持的文件 ($patterns)|$patterns|All Files (*.*)|*.*"
    if ($d.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { return }
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        $null = Invoke-SingleImport -id $dep.Id -arch ([int]$dep.Arch) -filePath $d.FileName
        Refresh-DepsGrid
    }
    finally { $window.Cursor = $null }
})

$controls['CmbNrBackend'].Add_SelectionChanged({ Refresh-HeaderGpuAndCache })
$controls['CmbCapSourceKind'].Add_SelectionChanged({
    $sk = [string]$controls['CmbCapSourceKind'].SelectedItem.Tag
    $controls['CmbCapInputHeight'].IsEnabled = ($sk -eq 'video')
    if ($sk -ne 'video') { $controls['CmbCapInputHeight'].SelectedIndex = 0 }
})

$controls['BtnSaveCapture'].Add_Click({
    $sk = [string]$controls['CmbCapSourceKind'].SelectedItem.Tag
    $ih = if ($sk -eq 'video') { [string]$controls['CmbCapInputHeight'].SelectedItem.Tag } else { '0' }
    $follow = if ($controls['ChkFollowSource'].IsChecked) { 1 } else { 0 }
    $fps = [Math]::Max(15, [Math]::Min(360, ([int]($controls['TxtFrameRate'].Text -as [int]))))
    if ($fps -lt 15) { $fps = 60 }
    $pacing = [string]$controls['CmbPacing'].SelectedItem.Tag
    $dup = [string]$controls['CmbDuplicate'].SelectedItem.Tag
    $idle = if ($controls['ChkIdleRedraw'].IsChecked) { 1 } else { 0 }
    $idleRate = [Math]::Max(15, [Math]::Min(360, ([int]($controls['TxtIdleRate'].Text -as [int]))))
    if ($idleRate -lt 15) { $idleRate = 30 }
    $xell = if ($controls['ChkXellPacing'].IsChecked) { 1 } else { 0 }
    $rtss = if ($controls['ChkRtssSync'].IsChecked) { 1 } else { 0 }

    $lines = @(
        '; Applied at the next host start. Games retain their own render/client size.'
        '[OBS]'
        "SourceKind=$sk"
        "InputHeight=$ih"
        ''
        '[CaptureTiming]'
        "FollowSource=$follow"
        "FrameRate=$fps"
        "Pacing=$pacing"
        "DuplicateDetection=$dup"
        "IdleRedraw=$idle"
        "IdleRate=$idleRate"
        "XeLLOwnsPacing=$xell"
        "RTSSSync=$rtss"
    )
    [IO.File]::WriteAllText((Join-Path $here 'config\capture_defaults.ini'), ($lines -join "`r`n") + "`r`n", [Text.UTF8Encoding]::new($false))
    Append-Log "已保存 capture_defaults.ini (SourceKind=$sk, FPS=$fps, Pacing=$pacing)"
})

$script:captureProcess = $null
$script:captureStopEvent = $null
$script:captureStopRequested = $false
$script:captureTargetLabel = ''
$script:captureCountdown = 0

function Initialize-CaptureWindowApi {
    if ('IntelNrCaptureWindows' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

public static class IntelNrCaptureWindows {
    public sealed class Target {
        public long Handle { get; set; }
        public string Label { get; set; }
        public override string ToString() { return Label ?? ""; }
    }
    [StructLayout(LayoutKind.Sequential)]
    private struct Rect { public int Left, Top, Right, Bottom; }
    private delegate bool EnumProc(IntPtr hwnd, IntPtr parameter);
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumProc callback, IntPtr parameter);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern bool IsIconic(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] private static extern IntPtr GetAncestor(IntPtr hwnd, uint flags);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out int pid);
    [DllImport("user32.dll")] public static extern bool AllowSetForegroundWindow(int pid);
    [DllImport("user32.dll")] private static extern bool GetClientRect(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetWindowText(IntPtr hwnd, StringBuilder title, int capacity);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetWindowTextLength(IntPtr hwnd);
    [DllImport("dwmapi.dll")] private static extern int DwmGetWindowAttribute(IntPtr hwnd, int attribute, out int value, int size);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern uint GetPrivateProfileStringW(string section, string key, string fallback, StringBuilder text, int capacity, string path);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
    public static extern bool WritePrivateProfileStringW(string section, string key, string value, string path);
    [DllImport("kernel32.dll")] private static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
    [DllImport("kernel32.dll")] private static extern bool CloseHandle(IntPtr handle);
    [DllImport("advapi32.dll")] private static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
    [DllImport("advapi32.dll")] private static extern bool GetTokenInformation(IntPtr token, int info, IntPtr output, int size, out int length);
    [DllImport("advapi32.dll")] private static extern IntPtr GetSidSubAuthorityCount(IntPtr sid);
    [DllImport("advapi32.dll")] private static extern IntPtr GetSidSubAuthority(IntPtr sid, uint index);

    public static int ProcessIntegrity(IntPtr process) {
        IntPtr token;
        if (process == IntPtr.Zero || !OpenProcessToken(process, 0x0008, out token)) return 0;
        var buffer = IntPtr.Zero;
        try {
            const int tokenIntegrityLevel = 25;
            int size;
            GetTokenInformation(token, tokenIntegrityLevel, IntPtr.Zero, 0, out size);
            if (size <= 0) return 0;
            buffer = Marshal.AllocHGlobal(size);
            if (!GetTokenInformation(token, tokenIntegrityLevel, buffer, size, out size)) return 0;
            IntPtr sid = Marshal.ReadIntPtr(buffer);
            uint count = Marshal.ReadByte(GetSidSubAuthorityCount(sid));
            return count != 0 ? Marshal.ReadInt32(GetSidSubAuthority(sid, count - 1)) : 0;
        } finally {
            if (buffer != IntPtr.Zero) Marshal.FreeHGlobal(buffer);
            CloseHandle(token);
        }
    }

    public static int TargetIntegrity(long handle) {
        int pid;
        if (GetWindowThreadProcessId(new IntPtr(handle), out pid) == 0) return 0;
        IntPtr target = OpenProcess(0x1000, false, pid);
        if (target == IntPtr.Zero) return 0;
        try {
            return ProcessIntegrity(target);
        } finally {
            CloseHandle(target);
        }
    }

    public static string ReadHotkey(string path, string key) {
        var value = new StringBuilder(64);
        if (GetPrivateProfileStringW("IntelNR_Overlay", key, "", value, value.Capacity, path) >= value.Capacity - 1)
            return "";
        return value.ToString();
    }

    private static Target Describe(IntPtr hwnd, int managerPid) {
        int pid, cloaked;
        Rect client;
        if (hwnd == IntPtr.Zero || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
            GetWindowThreadProcessId(hwnd, out pid) == 0 || pid == managerPid ||
            (DwmGetWindowAttribute(hwnd, 14, out cloaked, 4) == 0 && cloaked != 0) ||
            !GetClientRect(hwnd, out client) || client.Right <= 0 || client.Bottom <= 0)
            return null;
        int length = GetWindowTextLength(hwnd);
        if (length == 0) return null;
        var title = new StringBuilder(length + 1);
        if (GetWindowText(hwnd, title, title.Capacity) == 0) return null;
        string processName;
        try {
            using (var process = Process.GetProcessById(pid)) processName = process.ProcessName;
        } catch (ArgumentException) { return null; }
        if (String.Equals(processName, "intel_nr_presenter", StringComparison.OrdinalIgnoreCase) ||
            String.Equals(processName, "OptiHost", StringComparison.OrdinalIgnoreCase) ||
            String.Equals(processName, "OptiHostLauncher", StringComparison.OrdinalIgnoreCase))
            return null;
        return new Target { Handle = hwnd.ToInt64(), Label = String.Format("{0}  ·  {1}  ·  {2}×{3}",
            title, processName, client.Right, client.Bottom) };
    }

    public static Target[] List(int managerPid) {
        var windows = new List<Target>();
        EnumWindows(delegate(IntPtr hwnd, IntPtr parameter) {
            Target target = Describe(hwnd, managerPid);
            if (target != null) windows.Add(target);
            return true;
        }, IntPtr.Zero);
        return windows.ToArray();
    }

    public static Target Foreground(int managerPid) {
        return Describe(GetAncestor(GetForegroundWindow(), 2), managerPid);
    }
}
'@
}

$script:captureHotkeyIni = Join-Path $here 'capture-runtime\intel_nr_overlay.ini'
$script:captureHotkeyDefaults = [ordered]@{
    HotkeyPanel = 'Ctrl+Insert'
    HotkeyFullscreen = 'Ctrl+Shift+Enter'
    HotkeyScreenshot = 'F11'
    HotkeyOverlay = 'End'
    HotkeyNr = 'PageUp'
    HotkeySplit = 'PageDown'
    HotkeyStopCapture = 'Ctrl+Shift+F12'
}
$script:captureHotkeyNames = @{
    0x2D = 'Insert'; 0x2E = 'Delete'; 0x24 = 'Home'; 0x23 = 'End'
    0x21 = 'PageUp'; 0x22 = 'PageDown'; 0x0D = 'Enter'; 0x09 = 'Tab'
    0x20 = 'Space'; 0x13 = 'Pause'; 0x91 = 'ScrollLock'; 0x2C = 'PrintScreen'
    0x6B = 'Add'; 0x6D = 'Subtract'; 0x6A = 'Multiply'; 0x6F = 'Divide'
    0xC0 = [string][char]96; 0xBD = '-'; 0xBB = '='; 0xDB = '['
    0xDD = ']'; 0xDC = '\'; 0xBA = ';'; 0xDE = "'"; 0xBC = ','; 0xBE = '.'; 0xBF = '/'
}
$script:captureHotkeyCodes = @{ Ins = 0x2D; Del = 0x2E; PgUp = 0x21; PgDn = 0x22; Return = 0x0D; Oem3 = 0xC0 }
foreach ($entry in $script:captureHotkeyNames.GetEnumerator()) { $script:captureHotkeyCodes[$entry.Value] = $entry.Key }
$script:captureHotkeyModifierKeys = @(0x10, 0x11, 0x12, 0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0x5B, 0x5C)
$script:captureHotkeyRecord = ''
$script:captureHotkeyHint = ''

function Format-CaptureHotkey([int]$VirtualKey, [int]$Modifiers) {
    if ($VirtualKey -le 0 -or $VirtualKey -gt 0xFE -or ($Modifiers -band (-bnot 7)) -or
        $VirtualKey -in $script:captureHotkeyModifierKeys -or $VirtualKey -eq 0x1B -or
        ($VirtualKey -eq 0x2E -and ($Modifiers -band 3) -eq 3) -or
        ($VirtualKey -eq 0x09 -and ($Modifiers -band 1))) { return $null }
    $prefix = ''
    if ($Modifiers -band 2) { $prefix += 'Ctrl+' }
    if ($Modifiers -band 1) { $prefix += 'Alt+' }
    if ($Modifiers -band 4) { $prefix += 'Shift+' }
    $key = $script:captureHotkeyNames[$VirtualKey]
    if ($null -eq $key) {
        $key = if (($VirtualKey -ge 0x30 -and $VirtualKey -le 0x39) -or ($VirtualKey -ge 0x41 -and $VirtualKey -le 0x5A)) {
            [string][char]$VirtualKey
        } elseif ($VirtualKey -ge 0x70 -and $VirtualKey -le 0x87) {
            'F' + ($VirtualKey - 0x70 + 1)
        } elseif ($VirtualKey -ge 0x60 -and $VirtualKey -le 0x69) {
            'Numpad' + ($VirtualKey - 0x60)
        } else {
            'VK_0x{0:X2}' -f $VirtualKey
        }
    }
    return $prefix + $key
}

function Convert-CaptureHotkey([string]$Text) {
    if ($Text.Trim() -ieq 'None') { return 'None' }
    $parts = $Text -split '\+'
    $mods = 0
    for ($i = 0; $i -lt $parts.Count - 1; $i++) {
        $mod = switch ($parts[$i].Trim()) { 'Ctrl' { 2 } 'Alt' { 1 } 'Shift' { 4 } default { 0 } }
        if (-not $mod -or ($mods -band $mod)) { return $null }
        $mods = $mods -bor $mod
    }
    $key = $parts[-1].Trim()
    $vk = $script:captureHotkeyCodes[$key]
    if ($null -eq $vk) {
        $vk = switch -Regex ($key) {
            '^[A-Z0-9]$'             { [int][char]$key.ToUpperInvariant(); break }
            '^F([1-9]|1[0-9]|2[0-4])$' { 0x70 + [int]$Matches[1] - 1; break }
            '^Numpad([0-9])$'        { 0x60 + [int]$Matches[1]; break }
            '^VK_0x([0-9A-F]{2})$'  { [Convert]::ToInt32($Matches[1], 16); break }
            default                 { 0 }
        }
    }
    return Format-CaptureHotkey $vk $mods
}

function Get-CaptureHotkeyHint {
    $hint = foreach ($item in @(@('HotkeyPanel', '打开面板'), @('HotkeyFullscreen', '切换全屏'), @('HotkeyStopCapture', '停止捕获'))) {
        $key = $script:captureHotkeyValues[$item[0]]
        if ($key -eq 'None') { "$($item[1])快捷键已禁用" } else { "$key $($item[1])" }
    }
    return ($hint -join ' · ')
}

function Show-CaptureHotkeys {
    foreach ($key in $script:captureHotkeyDefaults.Keys) {
        $controls[$key].Text = if ($key -eq $script:captureHotkeyRecord) { '按键… (Esc 取消)' } else { $script:captureHotkeyValues[$key] }
    }
    $controls['ChkCaptureHotkeyBlock'].IsChecked = $script:captureHotkeyValues['HotkeyBlockGame'] -eq '1'
    $previousHint = $script:captureHotkeyHint
    $script:captureHotkeyHint = Get-CaptureHotkeyHint
    if (-not $controls['TxtCaptureStatus'].Text -or $controls['TxtCaptureStatus'].Text -eq $previousHint) {
        $controls['TxtCaptureStatus'].Text = $script:captureHotkeyHint
    }
}

function Load-CaptureHotkeys {
    $script:captureHotkeyValues = @{}
    $exists = Test-Path -LiteralPath $script:captureHotkeyIni -PathType Leaf
    if ($exists) { Initialize-CaptureWindowApi }
    foreach ($name in $script:captureHotkeyDefaults.Keys) {
        $value = if ($exists) { Convert-CaptureHotkey ([IntelNrCaptureWindows]::ReadHotkey($script:captureHotkeyIni, $name)) }
        $script:captureHotkeyValues[$name] = if ($null -eq $value) { $script:captureHotkeyDefaults[$name] } else { $value }
    }
    $script:captureHotkeyValues['HotkeyBlockGame'] = if ($exists -and
        [IntelNrCaptureWindows]::ReadHotkey($script:captureHotkeyIni, 'HotkeyBlockGame').Trim() -eq '0') { '0' } else { '1' }
    Show-CaptureHotkeys
}

function Save-CaptureHotkeys([System.Collections.IDictionary]$Changes) {
    Initialize-CaptureWindowApi
    if (-not (Test-Path -LiteralPath $script:captureHotkeyIni -PathType Leaf)) {
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $script:captureHotkeyIni) | Out-Null
        $template = Join-Path $here 'config\intel_nr_overlay.ini'
        if (Test-Path -LiteralPath $template -PathType Leaf) {
            Copy-Item -LiteralPath $template -Destination $script:captureHotkeyIni
        }
        $initial = $script:captureHotkeyValues.Clone()
        foreach ($name in $Changes.Keys) { $initial[$name] = $Changes[$name] }
        $Changes = $initial
    }
    foreach ($entry in $Changes.GetEnumerator()) {
        if (-not [IntelNrCaptureWindows]::WritePrivateProfileStringW('IntelNR_Overlay', $entry.Key, $entry.Value, $script:captureHotkeyIni)) {
            $errorCode = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
            throw "无法保存快捷键 $($entry.Key)（Win32 $errorCode）。"
        }
    }
}

function Apply-CaptureHotkeyChanges([System.Collections.IDictionary]$Changes) {
    try {
        Save-CaptureHotkeys $Changes
    } catch {
        Append-Log $_.Exception.Message
        $controls['TxtCaptureStatus'].Text = $_.Exception.Message
    } finally {
        $script:captureHotkeyRecord = ''
        Load-CaptureHotkeys
    }
}

foreach ($name in $script:captureHotkeyDefaults.Keys) {
    $box = $controls[$name]
    $box.Add_GotKeyboardFocus({
        param($sender, $event)
        $script:captureHotkeyRecord = $sender.Name
        Show-CaptureHotkeys
    })
    $box.Add_PreviewMouseLeftButtonDown({
        param($sender, $event)
        $script:captureHotkeyRecord = $sender.Name
        Show-CaptureHotkeys
    })
    $box.Add_LostKeyboardFocus({
        param($sender, $event)
        if ($script:captureHotkeyRecord -eq $sender.Name) {
            $script:captureHotkeyRecord = ''
            Show-CaptureHotkeys
        }
    })
    $box.Add_PreviewKeyDown({
        param($sender, $event)
        if ($script:captureHotkeyRecord -ne $sender.Name) { return }
        $event.Handled = $true
        if ($event.IsRepeat) { return }
        $key = switch ([string]$event.Key) {
            'System' { $event.SystemKey }
            'ImeProcessed' { $event.ImeProcessedKey }
            'DeadCharProcessed' { $event.DeadCharProcessedKey }
            default { $event.Key }
        }
        $vk = [System.Windows.Input.KeyInterop]::VirtualKeyFromKey($key)
        if ($vk -eq 0x1B) {
            $script:captureHotkeyRecord = ''
            Show-CaptureHotkeys
            return
        }
        $mods = [int][System.Windows.Input.Keyboard]::Modifiers
        if ($mods -band 8) { return }
        $value = if ($vk -in 0x08, 0x2E) { 'None' } else { Format-CaptureHotkey $vk $mods }
        if ($null -ne $value) {
            $changes = @{}
            $changes[$sender.Name] = $value
            Apply-CaptureHotkeyChanges $changes
        }
    })
}
$controls['ChkCaptureHotkeyBlock'].Add_Click({
    $value = if ($controls['ChkCaptureHotkeyBlock'].IsChecked) { '1' } else { '0' }
    Apply-CaptureHotkeyChanges @{ HotkeyBlockGame = $value }
})
$controls['BtnResetCaptureHotkeys'].Add_Click({
    $defaults = @{ HotkeyBlockGame = '1' }
    foreach ($name in $script:captureHotkeyDefaults.Keys) { $defaults[$name] = $script:captureHotkeyDefaults[$name] }
    Apply-CaptureHotkeyChanges $defaults
})

function Update-CaptureControls {
    $running = $script:captureProcess -and -not $script:captureProcess.HasExited
    $counting = $script:captureCountdown -gt 0
    $ready = -not ($running -or $counting)
    foreach ($name in 'CmbCaptureWindow','BtnRefreshCaptureWindows','CmbCaptureMode','CmbCaptureBackend','BtnCaptureForeground') {
        $controls[$name].IsEnabled = $ready
    }
    $controls['BtnStartCapture'].IsEnabled = $ready -and ($null -ne $controls['CmbCaptureWindow'].SelectedItem)
    $controls['BtnStopCapture'].IsEnabled = $counting -or ($running -and -not $script:captureStopRequested)
    $controls['BtnOpenCapturePanel'].IsEnabled = -not ($counting -or ($running -and $script:captureStopRequested))
    $controls['ExpCaptureHotkeys'].IsEnabled = $ready
}

function Refresh-CaptureWindows {
    try {
        Initialize-CaptureWindowApi
        $combo = $controls['CmbCaptureWindow']
        $selected = $combo.SelectedItem
        $combo.ItemsSource = @([IntelNrCaptureWindows]::List($PID))
        $combo.SelectedItem = $combo.ItemsSource | Where-Object Handle -EQ $selected.Handle | Select-Object -First 1
        if ($combo.SelectedIndex -lt 0 -and $combo.Items.Count) { $combo.SelectedIndex = 0 }
        Update-CaptureControls
    } catch {
        $controls['TxtCaptureStatus'].Text = "枚举窗口失败：$($_.Exception.Message)"
    }
}

function Copy-CaptureFile([string]$Source, [string]$Destination) {
    $item = Get-Item -LiteralPath $Source
    if (Test-Path -LiteralPath $Destination -PathType Leaf) {
        $old = Get-Item -LiteralPath $Destination
        if ($old.Length -eq $item.Length -and $old.LastWriteTimeUtc -eq $item.LastWriteTimeUtc) { return }
    }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Destination) | Out-Null
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}

function Copy-CaptureTree([string]$Source, [string]$Destination) {
    if (-not (Test-Path -LiteralPath $Source -PathType Container)) { return }
    foreach ($file in Get-ChildItem -LiteralPath $Source -File -Recurse -Force) {
        if ($file.Name -eq 'IMPORT.json') { continue }
        $relative = $file.FullName.Substring($Source.Length + 1)
        Copy-CaptureFile $file.FullName (Join-Path $Destination $relative)
    }
}

function Sync-CaptureRuntime([string]$Runtime, [string]$Backend) {
    Copy-CaptureFile (Join-Path $here 'host\intel_nr_presenter.exe') (Join-Path $Runtime 'intel_nr_presenter.exe')
    Copy-CaptureFile (Join-Path $here 'runtime\nr_hdr_proxy.hlsl') (Join-Path $Runtime 'nr_hdr_proxy.hlsl')
    $fullBridge = if ($Backend -eq 'b390') { Join-Path $here 'nr-intel\b390\full\nrvk_bridge.dll' } else { Join-Path $here 'runtime\nrvk_bridge.dll' }
    Copy-CaptureFile $fullBridge (Join-Path $Runtime 'nrvk_bridge.dll')
    foreach ($profile in 'full', 'small') {
        $source = Join-Path $here "nr-intel\$profile"
        $dest = Join-Path $Runtime "nr-intel\$profile"
        Copy-CaptureTree (Join-Path $source 'manifest') (Join-Path $dest 'manifest')
        Copy-CaptureTree (Join-Path $source 'assets') (Join-Path $dest 'assets')
        if ($Backend -eq 'b390') {
            foreach ($name in 'ptl.zebin','kernels.spv','nrvk_bridge.dll','refit.delta') {
                if (-not (Test-Path -LiteralPath (Join-Path $here "nr-intel\b390\$profile\$name") -PathType Leaf)) { continue }
                Copy-CaptureFile (Join-Path $here "nr-intel\b390\$profile\$name") (Join-Path $dest $name)
            }
            $inactive = @('bmg.zebin')
        } else {
            Copy-CaptureFile (Join-Path $source 'bmg.zebin') (Join-Path $dest 'bmg.zebin')
            $bridge = if ($profile -eq 'full') { $fullBridge } else { Join-Path $source 'nrvk_bridge.dll' }
            Copy-CaptureFile $bridge (Join-Path $dest 'nrvk_bridge.dll')
            $inactive = @('ptl.zebin', 'kernels.spv')
        }
        foreach ($name in $inactive) {
            $path = Join-Path $dest $name
            if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path -Force }
        }
    }
    foreach ($dep in 'xefg','xess','fsr') {
        Copy-CaptureTree (Join-Path $here "deps\$dep\x64") $Runtime
    }
    $defaults = Join-Path $here 'config\capture_defaults.ini'
    if (Test-Path -LiteralPath $defaults -PathType Leaf) {
        Copy-CaptureFile $defaults (Join-Path $Runtime 'capture_defaults.ini')
    }
    $overlay = Join-Path $here 'config\intel_nr_overlay.ini'
    $overlayDest = Join-Path $Runtime 'intel_nr_overlay.ini'
    if ((Test-Path -LiteralPath $overlay -PathType Leaf) -and -not (Test-Path -LiteralPath $overlayDest)) {
        Copy-CaptureFile $overlay $overlayDest
    }
}

function Start-WindowCapture($Target) {
    if (-not $Target) { return }
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        $runtime = Join-Path $here 'capture-runtime'
        $exe = Join-Path $runtime 'intel_nr_presenter.exe'
        if (Get-Process -Name 'intel_nr_presenter' -ErrorAction SilentlyContinue | Where-Object Path -EQ $exe) {
            throw '本套件已有增强会话。请先停止该会话。'
        }
        $mode = [string]$controls['CmbCaptureMode'].SelectedItem.Tag
        $preference = [string]$controls['CmbCaptureBackend'].SelectedItem.Tag
        $backend = Resolve-NrBackendProfile $here $preference
        if (-not (Test-Path -LiteralPath $script:captureHotkeyIni -PathType Leaf)) {
            Save-CaptureHotkeys @{}
        }
        Sync-CaptureRuntime $runtime $backend
        Load-CaptureHotkeys
        if ($mode -eq 'obs') {
            $obs = Join-Path $here 'deps\obs\runtime'
            try {
                if ((Test-Path -LiteralPath (Join-Path $obs 'bin\64bit\obs64.exe') -PathType Leaf) -and
                    (Test-Path -LiteralPath (Join-Path $obs 'obs-plugins\64bit\xess-obs-bridge.dll') -PathType Leaf)) {
                    Copy-CaptureTree $obs (Join-Path $runtime 'obs\runtime')
                } else {
                    $mode = 'wgc'
                    Append-Log '便携 OBS 缓存不完整，使用 WGC。'
                }
            } catch {
                $mode = 'wgc'
                Append-Log "便携 OBS 同步失败，使用 WGC：$($_.Exception.Message)"
            }
        }
        Initialize-CaptureWindowApi
        $launch = @{
            FilePath = $exe
            WorkingDirectory = $runtime
            WindowStyle = 'Hidden'
            PassThru = $true
            ArgumentList = @('--capture-hwnd', [string]$Target.Handle, '--capture-mode', $mode)
        }
        $targetIntegrity = [IntelNrCaptureWindows]::TargetIntegrity($Target.Handle)
        $script:captureProcess = Start-Process @launch
        $script:captureStopEvent = [Threading.EventWaitHandle]::new($false, 'ManualReset', "Local\IntelNR_Capture_Stop_$($script:captureProcess.Id)")
        $script:captureStopRequested = $false
        $script:captureTargetLabel = $Target.Label
        $presenterIntegrity = [IntelNrCaptureWindows]::ProcessIntegrity($script:captureProcess.Handle)
        $hint = if ($presenterIntegrity -gt 0 -and $targetIntegrity -gt $presenterIntegrity) {
            '游戏权限高于增强进程，请用「打开增强面板」。'
        } else { $script:captureHotkeyHint }
        $controls['TxtCaptureStatus'].Text = "已启动 $($mode.ToUpperInvariant())：$($Target.Label)  ·  $hint"
        Append-Log $controls['TxtCaptureStatus'].Text
    } catch {
        $controls['TxtCaptureStatus'].Text = "启动增强失败：$($_.Exception.Message)"
        Append-Log $controls['TxtCaptureStatus'].Text
    } finally {
        $window.Cursor = $null
        Update-CaptureControls
    }
}

function Request-CapturePanel([int]$ProcessId) {
    $signal = [Threading.EventWaitHandle]::OpenExisting("Local\IntelNR_Capture_Panel_$ProcessId")
    try {
        $null = [IntelNrCaptureWindows]::AllowSetForegroundWindow($ProcessId)
        return $signal.Set()
    } finally { $signal.Dispose() }
}

$controlGroups = [ordered]@{
    'Intel NR' = [ordered]@{
        EnableNR          = @('启用 Intel NR', $true)
        NrModel           = @('模型', 0, @('Full', 'Small'))
        NrInputHeight     = @('输入高度', 0, @('原生', '360', '480', '540', '720', '1080'), @(0, 360, 480, 540, 720, 1080))
        NrStyle           = @('风格', 0, @('经典', '自然', '电影'))
        NrIntensity       = @('强度', 1.0, 2.0)
        NrStructure       = @('结构', 1.0, 2.0)
        NrTone            = @('色调', 1.0, 2.0)
        NrDisplayStrength = @('显示强度', 1.0, 1.0)
        NrShadowFloor     = @('阴影下限', 0.35, 1.0)
        NrAutoMask        = @('自动遮罩', $true)
    }
    '超分' = [ordered]@{
        ScaleToMonitor    = @('铺满显示器', $false)
        UpscalerMode      = @('超分算法', 0, @('关闭 / 双线性', 'Intel VSR', 'XeSS 2', 'FSR4 XMX'))
        XeSSQuality       = @('XeSS 画质', 0, @('自动', 'Ultra Performance', 'Performance', 'Balanced', 'Quality', 'Ultra Quality', 'Ultra Quality+', 'Native AA'))
        VsrQuality        = @('VSR 画质', 0, @('HQ', 'Fast', 'Basic'))
        UpscalerSharpness = @('锐度', 0.0, 1.0)
    }
    '帧生成与光流' = [ordered]@{
        FgMultiplier   = @('XeFG 帧生成', 2, @('关闭', '2X', '3X', '4X'), @(0, 2, 3, 4))
        EnableXeLL     = @('XeLL 低延迟', $true)
        BaseFpsLimit   = @('基帧率限制', 0, @('关闭 (不限)', '自动 (刷新率 ÷ 倍率)', '30', '36', '40', '45', '48', '50', '54', '60', '72', '80', '90', '120'))
        OpticalFlowMode = @('光流 / MV 来源', 1, @('自动', '强制 AMD 光流', '仅源 MV / ReShade 光流', '关闭光流 (零 MV)'))
    }
    '窗口与辅助' = [ordered]@{
        EnableOverlay    = @('启用增强覆盖', $true)
        DetachedWindow   = @('独立增强窗', $false)
        KeepAspect       = @('保持画面比例', $true)
        MouseMapEnabled  = @('缩放鼠标映射', $true)
        EnableHud        = @('监控 HUD', $true)
        SplitCompare     = @('分屏对比', $false)
        SyncBackpressure = @('1:1 同步背压', $true)
    }
}
$controlFields = [ordered]@{}
foreach ($group in $controlGroups.GetEnumerator()) {
    $parent = if ($group.Key -eq 'Intel NR') { $controls['ControlNrFields'] } else { $controls['ControlOtherFields'] }
    $card = [System.Windows.Controls.Border]::new()
    $card.Background = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#121824')
    $card.BorderBrush = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#222D40')
    $card.BorderThickness = [System.Windows.Thickness]::new(1)
    $card.CornerRadius = [System.Windows.CornerRadius]::new(8)
    $card.Padding = [System.Windows.Thickness]::new(14, 12, 14, 8)
    $card.Margin = [System.Windows.Thickness]::new(0, 0, 0, 10)
    $body = [System.Windows.Controls.StackPanel]::new()
    $card.Child = $body
    $title = [System.Windows.Controls.TextBlock]::new()
    $title.Text = $group.Key
    $title.FontSize = 14
    $title.FontWeight = [System.Windows.FontWeights]::SemiBold
    $title.Margin = [System.Windows.Thickness]::new(0, 0, 0, 8)
    [void]$body.Children.Add($title)
    foreach ($entry in $group.Value.GetEnumerator()) {
        $label, $default, $options, $values = $entry.Value
        $row = [System.Windows.Controls.DockPanel]::new()
        $row.Margin = [System.Windows.Thickness]::new(0, 0, 0, 6)
        $max = $null
        if ($default -is [bool]) {
            $inputControl = [System.Windows.Controls.CheckBox]::new()
            $inputControl.Content = $label
            $inputControl.Margin = [System.Windows.Thickness]::new(0, 4, 0, 4)
        } else {
            $caption = [System.Windows.Controls.Label]::new()
            $caption.Content = $label
            $caption.Width = 110
            $caption.Foreground = [System.Windows.Media.BrushConverter]::new().ConvertFromString('#9FB0C9')
            [void]$row.Children.Add($caption)
            if ($options -is [array]) {
                $inputControl = [System.Windows.Controls.ComboBox]::new()
                $inputControl.SelectedValuePath = 'Tag'
                for ($i = 0; $i -lt $options.Count; $i++) {
                    $option = [System.Windows.Controls.ComboBoxItem]::new()
                    $option.Content = $options[$i]
                    $option.Tag = if ($values) { $values[$i] } else { $i }
                    [void]$inputControl.Items.Add($option)
                }
            } else {
                $inputControl = [System.Windows.Controls.TextBox]::new()
                $max = [double]$options
                $inputControl.ToolTip = "0–$max"
            }
            $caption.Target = $inputControl
        }
        [void]$row.Children.Add($inputControl)
        [void]$body.Children.Add($row)
        $controlFields[$entry.Key] = @{ Input = $inputControl; Default = $default; Label = $label; Max = $max }
    }
    [void]$parent.Children.Add($card)
}

function Read-ControlIni([string]$Text) {
    $values = @{}
    $section = [regex]::Match($Text, '(?ims)^\[IntelNR_Overlay\][^\r\n]*\r?\n(.*?)(?=^\[|\z)')
    foreach ($match in [regex]::Matches($section.Groups[1].Value, '(?m)^[^\S\r\n]*([\w]+)[^\S\r\n]*=([^\r\n]*)')) {
        if (-not $values.ContainsKey($match.Groups[1].Value)) {
            $values[$match.Groups[1].Value] = $match.Groups[2].Value.Trim()
        }
    }
    return $values
}

function Set-ControlIniValues([string]$Text, [System.Collections.IDictionary]$Values) {
    foreach ($entry in $Values.GetEnumerator()) {
        $Text = Set-IniSectionKey $Text 'IntelNR_Overlay' $entry.Key $entry.Value
    }
    return $Text
}

function Update-ControlFields([switch]$Defaults) {
    $target = $controls['CmbControlTarget'].SelectedItem
    $hasIni = $target -and (Test-Path -LiteralPath $target.Ini -PathType Leaf)
    $saved = if ($hasIni -and -not $Defaults) { Read-ControlIni ([IO.File]::ReadAllText($target.Ini)) } else { @{} }
    foreach ($entry in $controlFields.GetEnumerator()) {
        $key = $entry.Key
        $field = $entry.Value
        $value = $field.Default
        if ($target.IsRe) {
            if ($key -eq 'FgMultiplier' -or $key -eq 'OpticalFlowMode') { $value = 0 }
            if ($key -eq 'DetachedWindow') { $value = $true }
        } elseif ($target.IsCapture -and $key -eq 'DetachedWindow') { $value = $true }
        elseif ($target.IsShader -and $key -eq 'NrInputHeight') { $value = 720 }
        if ($saved.ContainsKey($key)) { $value = $saved[$key] }
        if ($key -eq 'FgMultiplier' -and $saved['EnableFG'] -eq '0') { $value = 0 }
        if ($key -eq 'BaseFpsLimit' -and -not $saved.ContainsKey($key) -and $saved['CapturePacing'] -match '^[0-5]$') {
            $value = @(0, 1, 2, 4, 6, 9)[[int]$saved['CapturePacing']]
        }
        $inputControl = $field.Input
        if ($inputControl -is [System.Windows.Controls.CheckBox]) {
            $inputControl.IsChecked = if ($value -is [bool]) { $value } else { $value -ne '0' }
        } elseif ($inputControl -is [System.Windows.Controls.ComboBox]) {
            $choice = $inputControl.Items | Where-Object { [string]$_.Tag -eq [string]$value } | Select-Object -First 1
            $inputControl.SelectedValue = if ($choice) { $choice.Tag } else { $field.Default }
        } else {
            $inputControl.Text = [Convert]::ToString($value, [Globalization.CultureInfo]::InvariantCulture)
        }
    }
    $controls['BtnControlOpenOverlayPanel'].IsEnabled = $target -and $target.ProcessId -gt 0
    $controls['BtnControlOpenIni'].IsEnabled = $hasIni
    $controls['BtnControlApply'].IsEnabled = [bool]$target
    $controls['BtnControlReset'].IsEnabled = [bool]$target
}

function Refresh-ControlTargets {
    $combo = $controls['CmbControlTarget']
    $previous = $combo.SelectedItem
    $known = @{}
    $offline = New-Object System.Collections.Generic.List[object]
    foreach ($row in $script:allTargets) {
        if ($row.InstalledRoute -notin 're-engine-presenter', 're-engine-reshade', 'reshade', 'vulkan', 'dx9') { continue }
        $exe = Join-Path $row.GameDir 'Intel-NR-Suite\intel_nr_presenter.exe'
        if ($known.ContainsKey($exe) -or -not (Test-Path -LiteralPath $exe -PathType Leaf)) { continue }
        $target = [pscustomobject]@{
            Label = $row.Name; Exe = $exe; Ini = Join-Path (Split-Path -Parent $exe) 'intel_nr_overlay.ini'
            ProcessId = 0; IsRe = $row.InstalledRoute -like 're-engine-*'; IsShader = $row.InstalledRoute -in 'reshade', 'vulkan', 'dx9'
            IsCapture = $false
        }
        $known[$exe] = $target
        $offline.Add($target)
    }
    foreach ($item in @(@('外部捕获', 'capture-runtime', $true), @('内置视频播放器', 'player-runtime\Intel-NR-Suite', $false))) {
        $dir = Join-Path $here $item[1]
        $exe = Join-Path $dir 'intel_nr_presenter.exe'
        $target = [pscustomobject]@{
            Label = $item[0]; Exe = $exe; Ini = Join-Path $dir 'intel_nr_overlay.ini'
            ProcessId = 0; IsRe = $false; IsShader = -not $item[2]; IsCapture = $item[2]
        }
        $known[$exe] = $target
        $offline.Add($target)
    }
    $targets = New-Object System.Collections.Generic.List[object]
    $runningPaths = @{}
    foreach ($proc in Get-Process -Name 'intel_nr_presenter' -ErrorAction SilentlyContinue) {
        $exe = $proc.Path
        if (-not $exe) { continue }
        $meta = $known[$exe]
        if (-not $meta) {
            $dir = Split-Path -Parent $exe
            $meta = [pscustomobject]@{ Label = $dir; Ini = Join-Path $dir 'intel_nr_overlay.ini'; IsRe = $false; IsShader = $true; IsCapture = $false }
        }
        $targets.Add([pscustomobject]@{
            Label = "[运行中 PID=$($proc.Id)] $($meta.Label)"; Exe = $exe; Ini = $meta.Ini; ProcessId = $proc.Id
            IsRe = $meta.IsRe; IsShader = $meta.IsShader; IsCapture = $meta.IsCapture
        })
        $runningPaths[$exe] = $true
    }
    foreach ($target in $offline) {
        if (-not $runningPaths.ContainsKey($target.Exe)) { $targets.Add($target) }
    }
    $combo.ItemsSource = $targets
    $same = $targets | Where-Object { $_.Exe -eq $previous.Exe -and ($previous.ProcessId -eq 0 -or $_.ProcessId -eq $previous.ProcessId) } | Select-Object -First 1
    if ($same) { $combo.SelectedItem = $same } else { $combo.SelectedIndex = 0 }
    Update-ControlFields
}

function Get-ControlInputValues {
    $values = [ordered]@{}
    $culture = [Globalization.CultureInfo]::InvariantCulture
    foreach ($entry in $controlFields.GetEnumerator()) {
        $key = $entry.Key
        $field = $entry.Value
        $inputControl = $field.Input
        if ($inputControl -is [System.Windows.Controls.CheckBox]) {
            $values[$key] = [int]$inputControl.IsChecked
        } elseif ($inputControl -is [System.Windows.Controls.ComboBox]) {
            $value = [int]$inputControl.SelectedValue
            if ($key -eq 'FgMultiplier') {
                $values['EnableFG'] = [int]($value -gt 0)
                if ($value -eq 0) { continue }
            }
            $values[$key] = $value
        } else {
            $value = 0.0
            if (-not [double]::TryParse($inputControl.Text, [Globalization.NumberStyles]::Float, $culture, [ref]$value) -or
                [double]::IsNaN($value) -or $value -lt 0 -or $value -gt $field.Max) {
                throw "$($field.Label) 请输入 0–$($field.Max) 之间的数值。"
            }
            $values[$key] = $value.ToString($culture)
        }
    }
    return $values
}

function Save-ControlIni([string]$Path, [System.Collections.IDictionary]$Values) {
    $dir = Split-Path -Parent $Path
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $exists = Test-Path -LiteralPath $Path -PathType Leaf
    $text = if ($exists) { [IO.File]::ReadAllText($Path) } else { '' }
    $staging = Join-Path $dir ("intel-nr-ini-" + [guid]::NewGuid().ToString('N') + '.tmp')
    try {
        [IO.File]::WriteAllText($staging, (Set-ControlIniValues $text $Values), [Text.Encoding]::Unicode)
        if ($exists) { [IO.File]::Replace($staging, $Path, [NullString]::Value) }
        else { [IO.File]::Move($staging, $Path) }
    } finally {
        if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Force }
    }
}

$controls['BtnNavControl'].Add_Click({ Set-ActivePage 'control'; Refresh-ControlTargets })
$controls['BtnControlRefresh'].Add_Click({ Refresh-ControlTargets })
$controls['CmbControlTarget'].Add_SelectionChanged({ Update-ControlFields })
$controls['BtnControlReset'].Add_Click({ Update-ControlFields -Defaults })
$controls['BtnControlOpenIni'].Add_Click({
    $target = $controls['CmbControlTarget'].SelectedItem
    if ($target) { Invoke-Item -LiteralPath $target.Ini }
})
$controls['BtnControlOpenOverlayPanel'].Add_Click({
    $target = $controls['CmbControlTarget'].SelectedItem
    try {
        $proc = Get-Process -Id $target.ProcessId -ErrorAction SilentlyContinue
        if (-not $proc -or $proc.Path -ne $target.Exe) { throw '会话已退出，请刷新目标。' }
        Initialize-CaptureWindowApi
        if (Request-CapturePanel $proc.Id) { Append-Log "已请求打开 Presenter 面板（PID $($proc.Id)）。" }
    } catch { Append-Log "呼出面板失败：$($_.Exception.Message)" }
})
$controls['BtnControlApply'].Add_Click({
    $target = $controls['CmbControlTarget'].SelectedItem
    if (-not $target) { return }
    try {
        Save-ControlIni $target.Ini (Get-ControlInputValues)
        $controls['BtnControlOpenIni'].IsEnabled = $true
        $live = @(Get-Process -Name 'intel_nr_presenter' -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $target.Exe })
        if (-not $live) { Append-Log "配置已保存，Presenter 下次启动时读取。"; return }
        foreach ($proc in $live) {
            $event = [Threading.EventWaitHandle]::OpenExisting("Local\IntelNR_Presenter_Reload_$($proc.Id)")
            try {
                if (-not $event.Set()) { throw "无法通知 PID $($proc.Id) 重载配置。" }
            } finally { $event.Dispose() }
        }
        Append-Log "配置已保存，已通知 Presenter 热重载。"
    } catch { Append-Log "应用配置：$($_.Exception.Message)" }
})

function Open-WindowCapturePanel {
    try {
        Initialize-CaptureWindowApi
        $exe = Join-Path $here 'capture-runtime\intel_nr_presenter.exe'
        $processes = if ($script:captureProcess -and -not $script:captureProcess.HasExited) {
            @($script:captureProcess)
        } else {
            @(Get-Process -Name 'intel_nr_presenter' -ErrorAction SilentlyContinue | Where-Object Path -EQ $exe)
        }
        foreach ($process in $processes) {
            try {
                if (Request-CapturePanel $process.Id) {
                    $controls['TxtCaptureStatus'].Text = '已请求打开增强面板。'
                    return
                }
            } catch [Threading.WaitHandleCannotBeOpenedException] { }
        }
        $controls['TxtCaptureStatus'].Text = '请启动新版增强会话后再打开面板。'
    } catch {
        $controls['TxtCaptureStatus'].Text = "打开增强面板失败：$($_.Exception.Message)"
        Append-Log $controls['TxtCaptureStatus'].Text
    }
}

function Stop-WindowCapture {
    if ($script:captureCountdown -gt 0) {
        $script:captureCountdown = 0
        $captureCountdownTimer.Stop()
        $controls['TxtCaptureStatus'].Text = '已取消倒计时。'
    }
    if ($script:captureProcess -and -not $script:captureProcess.HasExited -and $script:captureStopEvent) {
        $null = $script:captureStopEvent.Set()
        $script:captureStopRequested = $true
        $controls['TxtCaptureStatus'].Text = '正在停止增强…'
    }
    Update-CaptureControls
}

$captureCountdownTimer = [Windows.Threading.DispatcherTimer]::new()
$captureCountdownTimer.Interval = [TimeSpan]::FromSeconds(1)
$captureCountdownTimer.Add_Tick({
    $script:captureCountdown--
    if ($script:captureCountdown -gt 0) {
        $controls['TxtCaptureStatus'].Text = "$script:captureCountdown 秒后捕获，请切换到目标窗口。"
    } else {
        $captureCountdownTimer.Stop()
        $target = [IntelNrCaptureWindows]::Foreground($PID)
        if ($target) { Start-WindowCapture $target }
        else { $controls['TxtCaptureStatus'].Text = '未找到可捕获的前台窗口，请切换窗口后重试。' }
        Update-CaptureControls
    }
})
$captureProcessTimer = [Windows.Threading.DispatcherTimer]::new()
$captureProcessTimer.Interval = [TimeSpan]::FromMilliseconds(350)
$captureProcessTimer.Add_Tick({
    if ($script:captureProcess -and $script:captureProcess.HasExited) {
        $code = $script:captureProcess.ExitCode
        $script:captureProcess.Dispose()
        $script:captureProcess = $null
        if ($script:captureStopEvent) { $script:captureStopEvent.Dispose(); $script:captureStopEvent = $null }
        $controls['TxtCaptureStatus'].Text = if ($code -eq 0) {
            "已停止：$script:captureTargetLabel"
        } else {
            $captureLog = Join-Path $here 'capture-runtime\intel_nr_overlay.log'
            $details = @(Get-Content -LiteralPath $captureLog -Encoding UTF8 -Tail 150 -ErrorAction SilentlyContinue |
                Where-Object { $_ -match '\[ERR\]|\bWGC\b' } | Select-Object -Last 3)
            $summary = "增强已退出（$code）。详见 capture-runtime\intel_nr_overlay.log。"
            if ($details.Count) { $summary += [Environment]::NewLine + ($details -join [Environment]::NewLine) }
            $summary
        }
        Append-Log $controls['TxtCaptureStatus'].Text
        Load-CaptureHotkeys
        Update-CaptureControls
    }
})

$controls['CmbCaptureWindow'].Add_SelectionChanged({ Update-CaptureControls })
$controls['BtnRefreshCaptureWindows'].Add_Click({ Refresh-CaptureWindows })
$controls['BtnStartCapture'].Add_Click({ Start-WindowCapture $controls['CmbCaptureWindow'].SelectedItem })
$controls['BtnStopCapture'].Add_Click({ Stop-WindowCapture })
$controls['BtnOpenCapturePanel'].Add_Click({ Open-WindowCapturePanel })
$controls['BtnCaptureForeground'].Add_Click({
    Initialize-CaptureWindowApi
    $script:captureCountdown = 3
    $controls['TxtCaptureStatus'].Text = '3 秒后捕获，请切换到目标窗口。'
    Update-CaptureControls
    $captureCountdownTimer.Start()
})
$window.Add_Closed({
    Stop-WindowCapture
    $captureProcessTimer.Stop()
})

$controls['BtnOpenCaptureLauncher'].Add_Click({
    $window.Cursor = [System.Windows.Input.Cursors]::Wait
    try {
        $legacy = Join-Path $here 'capture-runtime\legacy'
        $deployment = Join-Path $legacy 'Intel-NR-Suite'
        $launcher = Join-Path $deployment 'OptiHostLauncher.exe'
        $legacyHost = Join-Path $deployment 'OptiHost.exe'
        if (Get-Process -Name 'OptiHost','OptiHostLauncher' -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -in $launcher,$legacyHost }) {
            throw '旧版捕获已在运行。请先退出旧版捕获和选择器。'
        }
        New-Item -ItemType Directory -Force -Path $legacy | Out-Null
        $mode = [string]$controls['CmbCaptureMode'].SelectedItem.Tag
        $backend = [string]$controls['CmbCaptureBackend'].SelectedItem.Tag
        $variant = [string]$controls['CmbVariant'].SelectedItem.Tag
        if (-not $variant) { $variant = 'custom' }
        $result = Invoke-ChildPs @('-NoProfile','-ExecutionPolicy','Bypass','-STA','-File',(Join-Path $here 'Install-IntelNR.ps1'),
             '-Target',$legacy,'-Route','capture-legacy','-OptiScalerVariant',$variant,'-Capture',$mode,'-NrBackend',$backend,'-NonInteractive')
        foreach ($line in ($result.Output -split "\r?\n")) { if ($line.Trim()) { Append-Log $line.Trim() } }
        if ($result.ExitCode -ne 0) { throw "旧版捕获部署失败，退出码 $($result.ExitCode)。" }
        Start-Process -FilePath $launcher -WorkingDirectory $deployment
    } catch {
        $controls['TxtCaptureStatus'].Text = $_.Exception.Message
        Append-Log $controls['TxtCaptureStatus'].Text
    } finally {
        $window.Cursor = $null
    }
})

Set-ActivePage 'games'
Update-RouteOptionControls
Refresh-DepsGrid
Load-CaptureDefaultsToUi
Load-CaptureHotkeys
if ($SelfTestXaml) {
    $mainRoutes = @($controls['CmbRoute'].Items | Where-Object Visibility -EQ 'Visible' | ForEach-Object Tag)
    $legacyRoutes = @($controls['CmbRoute'].Items | Where-Object Visibility -EQ 'Collapsed' | ForEach-Object Tag)
    if (($mainRoutes -join ',') -ne 'optiscaler,re-engine-presenter,re-engine-reshade,reshade,vulkan,dx9,capture' -or
        ($legacyRoutes -join ',') -ne ($legacyGameRoutes -join ',') -or $controls['ChkShowExperimentalOpti'].IsChecked) {
        throw 'Default and experimental route visibility is incorrect.'
    }
    foreach ($item in $controls['CmbRoute'].Items | Where-Object Visibility -EQ 'Visible') {
        $controls['CmbRoute'].SelectedItem = $item
        if ($controls['ChkDeployFsr4Xmx'].IsEnabled -ne ($item.Tag -ne 'capture') -or
            (-not $controls['ChkDeployFsr4Xmx'].IsChecked)) {
            throw "FSR4 XMX option state is incorrect for $($item.Tag)."
        }
    }
    $controls['CmbRoute'].SelectedIndex = 0
    if ((($controls['CmbOpticalFlow'].Items | ForEach-Object Tag) -join ',') -ne 'amd,reshade' -or
        $controls['CmbOpticalFlow'].SelectedItem.Tag -ne 'amd') {
        throw 'Default optical flow selection is incorrect.'
    }
    if (@((Read-DependencySources $here).dependencies | Where-Object { $_.id -eq 're-upscaler-base' -or $_.id -like 'reframework-*' }).Count -ne 8) {
        throw 'RE Engine dependency definitions missing.'
    }
    $iniFixture = Join-Path $env:TEMP ("intel-nr-control-selftest-" + [guid]::NewGuid().ToString('N') + '.ini')
    try {
        [IO.File]::WriteAllLines($iniFixture, @('[IntelNR_Overlay]', 'HotkeyPanel=Alt+F10', 'FsrProviderIndex=3',
            'OpticalFlowMode=1', '[OtherSection]', 'OpticalFlowMode=9'))
        $inputValues = [ordered]@{ OpticalFlowMode = 2; NrIntensity = '1.5'; EnableFG = 0 }
        Save-ControlIni $iniFixture $inputValues
        $rawIni = [IO.File]::ReadAllText($iniFixture)
        $values = Read-ControlIni $rawIni
        if ($values['HotkeyPanel'] -cne 'Alt+F10' -or $values['FsrProviderIndex'] -ne '3' -or
            $values['OpticalFlowMode'] -ne '2' -or $values['NrIntensity'] -ne '1.5' -or $values['EnableFG'] -ne '0' -or
            $rawIni -notmatch '(?m)^OpticalFlowMode=9\r?$') {
            throw 'Control INI write lost existing settings or changed a different section.'
        }
        $controls['CmbControlTarget'].ItemsSource = @([pscustomobject]@{
            Ini = $iniFixture; ProcessId = 0; IsRe = $false; IsShader = $true; IsCapture = $false
        })
        $controls['CmbControlTarget'].SelectedIndex = 0
        if ($controlFields['OpticalFlowMode'].Input.SelectedValue -ne 2 -or
            $controlFields['FgMultiplier'].Input.SelectedValue -ne 0) {
            throw 'Control INI values did not populate the controls.'
        }
        Update-ControlFields -Defaults
        $defaults = Get-ControlInputValues
        if ($defaults['OpticalFlowMode'] -ne 1 -or $defaults['EnableFG'] -ne 1 -or $defaults['FgMultiplier'] -ne 2) {
            throw 'Control panel defaults did not round-trip.'
        }
    } finally {
        if (Test-Path -LiteralPath $iniFixture) { Remove-Item -LiteralPath $iniFixture -Force }
    }
    Initialize-CaptureWindowApi
    $labelCheck = [IntelNrCaptureWindows+Target]::new()
    $labelCheck.Label = '窗口 · 进程 · 640×480'
    if ($labelCheck.ToString() -cne $labelCheck.Label) { throw 'Capture window label is not used by SelectionBoxItem.' }
    foreach ($entry in $script:captureHotkeyDefaults.GetEnumerator()) {
        if (-not $controls[$entry.Key].IsReadOnly -or (Convert-CaptureHotkey $entry.Value) -cne $entry.Value) {
            throw "Capture shortcut contract failed: $($entry.Key)"
        }
    }
    foreach ($sample in @(@('alt+f10', 'Alt+F10'), @('shift+ctrl+PgDn', 'Ctrl+Shift+PageDown'),
                          @('None', 'None'), @('Ctrl+VK_0x25', 'Ctrl+VK_0x25'), @('Alt+;', 'Alt+;'),
                          @('Oem3', [string][char]96), @('Numpad0', 'Numpad0'))) {
        if ((Convert-CaptureHotkey $sample[0]) -cne $sample[1]) { throw "Capture shortcut did not round-trip: $($sample[0])" }
    }
    foreach ($invalid in 'Ctrl', 'Alt', 'Shift', 'Win', 'Escape', 'Ctrl+Alt+Delete', 'Alt+Tab', 'VK_0xA0', 'F25') {
        if ($null -ne (Convert-CaptureHotkey $invalid)) { throw "Invalid capture shortcut accepted: $invalid" }
    }
    Write-Output 'PASS: Manager XAML, routes, control INI preservation, hotkeys and RE dependencies.'
    exit 0
}
if ($SelfTestBundle) {
    $null = Invoke-BundleImport -SourcePath $SelfTestBundle -Quiet
    exit 0
}
if ($SelfTestPlayerSetup) {
    Invoke-EnhancedVideoPlayer -SetupOnly
    exit 0
}
Run-Scan
$captureProcessTimer.Start()
$null = $window.ShowDialog()
} catch {
    if ($SelfTestXaml -or $SelfTestBundle -or $SelfTestPlayerSetup) {
        [Console]::Error.WriteLine("STARTUP_ERROR: $($_.Exception.Message)`n$($_.InvocationInfo.PositionMessage)")
        exit 1
    }
    [System.Windows.MessageBox]::Show(
        "Intel NR Manager 启动失败：`n$($_.Exception.Message)`n$($_.InvocationInfo.PositionMessage)",
        'Intel NR Manager 错误',
        [System.Windows.MessageBoxButton]::OK,
        [System.Windows.MessageBoxImage]::Error
    ) | Out-Null
    exit 1
}
