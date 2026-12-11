using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Microsoft.Win32;
using SecondSonLauncher.Core;

namespace SecondSonLauncher.ViewModels;

public sealed class MainViewModel : ObservableObject, ISaveRowHost
{
    static readonly Brush Good = new SolidColorBrush(Color.FromRgb(0x82, 0xD9, 0x9D));
    static readonly Brush Warn = new SolidColorBrush(Color.FromRgb(0xF2, 0xC2, 0x5A));
    static readonly Brush Bad = new SolidColorBrush(Color.FromRgb(0xFF, 0x8E, 0x86));
    static readonly Brush SubText = new SolidColorBrush(Color.FromRgb(0x95, 0x9B, 0xA4)); // Theme.xaml's SubTextBrush

    readonly LauncherSettings _settings = LauncherSettings.Load();
    GameReport _report;
    AddOnCount _addOns = new(0, 0);
    (bool Ready, string Text) _dlss;
    Process? _game;
    List<string> _playArguments = new();
    DateTime _started;
    string _page = "Home";
    string _sectionKey = "Picture";
    string _statusMessage = "";
    bool _confirmingCopy;
    string? _lastCard;
    string _lastSessionText = "";
    IReadOnlyList<LogLine> _logLines = Array.Empty<LogLine>();
    bool _showSetup;
    int _setupStep = 1;
    IReadOnlyList<SaveRow> _saveRows = Array.Empty<SaveRow>();
    IReadOnlyList<PlaythroughRow> _storedRows = Array.Empty<PlaythroughRow>();
    string _newGameStep = ""; // "", "choose" (store or delete) or "delete" (the second question)
    string _storeName = "";
    string _savesMessage = "";

    public MainViewModel()
    {
        _report = GameInspector.Inspect(GameFolder, PatchFolder);
        _addOns = CountAddOns();
        _dlss = DlssCheck.Check();
        _lastCard = Sessions.LastGraphicsCard();
        _nvidiaCard = NvidiaFiles.NvidiaCard();
        DownloadNvidiaCommand = new RelayCommand(DownloadNvidia, () => !_downloadingNvidia && !IsPlaying);
        OpenNvidiaLicenseCommand = new RelayCommand(() =>
            Process.Start(new ProcessStartInfo(NvidiaFiles.LicenseUrl) { UseShellExecute = true }));
        GraphicsCards = BuildGraphicsCards();
        // Only on a launcher that never finished or skipped it here (Settings.SetupDone): a player who
        // chose the game folder in step 1 and closed the launcher sees the other steps the next time.
        _showSetup = !_settings.SetupDone;

        PlayCommand = new RelayCommand(() => Play(), () => _game == null);
        GoSettingsCommand = new RelayCommand(key =>
        {
            SectionKey = key as string ?? "Picture";
            Page = "Settings";
        });
        BrowseGameCommand = new RelayCommand(() => Browse(true));
        BrowsePatchCommand = new RelayCommand(() => Browse(false));
        CheckGameCommand = new RelayCommand(Recheck);
        BrowseDlcCommand = new RelayCommand(BrowseDlc, () => _report.Found);
        ClearDlcCommand = new RelayCommand(() =>
        {
            _settings.For(TitleId).DlcFolder = null;
            _addOns = CountAddOns();
            Saved();
        });
        OpenSavesCommand = new RelayCommand(() => GameRunner.OpenFolder(AppPaths.SavesDir(TitleId)));
        OpenBackupsCommand = new RelayCommand(() => GameRunner.OpenFolder(AppPaths.BackupDir));
        BackupNowCommand = new RelayCommand(() =>
        {
            // The game holds its save files open while it runs: a copy then would be cut short.
            if (GameRunner.PortIsOpen())
            {
                StatusMessage = Lang.Pick("The port is open (a test may be running): close it before backing up saves.",
                                          "O port está aberto (pode ser um teste rodando): feche antes de guardar os saves.");
                return;
            }
            try
            {
                var name = SaveBackups.Create(TitleId);
                StatusMessage = name == null
                    ? Lang.Pick("There are no saves to back up yet.", "Ainda não há saves para guardar.")
                    : Lang.Pick("Saves backed up: ", "Saves guardados: ") + name;
            }
            catch (IOException e)
            {
                StatusMessage = Lang.Pick("The saves could not be backed up: ", "Os saves não puderam ser guardados: ") + e.Message;
            }
            Raise(nameof(GameCard));
        }, () => !IsPlaying);
        CopySavesCommand = new RelayCommand(() => ConfirmingCopy = true, CanCopySaves);
        ConfirmCopySavesCommand = new RelayCommand(CopySaves, CanCopySaves);
        CancelCopySavesCommand = new RelayCommand(() => ConfirmingCopy = false);
        OpenSessionsCommand = new RelayCommand(() => GameRunner.OpenFolder(AppPaths.SessionsDir));
        OpenLastSessionCommand = new RelayCommand(() =>
        {
            var latest = Sessions.Latest();
            if (latest != null)
                GameRunner.OpenFolder(latest);
        });
        ShortcutCommand = new RelayCommand(() =>
            StatusMessage = Lang.Pick("Shortcut created: ", "Atalho criado: ") + GameRunner.CreateDesktopShortcut());
        CheckUpdatesCommand = new RelayCommand(() => _ = OfferUpdateAsync(asked: true),
                                               () => !_checkingUpdates && !IsPlaying && !ShowSetup);
        OpenGameFolderCommand = new RelayCommand(() => OpenExisting(GameFolder));
        OpenPatchFolderCommand = new RelayCommand(() => OpenExisting(PatchFolder));
        CopyLogCommand = new RelayCommand(CopyLog, () => HasLastSession);
        RefreshLogCommand = new RelayCommand(ReadLastSession);
        SetupNextCommand = new RelayCommand(() =>
        {
            if (SetupStep < SetupSteps)
                SetupStep++;
            else
                FinishSetup();
        });
        BrowseSavesCommand = new RelayCommand(BrowseSaves, () => !IsPlaying);
        ResetSavesFolderCommand = new RelayCommand(() => SetSavesFolder(null), () => !IsPlaying && _settings.SavesFolder != null);
        CreateReportCommand = new RelayCommand(CreateReport, () => !IsPlaying && !_sendingReport && Sessions.Latest() != null);
        SendReportCommand = new RelayCommand(SendReport, () => !IsPlaying && !_sendingReport && Sessions.Latest() != null);
        OpenReportsCommand = new RelayCommand(() => GameRunner.OpenFolder(AppPaths.ReportsDir));
        SetupBackCommand = new RelayCommand(() => SetupStep--, () => SetupStep > 1);
        SetupSkipCommand = new RelayCommand(FinishSetup);
        NewGameCommand = new RelayCommand(() =>
        {
            OpeningQuestion(this);
            StoreName = SaveProfiles.DefaultName(SaveProfiles.ListSaves(AppPaths.UserDir, TitleId), DateTime.Now);
            NewGameStep = "choose";
        }, () => CanChangeSaves && _saveRows.Count > 0);
        StoreAndStartCommand = new RelayCommand(StoreAndStart, () => CanChangeSaves);
        DeleteAndStartCommand = new RelayCommand(() => NewGameStep = "delete", () => CanChangeSaves);
        ConfirmDeleteAndStartCommand = new RelayCommand(DeleteAndStart, () => CanChangeSaves);
        CancelNewGameCommand = new RelayCommand(() => NewGameStep = "");
        OpenProfilesCommand = new RelayCommand(() =>
        {
            Directory.CreateDirectory(AppPaths.ProfilesDir(TitleId));
            GameRunner.OpenFolder(AppPaths.ProfilesDir(TitleId));
        });
        RefreshSaves();
        _ = OfferUpdateAsync();
    }

    /// A newer version, when this copy knows where to look (Core\Updates): offered once the window
    /// is up, not during the first-start setup or a game, and not again after Ignore for that version.
    /// `asked` (the "Check for updates" button, the owner's order of 11/12/2026): the player asked, so
    /// an ignored version is offered again, and the answer is said when there is nothing to offer.
    async Task OfferUpdateAsync(bool asked = false)
    {
        if (!Updates.Available || _checkingUpdates)
            return;
        _checkingUpdates = true;
        CommandManager.InvalidateRequerySuggested();
        if (asked)
            StatusMessage = Lang.Pick("Looking for a new version...", "Procurando versão nova...");
        UpdateInfo? update;
        try
        {
            update = await Updates.CheckAsync();
        }
        finally
        {
            _checkingUpdates = false;
            CommandManager.InvalidateRequerySuggested();
        }
        for (var tries = 0; tries < 50 && Application.Current?.MainWindow is not { IsLoaded: true }; tries++)
            await Task.Delay(100);
        if (asked && update == null)
        {
            StatusMessage = Updates.LastCheckFailed
                ? Lang.Pick("Could not reach the update list (no connection?). Try again later.",
                            "Não deu para ler a lista de atualizações (sem conexão?). Tente de novo mais tarde.")
                : Lang.Pick($"You have the newest version ({Updates.CurrentVersionText}).",
                            $"Você já tem a versão mais nova ({Updates.CurrentVersionText}).");
            return;
        }
        if (update == null || (!asked && update.Version == _settings.IgnoredUpdate) || ShowSetup || IsPlaying ||
            Application.Current?.MainWindow is not { IsLoaded: true } owner)
        {
            if (asked)
                StatusMessage = ""; // a game or the setup began meanwhile: not "Looking..." for ever
            return;
        }
        if (asked)
            StatusMessage = "";
        var window = new UpdateWindow(update) { Owner = owner };
        window.ShowDialog();
        if (window.Ignored)
        {
            _settings.IgnoredUpdate = update.Version;
            _settings.Save();
        }
    }

