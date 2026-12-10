using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.Serialization;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Markup;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using Microsoft.Win32;
using Path = System.IO.Path;

namespace OptScalerNR.Launcher
{
    public sealed class GameItemViewModel : System.ComponentModel.INotifyPropertyChanged
    {
        public GameInfo Info { get; set; }
        public bool IsZh { get; set; }
        ImageSource _image;
        public event System.ComponentModel.PropertyChangedEventHandler PropertyChanged;
        public ImageSource IconSource
        {
            get { return _image; }
            set
            {
                _image = value;
                if (PropertyChanged != null)
                {
                    PropertyChanged(this, new System.ComponentModel.PropertyChangedEventArgs("DisplayImage"));
                    PropertyChanged(this, new System.ComponentModel.PropertyChangedEventArgs("CoverVisibility"));
                    PropertyChanged(this, new System.ComponentModel.PropertyChangedEventArgs("InitialVisibility"));
                    PropertyChanged(this, new System.ComponentModel.PropertyChangedEventArgs("ImageStretch"));
                }
            }
        }
        public string Name { get { return Info != null ? Info.DisplayName : ""; } }
        public string Initial { get { return string.IsNullOrEmpty(Name) ? "?" : Name.Substring(0, 1).ToUpperInvariant(); } }
        public string SourceText { get { return Info != null ? (Info.Source ?? "") : ""; } }
        public string StatusText
        {
            get
            {
                if (Info != null && !Info.HasExecutable) return IsZh ? "待选 EXE" : "Select EXE";
                if (Info != null && Info.Installed) return IsZh ? "已安装" : "Installed";
                return IsZh ? "未安装" : "Not installed";
            }
        }
        public Brush StatusBrush
        {
            get
            {
                if (Info != null && !Info.HasExecutable) return LauncherTheme.Brush("ThemeMuted");
                if (Info != null && Info.Installed) return LauncherTheme.Brush("ThemeSuccess");
                return LauncherTheme.Brush("ThemeMuted");
            }
        }
        public string Cover { get { return Info != null ? Info.DisplayCover : null; } }
        public bool HasCover { get { try { return !string.IsNullOrEmpty(Cover) && File.Exists(Cover); } catch { return false; } } }
        public ImageSource DisplayImage { get { return _image; } }
        public Stretch ImageStretch { get { var b = _image as BitmapSource; return HasCover && b != null && b.PixelHeight > b.PixelWidth * 1.15 ? Stretch.UniformToFill : Stretch.Uniform; } }
        public Visibility CoverVisibility { get { return _image != null ? Visibility.Visible : Visibility.Collapsed; } }
        public Visibility InitialVisibility { get { return _image != null ? Visibility.Collapsed : Visibility.Visible; } }
    }

    [DataContract]
    public sealed class LauncherSettingsData
    {
        [DataMember(Name = "theme")] public string Theme = "dark";
        [DataMember(Name = "language")] public string Language = "zh";
        [DataMember(Name = "packageRoot")] public string PackageRoot = "";
        [DataMember(Name = "scanOnStartup")] public bool ScanOnStartup = true;
        [DataMember(Name = "recentGameId")] public string RecentGameId = "";
        [DataMember(Name = "proxyChoices")] public Dictionary<string, string> ProxyChoices = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        [DataMember(Name = "optiPatcherByGame")] public Dictionary<string, bool> OptiPatcherByGame = new Dictionary<string, bool>(StringComparer.OrdinalIgnoreCase);
        [DataMember(Name = "intelModelsByGame")] public Dictionary<string, string> IntelModelsByGame = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
    }

    [DataContract]
    public sealed class LibraryStorageData
    {
        [DataMember(Name = "manualGames")] public List<GameInfo> ManualGames = new List<GameInfo>();
        [DataMember(Name = "hiddenIds")] public List<string> HiddenIds = new List<string>();
    }

    public sealed partial class MainController
    {
        readonly Window _window;
        TextBox _searchBox, _logView, _packageRootBox;
        Button _minBtn, _maxBtn, _closeBtn;
        Button _addMenuBtn, _addBtn, _addFolderBtn, _refreshBtn, _langToggle, _themeToggle, _settingsTab, _settingsCloseBtn, _packageBrowse;
        Button _primaryBtn, _launchGameBtn, _openFolderBtn, _uninstallBtn, _refreshInspectBtn, _importDllBtn, _modelImportBtn;
        Button _useRecommendBtn, _refreshProfilesBtn, _packLogBtn, _compatBtn, _restoreCompatBtn, _openLogBtn, _quickLogBtn;
        Button _iniFolderBtn, _iniSaveBtn, _iniImportBtn, _iniApplyBtn, _iniRenameBtn, _iniDeleteBtn;
        System.Windows.Controls.Primitives.Popup _addPopup;
        ComboBox _filterCombo, _themeCombo, _iniProfileCombo;
        ListBox _gameList;
        FrameworkElement _settingsPage;
        Border _fullBadge, _smallBadge, _modelImportBar;
        CheckBox _fullCheck, _smallCheck, _keepIniCheck, _optiPatcherToggle, _scanOnStartup;
        TextBlock _countBadge, _heroKicker, _heroTitle, _heroMeta, _heroPath, _fullReason, _smallReason, _envSummary, _modelImportText;
        TextBlock _injectRecommendation, _profileStatus, _compatSummary, _iniProfileStatus, _statusText, _hardwareInfo, _versionTag, _refundWarning;
        TextBlock _localGamesHeading, _modelsHeading, _proxyHeading, _optionsHeading, _iniHeading, _settingsHeading, _themeHeading, _packageHeading;
        Expander _logExpander;
        ProgressBar _progress;
        Image _heroBgImage;
        Ellipse _statusLed;
        Dictionary<string, RadioButton> _proxyPills = new Dictionary<string, RadioButton>(StringComparer.OrdinalIgnoreCase);

        readonly string _settingsDir, _settingsPath, _libraryPath, _workRoot;
        LauncherSettingsData _settings = new LauncherSettingsData();
        LibraryStorageData _library = new LibraryStorageData();
        ProxyRecommendations _recommendations;
        IniProfiles _iniProfiles;
        WorkerSession _session;
        Mutex _targetMutex;
        LocalArtwork.Scope _listArtworkScope, _heroArtworkScope;

        readonly List<GameInfo> _allGames = new List<GameInfo>();
        GameInfo _selectedGame;
        LauncherResult _lastInspect;
        string _activeAction = "";
        string _currentLogPath = "";
        bool _suppressEvents = false;
        bool _writeBusy = false;

        public static Window Create(string[] args)
        {
            if (Application.Current != null)
                Application.Current.Resources.MergedDictionaries.Add(DialogTheme.Resources());
            Window window;
            using (var stream = Program.OpenXaml("MainWindow.xaml"))
                window = (Window)XamlReader.Load(stream);
            new MainController(window);
            return window;
        }

        MainController(Window window)
        {
            _window = window;
            var appData = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            _settingsDir = Path.Combine(appData, "IntelNR", "Launcher");
            Directory.CreateDirectory(_settingsDir);
            _settingsPath = Path.Combine(_settingsDir, "settings.json");
            _libraryPath = Path.Combine(_settingsDir, "library.json");
            _workRoot = Path.Combine(_settingsDir, "work");
            Directory.CreateDirectory(_workRoot);

            LoadSettingsAndLibrary();
            LauncherTheme.Apply(_settings.Theme);
            _recommendations = new ProxyRecommendations(_settingsDir);
            _iniProfiles = new IniProfiles(_settingsDir);
            _listArtworkScope = new LocalArtwork.Scope(_window.Dispatcher);
            _heroArtworkScope = new LocalArtwork.Scope(_window.Dispatcher);

            BindControls();
            WireEvents();
            ApplyLocalization();
            RefreshHardwareBanner();

            _window.Loaded += delegate { OnLoaded(); };
            _window.Closing += delegate { CleanupSession(); _recommendations.Dispose(); };
        }

        bool IsZh { get { return !string.Equals(_settings.Language, "en", StringComparison.OrdinalIgnoreCase); } }
        string L(string zh, string en) { return IsZh ? zh : en; }

