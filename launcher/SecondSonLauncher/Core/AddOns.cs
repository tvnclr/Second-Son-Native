using System.IO;
using System.Text;

namespace SecondSonLauncher.Core;

/// What a folder of add-on packages (DLC .pkg files) holds for a copy of the game.
public sealed record AddOnCount(int ForThisCopy, int ForOtherCopies);

/// The game's add-ons (DLC) come as PS4 packages. A package starts with "\x7FCNT" and holds its
/// content id at byte 0x40: 36 ASCII characters such as "UP9000-CUSA00223_00-UNLOCKCOLEJACKET", the
/// title id being characters 7 to 15. The game's own package and its update have the game's own
/// content id (param.sfo's CONTENT_ID) and are not add-ons. Only the folder itself is looked at, not
/// the folders inside it.
public static class AddOns
{
    const int ContentIdAt = 0x40;
    const int ContentIdLength = 36;

    public static AddOnCount Count(string folder, string titleId, string gameContentId)
    {
        int mine = 0, others = 0;
        IEnumerable<string> files;
        try
        {
            files = Directory.EnumerateFiles(folder, "*.pkg", SearchOption.TopDirectoryOnly).ToList();
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return new AddOnCount(0, 0);
        }
        foreach (var file in files)
        {
            var id = ContentId(file);
            if (id == null || id == gameContentId)
                continue;
            if (string.Equals(id.Substring(7, 9), titleId, StringComparison.Ordinal))
                mine++;
            else
                others++;
        }
        return new AddOnCount(mine, others);
    }

    /// The package's content id, or null when the file is not a PS4 package.
    static string? ContentId(string path)
    {
        try
        {
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            var head = new byte[ContentIdAt + ContentIdLength];
            if (fs.ReadAtLeast(head, head.Length, throwOnEndOfStream: false) != head.Length)
                return null;
            if (head[0] != 0x7F || head[1] != (byte)'C' || head[2] != (byte)'N' || head[3] != (byte)'T')
                return null;
            var id = Encoding.ASCII.GetString(head, ContentIdAt, ContentIdLength);
            return id[6] == '-' && id[16] == '_' ? id : null;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return null;
        }
    }
}