    /// Opens a folder the player chose, only when it is there (Open folder must not make the game's folder).
    void OpenExisting(string path)
    {
        if (path.Length > 0 && Directory.Exists(path))
            GameRunner.OpenFolder(path);
        else
            StatusMessage = Lang.Pick("This folder is not there: choose it first.", "Esta pasta não existe: escolha ela antes.");
    }

    // ---------------------------------------------------------------- navigation

    public string Page
    {
        get => _page;
        set => Set(ref _page, value);
    }

    public IReadOnlyList<Section> Sections { get; } = new[]
    {
        new Section("Picture", Lang.Pick("Screen and picture", "Tela e imagem"),
            Lang.Pick("Monitor, DLSS, speed, controls, sound", "Monitor, DLSS, desempenho, controles, som"), ""),
        new Section("Game", Lang.Pick("Game and saves", "Jogo e saves"),
            Lang.Pick("Game folders, languages, DLC, saves", "Pastas do jogo, idiomas, DLC, saves"),""),
        new Section("Sessions", Lang.Pick("Sessions and reports", "Sessões e relatos"),
            Lang.Pick("What is kept each time you play, the last log", "O que fica guardado de cada partida, o último registro"), ""),
        new Section("Advanced", Lang.Pick("Advanced", "Avançado"),
            Lang.Pick("More of the port's settings, for tests", "Mais ajustes do port, para testes"), ""),
        new Section("Launcher", "Launcher", Lang.Pick("Language, shortcut", "Idioma, atalho"), ""),
    };

    public string SectionKey
    {
        get => _sectionKey;
        set
        {
            if (Set(ref _sectionKey, value))
                Raise(nameof(CurrentSection));
            // The last session's log is read each time its page is shown.
            if (value == "Sessions")
                ReadLastSession();
            // The saves are read again too: the game or a test may have written them meanwhile.
            if (value == "Game")
                RefreshSaves();
        }
    }

    public Section CurrentSection => Sections.First(s => s.Key == _sectionKey);

    public string Version
    {
        get
        {
            var port = File.Exists(AppPaths.PortExe) ? File.GetLastWriteTime(AppPaths.PortExe).ToString("dd/MM HH:mm") : "?";
            // The release's own name, which may end in a letter ("0.1.0b": the informational version,
            // set by tools\package.ps1 and launcher\publish.ps1), without anything after a "+".
            var assembly = Assembly.GetExecutingAssembly();
            var name = assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion;
            name = string.IsNullOrEmpty(name) ? assembly.GetName().Version?.ToString(3) : name.Split('+')[0];
            return "v" + name + "\n" + port;
        }
    }

    // ---------------------------------------------------------------- home

    public string Heading => "inFAMOUS Second Son";

    public bool IsPlaying => _game != null;

    bool PortFound => File.Exists(AppPaths.PortExe);

    public string Summary
    {
        get
        {
            if (IsPlaying)
                return Lang.Pick("The game is open.", "O jogo está aberto.");
            if (!PortFound)
                return Lang.Pick("The port is not in the play folder yet.", "O port ainda não está na pasta de jogar.");
            var problem = _report.Issues.FirstOrDefault(i => i.Level == IssueLevel.Error);
            return problem?.Text ?? Lang.Pick("Ready to play.", "Pronto para jogar.");
        }
    }

    /// "US copy (CUSA00223), update 1.07  ·  <folder>".
    public string GameLine => _report.Found ? _report.CopyName + "  ·  " + _report.Folder : "";

    public string PlayLabel => IsPlaying ? Lang.Pick("Playing", "Jogando") : Lang.Pick("Play", "Jogar");

    public string StatusText =>
        IsPlaying ? Lang.Pick("Running", "Rodando")
        : PortFound && _report.Ready ? Lang.Pick("Ready", "Pronto")
        : Lang.Pick("Needs attention", "Precisa de atenção");

    public Brush StatusBrush => IsPlaying || (PortFound && _report.Ready) ? Good : Bad;

    public string StatusMessage
    {
        get => _statusMessage;
        set => Set(ref _statusMessage, value);
    }

    public ImageSource? BackgroundImage
    {
        get
        {
            try
            {
                if (_report.Background == null)
                    return null;
                var image = new BitmapImage();
                image.BeginInit();
                image.CacheOption = BitmapCacheOption.OnLoad;
                image.UriSource = new Uri(_report.Background);
                image.EndInit();
                image.Freeze();
                return image;
            }
            catch (Exception e) when (e is IOException or NotSupportedException or UriFormatException)
            {
                return null;
            }
        }
    }

    public string PictureCard =>
        (Fullscreen ? Lang.Pick("Full screen", "Tela cheia") : Lang.Pick("Window", "Janela")) + "  ·  " + UpscalerShort;

    /// "DLSS Quality", "FSR Native AA" or "Upscaler off", without the "(recommended)" of the list.
    string UpscalerShort =>
        !Upscaling ? Lang.Pick("Upscaler off", "Reconstrução desligada")
        : Upscaler.ToUpperInvariant() + " " + UpscalerMode switch
        {
            "native" => Lang.Pick("Native AA", "AA nativo"),
            "balanced" => Lang.Pick("Balanced", "Balanceado"),
            "performance" => Lang.Pick("Performance", "Desempenho"),
            "ultra_performance" => Lang.Pick("Ultra performance", "Ultra desempenho"),
            _ => Lang.Pick("Quality", "Qualidade"),
        };

    /// The line under Play: "EU copy 1.07  ·  DLSS Quality  ·  No frame limit  ·  Full screen  ·  Main screen".
    public string HomeSummary
    {
        get
        {
            var parts = new List<string>();
            if (_report.Found)
            {
                var copy = GameInspector.CopyLabel(TitleId);
                copy = char.ToUpper(copy[0], CultureInfo.CurrentCulture) + copy[1..];
                parts.Add(_report.UpdateVersion == null ? copy : copy + " " + GameInspector.ShortVersion(_report.UpdateVersion));
            }
            parts.Add(UpscalerShort);
            parts.Add(_settings.FrameLimit > 0
                ? Lang.Pick($"Limit {_settings.FrameLimit} fps", $"Limite de {_settings.FrameLimit} quadros/s")
                : Lang.Pick("No frame limit", "Sem limite de quadros"));
            parts.Add(Fullscreen ? Lang.Pick("Full screen", "Tela cheia") : Lang.Pick("Window", "Janela"));
            parts.Add(_settings.Display == 0 ? Lang.Pick("Main screen", "Tela principal")
                                             : Lang.Pick($"Screen {_settings.Display}", $"Tela {_settings.Display}"));
            return string.Join("  ·  ", parts);
        }
    }

    /// The small facts beside Play: the saves, the copy's check, the graphics card of the last session.
    public IReadOnlyList<Chip> Chips
    {
        get
        {
            var chips = new List<Chip>
            {
                SaveBackups.HasSaves(TitleId)
                    ? new Chip(Lang.Pick("Saves found", "Saves encontrados"), Good)
                    : new Chip(Lang.Pick("No saves for this copy", "Nenhum save desta cópia"), SubText),
                !_report.Ready ? new Chip(Lang.Pick("Game copy not checked", "Cópia do jogo não conferida"), Bad)
                : _report.HasWarnings ? new Chip(Lang.Pick("Game copy checked, with a warning", "Cópia do jogo conferida, com um aviso"), Warn)
                : new Chip(Lang.Pick("Game copy checked", "Cópia do jogo conferida"), Good),
            };
            if (_lastCard != null)
                chips.Add(new Chip(_lastCard, SubText));
            return chips;
        }
    }

    public string GameCard
    {
        get
        {
            var backups = SaveBackups.List(TitleId).Count;
            return SaveBackups.HasSaves(TitleId)
                ? Lang.Pick($"Saves found  ·  {backups} backups", $"Saves encontrados  ·  {backups} cópias")
                : Lang.Pick("No saves yet", "Nenhum save ainda");
        }
    }

    public string SessionsCard
    {
        get
        {
            var count = Sessions.Count();
            return Lang.Pick($"{count} kept", $"{count} guardadas");
        }
    }

    public ICommand PlayCommand { get; }
    public ICommand GoSettingsCommand { get; }

    // ---------------------------------------------------------------- settings: screen and picture

    public IReadOnlyList<Option> Displays { get; } = BuildDisplays();