        void BindControls()
        {
            _minBtn = _window.FindName("MinBtn") as Button;
            _maxBtn = _window.FindName("MaxBtn") as Button;
            _closeBtn = _window.FindName("CloseBtn") as Button;
            _versionTag = _window.FindName("VersionTag") as TextBlock;
            _refundWarning = _window.FindName("RefundWarning") as TextBlock;
            _searchBox = _window.FindName("SearchBox") as TextBox;
            _addMenuBtn = _window.FindName("AddMenuButton") as Button;
            _addPopup = _window.FindName("AddMenuPopup") as System.Windows.Controls.Primitives.Popup;
            _addBtn = _window.FindName("AddButton") as Button;
            _addFolderBtn = _window.FindName("AddFolderButton") as Button;
            _refreshBtn = _window.FindName("RefreshButton") as Button;
            _langToggle = _window.FindName("LangToggle") as Button;
            _themeToggle = _window.FindName("ThemeToggle") as Button;
            _settingsTab = _window.FindName("SettingsTab") as Button;

            _statusLed = _window.FindName("StatusLed") as Ellipse;
            _statusText = _window.FindName("StatusText") as TextBlock;
            _hardwareInfo = _window.FindName("HardwareInfo") as TextBlock;
            _quickLogBtn = _window.FindName("QuickLogButton") as Button;

            _localGamesHeading = _window.FindName("LocalGamesHeading") as TextBlock;
            _countBadge = _window.FindName("CountBadge") as TextBlock;
            _filterCombo = _window.FindName("FilterCombo") as ComboBox;
            _gameList = _window.FindName("GameList") as ListBox;

            _heroBgImage = _window.FindName("HeroBgImage") as Image;
            _heroKicker = _window.FindName("HeroKicker") as TextBlock;
            _heroTitle = _window.FindName("HeroTitle") as TextBlock;
            _heroMeta = _window.FindName("HeroMeta") as TextBlock;
            _heroPath = _window.FindName("HeroPath") as TextBlock;
            _primaryBtn = _window.FindName("PrimaryButton") as Button;
            _launchGameBtn = _window.FindName("LaunchGameButton") as Button;
            _openFolderBtn = _window.FindName("OpenFolderButton") as Button;
            _uninstallBtn = _window.FindName("UninstallButton") as Button;
            _progress = _window.FindName("Progress") as ProgressBar;

            _modelsHeading = _window.FindName("ModelsHeading") as TextBlock;
            _refreshInspectBtn = _window.FindName("RefreshInspectButton") as Button;
            _importDllBtn = _window.FindName("ImportDllButton") as Button;
            _fullCheck = _window.FindName("FullCheck") as CheckBox;
            _smallCheck = _window.FindName("SmallCheck") as CheckBox;
            _fullBadge = _window.FindName("FullBadge") as Border;
            _smallBadge = _window.FindName("SmallBadge") as Border;
            _fullReason = _window.FindName("FullReason") as TextBlock;
            _smallReason = _window.FindName("SmallReason") as TextBlock;
            _envSummary = _window.FindName("EnvSummary") as TextBlock;
            _modelImportBar = _window.FindName("ModelImportBar") as Border;
            _modelImportText = _window.FindName("ModelImportText") as TextBlock;
            _modelImportBtn = _window.FindName("ModelImportButton") as Button;

            _proxyHeading = _window.FindName("ProxyHeading") as TextBlock;
            foreach (var pair in new[] {
                new KeyValuePair<string, string>("dxgi.dll", "PillDxgi"),
                new KeyValuePair<string, string>("d3d12.dll", "PillD3d12"),
                new KeyValuePair<string, string>("winmm.dll", "PillWinmm"),
                new KeyValuePair<string, string>("winhttp.dll", "PillWinhttp"),
                new KeyValuePair<string, string>("wininet.dll", "PillWininet"),
                new KeyValuePair<string, string>("dbghelp.dll", "PillDbghelp"),
                new KeyValuePair<string, string>("version.dll", "PillVersion")
            })
            {
                var rb = _window.FindName(pair.Value) as RadioButton;
                if (rb != null) _proxyPills[pair.Key] = rb;
            }
            _injectRecommendation = _window.FindName("InjectRecommendation") as TextBlock;
            _useRecommendBtn = _window.FindName("UseRecommendationButton") as Button;
            _refreshProfilesBtn = _window.FindName("RefreshProfilesButton") as Button;
            _profileStatus = _window.FindName("ProfileStatus") as TextBlock;

            _optionsHeading = _window.FindName("OptionsHeading") as TextBlock;
            _packLogBtn = _window.FindName("PackLogButton") as Button;
            _keepIniCheck = _window.FindName("KeepIniCheck") as CheckBox;
            _optiPatcherToggle = _window.FindName("OptiPatcherToggle") as CheckBox;
            _compatSummary = _window.FindName("CompatSummary") as TextBlock;
            _compatBtn = _window.FindName("CompatButton") as Button;
            _restoreCompatBtn = _window.FindName("RestoreCompatButton") as Button;

            _iniHeading = _window.FindName("IniHeading") as TextBlock;
            _iniFolderBtn = _window.FindName("IniFolderButton") as Button;
            _iniSaveBtn = _window.FindName("IniSaveButton") as Button;
            _iniImportBtn = _window.FindName("IniImportButton") as Button;
            _iniApplyBtn = _window.FindName("IniApplyButton") as Button;
            _iniProfileCombo = _window.FindName("IniProfileCombo") as ComboBox;
            _iniRenameBtn = _window.FindName("IniRenameButton") as Button;
            _iniDeleteBtn = _window.FindName("IniDeleteButton") as Button;
            _iniProfileStatus = _window.FindName("IniProfileStatus") as TextBlock;

            _logExpander = _window.FindName("LogExpander") as Expander;
            _openLogBtn = _window.FindName("OpenLogButton") as Button;
            _logView = _window.FindName("LogView") as TextBox;

            _settingsPage = _window.FindName("SettingsPage") as FrameworkElement;
            _settingsCloseBtn = _window.FindName("SettingsCloseButton") as Button;
            _settingsHeading = _window.FindName("SettingsHeading") as TextBlock;
            _themeHeading = _window.FindName("ThemeHeading") as TextBlock;
            _themeCombo = _window.FindName("ThemeCombo") as ComboBox;
            _scanOnStartup = _window.FindName("ScanOnStartup") as CheckBox;
            _packageHeading = _window.FindName("PackageHeading") as TextBlock;
            _packageRootBox = _window.FindName("PackageRootBox") as TextBox;
            _packageBrowse = _window.FindName("PackageBrowse") as Button;
        }

