using System.IO;
using System.Runtime.InteropServices;

namespace SecondSonLauncher.Core;

/// One save of a copy: a folder in <user dir>\savedata\<title id>, such as "infamousssUser2".
/// Automatic: one of the game's two automatic saves (infamousssAuto0/1); otherwise a manual slot
/// (infamousssUser0..4). Slot counts from 1 as the player reads it; 0 when the name is neither.
/// Title and Subtitle come from the save's sce_sys\param.sfo (MAINTITLE, SUBTITLE: the subtitle is
/// where the story is, as the game's own save list shows it). Written is when the save was last
/// written: the newest file date inside it, as the port reads it (savedata.cpp NewestWrite); the game
/// picks the newest save by that date.
public sealed record SaveInfo(string Folder, string Name, bool Automatic, int Slot, string Title, string Subtitle, DateTime Written);

/// One stored playthrough: a folder in <user dir>\save-profiles\<title id>\<name> holding save
/// folders moved out of savedata. Stored is the folder's creation time (a rename keeps it); Newest is
/// the save of it written last (null when it holds none).
public sealed record StoredPlaythrough(string Folder, string Name, DateTime Stored, IReadOnlyList<SaveInfo> Saves)
{
    public SaveInfo? Newest => Saves.Count == 0 ? null : Saves[0];
}

/// The saves of a copy and the stored playthroughs: list them, store the current saves away (start a
/// new game), switch back to a stored playthrough, rename, delete (to the Recycle Bin only). Every
/// method takes the user directory (local\user) as a parameter, so the test script can run them on a
/// folder of its own. Saves are MOVED, never copied and deleted: a move on the same volume keeps every
/// file's date, and the game picks the newest save by its files' dates. savedata and save-profiles are
/// both under the user directory, so they are on the same volume.
///
/// These methods do not check that the game is closed nor make the zip backup: the caller does both
/// first (MainViewModel).
public static class SaveProfiles
{
    public const string AutoPrefix = "infamousssAuto";
    public const string UserPrefix = "infamousssUser";

    public static string SavesDir(string userDir, string titleId) => Path.Combine(userDir, "savedata", titleId);
    public static string ProfilesDir(string userDir, string titleId) => Path.Combine(userDir, "save-profiles", titleId);

    // ---------------------------------------------------------------- reading

    /// The saves of a copy, newest first.
    public static IReadOnlyList<SaveInfo> ListSaves(string userDir, string titleId) => ListIn(SavesDir(userDir, titleId));

    /// The stored playthroughs of a copy, the most recently stored first.
    public static IReadOnlyList<StoredPlaythrough> ListStored(string userDir, string titleId)
    {
        var root = ProfilesDir(userDir, titleId);
        if (!Directory.Exists(root))
            return Array.Empty<StoredPlaythrough>();
        return Directory.GetDirectories(root)
            .Select(d => new StoredPlaythrough(d, Path.GetFileName(d), Directory.GetCreationTime(d), ListIn(d)))
            .OrderByDescending(p => p.Stored)
            .ToList();
    }

    static List<SaveInfo> ListIn(string folder)
    {
        if (!Directory.Exists(folder))
            return new List<SaveInfo>();
        return Directory.GetDirectories(folder).Select(Describe).OrderByDescending(s => s.Written).ToList();
    }

    /// What one save folder holds: its kind and slot from its name, its texts from sce_sys\param.sfo.
    public static SaveInfo Describe(string folder)
    {
        var name = Path.GetFileName(folder.TrimEnd(Path.DirectorySeparatorChar));
        var automatic = name.StartsWith(AutoPrefix, StringComparison.OrdinalIgnoreCase);
        var manual = name.StartsWith(UserPrefix, StringComparison.OrdinalIgnoreCase);
        var slot = 0;
        if ((automatic || manual) && int.TryParse(name.AsSpan(AutoPrefix.Length), out var n) && n >= 0)
            slot = n + 1;
        IReadOnlyDictionary<string, string> sfo;
        try
        {
            sfo = SfoReader.Read(Path.Combine(folder, "sce_sys", "param.sfo"));
        }
        catch (UnauthorizedAccessException)
        {
            sfo = new Dictionary<string, string>();
        }
        var written = NewestWrite(folder) ?? Directory.GetLastWriteTime(folder);
        return new SaveInfo(folder, name, automatic, slot, sfo.GetValueOrDefault("MAINTITLE", ""),
                            sfo.GetValueOrDefault("SUBTITLE", ""), written);
    }