    static List<Option> BuildDisplays()
    {
        var list = new List<Option> { new("0", Lang.Pick("Windows' main screen", "Tela principal do Windows")) };
        var count = Math.Clamp(GetSystemMetrics(80), 1, 8); // SM_CMONITORS
        for (var n = 1; n <= count && count > 1; ++n)
            list.Add(new(n.ToString(), Lang.Pick($"Screen {n}, counting from the left", $"Tela {n}, contando da esquerda")));
        return list;
    }

    public string Display
    {
        get => _settings.Display.ToString();
        set
        {
            if (int.TryParse(value, out var n) && n != _settings.Display)
            {
                _settings.Display = n;
                Saved();
            }
        }
    }

    public bool Fullscreen
    {
        get => _settings.Fullscreen;
        set
        {
            if (value != _settings.Fullscreen)
            {
                _settings.Fullscreen = value;
                Saved();
            }
        }
    }

    public IReadOnlyList<Option> Upscalers { get; } = new[]
    {
        new Option("dlss", "DLSS"),
        new Option("fsr", "FSR"),
        new Option("off", Lang.Pick("Off", "Desligado")),
    };

    readonly Option[] _upscaleModes =
    {
        new Option("quality", Lang.Pick("Quality (recommended)", "Qualidade (recomendado)")),
        new Option("balanced", Lang.Pick("Balanced", "Balanceado")),
        new Option("performance", Lang.Pick("Performance", "Desempenho")),
        new Option("ultra_performance", Lang.Pick("Ultra performance", "Ultra desempenho")),
    };

    public IReadOnlyList<Option> UpscalerModes => Upscaler == "fsr"
        ? [new Option("native", Lang.Pick("Native AA", "Antisserrilhado nativo")), .. _upscaleModes]
        : _upscaleModes;

    public string Upscaler
    {
        get => _settings.SelectedUpscaler;
        set => Change(Upscaler, value, v => _settings.Upscaler = v);
    }

    public string UpscalerMode
    {
        get => _settings.SelectedMode;
        set => Change(UpscalerMode, value, v => _settings.UpscalerMode = v);
    }

    public string DlssStatus => _dlss.Ready
        ? Lang.Pick("DLSS is ready on this copy.", "O DLSS está pronto nesta cópia.")
        : Lang.Pick(_dlss.Text, "O DLSS não está disponível nesta cópia; o jogo roda sem ele.");

    public Brush DlssStatusBrush => _dlss.Ready ? Good : Warn;

    // ---- NVIDIA's own files (NvidiaFiles): not in the packages; fetched from NVIDIA on a click

    readonly bool _nvidiaCard;
    bool _downloadingNvidia;
    string _nvidiaMessage = "";

    /// An NVIDIA card and some of NVIDIA's files missing beside ssn.exe: the offer shows.
    public bool OfferNvidiaFiles => _nvidiaCard && NvidiaFiles.Missing().Count > 0;
    public string NvidiaOffer => Lang.Pick(
        $"Your card can use NVIDIA DLSS and DLSS Frame Generation. Their files come from NVIDIA, not with this port: the button fetches them from NVIDIA's own GitHub ({NvidiaFiles.MissingBytes / (1024 * 1024)} MB). By downloading you accept NVIDIA's licence. Without them the game uses FSR.",
        $"A sua placa pode usar o NVIDIA DLSS e a geração de quadros DLSS. Os arquivos deles vêm da NVIDIA, não junto com este port: o botão baixa direto do GitHub oficial da NVIDIA ({NvidiaFiles.MissingBytes / (1024 * 1024)} MB). Ao baixar você aceita a licença da NVIDIA. Sem eles o jogo usa o FSR.");
    public string NvidiaMessage
    {
        get => _nvidiaMessage;
        set => Set(ref _nvidiaMessage, value);
    }
    public ICommand DownloadNvidiaCommand { get; }
    public ICommand OpenNvidiaLicenseCommand { get; }

    async void DownloadNvidia()
    {
        if (_downloadingNvidia)
            return;
        _downloadingNvidia = true;
        CommandManager.InvalidateRequerySuggested();
        NvidiaMessage = Lang.Pick("Downloading from NVIDIA...", "Baixando da NVIDIA...");
        string? problem;
        try
        {
            var dispatcher = Application.Current.Dispatcher;
            problem = await Task.Run(() => NvidiaFiles.Download((name, share) => dispatcher.BeginInvoke(() =>
                NvidiaMessage = Lang.Pick($"Downloading from NVIDIA: {name}, {share:P0}", $"Baixando da NVIDIA: {name}, {share:P0}"))));
        }
        finally
        {
            _downloadingNvidia = false;
            CommandManager.InvalidateRequerySuggested();
        }
        NvidiaMessage = problem == null
            ? Lang.Pick("NVIDIA's files are in place: DLSS is ready.", "Os arquivos da NVIDIA estão no lugar: o DLSS está pronto.")
            : Lang.Pick("NVIDIA's files could not be downloaded: ", "Os arquivos da NVIDIA não puderam ser baixados: ") + problem;
        Recheck();
        RaiseAll(nameof(OfferNvidiaFiles), nameof(NvidiaOffer));
    }

    readonly Option[] _frameGenerationModes =
    [
        new Option("off", Lang.Pick("Off", "Desligado")),
        new Option("fsr", "AMD FSR 3"),
        new Option("dlss", "NVIDIA DLSS"),
    ];

    public IReadOnlyList<Option> FrameGenerationModes =>
        _frameGenerationModes.Where(mode => LauncherSettings.CanSelectFrameGeneration(mode.Value)).ToArray();

    public bool CanChangeFrameGeneration => Upscaling &&
        (LauncherSettings.CanSelectFrameGeneration("fsr") || LauncherSettings.CanSelectFrameGeneration("dlss"));

    public string FrameGeneration
    {
        get => _settings.SelectedFrameGeneration;
        set
        {
            if (CanChangeFrameGeneration && LauncherSettings.CanSelectFrameGeneration(value))
                Change(FrameGeneration, value, v => _settings.FrameGeneration = v);
        }
    }

    public string FrameGenerationDescription
    {
        get
        {
            var help = Lang.Pick("Adds a generated frame between two game frames for smoother motion, with a little more input delay.",
                                 "Insere um quadro gerado entre dois quadros do jogo para suavizar o movimento, com um pouco mais de atraso nos comandos.");
            if (!Upscaling)
                return Lang.Pick("Turn on DLSS or FSR to use frame generation.",
                                 "Ative DLSS ou FSR para usar a geração de quadros.") + "\n" + help;
            if (!CanChangeFrameGeneration)
                return Lang.Pick("Frame generation needs its files beside ssn.exe (AMD: ssn_fsr.dll, amd_fidelityfx_loader_vk.dll, amd_fidelityfx_framegeneration_vk.dll; NVIDIA: ssn_dlssg.dll, sl.interposer.dll, nvngx_dlssg.dll).",
                                 "A geração de quadros precisa dos arquivos dela na pasta do ssn.exe (AMD: ssn_fsr.dll, amd_fidelityfx_loader_vk.dll, amd_fidelityfx_framegeneration_vk.dll; NVIDIA: ssn_dlssg.dll, sl.interposer.dll, nvngx_dlssg.dll).") + "\n" + help;
            if (FrameGeneration == "dlss")
                return help + "\n" + Lang.Pick("NVIDIA's makes pictures only while the game window is in front (has the keyboard).",
                                                "A da NVIDIA só gera quadros com a janela do jogo na frente (com o teclado).");
            return help;
        }
    }

    public IReadOnlyList<Option> SharpnessLevels { get; } = new[]
    {
        new Option("0", Lang.Pick("Off (as the game draws it)", "Desligada (como o jogo desenha)")),
        new Option("25", Lang.Pick("Light", "Leve")),
        new Option("50", Lang.Pick("Medium (recommended)", "Média (recomendado)")),
        new Option("75", Lang.Pick("Strong", "Forte")),
        new Option("100", Lang.Pick("Very strong", "Muito forte")),
    };

    public string Sharpness
    {
        get => _settings.Sharpness.ToString();
        set
        {
            if (int.TryParse(value, out var n) && n != _settings.Sharpness)
            {
                _settings.Sharpness = n;
                Saved();
            }
        }
    }

    public IReadOnlyList<Option> FrameLimits { get; } = new[]
    {
        new Option("0", Lang.Pick("No limit (recommended)", "Sem limite (recomendado)")),
        new Option("144", "144"),
        new Option("120", "120"),
        new Option("72", "72"),
        new Option("60", "60"),
    };

    public string FrameLimit
    {
        get => _settings.FrameLimit.ToString();
        set
        {
            if (int.TryParse(value, out var n) && n != _settings.FrameLimit)
            {
                _settings.FrameLimit = n;
                Saved();
            }
        }
    }

    public bool ShowFps
    {
        get => _settings.ShowFps;
        set
        {
            if (value != _settings.ShowFps)
            {
                _settings.ShowFps = value;
                Saved();
            }
        }
    }

    public bool UpscalerNotice
    {
        get => _settings.UpscalerNotice;
        set
        {
            if (value != _settings.UpscalerNotice)
            {
                _settings.UpscalerNotice = value;
                Saved();
            }
        }
    }