        void WireEvents()
        {
            if (_minBtn != null) _minBtn.Click += delegate { _window.WindowState = WindowState.Minimized; };
            if (_maxBtn != null) _maxBtn.Click += delegate { _window.WindowState = _window.WindowState == WindowState.Maximized ? WindowState.Normal : WindowState.Maximized; };
            if (_closeBtn != null) _closeBtn.Click += delegate { _window.Close(); };

            if (_addMenuBtn != null) _addMenuBtn.Click += delegate { if (_addPopup != null) _addPopup.IsOpen = !_addPopup.IsOpen; };
            if (_addBtn != null) _addBtn.Click += delegate { if (_addPopup != null) _addPopup.IsOpen = false; AddManualExe(); };
            if (_addFolderBtn != null) _addFolderBtn.Click += delegate { if (_addPopup != null) _addPopup.IsOpen = false; AddManualFolder(); };
            if (_refreshBtn != null) _refreshBtn.Click += delegate { RunScan(true); };
            if (_langToggle != null) _langToggle.Click += delegate {
                _settings.Language = IsZh ? "en" : "zh";
                SaveSettings();
                ApplyLocalization();
                RefreshGameList();
                RefreshInspectUi();
            };
            if (_themeToggle != null) _themeToggle.Click += delegate {
                _settings.Theme = string.Equals(_settings.Theme, "dark", StringComparison.OrdinalIgnoreCase) ? "light" : "dark";
                LauncherTheme.Apply(_settings.Theme);
                SyncSettingsControls();
                SaveSettings();
            };
            if (_settingsTab != null) _settingsTab.Click += delegate {
                if (_settingsPage != null) _settingsPage.Visibility = _settingsPage.Visibility == Visibility.Visible ? Visibility.Collapsed : Visibility.Visible;
            };
            if (_settingsCloseBtn != null) _settingsCloseBtn.Click += delegate {
                if (_settingsPage != null) _settingsPage.Visibility = Visibility.Collapsed;
                if (_packageRootBox != null) _settings.PackageRoot = _packageRootBox.Text.Trim();
                SaveSettings();
                if (_selectedGame != null && _selectedGame.HasExecutable) RunInspect(_selectedGame);
            };

            if (_searchBox != null) _searchBox.TextChanged += delegate { if (!_suppressEvents) RefreshGameList(); };
            if (_filterCombo != null) _filterCombo.SelectionChanged += delegate { if (!_suppressEvents) RefreshGameList(); };
            if (_gameList != null)
            {
                _gameList.SelectionChanged += delegate {
                    if (_suppressEvents) return;
                    var vm = _gameList.SelectedItem as GameItemViewModel;
                    SelectGame(vm != null ? vm.Info : null);
                };
            }

            if (_primaryBtn != null) _primaryBtn.Click += delegate { StartInstallOrUpdate(); };
            if (_uninstallBtn != null) _uninstallBtn.Click += delegate { StartUninstall(); };
            if (_launchGameBtn != null) _launchGameBtn.Click += delegate { LaunchSelectedGame(); };
            if (_openFolderBtn != null) _openFolderBtn.Click += delegate { OpenSelectedFolder(); };
            if (_refreshInspectBtn != null) _refreshInspectBtn.Click += delegate { if (_selectedGame != null && _selectedGame.HasExecutable) RunInspect(_selectedGame); };
            if (_importDllBtn != null) _importDllBtn.Click += delegate { PickAndExtractModelDll(); };
            if (_modelImportBtn != null) _modelImportBtn.Click += delegate { PickAndExtractModelDll(); };

            foreach (var kv in _proxyPills)
            {
                var proxy = kv.Key;
                kv.Value.Checked += delegate {
                    if (_suppressEvents || _selectedGame == null) return;
                    _settings.ProxyChoices[GameKey(_selectedGame)] = proxy;
                    SaveSettings();
                };
            }
            if (_fullCheck != null) _fullCheck.Click += delegate { SaveSelectedModels(); };
            if (_smallCheck != null) _smallCheck.Click += delegate { SaveSelectedModels(); };
            if (_optiPatcherToggle != null) _optiPatcherToggle.Click += delegate {
                if (_selectedGame == null) return;
                _settings.OptiPatcherByGame[GameKey(_selectedGame)] = (_optiPatcherToggle.IsChecked == true);
                SaveSettings();
            };

            if (_useRecommendBtn != null) _useRecommendBtn.Click += delegate { ApplyRecommendedProxy(); };
            if (_refreshProfilesBtn != null) _refreshProfilesBtn.Click += delegate { RefreshRecommendationsOnline(); };
            if (_packLogBtn != null) _packLogBtn.Click += delegate { RunCollectLogs(); };
            if (_compatBtn != null) _compatBtn.Click += delegate { StartRepairXess(); };
            if (_restoreCompatBtn != null) _restoreCompatBtn.Click += delegate { StartRestoreXess(); };
            if (_openLogBtn != null) _openLogBtn.Click += delegate { OpenLogFile(); };
            if (_quickLogBtn != null) _quickLogBtn.Click += delegate {
                if (_logExpander != null) _logExpander.IsExpanded = !_logExpander.IsExpanded;
                OpenLogFile();
            };

            if (_iniFolderBtn != null) _iniFolderBtn.Click += delegate {
                Directory.CreateDirectory(_iniProfiles.RootDirectory);
                Process.Start(new ProcessStartInfo("explorer.exe", _iniProfiles.RootDirectory) { UseShellExecute = true });
            };
            if (_iniSaveBtn != null) _iniSaveBtn.Click += delegate { SaveIniProfileFromGame(); };
            if (_iniImportBtn != null) _iniImportBtn.Click += delegate { ImportIniProfile(); };
            if (_iniApplyBtn != null) _iniApplyBtn.Click += delegate { ApplyIniProfileToGame(); };
            if (_iniRenameBtn != null) _iniRenameBtn.Click += delegate { RenameIniProfile(); };
            if (_iniDeleteBtn != null) _iniDeleteBtn.Click += delegate { DeleteIniProfile(); };

            if (_themeCombo != null) _themeCombo.SelectionChanged += delegate {
                if (_suppressEvents) return;
                var idx = _themeCombo.SelectedIndex;
                _settings.Theme = idx == 1 ? "light" : (idx == 2 ? "auto" : "dark");
                LauncherTheme.Apply(_settings.Theme);
                SaveSettings();
            };
            if (_scanOnStartup != null) _scanOnStartup.Click += delegate {
                _settings.ScanOnStartup = (_scanOnStartup.IsChecked == true);
                SaveSettings();
            };
            if (_packageBrowse != null) _packageBrowse.Click += delegate { BrowsePackageFolder(); };

            _window.PreviewDragOver += delegate(object s, DragEventArgs e) {
                e.Effects = e.Data.GetDataPresent(DataFormats.FileDrop) ? DragDropEffects.Copy : DragDropEffects.None;
                e.Handled = true;
            };
            _window.Drop += delegate(object s, DragEventArgs e) { HandleFileDrop(e); };
        }

        void OnLoaded()
        {
            SyncSettingsControls();
            LoadManualGamesIntoList();
            RefreshGameList();
            RefreshIniProfileList();
            if (_settings.ScanOnStartup)
                RunScan(false);
            else if (_allGames.Count > 0)
                SelectGameById(_settings.RecentGameId);
        }

        void LoadSettingsAndLibrary()
        {
            try
            {
                if (File.Exists(_settingsPath))
                {
                    var loaded = JsonUtil.Read<LauncherSettingsData>(File.ReadAllText(_settingsPath, Encoding.UTF8));
                    if (loaded != null) _settings = loaded;
                }
            }
            catch { }
            if (_settings.ProxyChoices == null) _settings.ProxyChoices = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (_settings.OptiPatcherByGame == null) _settings.OptiPatcherByGame = new Dictionary<string, bool>(StringComparer.OrdinalIgnoreCase);
            if (_settings.IntelModelsByGame == null) _settings.IntelModelsByGame = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (string.IsNullOrEmpty(_settings.PackageRoot) || !IsValidPackageRoot(_settings.PackageRoot))
                _settings.PackageRoot = DiscoverDefaultPackageRoot();

            try
            {
                if (File.Exists(_libraryPath))
                {
                    var lib = JsonUtil.Read<LibraryStorageData>(File.ReadAllText(_libraryPath, Encoding.UTF8));
                    if (lib != null) _library = lib;
                }
            }
            catch { }
            if (_library.ManualGames == null) _library.ManualGames = new List<GameInfo>();
            if (_library.HiddenIds == null) _library.HiddenIds = new List<string>();
        }

        void SaveSettings()
        {
            try { JsonUtil.WriteFile(_settingsPath, _settings); } catch { }
        }

        void SaveLibrary()
        {
            try { JsonUtil.WriteFile(_libraryPath, _library); } catch { }
        }

        static bool IsValidPackageRoot(string dir)
        {
            if (string.IsNullOrWhiteSpace(dir)) return false;
            try
            {
                return File.Exists(Path.Combine(dir, "payload", "OptiScaler.dll")) &&
                       File.Exists(Path.Combine(dir, "PACKAGE-MANIFEST.json"));
            }
            catch { return false; }
        }

        static string DiscoverDefaultPackageRoot()
        {
            var baseDir = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\', '/');
            foreach (var cand in new[] {
                baseDir,
                Path.GetDirectoryName(baseDir),
                Path.GetFullPath(Path.Combine(baseDir, "..", "..", "dist", "Intel-NR-DX12-v0.8-bmg")),
                Path.GetFullPath(Path.Combine(baseDir, "..", "dist", "Intel-NR-DX12-v0.8-bmg"))
            })
            {
                if (IsValidPackageRoot(cand)) return cand;
            }
            return baseDir;
        }

        string ResolveWorkerScript()
        {
            var baseDir = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\', '/');
            foreach (var cand in new[] {
                Path.Combine(baseDir, "intel-worker.ps1"),
                Path.Combine(baseDir, "scripts", "intel-worker.ps1"),
                Path.GetFullPath(Path.Combine(baseDir, "..", "scripts", "intel-worker.ps1"))
            })
            {
                if (File.Exists(cand)) return cand;
            }
            return Path.Combine(baseDir, "intel-worker.ps1");
        }

        void SyncSettingsControls()
        {
            _suppressEvents = true;
            if (_themeCombo != null)
            {
                _themeCombo.Items.Clear();
                _themeCombo.Items.Add(L("深色 (Dark)", "Dark"));
                _themeCombo.Items.Add(L("浅色 (Light)", "Light"));
                _themeCombo.Items.Add(L("跟随系统 (Auto)", "Auto"));
                _themeCombo.SelectedIndex = string.Equals(_settings.Theme, "light", StringComparison.OrdinalIgnoreCase) ? 1 :
                    string.Equals(_settings.Theme, "auto", StringComparison.OrdinalIgnoreCase) ? 2 : 0;
            }
            if (_filterCombo != null)
            {
                int prev = _filterCombo.SelectedIndex;
                _filterCombo.Items.Clear();
                _filterCombo.Items.Add(L("全部", "All"));
                _filterCombo.Items.Add(L("已安装", "Installed"));
                _filterCombo.Items.Add(L("未安装", "Not installed"));
                _filterCombo.SelectedIndex = prev >= 0 ? prev : 0;
            }
            if (_scanOnStartup != null) _scanOnStartup.IsChecked = _settings.ScanOnStartup;
            if (_packageRootBox != null) _packageRootBox.Text = _settings.PackageRoot ?? "";
            _suppressEvents = false;
        }

