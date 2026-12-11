using System;
using System.IO;

namespace BatonVR;

// Small append-only log: %LOCALAPPDATA%\BatonVR\ui.log. Used to find out why the
// window closed (crash, SteamVR stopped, tray Exit ...). Kept below ~1 MB.
internal static class UiLog
{
    static readonly object Gate = new();
    static readonly string Path = System.IO.Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "BatonVR", "ui.log");

    public static void Write(string line)
    {
        try
        {
            lock (Gate)
            {
                Directory.CreateDirectory(System.IO.Path.GetDirectoryName(Path)!);
                var info = new FileInfo(Path);
                if (info.Exists && info.Length > 1_000_000) File.Move(Path, Path + ".old", true);
                File.AppendAllText(Path, $"{DateTime.Now:yyyy-MM-dd HH:mm:ss.fff} {line}{Environment.NewLine}");
            }
        }
        catch { }
    }

    public static string Tail(int maxChars = 6000)
    {
        try
        {
            var text = File.ReadAllText(Path);
            return text.Length > maxChars ? text[^maxChars..] : text;
        }
        catch { return ""; }
    }
}