    public bool FrameGenerationNotice
    {
        get => _settings.FrameGenerationNotice;
        set
        {
            if (value != _settings.FrameGenerationNotice)
            {
                _settings.FrameGenerationNotice = value;
                Saved();
            }
        }
    }

    public bool Sound
    {
        get => _settings.Sound;
        set
        {
            if (value != _settings.Sound)
            {
                _settings.Sound = value;
                Saved();
            }
        }
    }

    // ---- more of the port's own settings, each passed only when it differs from the port's default

    /// Keeps a changed choice and saves the file.
    void Change<T>(T current, T value, Action<T> store)
    {
        if (value is null || EqualityComparer<T>.Default.Equals(current, value))
            return;
        store(value);
        Saved();
    }

    public bool DlssChosen => Upscaler == "dlss";
    public bool Upscaling => Upscaler != "off";
    public bool UpscalingOff => !Upscaling;

    public IReadOnlyList<Option> Brightnesses { get; } = new[]
    {
        new Option("0.8", Lang.Pick("Brighter", "Mais clara")),
        new Option("0.9", Lang.Pick("A little brighter", "Um pouco mais clara")),
        new Option("0", Lang.Pick("As the game makes it (recommended)", "Como o jogo faz (recomendado)")),
        new Option("1.1", Lang.Pick("A little darker", "Um pouco mais escura")),
        new Option("1.2", Lang.Pick("Darker", "Mais escura")),
    };

    public string Gamma
    {
        get => _settings.Gamma > 0 ? _settings.Gamma.ToString("0.0#", CultureInfo.InvariantCulture) : "0";
        set
        {
            if (double.TryParse(value, NumberStyles.Float, CultureInfo.InvariantCulture, out var gamma))
                Change(_settings.Gamma, gamma, v => _settings.Gamma = v);
        }
    }

    public IReadOnlyList<Option> DlssPresets { get; } = new[]
    {
        new Option("", Lang.Pick("Automatic, by mode (recommended)", "Automático, pelo modo (recomendado)")),
        new Option("K", Lang.Pick("K: transformer (Quality and Balanced's)", "K: transformer (o do Qualidade e Balanceado)")),
        new Option("J", Lang.Pick("J: transformer, less trailing, more shimmer", "J: transformer, menos rastro, mais cintilação")),
        new Option("M", Lang.Pick("M: newer transformer (Performance's)", "M: transformer mais novo (o do Desempenho)")),
        new Option("L", Lang.Pick("L: newer transformer (Ultra performance's)", "L: transformer mais novo (o do Ultra desempenho)")),
        new Option("E", Lang.Pick("E: older model (CNN)", "E: modelo antigo (CNN)")),
        new Option("F", Lang.Pick("F: older model (CNN), for small pictures", "F: modelo antigo (CNN), para imagens pequenas")),
    };

    public string DlssPreset
    {
        get => _settings.DlssPreset;
        set => Change(_settings.DlssPreset, value, v => _settings.DlssPreset = v);
    }

    public IReadOnlyList<Option> FsrVersions { get; } = new[]
    {
        new Option("", Lang.Pick("Automatic (recommended)", "Automático (recomendado)")),
        new Option("4", Lang.Pick("FSR 4 (AMD RX 6000 or newer)", "FSR 4 (AMD RX 6000 ou mais nova)")),
        new Option("3", Lang.Pick("FSR 3.1 (every card)", "FSR 3.1 (qualquer placa)")),
    };

    public string FsrVersion
    {
        get => _settings.FsrVersion;
        set => Change(_settings.FsrVersion, value, v => _settings.FsrVersion = v);
    }

    /// AMD's kit makes the picture or the generated frames.
    public bool FsrInUse => Upscaler == "fsr" || FrameGeneration == "fsr";

    public IReadOnlyList<Option> SceneHeights { get; } = new[]
    {
        new Option("0", Lang.Pick("1920 x 1080, the game's own (recommended)", "1920 x 1080, o do jogo (recomendado)")),
        new Option("900", "1600 x 900"),
        new Option("720", "1280 x 720"),
        new Option("540", "960 x 540"),
    };

    public string SceneHeight
    {
        get => _settings.SceneHeight.ToString();
        set
        {
            if (int.TryParse(value, out var n))
                Change(_settings.SceneHeight, n, v => _settings.SceneHeight = v);
        }
    }

    public bool DofPs4Step
    {
        get => _settings.DofPs4Step;
        set => Change(_settings.DofPs4Step, value, v => _settings.DofPs4Step = v);
    }

    public bool DlssKeepFxaa
    {
        get => _settings.DlssKeepFxaa;
        set => Change(_settings.DlssKeepFxaa, value, v => _settings.DlssKeepFxaa = v);
    }

    public bool SteadyLights
    {
        get => _settings.SteadyLights;
        set => Change(_settings.SteadyLights, value, v => _settings.SteadyLights = v);
    }

    public bool WaitForMonitor
    {
        get => _settings.WaitForMonitor;
        set => Change(_settings.WaitForMonitor, value, v => _settings.WaitForMonitor = v);
    }

    public bool PrepareAtStart
    {
        get => _settings.PrepareAtStart;
        set => Change(_settings.PrepareAtStart, value, v => _settings.PrepareAtStart = v);
    }

    public IReadOnlyList<Option> ButtonPictureFamilies { get; } = new[]
    {
        new Option("", Lang.Pick("Automatic (recommended)", "Automático (recomendado)")),
        new Option("keyboard", Lang.Pick("Keyboard and mouse", "Teclado e mouse")),
        new Option("xbox", "Xbox"),
        new Option("sony", "PlayStation"),
    };

    public string ButtonPictures
    {
        get => _settings.ButtonPictures;
        set => Change(_settings.ButtonPictures, value, v => _settings.ButtonPictures = v);
    }

    public IReadOnlyList<Option> WindowThemes { get; } = new[]
    {
        new Option("system", Lang.Pick("Follow Windows", "Seguir o Windows")),
        new Option("dark", Lang.Pick("Dark", "Escuro")),
        new Option("light", Lang.Pick("Light", "Claro")),
    };

    public string WindowTheme
    {
        get => _settings.WindowTheme;
        set => Change(_settings.WindowTheme, value, v => _settings.WindowTheme = v);
    }

    public bool InvertMouseY
    {
        get => _settings.InvertMouseY;
        set => Change(_settings.InvertMouseY, value, v => _settings.InvertMouseY = v);
    }

    public bool InvertMouseX
    {
        get => _settings.InvertMouseX;
        set => Change(_settings.InvertMouseX, value, v => _settings.InvertMouseX = v);
    }

    public IReadOnlyList<Option> SpeakerVolumes { get; } = new[]
    {
        new Option("0", Lang.Pick("Off", "Desligado")),
        new Option("20", "20%"),
        new Option("35", Lang.Pick("35% (recommended)", "35% (recomendado)")),
        new Option("50", "50%"),
        new Option("75", "75%"),
        new Option("100", Lang.Pick("100% (as loud as the game)", "100% (alto como o jogo)")),
    };

    public string ControllerSpeakerVolume
    {
        get => _settings.ControllerSpeakerVolume.ToString();
        set
        {
            if (int.TryParse(value, out var n))
                Change(_settings.ControllerSpeakerVolume, n, v => _settings.ControllerSpeakerVolume = v);
        }
    }

    // ---- graphics card

    /// "Automatic" first, then each card Windows knows; a chosen card that is not there any more stays
    /// in the list, marked, so the choice shows and can be changed.
    public IReadOnlyList<Option> GraphicsCards { get; }

    IReadOnlyList<Option> BuildGraphicsCards()
    {
        var list = new List<Option> { new("", Lang.Pick("Automatic (recommended)", "Automático (recomendado)")) };
        var names = GpuList.Names();
        list.AddRange(names.Select(n => new Option(n, n)));
        var chosen = _settings.GpuName.Trim();
        if (chosen.Length > 0 && !names.Contains(chosen))
            list.Add(new Option(chosen, chosen + Lang.Pick(" (not found now)", " (não encontrada agora)")));
        return list;
    }

    public string GpuName
    {
        get => _settings.GpuName;
        set => Change(_settings.GpuName, value ?? "", v => _settings.GpuName = v);
    }

    // ---- advanced

    /// Free text: more of the port's settings, handed last (GameRunner.Arguments). Saved as it is
    /// typed, without raising the other properties (the text box keeps its caret).
    public string ExtraArguments
    {
        get => _settings.ExtraArguments;
        set
        {
            if (value != null && value != _settings.ExtraArguments)
            {
                _settings.ExtraArguments = value;
                _settings.Save();
            }
        }
    }

    // ---------------------------------------------------------------- settings: game and saves

    /// The player's choice, or the folder the port's own settings file names.
    public string GameFolder => _settings.GameFolder ?? PortConfig.Read("game_base_dir") ?? "";

    /// The player's choice; else the port's settings file's, when the game folder is its too; else the
    /// -patch / -UPDATE folder next to the game.
    public string PatchFolder =>
        _settings.PatchFolder
        ?? (_settings.GameFolder == null ? PortConfig.Read("game_patch_dir") : null)
        ?? GameInspector.FindUpdateFolder(GameFolder) ?? "";