        void ApplyLocalization()
        {
            _window.Title = L("Intel NR Launcher - 本软件完全免费，如付费购买请立即退款！", "Intel NR Launcher - Free & Open Source");
            if (_refundWarning != null) _refundWarning.Text = L("本软件完全免费，如付费购买请立即退款！", "Free software — demand a refund if sold!");
            if (_addMenuBtn != null) _addMenuBtn.Content = L("+ 添加游戏", "+ Add Game");
            if (_addBtn != null) _addBtn.Content = L("选择游戏 EXE…", "Select Game EXE…");
            if (_addFolderBtn != null) _addFolderBtn.Content = L("选择游戏文件夹…", "Select Game Folder…");
            if (_settingsTab != null) _settingsTab.Content = L("设置", "Settings");
            if (_localGamesHeading != null) _localGamesHeading.Text = L("游戏库", "Game Library");
            if (_modelsHeading != null) _modelsHeading.Text = L("Intel Arc BMG 模型与运行时", "Intel Arc BMG Models & Runtime");
            if (_refreshInspectBtn != null) _refreshInspectBtn.Content = L("重新检测", "Recheck");
            if (_importDllBtn != null) _importDllBtn.Content = L("导入 nvngx_dlssnr.dll…", "Import nvngx_dlssnr.dll…");
            if (_modelImportBtn != null) _modelImportBtn.Content = L("选择 nvngx_dlssnr.dll…", "Browse DLL…");
            if (_proxyHeading != null) _proxyHeading.Text = L("注入代理 DLL（自动结合 PE 导入表与 Wiki 推荐）", "Proxy DLL Injection (PE Imports + Wiki)");
            if (_useRecommendBtn != null) _useRecommendBtn.Content = L("使用推荐", "Use Recommended");
            if (_refreshProfilesBtn != null) _refreshProfilesBtn.Content = L("更新推荐资料", "Refresh Profiles");
            if (_optionsHeading != null) _optionsHeading.Text = L("安装选项、XeSS 组件修复与配置管理", "Install Options, XeSS Repair & Config Profiles");
            if (_packLogBtn != null) _packLogBtn.Content = L("导出诊断日志包", "Export Diagnostics");
            if (_keepIniCheck != null) _keepIniCheck.Content = L("更新/重装时保留现有 OptiScaler.ini（保留画面与型号设置）", "Keep existing OptiScaler.ini on update/reinstall");
            if (_optiPatcherToggle != null) _optiPatcherToggle.Content = L("安装 OptiPatcher（绕过黑名单/强制开启 DLSS 伪装）", "Install OptiPatcher (force DLSS spoofing)");
            if (_compatBtn != null) _compatBtn.Content = L("XeSS / FSR 组件兼容修复", "Repair XeSS / FSR DLLs");
            if (_restoreCompatBtn != null) _restoreCompatBtn.Content = L("还原游戏原版 DLL", "Restore Original DLLs");
            if (_iniHeading != null) _iniHeading.Text = L("OptiScaler.ini 配置档案（一处调好，跨游戏复用）", "OptiScaler.ini Profiles");
            if (_launchGameBtn != null) _launchGameBtn.Content = L("启动游戏", "Launch");
            if (_openFolderBtn != null) _openFolderBtn.Content = L("打开目录", "Open Folder");
            if (_uninstallBtn != null) _uninstallBtn.Content = L("卸载", "Uninstall");
            if (_quickLogBtn != null) _quickLogBtn.Content = L("查看操作日志", "Open Log");
            SyncSettingsControls();
            if (_selectedGame == null && _heroTitle != null)
                _heroTitle.Text = L("请选择或拖入一款游戏", "Select or drop a game");
        }

        void RefreshHardwareBanner()
        {
            if (_hardwareInfo != null)
                _hardwareInfo.Text = L("目标平台：Intel Arc BMG · Level Zero + ESIMD FP16 · 纯 NR -> 超分", "Target: Intel Arc BMG · Level Zero + ESIMD FP16 · NR -> SR");
        }

        void SetBusy(bool busy, string message)
        {
            _writeBusy = busy;
            if (_progress != null) _progress.IsIndeterminate = busy;
            if (_statusText != null && !string.IsNullOrEmpty(message)) _statusText.Text = message;
            if (_statusLed != null) _statusLed.Fill = LauncherTheme.Brush(busy ? "ThemeWarning" : "ThemeSuccess");
            UpdateActionButtons();
        }

        void AppendLog(string stage, string msg)
        {
            if (_logView == null || string.IsNullOrEmpty(msg)) return;
            _logView.AppendText("[" + (stage ?? "info") + "] " + msg + Environment.NewLine);
            _logView.ScrollToEnd();
        }

        void LoadManualGamesIntoList()
        {
            foreach (var mg in _library.ManualGames)
            {
                if (mg != null && !_library.HiddenIds.Contains(mg.Id ?? ""))
                    UpsertGame(mg);
            }
        }

        void UpsertGame(GameInfo game)
        {
            if (game == null || string.IsNullOrEmpty(game.Exe)) return;
            for (int i = 0; i < _allGames.Count; i++)
            {
                if (string.Equals(_allGames[i].Exe, game.Exe, StringComparison.OrdinalIgnoreCase))
                {
                    if (!string.IsNullOrEmpty(game.Cover)) _allGames[i].Cover = game.Cover;
                    if (!string.IsNullOrEmpty(game.Hero)) _allGames[i].Hero = game.Hero;
                    _allGames[i].Installed = game.Installed;
                    if (!string.IsNullOrEmpty(game.Source) && string.IsNullOrEmpty(_allGames[i].Source)) _allGames[i].Source = game.Source;
                    return;
                }
            }
            _allGames.Add(game);
        }

        void RefreshGameList()
        {
            if (_gameList == null) return;
            var query = _searchBox != null ? (_searchBox.Text ?? "").Trim() : "";
            int filter = _filterCombo != null ? _filterCombo.SelectedIndex : 0;
            var items = new List<GameItemViewModel>();
            var requests = new List<LocalArtwork.Request>();
            foreach (var g in _allGames)
            {
                if (_library.HiddenIds.Contains(g.Id ?? "")) continue;
                if (filter == 1 && !g.Installed) continue;
                if (filter == 2 && g.Installed) continue;
                if (query.Length > 0 && g.DisplayName.IndexOf(query, StringComparison.OrdinalIgnoreCase) < 0 &&
                    (g.Exe ?? "").IndexOf(query, StringComparison.OrdinalIgnoreCase) < 0) continue;
                var vm = new GameItemViewModel { Info = g, IsZh = IsZh };
                items.Add(vm);
                var artPath = vm.HasCover ? vm.Cover : (File.Exists(g.Exe ?? "") ? g.Exe : null);
                var capturedVm = vm;
                requests.Add(new LocalArtwork.Request {
                    Path = artPath, Pixels = 84, Icon = !capturedVm.HasCover, Landscape = false,
                    Complete = delegate(ImageSource img) { capturedVm.IconSource = img; }
                });
            }
            _suppressEvents = true;
            _gameList.ItemsSource = items;
            if (_selectedGame != null)
            {
                foreach (var vm in items)
                {
                    if (string.Equals(vm.Info.Exe, _selectedGame.Exe, StringComparison.OrdinalIgnoreCase))
                    {
                        _gameList.SelectedItem = vm;
                        break;
                    }
                }
            }
            _suppressEvents = false;
            if (_countBadge != null) _countBadge.Text = items.Count.ToString(CultureInfo.InvariantCulture);
            _listArtworkScope.Replace(requests);
        }

        void SelectGameById(string id)
        {
            GameInfo match = null;
            if (!string.IsNullOrEmpty(id))
            {
                foreach (var g in _allGames)
                    if (string.Equals(g.Id, id, StringComparison.OrdinalIgnoreCase) || string.Equals(g.Exe, id, StringComparison.OrdinalIgnoreCase))
                    { match = g; break; }
            }
            if (match == null && _allGames.Count > 0) match = _allGames[0];
            if (match != null)
            {
                SelectGame(match);
                RefreshGameList();
            }
        }

