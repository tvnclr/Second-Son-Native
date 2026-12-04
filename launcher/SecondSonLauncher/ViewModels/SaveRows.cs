using System.Windows.Input;
using SecondSonLauncher.Core;

namespace SecondSonLauncher.ViewModels;

/// What the rows of the saves page ask of the page: whether saves may change now (the game closed),
/// that every other row closes its question when one opens, and the changes themselves.
public interface ISaveRowHost
{
    bool CanChangeSaves { get; }
    void OpeningQuestion(object row);
    void DeleteSave(SaveRow row);
    void SwitchTo(PlaythroughRow row);
    void Rename(PlaythroughRow row, string newName);
    void DeleteStored(PlaythroughRow row);
}

/// One save of the copy on the saves page: what the game calls it (its subtitle: where the story is),
/// automatic or manual and its slot, when it was written; Delete asks in the row first.
public sealed class SaveRow : ObservableObject
{
    bool _confirming;

    public SaveRow(SaveInfo save, bool newest, ISaveRowHost host)
    {
        Save = save;
        var kind = save.Slot == 0 ? save.Name
            : save.Automatic ? Lang.Pick($"Automatic save {save.Slot}", $"Salvamento automático {save.Slot}")
            : Lang.Pick($"Manual slot {save.Slot}", $"Espaço manual {save.Slot}");
        Line = kind + "  ·  " + SaveRows.When(save.Written) + (newest ? Lang.Pick("  ·  newest", "  ·  mais recente") : "");
        DeleteCommand = new RelayCommand(() =>
        {
            host.OpeningQuestion(this);
            Confirming = true;
        }, () => host.CanChangeSaves);
        ConfirmDeleteCommand = new RelayCommand(() =>
        {
            Confirming = false;
            host.DeleteSave(this);
        }, () => host.CanChangeSaves);
        CancelCommand = new RelayCommand(() => Confirming = false);
    }

    public SaveInfo Save { get; }
    public string Title => SaveRows.TitleOf(Save);
    public string Line { get; }

    public string Description => Confirming
        ? Lang.Pick("Send this save to the Recycle Bin? A zip of all the saves is kept first.",
                    "Mandar este save para a Lixeira? Antes, um zip de todos os saves fica guardado.")
        : Line;

    public bool Confirming
    {
        get => _confirming;
        set
        {
            if (Set(ref _confirming, value))
                Raise(nameof(Description));
        }
    }

    public ICommand DeleteCommand { get; }
    public ICommand ConfirmDeleteCommand { get; }
    public ICommand CancelCommand { get; }
}

/// One stored playthrough on the saves page: its name, when it was stored, how many saves and the
/// newest one's subtitle; Switch to this one, Rename (a text box in the row), Delete (asks in the row).
public sealed class PlaythroughRow : ObservableObject
{
    string _mode = ""; // "", "rename" or "delete"
    string _newName;

    public PlaythroughRow(StoredPlaythrough stored, ISaveRowHost host)
    {
        Stored = stored;
        _newName = stored.Name;
        var line = Lang.Pick("Stored ", "Guardada em ") + SaveRows.When(stored.Stored) + "  ·  " +
                   Lang.Pick($"{stored.Saves.Count} save(s)", $"{stored.Saves.Count} save(s)");
        if (stored.Newest is { } newest)
            line += "  ·  " + SaveRows.TitleOf(newest);
        Line = line;
        SwitchCommand = new RelayCommand(() =>
        {
            host.OpeningQuestion(this);
            host.SwitchTo(this);
        }, () => host.CanChangeSaves);
        RenameCommand = new RelayCommand(() =>
        {
            host.OpeningQuestion(this);
            NewName = Stored.Name;
            Mode = "rename";
        }, () => host.CanChangeSaves);
        ConfirmRenameCommand = new RelayCommand(() =>
        {
            Mode = "";
            host.Rename(this, NewName);
        }, () => host.CanChangeSaves && NewName.Trim().Length > 0);
        DeleteCommand = new RelayCommand(() =>
        {
            host.OpeningQuestion(this);
            Mode = "delete";
        }, () => host.CanChangeSaves);
        ConfirmDeleteCommand = new RelayCommand(() =>
        {
            Mode = "";
            host.DeleteStored(this);
        }, () => host.CanChangeSaves);
        CancelCommand = new RelayCommand(() => Mode = "");
    }

    public StoredPlaythrough Stored { get; }
    public string Title => Stored.Name;
    public string Line { get; }

    public string Description => Deleting
        ? Lang.Pick($"Send this stored playthrough ({Stored.Saves.Count} save(s)) to the Recycle Bin?",
                    $"Mandar esta jogada guardada ({Stored.Saves.Count} save(s)) para a Lixeira?")
        : Renaming ? Lang.Pick("The new name:", "O novo nome:")
        : Line;

    public string Mode
    {
        get => _mode;
        set
        {
            if (Set(ref _mode, value))
                RaiseAll(nameof(Idle), nameof(Renaming), nameof(Deleting), nameof(Description));
        }
    }

    public bool Idle => _mode.Length == 0;
    public bool Renaming => _mode == "rename";
    public bool Deleting => _mode == "delete";

    public string NewName
    {
        get => _newName;
        set => Set(ref _newName, value ?? "");
    }

    public ICommand SwitchCommand { get; }
    public ICommand RenameCommand { get; }
    public ICommand ConfirmRenameCommand { get; }
    public ICommand DeleteCommand { get; }
    public ICommand ConfirmDeleteCommand { get; }
    public ICommand CancelCommand { get; }
}

static class SaveRows
{
    public static string When(DateTime time) => time.ToString("dd/MM/yyyy HH:mm");

    /// What the game calls a save: its subtitle, else its title, else its folder's name.
    public static string TitleOf(SaveInfo save) =>
        save.Subtitle.Length > 0 ? save.Subtitle
        : save.Title.Length > 0 ? save.Title.Replace("™", "")
        : save.Name;
}