    public IReadOnlyList<Issue> Issues => _report.Issues;

    /// The copy in the game folder (the port files its saves under this id).
    public string TitleId => _report.TitleId.Length > 0 ? _report.TitleId : AppPaths.DefaultTitleId;

    /// "inFAMOUS Second Son — US copy (CUSA00223), update 1.07".
    public string CopyTitle => _report.Found ? "inFAMOUS Second Son — " + _report.CopyName : "";

    // ---- languages: only what the copy carries; each copy keeps its own choice

    public IReadOnlyList<Option> TextLanguages => _report.TextLanguages.Select(l => new Option(l.Number.ToString(), l.Label)).ToList();
    public IReadOnlyList<Option> VoiceLanguages => _report.VoiceLanguages.Select(l => new Option(l.Number.ToString(), l.Label)).ToList();
    public bool HasTextLanguages => _report.TextLanguages.Count > 0;
    public bool HasVoiceLanguages => _report.VoiceLanguages.Count > 0;

    /// The saved choice when the copy carries it, else the player's language or English. Null: no copy.
    static int? ChooseLanguage(IReadOnlyList<GameLanguage> carried, int? saved) =>
        carried.Count == 0 ? null
        : saved is { } n && carried.Any(l => l.Number == n) ? n
        : GameLanguages.Default(carried, PlayerCulture());

    /// Windows' display language, unless the launcher is in Portuguese on a Windows in another
    /// language: then the player reads Brazilian Portuguese (the launcher's own).
    static CultureInfo PlayerCulture() =>
        Lang.Portuguese && CultureInfo.CurrentUICulture.TwoLetterISOLanguageName != "pt"
            ? CultureInfo.GetCultureInfo("pt-BR")
            : CultureInfo.CurrentUICulture;

    int? TextChoice => ChooseLanguage(_report.TextLanguages, _settings.Of(TitleId)?.TextLanguage);
    int? VoiceChoice => ChooseLanguage(_report.VoiceLanguages, _settings.Of(TitleId)?.VoiceLanguage);

    public string? TextLanguage
    {
        get => TextChoice?.ToString();
        set
        {
            if (int.TryParse(value, out var n) && n != TextChoice && _report.TextLanguages.Any(l => l.Number == n))
            {
                _settings.For(TitleId).TextLanguage = n;
                Saved();
            }
        }
    }

    public string? VoiceLanguage
    {
        get => VoiceChoice?.ToString();
        set
        {
            if (int.TryParse(value, out var n) && n != VoiceChoice && _report.VoiceLanguages.Any(l => l.Number == n))
            {
                _settings.For(TitleId).VoiceLanguage = n;
                Saved();
            }
        }
    }

    // ---- add-ons (DLC)

    public string DlcFolder => _settings.Of(TitleId)?.DlcFolder ?? "";
    public bool HasDlcFolder => DlcFolder.Length > 0;

    AddOnCount CountAddOns() =>
        _report.Found && DlcFolder.Length > 0 && Directory.Exists(DlcFolder)
            ? AddOns.Count(DlcFolder, TitleId, _report.ContentId)
            : new AddOnCount(0, 0);

    public string DlcStatus
    {
        get
        {
            if (DlcFolder.Length == 0)
                return Lang.Pick("No folder chosen: the game runs without its DLC.",
                                 "Nenhuma pasta escolhida: o jogo roda sem as DLCs.");
            if (!Directory.Exists(DlcFolder))
                return Lang.Pick("This folder is not there any more: the game runs without its DLC.",
                                 "Esta pasta não existe mais: o jogo roda sem as DLCs.");
            var text = _addOns.ForThisCopy > 0
                ? Lang.Pick($"{_addOns.ForThisCopy} DLC package(s) of this copy ({TitleId}) in this folder.",
                            $"{_addOns.ForThisCopy} pacote(s) de DLC desta cópia ({TitleId}) nesta pasta.")
                : Lang.Pick($"No DLC package of this copy ({TitleId}) in this folder.",
                            $"Nenhum pacote de DLC desta cópia ({TitleId}) nesta pasta.");
            if (_addOns.ForOtherCopies > 0)
                text += Lang.Pick($" {_addOns.ForOtherCopies} other package(s) are of another copy and do not count for this one.",
                                  $" Outros {_addOns.ForOtherCopies} pacote(s) são de outra cópia e não valem para esta.");
            return text;
        }
    }

    public Brush DlcStatusBrush => _addOns.ForThisCopy > 0 ? Good : DlcFolder.Length == 0 ? SubText : Warn;

    void BrowseDlc()
    {
        var dialog = new OpenFolderDialog
        {
            Title = Lang.Pick("The folder with the game's DLC (.pkg files)", "A pasta com as DLCs do jogo (arquivos .pkg)"),
            InitialDirectory = Directory.Exists(DlcFolder) ? DlcFolder : "",
        };
        if (dialog.ShowDialog() != true)
            return;
        _settings.For(TitleId).DlcFolder = dialog.FolderName;
        _addOns = CountAddOns();
        Saved();
    }

    // ---- saves of the other copy (EU <-> US)

    /// The other copy of the same game, whose saves can be brought here; null when the copy is neither.
    string? OtherTitleId => _report.Found ? GameInspector.OtherCopy(TitleId) : null;

    public bool ShowSaveCopy => OtherTitleId != null;

    string OtherCopyName => OtherTitleId is { } other ? $"{GameInspector.CopyLabel(other)} ({other})" : "";

    public string SaveCopyText
    {
        get
        {
            if (OtherTitleId is not { } other)
                return "";
            var count = SaveBackups.Count(other);
            return count > 0
                ? Lang.Pick($"The {OtherCopyName} has {count} save(s). Copying brings them into this copy; the saves here are backed up first.",
                            $"A {OtherCopyName} tem {count} save(s). Copiar traz para esta cópia; os saves daqui são guardados antes.")
                : Lang.Pick($"The {OtherCopyName} has no saves yet.", $"A {OtherCopyName} ainda não tem saves.");
        }
    }

    bool CanCopySaves() => !IsPlaying && OtherTitleId is { } other && SaveBackups.Count(other) > 0;

    public bool ConfirmingCopy
    {
        get => _confirmingCopy;
        set
        {
            if (Set(ref _confirmingCopy, value))
                Raise(nameof(ConfirmCopyText));
        }
    }

    public string ConfirmCopyText
    {
        get
        {
            if (OtherTitleId is not { } other)
                return "";
            var count = SaveBackups.Count(other);
            var here = $"{GameInspector.CopyLabel(TitleId)} ({TitleId})";
            return SaveBackups.HasSaves(TitleId)
                ? Lang.Pick($"Copy the {count} save(s) of the {OtherCopyName} into the {here}? A save here with the same name is replaced. A zip of the saves here is kept first.",
                            $"Copiar os {count} save(s) da {OtherCopyName} para a {here}? Um save daqui com o mesmo nome é substituído. Antes, um zip dos saves daqui fica guardado.")
                : Lang.Pick($"Copy the {count} save(s) of the {OtherCopyName} into the {here}? This copy has no saves yet.",
                            $"Copiar os {count} save(s) da {OtherCopyName} para a {here}? Esta cópia ainda não tem saves.");
        }
    }

    void CopySaves()
    {
        ConfirmingCopy = false;
        if (OtherTitleId is not { } other)
            return;
        if (GameRunner.PortIsOpen())
        {
            StatusMessage = Lang.Pick("The port is open (a test may be running): close it before copying saves.",
                                      "O port está aberto (pode ser um teste rodando): feche antes de copiar saves.");
            return;
        }
        try
        {
            var (copied, backup) = SaveBackups.CopyBetween(other, TitleId);
            var from = GameInspector.CopyLabel(other);
            StatusMessage = Lang.Pick($"{copied} save(s) copied from the {from}.", $"{copied} save(s) copiado(s) da {from}.") +
                            (backup == null ? "" : Lang.Pick(" The saves that were here: backup ", " Os saves que estavam aqui: cópia ") + backup);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            StatusMessage = Lang.Pick("The saves could not be copied: ", "Os saves não puderam ser copiados: ") + e.Message;
        }
        RefreshSaves();
    }

    public bool BackupBeforePlay
    {
        get => _settings.BackupBeforePlay;
        set
        {
            if (value != _settings.BackupBeforePlay)
            {
                _settings.BackupBeforePlay = value;
                Saved();
            }
        }
    }

    // ---- the saves of this copy, start from zero, stored playthroughs (Core\SaveProfiles.cs)

    public IReadOnlyList<SaveRow> SaveRows => _saveRows;
    public IReadOnlyList<PlaythroughRow> StoredRows => _storedRows;
    public bool HasSaveRows => _saveRows.Count > 0;
    public bool HasStoredRows => _storedRows.Count > 0;

    /// Saves change only with the game closed: the game holds its save files open and would write over
    /// what the launcher moved.
    public bool CanChangeSaves => !IsPlaying;