        void SelectGame(GameInfo game)
        {
            _selectedGame = game;
            _lastInspect = null;
            if (game == null)
            {
                UpdateActionButtons();
                return;
            }
            _settings.RecentGameId = game.Id ?? game.Exe;
            SaveSettings();
            if (_heroTitle != null) _heroTitle.Text = game.DisplayName;
            if (_heroPath != null) _heroPath.Text = game.Exe ?? "";
            if (_heroMeta != null) _heroMeta.Text = game.Source ?? "";
            if (_heroBgImage != null)
            {
                _heroBgImage.Source = null;
                var heroPath = !string.IsNullOrEmpty(game.Hero) && File.Exists(game.Hero) ? game.Hero : game.DisplayCover;
                if (!string.IsNullOrEmpty(heroPath) && File.Exists(heroPath))
                    LocalArtwork.Load(_heroArtworkScope, heroPath, 960, false, true, delegate(ImageSource img) { _heroBgImage.Source = img; });
            }
            LoadSavedGameChoices(game);
            ApplyProxyMatchBanner(game);
            RefreshIniProfileList();
            UpdateActionButtons();
            if (game.HasExecutable) RunInspect(game);
        }

        static string GameKey(GameInfo g) { return g == null ? "" : (!string.IsNullOrEmpty(g.Exe) ? g.Exe : (g.Id ?? "")); }

        void LoadSavedGameChoices(GameInfo game)
        {
            _suppressEvents = true;
            var key = GameKey(game);
            string models;
            if (!_settings.IntelModelsByGame.TryGetValue(key, out models) || string.IsNullOrEmpty(models)) models = "both";
            if (_fullCheck != null) _fullCheck.IsChecked = (models == "both" || models == "full");
            if (_smallCheck != null) _smallCheck.IsChecked = (models == "both" || models == "small");
            bool optiPatch;
            var prof = _recommendations.Match(game);
            bool defOpti = prof != null && prof.OptiPatcher;
            if (!_settings.OptiPatcherByGame.TryGetValue(key, out optiPatch)) optiPatch = defOpti;
            if (_optiPatcherToggle != null) _optiPatcherToggle.IsChecked = optiPatch;
            _suppressEvents = false;
        }

        void SaveSelectedModels()
        {
            if (_selectedGame == null) return;
            _settings.IntelModelsByGame[GameKey(_selectedGame)] = CurrentIntelModelsChoice();
            SaveSettings();
            UpdateActionButtons();
        }

        string CurrentIntelModelsChoice()
        {
            bool f = _fullCheck != null && _fullCheck.IsChecked == true;
            bool s = _smallCheck != null && _smallCheck.IsChecked == true;
            if (f && s) return "both";
            if (f) return "full";
            if (s) return "small";
            return "none";
        }

        string SelectedProxyChoice()
        {
            foreach (var kv in _proxyPills)
                if (kv.Value.IsChecked == true) return kv.Key;
            return "auto";
        }

        void SelectProxyPill(string name)
        {
            _suppressEvents = true;
            RadioButton target = null;
            if (!string.IsNullOrEmpty(name)) _proxyPills.TryGetValue(name, out target);
            if (target != null) target.IsChecked = true;
            _suppressEvents = false;
        }

        void ApplyProxyMatchBanner(GameInfo game)
        {
            var prof = _recommendations.Match(game);
            if (prof != null)
            {
                var notes = IsZh ? (!string.IsNullOrEmpty(prof.NotesZh) ? prof.NotesZh : prof.NotesEn) : (!string.IsNullOrEmpty(prof.NotesEn) ? prof.NotesEn : prof.NotesZh);
                if (_injectRecommendation != null)
                    _injectRecommendation.Text = string.Format(L("Wiki 推荐代理：{0}{1}", "Wiki recommended: {0}{1}"), prof.Preferred, string.IsNullOrEmpty(notes) ? "" : (" — " + notes));
            }
            else if (_injectRecommendation != null)
            {
                _injectRecommendation.Text = L("正在检查 PE 导入表推荐代理…", "Checking PE import table for proxy recommendation…");
            }
        }

        void ApplyRecommendedProxy()
        {
            if (_selectedGame == null) return;
            var prof = _recommendations.Match(_selectedGame);
            var rec = prof != null && !string.IsNullOrEmpty(prof.Preferred) ? prof.Preferred : (_lastInspect != null ? _lastInspect.Recommend : "dxgi.dll");
            if (string.IsNullOrEmpty(rec)) rec = "dxgi.dll";
            SelectProxyPill(rec);
            _settings.ProxyChoices[GameKey(_selectedGame)] = rec;
            SaveSettings();
        }

        void RefreshRecommendationsOnline()
        {
            if (_profileStatus != null) _profileStatus.Text = L("正在拉取 Wiki 兼容列表…", "Fetching Wiki list…");
            var t = _recommendations.RefreshAsync();
            t.ContinueWith(done => {
                _window.Dispatcher.Invoke(new Action(delegate {
                    if (_profileStatus != null) _profileStatus.Text = done.IsFaulted ? L("更新失败", "Update failed") : done.Result;
                    if (_selectedGame != null) ApplyProxyMatchBanner(_selectedGame);
                }));
            });
        }

        void CleanupSession()
        {
            if (_session != null) { _session.CancelInspect(); _session.Dispose(); _session = null; }
            ReleaseTargetMutex();
        }

        bool TryAcquireTargetMutex(string dir)
        {
            ReleaseTargetMutex();
            if (string.IsNullOrEmpty(dir)) return true;
            try
            {
                string name;
                using (var sha = SHA256.Create())
                    name = "Local\\IntelNR.Target." + BitConverter.ToString(sha.ComputeHash(Encoding.UTF8.GetBytes(Path.GetFullPath(dir).ToLowerInvariant()))).Replace("-", "");
                _targetMutex = new Mutex(false, name);
                bool ok;
                try { ok = _targetMutex.WaitOne(0); } catch (AbandonedMutexException) { ok = true; }
                if (!ok) { _targetMutex.Dispose(); _targetMutex = null; }
                return ok;
            }
            catch { return true; }
        }

        void ReleaseTargetMutex()
        {
            if (_targetMutex != null)
            {
                try { _targetMutex.ReleaseMutex(); } catch { }
                _targetMutex.Dispose();
                _targetMutex = null;
            }
        }

        void StartWorker(LauncherRequest req, bool canKill, string busyMessage)
        {
            if (_session != null && _session.IsRunning)
            {
                if (canKill) _session.CancelInspect();
                else return;
            }
            if (_session != null) { _session.Dispose(); _session = null; }
            _activeAction = req.Action;
            req.RequestId = Guid.NewGuid().ToString("N");
            req.Language = IsZh ? "zh" : "en";
            if (string.IsNullOrEmpty(req.PackageRoot)) req.PackageRoot = _settings.PackageRoot;
            var workDir = Path.Combine(_workRoot, req.Action + "-" + req.RequestId.Substring(0, 8));
            SetBusy(true, busyMessage);
            if (_logView != null && req.Action != "inspect") _logView.Clear();
            _session = WorkerSession.Start(ResolveWorkerScript(), req, workDir, canKill);
            _session.EventReceived += delegate(string stage, string msg) {
                AppendLog(stage, msg);
                if (_statusText != null && !string.IsNullOrEmpty(msg)) _statusText.Text = msg;
            };
            _session.Completed += OnWorkerCompleted;
        }