    /// The newest last-write time of the files in a folder (its sub-folders too), or null when it holds
    /// no file. Not the folder's own time: Windows changes that only when entries come or go.
    public static DateTime? NewestWrite(string folder)
    {
        DateTime? newest = null;
        foreach (var file in Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories))
        {
            var time = File.GetLastWriteTime(file);
            if (newest == null || time > newest)
                newest = time;
        }
        return newest;
    }

    // ---------------------------------------------------------------- names

    /// The name a playthrough gets when the player gives none: the date and time, and the newest
    /// save's subtitle when it is short and can be part of a folder name.
    public static string DefaultName(IReadOnlyList<SaveInfo> saves, DateTime now)
    {
        var name = now.ToString("yyyy-MM-dd HH.mm");
        var subtitle = saves.Count > 0 ? saves.OrderByDescending(s => s.Written).First().Subtitle.Trim() : "";
        if (subtitle.Length is > 0 and <= 60 && CleanName(subtitle) == subtitle)
            name += " - " + subtitle;
        return name;
    }

    /// The name as a folder name, or "" when it cannot be one: trimmed, at most 100 characters, no
    /// character Windows refuses in a file name, no trailing dot, not "." or "..".
    public static string CleanName(string? name)
    {
        var clean = (name ?? "").Trim().TrimEnd('.').Trim();
        if (clean.Length == 0 || clean.Length > 100 || clean.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
            return "";
        var reserved = new[] { "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "LPT1", "LPT2", "LPT3" };
        return reserved.Contains(clean.ToUpperInvariant()) ? "" : clean;
    }

    /// A folder name in root not taken yet: the name, else "name (2)", "name (3)"...
    static string Unique(string root, string name)
    {
        var candidate = name;
        for (var i = 2; Directory.Exists(Path.Combine(root, candidate)) || File.Exists(Path.Combine(root, candidate)); i++)
            candidate = $"{name} ({i})";
        return candidate;
    }

    // ---------------------------------------------------------------- changes

    /// Moves every entry of the copy's savedata folder (automatic saves included) into a new stored
    /// playthrough. Returns its name (the one given, made unique), or null when there was nothing to
    /// store. After it the savedata folder is empty: the game starts a new game. When a move fails the
    /// entries already moved are put back and the IOException goes on.
    public static string? Store(string userDir, string titleId, string? name, DateTime now)
    {
        var saves = SavesDir(userDir, titleId);
        if (!Directory.Exists(saves) || !Directory.EnumerateFileSystemEntries(saves).Any())
            return null;
        var clean = CleanName(name);
        if (clean.Length == 0)
            clean = CleanName(DefaultName(ListSaves(userDir, titleId), now));
        if (clean.Length == 0)
            clean = now.ToString("yyyy-MM-dd HH.mm");
        var root = ProfilesDir(userDir, titleId);
        Directory.CreateDirectory(root);
        clean = Unique(root, clean);
        var target = Path.Combine(root, clean);
        Directory.CreateDirectory(target);
        try
        {
            MoveEntries(saves, target);
        }
        catch
        {
            // Nothing was moved, or everything moved was put back: no empty playthrough left behind.
            if (!Directory.EnumerateFileSystemEntries(target).Any())
                Directory.Delete(target);
            throw;
        }
        return clean;
    }

    /// Makes a stored playthrough the current saves again. The current saves, if any, are first stored
    /// as a new playthrough (its name is returned, null when there were none), then the chosen one's
    /// saves are moved into savedata and its emptied folder is removed. Nothing is deleted.
    public static string? SwitchTo(string userDir, string titleId, string name, DateTime now)
    {
        var from = StoredFolder(userDir, titleId, name);
        var storedCurrent = Store(userDir, titleId, null, now);
        var saves = SavesDir(userDir, titleId);
        Directory.CreateDirectory(saves);
        try
        {
            MoveEntries(from, saves);
        }
        catch
        {
            // The chosen saves went back to their playthrough; the ones that were current come back too.
            if (storedCurrent != null && !Directory.EnumerateFileSystemEntries(saves).Any())
            {
                var back = Path.Combine(ProfilesDir(userDir, titleId), storedCurrent);
                MoveEntries(back, saves);
                Directory.Delete(back);
            }
            throw;
        }
        Directory.Delete(from);
        return storedCurrent;
    }

    /// Renames a stored playthrough; returns the new name (made unique). Throws ArgumentException for a
    /// name that cannot be a folder name.
    public static string Rename(string userDir, string titleId, string name, string newName)
    {
        var from = StoredFolder(userDir, titleId, name);
        var clean = CleanName(newName);
        if (clean.Length == 0)
            throw new ArgumentException("not a usable name: " + newName);
        if (clean == name)
            return name;
        var root = ProfilesDir(userDir, titleId);
        // Only a change of upper and lower case: Windows sees the same folder, so no "(2)".
        if (!string.Equals(clean, name, StringComparison.OrdinalIgnoreCase))
            clean = Unique(root, clean);
        Directory.Move(from, Path.Combine(root, clean));
        return clean;
    }

    /// Sends a stored playthrough to the Recycle Bin (recycle: RecycleBin.Send in the launcher).
    public static void DeleteStored(string userDir, string titleId, string name, Action<string> recycle) =>
        recycle(StoredFolder(userDir, titleId, name));

    /// Sends one save of the copy to the Recycle Bin.
    public static void DeleteSave(string userDir, string titleId, string saveName, Action<string> recycle)
    {
        if (CleanName(saveName) != saveName)
            throw new ArgumentException("not a save's folder name: " + saveName);
        var folder = Path.Combine(SavesDir(userDir, titleId), saveName);
        if (!Directory.Exists(folder))
            throw new DirectoryNotFoundException("no such save: " + saveName);
        recycle(folder);
    }

    /// Sends every save of the copy (automatic ones included) to the Recycle Bin: the copy's savedata
    /// folder goes whole, so one entry there brings them all back, and an empty one is made in its place.
    /// Returns false when there was nothing to delete.
    public static bool DeleteAll(string userDir, string titleId, Action<string> recycle)
    {
        var saves = SavesDir(userDir, titleId);
        if (!Directory.Exists(saves) || !Directory.EnumerateFileSystemEntries(saves).Any())
            return false;
        recycle(saves);
        Directory.CreateDirectory(saves);
        return true;
    }

    static string StoredFolder(string userDir, string titleId, string name)
    {
        if (CleanName(name) != name)
            throw new ArgumentException("not a playthrough's name: " + name);
        var folder = Path.Combine(ProfilesDir(userDir, titleId), name);
        if (!Directory.Exists(folder))
            throw new DirectoryNotFoundException("no such stored playthrough: " + name);
        return folder;
    }

    /// Moves every file and folder of from into to (a rename on the same volume: dates are kept). If
    /// one fails, the ones moved go back and the exception goes on.
    static void MoveEntries(string from, string to)
    {
        var moved = new List<(string From, string To, bool Folder)>();
        try
        {
            foreach (var entry in Directory.GetFileSystemEntries(from))
            {
                var target = Path.Combine(to, Path.GetFileName(entry));
                if (Directory.Exists(entry))
                {
                    Directory.Move(entry, target);
                    moved.Add((entry, target, true));
                }
                else
                {
                    File.Move(entry, target);
                    moved.Add((entry, target, false));
                }
            }
        }
        catch
        {
            foreach (var (back, at, folder) in Enumerable.Reverse(moved))
            {
                try
                {
                    if (folder)
                        Directory.Move(at, back);
                    else
                        File.Move(at, back);
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                }
            }
            throw;
        }
    }
}

/// The Windows Recycle Bin, through the shell (SHFileOperation with "allow undo"). Never a permanent
/// delete: when Windows cannot put an item in the Recycle Bin (too big, a network drive) it asks the
/// player first (FOF_WANTNUKEWARNING); anything not gone afterwards is an IOException.
public static class RecycleBin
{
    public static void Send(string path)
    {
        var full = Path.GetFullPath(path).TrimEnd(Path.DirectorySeparatorChar);
        if (!Directory.Exists(full) && !File.Exists(full))
            throw new FileNotFoundException("nothing to delete at " + full);
        var op = new ShFileOpStruct
        {
            wFunc = FoDelete,
            pFrom = full + "\0\0",
            fFlags = FofAllowUndo | FofNoConfirmation | FofNoConfirmMkdir | FofWantNukeWarning,
        };
        var result = SHFileOperation(ref op);
        if (result != 0 || op.fAnyOperationsAborted)
            throw new IOException($"Windows did not send it to the Recycle Bin (code {result}): {full}");
        if (Directory.Exists(full) || File.Exists(full))
            throw new IOException("It is still there after the Recycle Bin: " + full);
    }

    const uint FoDelete = 3;
    const ushort FofNoConfirmation = 0x0010;
    const ushort FofAllowUndo = 0x0040;
    const ushort FofNoConfirmMkdir = 0x0200;
    const ushort FofWantNukeWarning = 0x4000;

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct ShFileOpStruct
    {
        public IntPtr hwnd;
        public uint wFunc;
        [MarshalAs(UnmanagedType.LPWStr)] public string pFrom;
        [MarshalAs(UnmanagedType.LPWStr)] public string? pTo;
        public ushort fFlags;
        [MarshalAs(UnmanagedType.Bool)] public bool fAnyOperationsAborted;
        public IntPtr hNameMappings;
        [MarshalAs(UnmanagedType.LPWStr)] public string? lpszProgressTitle;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    static extern int SHFileOperation(ref ShFileOpStruct op);
}