    public string SavesIntro => Lang.Pick(
        $"The saves of the {GameInspector.CopyLabel(TitleId)} ({TitleId}), newest first. The game continues from the newest.",
        $"Os saves da {GameInspector.CopyLabel(TitleId)} ({TitleId}), o mais recente primeiro. O jogo continua do mais recente.");

    /// A line in the saves group: what the last change did, or why it was refused.
    public string SavesMessage
    {
        get => _savesMessage;
        set => Set(ref _savesMessage, value);
    }

    /// "" (no question open), "choose" (store or delete) or "delete" (the second question).
    public string NewGameStep
    {
        get => _newGameStep;
        set
        {
            if (Set(ref _newGameStep, value))
                RaiseAll(nameof(ChoosingNewGame), nameof(ConfirmingNewGameDelete), nameof(NewGameText), nameof(NewGameDeleteText));
        }
    }

    public bool ChoosingNewGame => _newGameStep == "choose";
    public bool ConfirmingNewGameDelete => _newGameStep == "delete";

    /// The name the current saves get when stored (Start a new game > Store); the player may change it.
    public string StoreName
    {
        get => _storeName;
        set => Set(ref _storeName, value ?? "");
    }

    string HereName => $"{GameInspector.CopyLabel(TitleId)} ({TitleId})";

    public string NewGameText => Lang.Pick(
        $"What should happen to the {_saveRows.Count} save(s) of the {HereName}? Store: they become a stored playthrough below, and you can switch back to it at any time. Delete: they go to the Recycle Bin.",
        $"O que fazer com os {_saveRows.Count} save(s) da {HereName}? Guardar: eles viram uma jogada guardada aqui embaixo, e você pode voltar para ela quando quiser. Apagar: eles vão para a Lixeira.");

    public string NewGameDeleteText => Lang.Pick(
        $"Send all {_saveRows.Count} save(s) of the {HereName}, automatic ones included, to the Recycle Bin? The game then starts a new game. A zip of them is kept in the backups first.",
        $"Mandar todos os {_saveRows.Count} save(s) da {HereName}, inclusive os automáticos, para a Lixeira? Aí o jogo começa do zero. Antes, um zip deles fica guardado nas cópias.");

    public ICommand NewGameCommand { get; }
    public ICommand StoreAndStartCommand { get; }
    public ICommand DeleteAndStartCommand { get; }
    public ICommand ConfirmDeleteAndStartCommand { get; }
    public ICommand CancelNewGameCommand { get; }
    public ICommand OpenProfilesCommand { get; }

    /// Reads the saves and the stored playthroughs again; every question open in them closes.
    void RefreshSaves()
    {
        try
        {
            var saves = SaveProfiles.ListSaves(AppPaths.UserDir, TitleId);
            _saveRows = saves.Select((s, i) => new SaveRow(s, i == 0 && saves.Count > 1, this)).ToList();
            _storedRows = SaveProfiles.ListStored(AppPaths.UserDir, TitleId).Select(p => new PlaythroughRow(p, this)).ToList();
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            _saveRows = Array.Empty<SaveRow>();
            _storedRows = Array.Empty<PlaythroughRow>();
            SavesMessage = Lang.Pick("The saves could not be read: ", "Os saves não puderam ser lidos: ") + e.Message;
        }
        _newGameStep = "";
        RaiseAll(nameof(SaveRows), nameof(StoredRows), nameof(HasSaveRows), nameof(HasStoredRows), nameof(SavesIntro),
                 nameof(NewGameStep), nameof(ChoosingNewGame), nameof(ConfirmingNewGameDelete),
                 nameof(GameCard), nameof(Chips), nameof(SaveCopyText));
        CommandManager.InvalidateRequerySuggested();
    }

    /// One question open at a time on the saves page: the others close.
    public void OpeningQuestion(object row)
    {
        foreach (var save in _saveRows)
            if (save != row)
                save.Confirming = false;
        foreach (var stored in _storedRows)
            if (stored != row)
                stored.Mode = "";
        if (row != this)
            NewGameStep = "";
        ConfirmingCopy = false;
    }

    /// Before any change to the saves: the game must be closed and a zip of the saves must be made. A
    /// refusal is said in the saves group and nothing changes.
    bool ReadyToChangeSaves()
    {
        if (IsPlaying || GameRunner.PortIsOpen())
        {
            SavesMessage = Lang.Pick("Close the game first: saves cannot change while it runs.",
                                     "Feche o jogo antes: os saves não podem mudar enquanto ele roda.");
            return false;
        }
        try
        {
            SaveBackups.Create(TitleId);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            SavesMessage = Lang.Pick("Nothing was changed: the zip backup of the saves could not be made: ",
                                     "Nada mudou: o zip de cópia dos saves não pôde ser feito: ") + e.Message;
            return false;
        }
    }

    /// Runs one change of the saves after ReadyToChangeSaves; says what it did or why it failed, then
    /// reads the saves again.
    void ChangeSaves(Func<string> change)
    {
        if (ReadyToChangeSaves())
        {
            try
            {
                SavesMessage = change();
            }
            catch (ArgumentException)
            {
                SavesMessage = Lang.Pick("That name cannot be a folder name: avoid \\ / : * ? \" < > | and a dot at the end.",
                                         "Esse nome não serve para pasta: evite \\ / : * ? \" < > | e ponto no final.");
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                SavesMessage = Lang.Pick("It did not work, and what was moved went back: ",
                                         "Não deu certo, e o que tinha sido movido voltou: ") + e.Message;
            }
        }
        RefreshSaves();
    }

    void StoreAndStart() => ChangeSaves(() =>
    {
        var name = SaveProfiles.Store(AppPaths.UserDir, TitleId, StoreName, DateTime.Now);
        return name == null
            ? Lang.Pick("There were no saves to store.", "Não havia saves para guardar.")
            : Lang.Pick($"The saves were stored as \"{name}\". The game starts a new game.",
                        $"Os saves foram guardados como \"{name}\". O jogo vai começar do zero.");
    });

    void DeleteAndStart() => ChangeSaves(() =>
        SaveProfiles.DeleteAll(AppPaths.UserDir, TitleId, RecycleBin.Send)
            ? Lang.Pick("The saves went to the Recycle Bin. The game starts a new game.",
                        "Os saves foram para a Lixeira. O jogo vai começar do zero.")
            : Lang.Pick("There were no saves to delete.", "Não havia saves para apagar."));

    public void DeleteSave(SaveRow row) => ChangeSaves(() =>
    {
        SaveProfiles.DeleteSave(AppPaths.UserDir, TitleId, row.Save.Name, RecycleBin.Send);
        return Lang.Pick($"\"{row.Title}\" went to the Recycle Bin.", $"\"{row.Title}\" foi para a Lixeira.");
    });

    public void SwitchTo(PlaythroughRow row) => ChangeSaves(() =>
    {
        var stored = SaveProfiles.SwitchTo(AppPaths.UserDir, TitleId, row.Stored.Name, DateTime.Now);
        return Lang.Pick($"Back to \"{row.Stored.Name}\".", $"De volta para \"{row.Stored.Name}\".") +
               (stored == null ? "" : Lang.Pick($" The saves you had are stored as \"{stored}\".",
                                                $" Os saves que você tinha foram guardados como \"{stored}\"."));
    });

    public void Rename(PlaythroughRow row, string newName)
    {
        // A name that cannot be a folder's is refused before the zip backup is made.
        if (SaveProfiles.CleanName(newName).Length == 0)
        {
            SavesMessage = Lang.Pick("That name cannot be a folder name: avoid \\ / : * ? \" < > | and a dot at the end.",
                                     "Esse nome não serve para pasta: evite \\ / : * ? \" < > | e ponto no final.");
            return;
        }
        if (SaveProfiles.CleanName(newName) == row.Stored.Name)
            return;
        RenameChecked(row, newName);
    }

    void RenameChecked(PlaythroughRow row, string newName) => ChangeSaves(() =>
    {
        var name = SaveProfiles.Rename(AppPaths.UserDir, TitleId, row.Stored.Name, newName);
        return Lang.Pick($"Renamed to \"{name}\".", $"Renomeada para \"{name}\".");
    });

    public void DeleteStored(PlaythroughRow row) => ChangeSaves(() =>
    {
        SaveProfiles.DeleteStored(AppPaths.UserDir, TitleId, row.Stored.Name, RecycleBin.Send);
        return Lang.Pick($"\"{row.Stored.Name}\" went to the Recycle Bin.", $"\"{row.Stored.Name}\" foi para a Lixeira.");
    });

    public ICommand BrowseGameCommand { get; }
    public ICommand BrowsePatchCommand { get; }
    public ICommand CheckGameCommand { get; }
    public ICommand BrowseDlcCommand { get; }
    public ICommand ClearDlcCommand { get; }
    public ICommand OpenSavesCommand { get; }
    public ICommand OpenBackupsCommand { get; }
    public ICommand BackupNowCommand { get; }
    public ICommand CopySavesCommand { get; }
    public ICommand ConfirmCopySavesCommand { get; }
    public ICommand CancelCopySavesCommand { get; }