        void OnWorkerCompleted(WorkerSession session, LauncherResult res, int exitCode)
        {
            _session = null;
            ReleaseTargetMutex();
            _currentLogPath = res != null ? res.LogPath : "";
            SetBusy(false, res != null && !string.IsNullOrEmpty(res.Error) ? res.Error : L("就绪", "Ready"));

            if (session.Action == "scan")
            {
                if (res != null && res.Games != null)
                {
                    foreach (var g in res.Games) UpsertGame(g);
                    RefreshGameList();
                    if (_selectedGame == null) SelectGameById(_settings.RecentGameId);
                    else UpdateActionButtons();
                }
                if (_statusText != null) _statusText.Text = string.Format(L("扫描完成，共发现 {0} 款游戏", "Scan done: {0} games"), _allGames.Count);
                return;
            }

            if (session.Action == "inspect")
            {
                _lastInspect = res;
                RefreshInspectUi();
                return;
            }

            if (session.Action == "extractModel")
            {
                if (res != null && string.Equals(res.Status, "success", StringComparison.OrdinalIgnoreCase))
                {
                    DialogTheme.Show(_window, L("模型文件处理完成！", "Model extraction completed."), _window.Title);
                    if (_selectedGame != null && _selectedGame.HasExecutable) RunInspect(_selectedGame);
                }
                else
                {
                    DialogTheme.Show(_window, (res != null ? res.Error : "Extraction failed"), _window.Title, MessageBoxButton.OK, MessageBoxImage.Error);
                }
                return;
            }

            if (session.Action == "collectLogs")
            {
                if (res != null && string.Equals(res.Status, "success", StringComparison.OrdinalIgnoreCase) && !string.IsNullOrEmpty(res.ReportPath))
                {
                    DialogTheme.Show(_window, L("诊断日志包已生成：\n", "Diagnostics saved:\n") + res.ReportPath, _window.Title);
                    try { Process.Start(new ProcessStartInfo("explorer.exe", "/select,\"" + res.ReportPath + "\"") { UseShellExecute = true }); } catch { }
                }
                else
                {
                    DialogTheme.Show(_window, L("日志导出失败：", "Export failed: ") + (res != null ? res.Error : ""), _window.Title, MessageBoxButton.OK, MessageBoxImage.Error);
                }
                return;
            }

            if (res != null && string.Equals(res.Status, "needsInput", StringComparison.OrdinalIgnoreCase))
            {
                HandleRequiredDecisions(session.Action, res);
                return;
            }

            if (res != null && string.Equals(res.Status, "success", StringComparison.OrdinalIgnoreCase))
            {
                if (_selectedGame != null)
                {
                    if (session.Action == "install" || session.Action == "update") _selectedGame.Installed = true;
                    else if (session.Action == "uninstall") _selectedGame.Installed = false;
                }
                RefreshGameList();
                if (_selectedGame != null && _selectedGame.HasExecutable) RunInspect(_selectedGame);
                DialogTheme.Show(_window, L("操作完成！", "Done!"), _window.Title);
            }
            else
            {
                DialogTheme.Show(_window, L("操作失败：", "Failed: ") + (res != null ? res.Error : ("exit " + exitCode)), _window.Title, MessageBoxButton.OK, MessageBoxImage.Error);
            }
        }

        void HandleRequiredDecisions(string action, LauncherResult res)
        {
            if (res.RequiredDecisions == null || res.RequiredDecisions.Length == 0) return;
            var decisions = BuildCurrentDecisions();
            foreach (var rd in res.RequiredDecisions)
            {
                if (string.Equals(rd.Id, "foreignProxy", StringComparison.OrdinalIgnoreCase))
                {
                    var ans = DialogTheme.Show(_window, rd.Prompt + L("\n\n点「是」先备份原文件后替换；点「否」取消。", "\n\nClick Yes to backup & replace, No to cancel."),
                        _window.Title, MessageBoxButton.YesNo, MessageBoxImage.Warning);
                    if (ans != MessageBoxResult.Yes) return;
                    if (decisions.ForeignProxy == null) decisions.ForeignProxy = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                    decisions.ForeignProxy[rd.File] = "backup";
                }
            }
            StartWorker(new LauncherRequest {
                Action = action, GameExe = _selectedGame.Exe, ProxyChoice = SelectedProxyChoice(),
                ExplicitDecisions = decisions, Fingerprint = res.Fingerprint
            }, false, L("正在安装…", "Installing…"));
        }

        void RefreshInspectUi()
        {
            if (_lastInspect == null || _selectedGame == null) { UpdateActionButtons(); return; }
            string savedProxy;
            if (_settings.ProxyChoices.TryGetValue(GameKey(_selectedGame), out savedProxy) && !string.IsNullOrEmpty(savedProxy))
                SelectProxyPill(savedProxy);
            else if (!string.IsNullOrEmpty(_lastInspect.ResolvedProxy))
                SelectProxyPill(_lastInspect.ResolvedProxy);
            else if (!string.IsNullOrEmpty(_lastInspect.Recommend))
                SelectProxyPill(_lastInspect.Recommend);

            var prof = _recommendations.Match(_selectedGame);
            if (prof == null && _injectRecommendation != null)
            {
                if (!string.IsNullOrEmpty(_lastInspect.Recommend))
                    _injectRecommendation.Text = string.Format(L("PE 导入检测推荐代理：{0}", "PE import recommendation: {0}"), _lastInspect.Recommend);
                else
                    _injectRecommendation.Text = L("未检测到特定代理导入，建议使用默认 dxgi.dll。", "No specific proxy import detected; dxgi.dll recommended.");
            }

            var intel = _lastInspect.Intel;
            if (intel != null)
            {
                _selectedGame.Installed = !string.IsNullOrEmpty(intel.InstalledVersion);
                if (_heroMeta != null)
                {
                    var inst = string.IsNullOrEmpty(intel.InstalledVersion) ? L("未安装 Intel NR", "Not installed") :
                        string.Format(L("已安装 {0}（代理：{1}）", "Installed {0} ({1})"), intel.InstalledVersion, intel.InstalledProxy);
                    _heroMeta.Text = (_selectedGame.Source ?? "") + " · " + inst;
                }
                ApplyBadge(_fullBadge, _fullReason, intel.FullState, intel.FullSource);
                ApplyBadge(_smallBadge, _smallReason, intel.SmallState, intel.SmallSource);

                if (_envSummary != null)
                {
                    var ze = intel.ZeLoaderReady ? L("Level Zero 驱动就绪", "Level Zero Ready") : L("缺少 ze_loader.dll（请升级 Intel Arc 驱动）", "Missing ze_loader.dll");
                    var vc = intel.VcReady ? L("VC++ 运行库就绪", "VC++ Ready") : L("需安装 VC++ 14.44+", "VC++ needed");
                    var gpu = string.IsNullOrEmpty(intel.GpuName) ? L("未识别显卡", "Unknown GPU") : intel.GpuName;
                    _envSummary.Text = L("环境预检：", "Preflight: ") + gpu + " · " + ze + " · " + vc;
                }
                bool needImport = (intel.FullState == "missing" || intel.SmallState == "missing" || intel.FullState == "preparable" || intel.SmallState == "preparable");
                if (_modelImportBar != null) _modelImportBar.Visibility = needImport ? Visibility.Visible : Visibility.Collapsed;
                if (_modelImportText != null && needImport)
                {
                    _modelImportText.Text = intel.SourceDllReady
                        ? L("已缓存 nvngx_dlssnr.dll 源文件；若尚未生成本地权重缓存，安装时会自动离线提取。", "nvngx_dlssnr.dll is cached and ready for extraction.")
                        : L("检测到本地或安装包缺少完整权重，点击右侧选择合法持有的 nvngx_dlssnr.dll（310.9.16 支持双模型），或直接拖入窗口。", "Weights missing: import or drag nvngx_dlssnr.dll (310.9.16 for Full+Small).");
                }
            }

            var compat = _lastInspect.Compatibility;
            if (_compatSummary != null)
            {
                if (compat == null || !string.IsNullOrEmpty(compat.Error))
                    _compatSummary.Text = compat != null ? compat.Error : L("未检查 XeSS 兼容性", "XeSS compat unchecked");
                else if (compat.Active)
                    _compatSummary.Text = L("XeSS/FSR 组件修复已生效，随时可一键还原游戏原版 DLL。", "XeSS/FSR repair active; originals backed up.");
                else
                    _compatSummary.Text = L("可检测并替换游戏自带旧版 XeSS / FSR DLL 为包内最新兼容版本。", "Ready to inspect/update bundled XeSS/FSR DLLs.");
            }
            if (_compatBtn != null) _compatBtn.IsEnabled = !_writeBusy && compat != null && !compat.Active && compat.Groups != null;
            if (_restoreCompatBtn != null) _restoreCompatBtn.IsEnabled = !_writeBusy && compat != null && compat.Active;

            RefreshGameList();
            UpdateActionButtons();
        }

        void ApplyBadge(Border badge, TextBlock label, string state, string source)
        {
            if (badge == null || label == null) return;
            bool ready = string.Equals(state, "ready", StringComparison.OrdinalIgnoreCase);
            bool prep = string.Equals(state, "preparable", StringComparison.OrdinalIgnoreCase);
            badge.BorderBrush = LauncherTheme.Brush(ready ? "ThemeSuccess" : (prep ? "ThemeWarning" : "ThemeBorder"));
            badge.Background = LauncherTheme.Brush(ready ? "ThemeSuccessBg" : (prep ? "ThemeWarningBg" : "ThemeSubtle"));
            label.Foreground = LauncherTheme.Brush(ready ? "ThemeSuccess" : (prep ? "ThemeWarning" : "ThemeMuted"));
            if (ready)
            {
                string srcZh = source == "package" ? "随包就绪" : (source == "cache" ? "本地缓存就绪" : (source == "game" ? "沿用游戏已有权重" : "就绪"));
                label.Text = IsZh ? srcZh : ("Ready (" + source + ")");
            }
            else if (prep) label.Text = L("可从 DLL 提取", "Extractable");
            else label.Text = L("需导入 DLL", "Missing weights");
        }

