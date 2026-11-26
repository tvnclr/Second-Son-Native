using System.Diagnostics;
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

public sealed class MainViewModel : ObservableObject
{
    static readonly Brush Good = new SolidColorBrush(Color.FromRgb(0x82, 0xD9, 0x9D));
    static readonly Brush Warn = new SolidColorBrush(Color.FromRgb(0xF2, 0xC2, 0x5A));
    static readonly Brush Bad = new SolidColorBrush(Color.FromRgb(0xFF, 0x8E, 0x86));

    readonly LauncherSettings _settings = LauncherSettings.Load();
    GameReport _report;
    (bool Ready, string Text) _dlss;
    Process? _game;
    DateTime _started;
    string _page = "Home";
    string _sectionKey = "Picture";
    string _statusMessage = "";

    public MainViewModel()
    {
        _report = GameInspector.Inspect(GameFolder);
        _dlss = DlssCheck.Check();

        PlayCommand = new RelayCommand(() => Play(), () => _game == null);
        GoSettingsCommand = new RelayCommand(key =>
        {
            SectionKey = key as string ?? "Picture";
            Page = "Settings";
        });
        BrowseGameCommand = new RelayCommand(() => Browse(true));
        BrowsePatchCommand = new RelayCommand(() => Browse(false));
        CheckGameCommand = new RelayCommand(Recheck);
        OpenSavesCommand = new RelayCommand(() => GameRunner.OpenFolder(AppPaths.SavesDir));
        OpenBackupsCommand = new RelayCommand(() => GameRunner.OpenFolder(AppPaths.BackupDir));
        BackupNowCommand = new RelayCommand(() =>
        {
            var name = SaveBackups.Create();
            StatusMessage = name == null
                ? Lang.Pick("There are no saves to back up yet.", "Ainda não há saves para guardar.")
                : Lang.Pick("Saves backed up: ", "Saves guardados: ") + name;
            Raise(nameof(GameCard));
        });
        OpenSessionsCommand = new RelayCommand(() => GameRunner.OpenFolder(AppPaths.SessionsDir));
        OpenLastSessionCommand = new RelayCommand(() =>
        {
            var latest = Sessions.Latest();
            if (latest != null)
                GameRunner.OpenFolder(latest);
        });
        ShortcutCommand = new RelayCommand(() =>
            StatusMessage = Lang.Pick("Shortcut created: ", "Atalho criado: ") + GameRunner.CreateDesktopShortcut());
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
            Lang.Pick("Monitor, DLSS, frame limit", "Monitor, DLSS, limite de quadros"), ""),
        new Section("Game", Lang.Pick("Game and saves", "Jogo e saves"),
            Lang.Pick("Game folders, backups", "Pastas do jogo, cópias dos saves"), ""),
        new Section("Sessions", Lang.Pick("Sessions and reports", "Sessões e relatos"),
            Lang.Pick("What is kept each time you play", "O que fica guardado de cada partida"), ""),
        new Section("Launcher", "Launcher", Lang.Pick("Language, shortcut", "Idioma, atalho"), ""),
    };

    public string SectionKey
    {
        get => _sectionKey;
        set
        {
            if (Set(ref _sectionKey, value))
                Raise(nameof(CurrentSection));
        }
    }

    public Section CurrentSection => Sections.First(s => s.Key == _sectionKey);

    public string Version
    {
        get
        {
            var port = File.Exists(AppPaths.PortExe) ? File.GetLastWriteTime(AppPaths.PortExe).ToString("dd/MM HH:mm") : "?";
            return "v" + Assembly.GetExecutingAssembly().GetName().Version?.ToString(3) + "\n" + port;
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

    public string GameLine =>
        _report.Found
            ? Lang.Pick("Update ", "Atualização ") + _report.Version + "  ·  " + _report.Folder
            : "";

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
        (Fullscreen ? Lang.Pick("Full screen", "Tela cheia") : Lang.Pick("Window", "Janela")) + "  ·  " +
        (Dlss == "off" ? Lang.Pick("DLSS off", "DLSS desligado") : "DLSS " + DlssModes.First(m => m.Value == Dlss).Label);

    public string GameCard
    {
        get
        {
            var backups = SaveBackups.List().Count;
            return SaveBackups.HasSaves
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
        var list = new List<Option> { new("0", Lang.Pick("Main screen (the one Windows calls main)", "Tela principal (a que o Windows chama de principal)")) };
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

    public IReadOnlyList<Option> DlssModes { get; } = new[]
    {
        new Option("off", Lang.Pick("Off", "Desligado")),
        new Option("quality", Lang.Pick("Quality (recommended)", "Qualidade (recomendado)")),
        new Option("balanced", Lang.Pick("Balanced", "Balanceado")),
        new Option("performance", Lang.Pick("Performance", "Desempenho")),
    };

    public string Dlss
    {
        get => _settings.Dlss;
        set
        {
            if (value != null && value != _settings.Dlss)
            {
                _settings.Dlss = value;
                Saved();
            }
        }
    }

    public string DlssStatus => _dlss.Ready
        ? Lang.Pick("DLSS is ready on this copy.", "O DLSS está pronto nesta cópia.")
        : Lang.Pick(_dlss.Text, "O DLSS não está disponível nesta cópia; o jogo roda sem ele.");

    public Brush DlssStatusBrush => _dlss.Ready ? Good : Warn;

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

    // ---------------------------------------------------------------- settings: game and saves

    /// The player's choice, or the folder the port's own settings file names.
    public string GameFolder => _settings.GameFolder ?? PortConfig.Read("game_base_dir") ?? "";

    public string PatchFolder =>
        _settings.PatchFolder ?? PortConfig.Read("game_patch_dir") ?? GameInspector.FindUpdateFolder(GameFolder) ?? "";

    public IReadOnlyList<Issue> Issues => _report.Issues;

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

    public ICommand BrowseGameCommand { get; }
    public ICommand BrowsePatchCommand { get; }
    public ICommand CheckGameCommand { get; }
    public ICommand OpenSavesCommand { get; }
    public ICommand OpenBackupsCommand { get; }
    public ICommand BackupNowCommand { get; }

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
            _settings.GameFolder = dialog.FolderName;
        else
            _settings.PatchFolder = dialog.FolderName;
        Saved();
        Recheck();
    }

    void Recheck()
    {
        _report = GameInspector.Inspect(GameFolder);
        _dlss = DlssCheck.Check();
        RaiseAll(nameof(GameFolder), nameof(PatchFolder), nameof(Issues), nameof(Summary), nameof(GameLine),
                 nameof(StatusText), nameof(StatusBrush), nameof(BackgroundImage), nameof(DlssStatus), nameof(DlssStatusBrush));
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

    void Saved()
    {
        _settings.Save();
        RaiseAll(nameof(Display), nameof(Fullscreen), nameof(Dlss), nameof(Sharpness), nameof(FrameLimit), nameof(Sound), nameof(ShowFps),
                 nameof(BackupBeforePlay),
                 nameof(AskAfterPlay), nameof(Language), nameof(PictureCard));
    }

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
                SaveBackups.Create();
            _started = DateTime.Now;
            _game = GameRunner.Start(_settings);
            _game.Exited += (_, _) => Application.Current.Dispatcher.BeginInvoke(GameClosed);
        }
        catch (Exception e) when (e is IOException or InvalidOperationException or System.ComponentModel.Win32Exception)
        {
            _game = null;
            StatusMessage = Lang.Pick("The game did not start: ", "O jogo não abriu: ") + e.Message;
            return false;
        }
        StatusMessage = Lang.Pick("In the game: F8 marks a moment for the report. Alt+F4 closes the game.",
                                  "No jogo: F8 marca um momento para o relato. Alt+F4 fecha o jogo.");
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
            session = Sessions.Close(_started, code, GameRunner.Arguments(_settings));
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
        StatusMessage = Lang.Pick($"Last session: {minutes} min, {how}, {session.Marks} mark(s) with F8.",
                                  $"Última sessão: {minutes} min, {how}, {session.Marks} marca(s) com F8.");
        PlayingChanged();
        if (_settings.AskAfterPlay && Application.Current.MainWindow is { } owner)
        {
            var note = new NoteWindow(session) { Owner = owner };
            if (note.ShowDialog() == true)
                Sessions.SaveNote(session, note.Note);
        }
    }

    void PlayingChanged()
    {
        RaiseAll(nameof(IsPlaying), nameof(Summary), nameof(PlayLabel), nameof(StatusText), nameof(StatusBrush),
                 nameof(SessionsCard), nameof(GameCard));
        CommandManager.InvalidateRequerySuggested();
    }

    [DllImport("user32.dll")]
    static extern int GetSystemMetrics(int index);
}