    void Browse(bool game)
    {
        var dialog = new OpenFolderDialog
        {
            Title = game
                ? Lang.Pick("The game's folder (it holds eboot.bin)", "A pasta do jogo (a que tem o eboot.bin)")
                : Lang.Pick("The folder of update 1.07", "A pasta da atualização 1.07"),
            InitialDirectory = Directory.Exists(game ? GameFolder : PatchFolder) ? (game ? GameFolder : PatchFolder) : "",
        };
        if (dialog.ShowDialog() != true)
            return;
        if (game)
        {
            _settings.GameFolder = dialog.FolderName;
            // Another game folder may be the other copy: an update chosen for a different copy is
            // dropped, and the one next to the new game is found instead.
            if (_settings.PatchFolder != null &&
                GameInspector.TitleIdOf(_settings.PatchFolder) != GameInspector.TitleIdOf(dialog.FolderName))
                _settings.PatchFolder = null;
        }
        else
        {
            _settings.PatchFolder = dialog.FolderName;
        }
        _settings.Save();
        Recheck();
    }

    void Recheck()
    {
        _report = GameInspector.Inspect(GameFolder, PatchFolder);
        _addOns = CountAddOns();
        _dlss = DlssCheck.Check();
        ConfirmingCopy = false;
        // The lists before the choices: a drop-down given a new list first keeps the right choice.
        RaiseAll(nameof(TextLanguages), nameof(VoiceLanguages), nameof(FrameGenerationModes));
        RaiseAll(nameof(GameFolder), nameof(PatchFolder), nameof(Issues), nameof(Summary), nameof(GameLine), nameof(CopyTitle),
                 nameof(TitleId), nameof(HasTextLanguages), nameof(HasVoiceLanguages), nameof(TextLanguage), nameof(VoiceLanguage),
                 nameof(DlcFolder), nameof(HasDlcFolder), nameof(DlcStatus), nameof(DlcStatusBrush),
                 nameof(ShowSaveCopy), nameof(SaveCopyText), nameof(GameCard),
                 nameof(StatusText), nameof(StatusBrush), nameof(BackgroundImage), nameof(DlssStatus), nameof(DlssStatusBrush),
                 nameof(OfferNvidiaFiles), nameof(NvidiaOffer),
                 nameof(FrameGeneration), nameof(CanChangeFrameGeneration), nameof(FrameGenerationDescription),
                 nameof(HomeSummary), nameof(Chips));
        RefreshSaves();
    }

    // ---------------------------------------------------------------- settings: sessions, launcher

    public bool AskAfterPlay
    {
        get => _settings.AskAfterPlay;
        set
        {
            if (value != _settings.AskAfterPlay)
            {
                _settings.AskAfterPlay = value;
                Saved();
            }
        }
    }

    public IReadOnlyList<Option> Languages { get; } = new[]
    {
        new Option("auto", Lang.Pick("Same as Windows", "Igual ao Windows")),
        new Option("en", "English"),
        new Option("pt", "Português"),
    };

    public string Language
    {
        get => _settings.Language;
        set
        {
            if (value != null && value != _settings.Language)
            {
                _settings.Language = value;
                Saved();
                StatusMessage = Lang.Pick("The language changes the next time the launcher opens.",
                                          "O idioma muda na próxima vez que o launcher abrir.");
            }
        }
    }

    public ICommand OpenSessionsCommand { get; }
    public ICommand OpenLastSessionCommand { get; }
    public ICommand ShortcutCommand { get; }
    public ICommand CheckUpdatesCommand { get; }
    /// The "Check for updates" button shows only in a copy that knows where the update list is.
    public bool CanCheckUpdates => Updates.Available;
    bool _checkingUpdates;

    // ---- what a testers' copy has and a release copy does not: F8 marks, the question after
    // playing, the report file (AppPaths.Edition)

    public bool Testers => AppPaths.Testers;
    public string VersionLine => AppPaths.VersionLine;
    public string KeysLine => Testers
        ? Lang.Pick("In the game: F1 controls and speeds  ·  F8 marks a moment for the report  ·  Alt+F4 closes the game",
                    "No jogo: F1 controles e velocidades  ·  F8 marca um momento para o relato  ·  Alt+F4 fecha o jogo")
        : Lang.Pick("In the game: F1 controls and speeds  ·  Alt+F4 closes the game",
                    "No jogo: F1 controles e velocidades  ·  Alt+F4 fecha o jogo");
    public string SessionsIntro => Testers
        ? Lang.Pick("The launcher keeps the record of each session (the last 30): what the port wrote while you played, and the marks you made. Saw something wrong in the game? Press F8 right then: the port saves what it knows about that moment.",
                    "O launcher guarda o registro de cada sessão (as 30 últimas): o que o port anotou enquanto você jogava e as marcas que você fez. Viu algo errado no jogo? Aperte F8 na hora: o port salva o que ele sabe daquele momento.")
        : Lang.Pick("The launcher keeps the record of each session (the last 30): what the port wrote while you played.",
                    "O launcher guarda o registro de cada sessão (as 30 últimas): o que o port anotou enquanto você jogava.");

    public ICommand CreateReportCommand { get; }
    public ICommand SendReportCommand { get; }
    /// This copy names a receiver for reports (report-service.txt beside the launcher).
    public bool CanSendReports => ReportUpload.Available;
    bool _sendingReport;
    public ICommand OpenReportsCommand { get; }

