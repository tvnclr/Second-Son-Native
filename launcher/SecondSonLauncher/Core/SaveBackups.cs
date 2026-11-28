using System.IO;
using System.IO.Compression;

namespace SecondSonLauncher.Core;

/// Zip copies of a copy's saves (local\user\savedata\<title id>) in local\user\save-backups, named
/// "<title id> <date time>.zip"; the last 10 of each copy are kept. Zips named by the date alone are
/// from before the launcher knew two copies: they hold CUSA00004's saves.
public static class SaveBackups
{
    public const int Keep = 10;

    /// The save folders (one per save, such as "infamousssAuto0") of a copy.
    public static int Count(string titleId)
    {
        var dir = AppPaths.SavesDir(titleId);
        return Directory.Exists(dir) ? Directory.GetDirectories(dir).Length : 0;
    }

    public static bool HasSaves(string titleId)
    {
        var dir = AppPaths.SavesDir(titleId);
        return Directory.Exists(dir) && Directory.EnumerateFileSystemEntries(dir).Any();
    }

    /// The backups of a copy, newest first.
    public static IReadOnlyList<string> List(string titleId)
    {
        if (!Directory.Exists(AppPaths.BackupDir))
            return new List<string>();
        return Directory.GetFiles(AppPaths.BackupDir, "*.zip")
            .Select(Path.GetFileNameWithoutExtension)
            .OfType<string>()
            .Where(n => n.StartsWith(titleId + " ", StringComparison.Ordinal) ||
                        (titleId == AppPaths.DefaultTitleId && n.Length > 0 && char.IsDigit(n[0])))
            .OrderByDescending(When, StringComparer.Ordinal)
            .ToList();
    }

    static string When(string name) => name.Length > 0 && char.IsDigit(name[0]) ? name : name[(name.IndexOf(' ') + 1)..];

    /// Returns the backup's name, or null when there is nothing to back up yet. Throws IOException
    /// when the copy fails; then nothing of it is left.
    public static string? Create(string titleId)
    {
        if (!HasSaves(titleId))
            return null;
        Directory.CreateDirectory(AppPaths.BackupDir);
        foreach (var left in Directory.GetFiles(AppPaths.BackupDir, "*.zip.tmp"))
            File.Delete(left); // from a launcher closed in the middle of a copy
        var name = titleId + " " + DateTime.Now.ToString("yyyy-MM-dd HH.mm.ss");
        var zip = Path.Combine(AppPaths.BackupDir, name + ".zip");
        if (File.Exists(zip))
            return name;
        // Written under another name and renamed only when whole: a copy cut short (full disk, a
        // save file held open) is never counted as one of the backups kept, nor pushes a good one out.
        var temp = zip + ".tmp";
        try
        {
            ZipFile.CreateFromDirectory(AppPaths.SavesDir(titleId), temp);
            File.Move(temp, zip);
        }
        catch (Exception e)
        {
            File.Delete(temp);
            throw e as IOException ?? new IOException(e.Message, e);
        }
        foreach (var old in List(titleId).Skip(Keep))
            File.Delete(Path.Combine(AppPaths.BackupDir, old + ".zip"));
        return name;
    }

    /// Backs the current saves up first, then replaces them with the chosen backup.
    public static void Restore(string titleId, string name)
    {
        var zip = Path.Combine(AppPaths.BackupDir, name + ".zip");
        if (!File.Exists(zip))
            throw new FileNotFoundException("Backup not found", zip);
        Create(titleId);
        var saves = AppPaths.SavesDir(titleId);
        var staging = saves + ".restoring";
        if (Directory.Exists(staging))
            Directory.Delete(staging, true);
        ZipFile.ExtractToDirectory(zip, staging);
        if (Directory.Exists(saves))
            Directory.Delete(saves, true);
        Directory.Move(staging, saves);
    }

    /// Copies every save of one copy into another (EU <-> US: the same game, and an EU save loads on
    /// the US copy). The saves already there are backed up first; one with the same name as a copied
    /// save is replaced whole, the others stay. Returns how many saves were copied and the backup's name.
    public static (int Copied, string? Backup) CopyBetween(string fromTitleId, string toTitleId)
    {
        var from = AppPaths.SavesDir(fromTitleId);
        var saves = Directory.Exists(from) ? Directory.GetDirectories(from) : Array.Empty<string>();
        if (saves.Length == 0)
            return (0, null);
        var backup = Create(toTitleId);
        var to = AppPaths.SavesDir(toTitleId);
        // Each save is copied beside the saves folder first, so a failure never leaves half a save
        // where the game looks.
        var staging = to + ".copying";
        if (Directory.Exists(staging))
            Directory.Delete(staging, true);
        foreach (var save in saves)
            CopyFolder(save, Path.Combine(staging, Path.GetFileName(save)));
        Directory.CreateDirectory(to);
        foreach (var save in saves)
        {
            var target = Path.Combine(to, Path.GetFileName(save));
            if (Directory.Exists(target))
                Directory.Delete(target, true);
            Directory.Move(Path.Combine(staging, Path.GetFileName(save)), target);
        }
        Directory.Delete(staging, true);
        return (saves.Length, backup);
    }

    static void CopyFolder(string from, string to)
    {
        Directory.CreateDirectory(to);
        foreach (var file in Directory.GetFiles(from))
            File.Copy(file, Path.Combine(to, Path.GetFileName(file)));
        foreach (var dir in Directory.GetDirectories(from))
            CopyFolder(dir, Path.Combine(to, Path.GetFileName(dir)));
    }
}