        void UpdateActionButtons()
        {
            bool hasGame = _selectedGame != null && _selectedGame.HasExecutable;
            bool installed = hasGame && _selectedGame.Installed;
            bool hasModel = CurrentIntelModelsChoice() != "none";
            if (_primaryBtn != null)
            {
                _primaryBtn.IsEnabled = !_writeBusy && hasGame && hasModel;
                _primaryBtn.Content = installed ? L("更新 / 重装 Intel NR", "Update Intel NR") : L("安装 Intel NR", "Install Intel NR");
            }
            if (_uninstallBtn != null) _uninstallBtn.IsEnabled = !_writeBusy && installed;
            if (_openFolderBtn != null) _openFolderBtn.IsEnabled = _selectedGame != null;
            if (_launchGameBtn != null) _launchGameBtn.IsEnabled = !_writeBusy && hasGame;
            if (_packLogBtn != null) _packLogBtn.IsEnabled = !_writeBusy && hasGame;
            if (_refreshInspectBtn != null) _refreshInspectBtn.IsEnabled = !_writeBusy && hasGame;
            if (_iniSaveBtn != null) _iniSaveBtn.IsEnabled = !_writeBusy && hasGame;
            if (_iniApplyBtn != null) _iniApplyBtn.IsEnabled = !_writeBusy && hasGame;
        }

        Decisions BuildCurrentDecisions()
        {
            return new Decisions {
                ExistingInstall = "uninstall",
                ExistingIni = (_keepIniCheck == null || _keepIniCheck.IsChecked == true) ? "keep" : "overwrite",
                IntelModels = CurrentIntelModelsChoice(),
                OptiPatcher = (_optiPatcherToggle != null && _optiPatcherToggle.IsChecked == true) ? "install" : "skip"
            };
        }

        void RunScan(bool force)
        {
            StartWorker(new LauncherRequest { Action = "scan" }, false, L("正在扫描本地游戏库…", "Scanning game libraries…"));
        }

        void RunInspect(GameInfo game)
        {
            if (game == null || !game.HasExecutable) return;
            StartWorker(new LauncherRequest {
                Action = "inspect", GameExe = game.Exe, ProxyChoice = "auto"
            }, true, L("正在检测游戏环境：", "Inspecting: ") + game.DisplayName);
        }

        void StartInstallOrUpdate()
        {
            if (_selectedGame == null || !_selectedGame.HasExecutable) return;
            if (CurrentIntelModelsChoice() == "none")
            {
                DialogTheme.Show(_window, L("请至少勾选一个模型（Full 或 Small）。", "Select at least Full or Small."), _window.Title);
                return;
            }
            var dir = Path.GetDirectoryName(_selectedGame.Exe);
            if (!TryAcquireTargetMutex(dir))
            {
                DialogTheme.Show(_window, L("另一个操作正在修改此游戏目录，请稍后再试。", "Another operation holds this game folder."), _window.Title);
                return;
            }
            var act = _selectedGame.Installed ? "update" : "install";
            StartWorker(new LauncherRequest {
                Action = act, GameExe = _selectedGame.Exe, ProxyChoice = SelectedProxyChoice(),
                ExplicitDecisions = BuildCurrentDecisions(),
                Fingerprint = _lastInspect != null ? _lastInspect.Fingerprint : null
            }, false, L("正在部署 Intel NR 到游戏目录…", "Installing Intel NR…"));
        }