    /// One zip of the last session for the developer; the folder opens with the file selected.
    void CreateReport()
    {
        var latest = Sessions.Latest();
        if (latest == null)
            return;
        try
        {
            var file = Reports.Create(latest);
            var size = new FileInfo(file).Length / (1024.0 * 1024.0);
            StatusMessage = Lang.Pick($"Report created ({size:0.#} MB): send this file to the developer. {file}",
                                      $"Relatório criado ({size:0.#} MB): envie este arquivo para o desenvolvedor. {file}");
            // Not while a tool drives the launcher (shot.ps1 places it with this variable).
            if (Environment.GetEnvironmentVariable("SECONDSON_LAUNCHER_AT") == null)
                Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{file}\"") { UseShellExecute = true });
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            StatusMessage = Lang.Pick("The report could not be created: ", "O relatório não pôde ser criado: ") + e.Message;
        }
    }

    /// The last session packed and sent to the developer's receiver, on the player's click (the box
    /// above the button says what the file holds). When it cannot be sent the file stays, and the
    /// message says where, to send by hand.
    async void SendReport()
    {
        var latest = Sessions.Latest();
        if (latest == null || _sendingReport)
            return;
        string file;
        try
        {
            file = Reports.Create(latest);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            StatusMessage = Lang.Pick("The report could not be created: ", "O relatório não pôde ser criado: ") + e.Message;
            return;
        }
        var size = new FileInfo(file).Length / (1024.0 * 1024.0);
        _sendingReport = true;
        CommandManager.InvalidateRequerySuggested();
        StatusMessage = Lang.Pick($"Sending the report ({size:0.#} MB)...", $"Enviando o relatório ({size:0.#} MB)...");
        string? problem;
        try
        {
            var dispatcher = Application.Current.Dispatcher;
            problem = await Task.Run(() => ReportUpload.Send(file, (part, parts) => dispatcher.BeginInvoke(() =>
                StatusMessage = Lang.Pick($"Sending the report ({size:0.#} MB): part {part} of {parts}...",
                                          $"Enviando o relatório ({size:0.#} MB): parte {part} de {parts}..."))));
        }
        finally
        {
            _sendingReport = false;
            CommandManager.InvalidateRequerySuggested();
        }
        StatusMessage = problem == null
            ? Lang.Pick($"Report sent ({size:0.#} MB). Thank you!", $"Relatório enviado ({size:0.#} MB). Obrigado!")
            : Lang.Pick($"The report could not be sent: {problem}. The file is kept: send it by hand. {file}",
                        $"O relatório não pôde ser enviado: {problem}. O arquivo ficou guardado: envie à mão. {file}");
    }

    // ---- the folder of the saves

    public string SavesFolder => AppPaths.UserDir;
    public bool SavesFolderChosen => _settings.SavesFolder != null;
    public ICommand BrowseSavesCommand { get; }
    public ICommand ResetSavesFolderCommand { get; }

    void BrowseSaves()
    {
        var dialog = new OpenFolderDialog
        {
            Title = Lang.Pick("The folder to keep your saves in", "A pasta para guardar os seus saves"),
            InitialDirectory = Directory.Exists(AppPaths.UserDir) ? AppPaths.UserDir : "",
        };
        if (dialog.ShowDialog() == true)
            SetSavesFolder(dialog.FolderName);
    }

    /// Null: back to local\user beside the port. Saves already in the old folder stay there (nothing
    /// is moved or deleted); the message says so.
    void SetSavesFolder(string? folder)
    {
        if (GameRunner.PortIsOpen())
        {
            StatusMessage = Lang.Pick("The port is open: close it before changing the saves folder.",
                                      "O port está aberto: feche antes de trocar a pasta dos saves.");
            return;
        }
        var old = AppPaths.UserDir;
        if (folder != null && string.Equals(Path.GetFullPath(folder), Path.GetFullPath(AppPaths.DefaultUserDir), StringComparison.OrdinalIgnoreCase))
            folder = null;
        _settings.SavesFolder = folder;
        Saved();
        var had = Directory.Exists(Path.Combine(old, "savedata")) && !string.Equals(old, AppPaths.UserDir, StringComparison.OrdinalIgnoreCase);
        StatusMessage = had
            ? Lang.Pick($"Saves folder changed. The saves in {old} were left there: copy them over if you want them.",
                        $"Pasta dos saves trocada. Os saves em {old} ficaram lá: copie para a nova se quiser usá-los.")
            : Lang.Pick("Saves folder changed.", "Pasta dos saves trocada.");
        RaiseAll(nameof(SavesFolder), nameof(SavesFolderChosen), nameof(GameCard));
        RefreshSaves();
        CommandManager.InvalidateRequerySuggested();
    }

    // ---- the last session: its session.txt and the end of its log

    public const int LogTailLines = 200;

    public string LastSessionText => _lastSessionText;
    public IReadOnlyList<LogLine> LogLines => _logLines;
    public bool HasLastSession => _lastSessionText.Length > 0 || _logLines.Count > 0;

    public ICommand CopyLogCommand { get; }
    public ICommand RefreshLogCommand { get; }

    void ReadLastSession()
    {
        _lastSessionText = Sessions.LastSummary();
        _logLines = Sessions.LastLogTail(LogTailLines)
            .Select(line => Sessions.LevelOf(line) switch
            {
                'E' => new LogLine(line, Bad),
                'W' => new LogLine(line, Warn),
                _ => new LogLine(line, SubText),
            })
            .ToList();
        RaiseAll(nameof(LastSessionText), nameof(LogLines), nameof(HasLastSession));
        CommandManager.InvalidateRequerySuggested();
    }

    void CopyLog()
    {
        var text = _lastSessionText + Environment.NewLine + Environment.NewLine +
                   string.Join(Environment.NewLine, _logLines.Select(l => l.Text));
        try
        {
            Clipboard.SetText(text);
            StatusMessage = Lang.Pick("The last session and its log were copied.", "A última sessão e o registro dela foram copiados.");
        }
        catch (COMException)
        {
            StatusMessage = Lang.Pick("The text could not be copied: try again.", "O texto não pôde ser copiado: tente de novo.");
        }
    }

    // ---------------------------------------------------------------- first-start setup

    /// The three steps over the whole window, on a launcher that never ran here (constructor).
    public bool ShowSetup
    {
        get => _showSetup;
        set => Set(ref _showSetup, value);
    }

    public const int SetupSteps = 4;

    /// 1: the game's folders, 2: the saves' folder and the languages, 3: the graphics card, 4: the
    /// picture basics.
    public int SetupStep
    {
        get => _setupStep;
        set
        {
            if (Set(ref _setupStep, Math.Clamp(value, 1, SetupSteps)))
            {
                RaiseAll(nameof(SetupStepLine), nameof(SetupNextLabel));
                CommandManager.InvalidateRequerySuggested();
            }
        }
    }

    public string SetupStepLine => Lang.Pick($"Step {SetupStep} of {SetupSteps}", $"Passo {SetupStep} de {SetupSteps}");
    public string SetupNextLabel => SetupStep < SetupSteps ? Lang.Pick("Next", "Próximo") : Lang.Pick("Finish", "Concluir");

    public ICommand SetupNextCommand { get; }
    public ICommand SetupBackCommand { get; }
    public ICommand SetupSkipCommand { get; }
    public ICommand OpenGameFolderCommand { get; }
    public ICommand OpenPatchFolderCommand { get; }

    void FinishSetup()
    {
        _settings.SetupDone = true;
        Saved();
        ShowSetup = false;
        Page = "Home";
        Recheck();
    }

    void Saved()
    {
        _settings.Save();
        RaiseAll(nameof(Display), nameof(Fullscreen), nameof(Upscaler), nameof(Sharpness), nameof(FrameLimit), nameof(Sound), nameof(ShowFps), nameof(UpscalerNotice), nameof(FrameGenerationNotice),
                 nameof(UpscalerModes), nameof(UpscalerMode), nameof(Upscaling), nameof(UpscalingOff),
                 nameof(FrameGeneration), nameof(CanChangeFrameGeneration), nameof(FrameGenerationDescription),
                 nameof(DlssChosen), nameof(Gamma), nameof(DlssPreset), nameof(FsrVersion), nameof(FsrInUse), nameof(SceneHeight),
                 nameof(DofPs4Step), nameof(DlssKeepFxaa), nameof(SteadyLights), nameof(WaitForMonitor), nameof(PrepareAtStart),
                 nameof(ButtonPictures), nameof(WindowTheme), nameof(InvertMouseY), nameof(InvertMouseX), nameof(ControllerSpeakerVolume),
                 nameof(BackupBeforePlay), nameof(TextLanguage), nameof(VoiceLanguage),
                 nameof(DlcFolder), nameof(HasDlcFolder), nameof(DlcStatus), nameof(DlcStatusBrush),
                 nameof(AskAfterPlay), nameof(Language), nameof(PictureCard),
                 nameof(GpuName), nameof(ExtraArguments), nameof(HomeSummary), nameof(Chips));
    }

    /// The copy and its choices, as checked: what Play hands to the port.
    GameChoice Choice() => new(
        GameFolder,
        _report.UpdateFolder ?? (PatchFolder.Length > 0 ? PatchFolder : null),
        TextChoice,
        VoiceChoice,
        DlcFolder.Length > 0 ? DlcFolder : null);

    // ---------------------------------------------------------------- play

    public bool Play()
    {
        if (_game != null)
            return false;
        Recheck();
        if (!PortFound)
        {
            StatusMessage = Lang.Pick("ssn.exe is not in " + AppPaths.PlayDir, "O ssn.exe não está em " + AppPaths.PlayDir);
            return false;
        }
        if (!_report.Ready)
        {
            SectionKey = "Game";
            Page = "Settings";
            return false;
        }
        if (GameRunner.PortIsOpen())
        {
            StatusMessage = Lang.Pick("The port is already open (a test may be running). Close it first.",
                                      "O port já está aberto (pode ser um teste rodando). Feche antes.");
            return false;
        }
        try
        {
            if (_settings.BackupBeforePlay)
                SaveBackups.Create(TitleId);
            _started = DateTime.Now;
            _playArguments = GameRunner.Arguments(_settings, Choice());
            _game = GameRunner.Start(_playArguments);
            _game.Exited += (_, _) => Application.Current.Dispatcher.BeginInvoke(GameClosed);
        }
        catch (Exception e) when (e is IOException or InvalidOperationException or System.ComponentModel.Win32Exception)
        {
            _game = null;
            StatusMessage = Lang.Pick("The game did not start: ", "O jogo não abriu: ") + e.Message;
            return false;
        }
        StatusMessage = KeysLine;
        PlayingChanged();
        return true;
    }

    void GameClosed()
    {
        var game = _game;
        if (game == null)
            return;
        var code = 0;
        try
        {
            code = game.ExitCode;
        }
        catch (InvalidOperationException)
        {
        }
        game.Dispose();
        _game = null;

        SessionSummary session;
        try
        {
            session = Sessions.Close(_started, code, _playArguments);
        }
        catch (IOException e)
        {
            StatusMessage = Lang.Pick("The session could not be saved: ", "A sessão não pôde ser guardada: ") + e.Message;
            PlayingChanged();
            return;
        }
        var minutes = Math.Max(1, (int)Math.Round(session.Length.TotalMinutes));
        var how = session.ClosedCleanly
            ? Lang.Pick("closed normally", "fechou normalmente")
            : Lang.Pick($"closed with a problem (code {code})", $"fechou com problema (código {code})");
        StatusMessage = Testers
            ? Lang.Pick($"Last session: {minutes} min, {how}, {session.Marks} mark(s) with F8.",
                        $"Última sessão: {minutes} min, {how}, {session.Marks} marca(s) com F8.")
            : Lang.Pick($"Last session: {minutes} min, {how}.", $"Última sessão: {minutes} min, {how}.");
        _lastCard = Sessions.LastGraphicsCard() ?? _lastCard;
        ReadLastSession();
        PlayingChanged();
        if (Testers && _settings.AskAfterPlay && Application.Current.MainWindow is { } owner)
        {
            var note = new NoteWindow(session) { Owner = owner };
            if (note.ShowDialog() == true)
                Sessions.SaveNote(session, note.Note);
        }
    }

    void PlayingChanged()
    {
        RaiseAll(nameof(IsPlaying), nameof(Summary), nameof(PlayLabel), nameof(StatusText), nameof(StatusBrush),
                 nameof(SessionsCard), nameof(GameCard), nameof(SaveCopyText), nameof(Chips), nameof(CanChangeSaves));
        ConfirmingCopy = false;
        RefreshSaves();
    }

    [DllImport("user32.dll")]
    static extern int GetSystemMetrics(int index);
}

/// One small fact beside Play: a coloured dot and its words.
public sealed record Chip(string Text, Brush Dot);

/// One line of the log, in the colour of its level (error, warning, the rest).
public sealed record LogLine(string Text, Brush Colour);