        void StartUninstall()
        {
            if (_selectedGame == null || !_selectedGame.HasExecutable) return;
            if (DialogTheme.Show(_window, L("确定要从该游戏卸载 Intel NR 并还原备份文件吗？\n（用户自行保留的 OptiScaler.ini 与日志会安全留存）", "Uninstall Intel NR and restore backups?"),
                _window.Title, MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return;
            var dir = Path.GetDirectoryName(_selectedGame.Exe);
            if (!TryAcquireTargetMutex(dir)) return;
            StartWorker(new LauncherRequest { Action = "uninstall", GameExe = _selectedGame.Exe }, false, L("正在卸载 Intel NR…", "Uninstalling…"));
        }

        void LaunchSelectedGame()
        {
            if (_selectedGame == null || !_selectedGame.HasExecutable) return;
            try { Process.Start(new ProcessStartInfo(_selectedGame.Exe) { WorkingDirectory = Path.GetDirectoryName(_selectedGame.Exe), UseShellExecute = true }); }
            catch (Exception ex) { DialogTheme.Show(_window, L("启动失败：", "Launch failed: ") + ex.Message, _window.Title); }
        }

        void OpenSelectedFolder()
        {
            if (_selectedGame == null) return;
            var dir = _selectedGame.RootDirectory;
            if (!string.IsNullOrEmpty(dir) && Directory.Exists(dir))
                Process.Start(new ProcessStartInfo("explorer.exe", dir) { UseShellExecute = true });
        }

        void RunCollectLogs()
        {
            if (_selectedGame == null || !_selectedGame.HasExecutable) return;
            StartWorker(new LauncherRequest { Action = "collectLogs", GameExe = _selectedGame.Exe }, false, L("正在打包诊断日志…", "Collecting logs…"));
        }

        void StartRepairXess()
        {
            if (_selectedGame == null || _lastInspect == null || _lastInspect.Compatibility == null) return;
            var groups = new List<string>();
            foreach (var g in _lastInspect.Compatibility.Groups)
                if (g != null && g.Ready && g.Different) groups.Add(g.Id);
            if (groups.Count == 0)
            {
                DialogTheme.Show(_window, L("当前游戏 XeSS / FSR DLL 已与安装包一致，无需替换。", "Game XeSS/FSR DLLs already match package."), _window.Title);
                return;
            }
            var dir = Path.GetDirectoryName(_selectedGame.Exe);
            if (!TryAcquireTargetMutex(dir)) return;
            StartWorker(new LauncherRequest {
                Action = "repairXess", GameExe = _selectedGame.Exe,
                CompatibilityFingerprint = _lastInspect.Compatibility.Fingerprint,
                ExplicitDecisions = new Decisions { XessGroups = groups.ToArray() }
            }, false, L("正在备份并更新 XeSS / FSR 组件…", "Updating XeSS/FSR DLLs…"));
        }

        void StartRestoreXess()
        {
            if (_selectedGame == null || _lastInspect == null || _lastInspect.Compatibility == null) return;
            var dir = Path.GetDirectoryName(_selectedGame.Exe);
            if (!TryAcquireTargetMutex(dir)) return;
            StartWorker(new LauncherRequest {
                Action = "restoreXess", GameExe = _selectedGame.Exe,
                CompatibilityFingerprint = _lastInspect.Compatibility.Fingerprint
            }, false, L("正在还原原版 XeSS / FSR 组件…", "Restoring original DLLs…"));
        }

        void PickAndExtractModelDll()
        {
            var dlg = new OpenFileDialog {
                Title = L("选择 NVIDIA nvngx_dlssnr.dll（支持 310.9.16 / 310.8.0）", "Select nvngx_dlssnr.dll (310.9.16 or 310.8.0)"),
                Filter = "nvngx_dlssnr.dll|nvngx_dlssnr*.dll|All DLL (*.dll)|*.dll",
                CheckFileExists = true, RestoreDirectory = true
            };
            if (dlg.ShowDialog(_window) != true) return;
            StartModelExtract(dlg.FileName);
        }

        void StartModelExtract(string dllPath)
        {
            StartWorker(new LauncherRequest {
                Action = "extractModel",
                GameExe = _selectedGame != null ? _selectedGame.Exe : "",
                ExplicitDecisions = new Decisions { ModelSourceDll = dllPath }
            }, false, L("正在校验并提取离线模型权重…", "Validating and extracting weights…"));
        }

        void AddManualExe()
        {
            var exe = GamePaths.PickExe(IsZh, null);
            if (string.IsNullOrEmpty(exe)) return;
            AddGameByExe(exe);
        }

        void AddGameByExe(string exe)
        {
            var g = new GameInfo {
                Id = "manual:" + Guid.NewGuid().ToString("N"),
                Name = Path.GetFileNameWithoutExtension(exe),
                Exe = exe,
                Source = L("手动添加", "Manual"),
                Root = Path.GetDirectoryName(exe)
            };
            _library.ManualGames.Add(g);
            SaveLibrary();
            UpsertGame(g);
            RefreshGameList();
            SelectGame(g);
        }

        void AddManualFolder()
        {
            var dlg = new System.Windows.Forms.FolderBrowserDialog { Description = L("选择游戏安装根目录", "Select game root folder") };
            if (dlg.ShowDialog() != System.Windows.Forms.DialogResult.OK) return;
            ScanFolderAndAdd(dlg.SelectedPath);
        }

        void ScanFolderAndAdd(string folder)
        {
            SetBusy(true, L("正在扫描目录中的可执行文件…", "Scanning folder…"));
            var cts = new CancellationTokenSource();
            FolderGameScanner.ScanAsync(folder, cts.Token, null).ContinueWith(t => {
                _window.Dispatcher.Invoke(new Action(delegate {
                    SetBusy(false, L("就绪", "Ready"));
                    if (t.IsFaulted || t.Result == null || t.Result.Candidates == null || t.Result.Candidates.Length == 0)
                    {
                        DialogTheme.Show(_window, L("未在该目录找到有效的 x64 游戏 EXE。", "No x64 game EXE found."), _window.Title);
                        return;
                    }
                    AddGameByExe(t.Result.Candidates[0].Path);
                }));
            });
        }

        void BrowsePackageFolder()
        {
            var dlg = new System.Windows.Forms.FolderBrowserDialog { Description = L("选择 Intel-NR-DX12 便携包根目录", "Select Intel-NR-DX12 package folder") };
            if (dlg.ShowDialog() != System.Windows.Forms.DialogResult.OK) return;
            if (!IsValidPackageRoot(dlg.SelectedPath))
            {
                DialogTheme.Show(_window, L("所选目录未包含 payload/OptiScaler.dll 与 PACKAGE-MANIFEST.json。", "Selected folder is missing payload/OptiScaler.dll or PACKAGE-MANIFEST.json."), _window.Title);
                return;
            }
            _settings.PackageRoot = dlg.SelectedPath;
            if (_packageRootBox != null) _packageRootBox.Text = dlg.SelectedPath;
            SaveSettings();
        }

        void HandleFileDrop(DragEventArgs e)
        {
            var paths = e.Data.GetData(DataFormats.FileDrop) as string[];
            if (paths == null || paths.Length == 0) return;
            var first = paths[0];
            if (Directory.Exists(first)) { ScanFolderAndAdd(first); return; }
            if (File.Exists(first))
            {
                if (first.EndsWith(".dll", StringComparison.OrdinalIgnoreCase)) { StartModelExtract(first); return; }
                if (first.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) { AddGameByExe(GamePaths.Normalize(first)); return; }
            }
        }

        void OpenLogFile()
        {
            if (!string.IsNullOrEmpty(_currentLogPath) && File.Exists(_currentLogPath))
                try { Process.Start(new ProcessStartInfo("notepad.exe", _currentLogPath) { UseShellExecute = true }); } catch { }
        }

        void RefreshIniProfileList()
        {
            if (_iniProfileCombo == null) return;
            _iniProfileCombo.Items.Clear();
            foreach (var name in _iniProfiles.List()) _iniProfileCombo.Items.Add(name);
            if (_selectedGame != null)
            {
                var sel = _iniProfiles.GetSelection(GameKey(_selectedGame));
                if (!string.IsNullOrEmpty(sel)) _iniProfileCombo.SelectedItem = sel;
            }
            if (_iniProfileCombo.SelectedIndex < 0 && _iniProfileCombo.Items.Count > 0) _iniProfileCombo.SelectedIndex = 0;
        }

        string PromptText(string caption, string initial)
        {
            var win = DialogTheme.Create(_window, caption, 460);
            var panel = new StackPanel { Margin = new Thickness(20) };
            var tb = new TextBox { Text = initial ?? "", Height = 30, Margin = new Thickness(0, 0, 0, 14) };
            tb.SetResourceReference(TextBox.BackgroundProperty, "ThemeSubtle");
            tb.SetResourceReference(TextBox.ForegroundProperty, "ThemeInk");
            panel.Children.Add(tb);
            var row = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
            string result = null;
            var ok = new Button { Content = L("确定", "OK"), MinWidth = 84, Margin = new Thickness(4) };
            DialogTheme.Primary(win, ok);
            ok.Click += delegate { result = tb.Text; win.DialogResult = true; };
            var cancel = new Button { Content = L("取消", "Cancel"), MinWidth = 84, Margin = new Thickness(4) };
            cancel.Click += delegate { win.Close(); };
            row.Children.Add(cancel); row.Children.Add(ok);
            panel.Children.Add(row);
            DialogTheme.SetContent(win, panel);
            win.ShowDialog();
            return result;
        }

        void SaveIniProfileFromGame()
        {
            if (_selectedGame == null || !_selectedGame.HasExecutable) return;
            var ini = Path.Combine(Path.GetDirectoryName(_selectedGame.Exe), "OptiScaler.ini");
            if (!File.Exists(ini)) { DialogTheme.Show(_window, L("该游戏目录暂无 OptiScaler.ini。", "No OptiScaler.ini in game directory."), _window.Title); return; }
            var name = PromptText(L("输入配置档案名称", "Profile name"), _selectedGame.DisplayName);
            if (string.IsNullOrWhiteSpace(name)) return;
            try
            {
                var created = _iniProfiles.Save(ini, name);
                _iniProfiles.SetSelection(GameKey(_selectedGame), created);
                RefreshIniProfileList();
                if (_iniProfileStatus != null) _iniProfileStatus.Text = L("已保存配置档案：", "Saved profile: ") + created;
            }
            catch (Exception ex) { DialogTheme.Show(_window, ex.Message, _window.Title); }
        }

        void ImportIniProfile()
        {
            var dlg = new OpenFileDialog { Filter = "INI (*.ini)|*.ini", CheckFileExists = true };
            if (dlg.ShowDialog(_window) != true) return;
            try
            {
                var created = _iniProfiles.Import(dlg.FileName, null);
                RefreshIniProfileList();
                if (_iniProfileStatus != null) _iniProfileStatus.Text = L("已导入：", "Imported: ") + created;
            }
            catch (Exception ex) { DialogTheme.Show(_window, ex.Message, _window.Title); }
        }

        void ApplyIniProfileToGame()
        {
            if (_selectedGame == null || !_selectedGame.HasExecutable || _iniProfileCombo == null || _iniProfileCombo.SelectedItem == null) return;
            var name = _iniProfileCombo.SelectedItem.ToString();
            var dir = Path.GetDirectoryName(_selectedGame.Exe);
            if (!TryAcquireTargetMutex(dir)) return;
            try
            {
                bool plugins = _optiPatcherToggle != null && _optiPatcherToggle.IsChecked == true;
                var backup = _iniProfiles.Apply(dir, name, plugins);
                _iniProfiles.SetSelection(GameKey(_selectedGame), name);
                if (_iniProfileStatus != null) _iniProfileStatus.Text = L("已应用到游戏并备份原配置：", "Applied; backup: ") + Path.GetFileName(backup);
            }
            catch (Exception ex) { DialogTheme.Show(_window, ex.Message, _window.Title); }
            finally { ReleaseTargetMutex(); }
        }

        void RenameIniProfile()
        {
            if (_iniProfileCombo == null || _iniProfileCombo.SelectedItem == null) return;
            var oldName = _iniProfileCombo.SelectedItem.ToString();
            var newName = PromptText(L("重命名配置档案", "Rename profile"), oldName);
            if (string.IsNullOrWhiteSpace(newName)) return;
            try { _iniProfiles.Rename(oldName, newName); RefreshIniProfileList(); }
            catch (Exception ex) { DialogTheme.Show(_window, ex.Message, _window.Title); }
        }

        void DeleteIniProfile()
        {
            if (_iniProfileCombo == null || _iniProfileCombo.SelectedItem == null) return;
            var name = _iniProfileCombo.SelectedItem.ToString();
            if (DialogTheme.Show(_window, L("确定删除配置档案：", "Delete profile: ") + name + " ?", _window.Title, MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return;
            try { _iniProfiles.Delete(name); RefreshIniProfileList(); }
            catch (Exception ex) { DialogTheme.Show(_window, ex.Message, _window.Title); }
        }
    }
}
