using System;
using System.Diagnostics;
using System.IO;
using Microsoft.Win32;

namespace BatonVR;

// Finds and starts the separately installed Baton Desktop. The mapper registers
// itself (HKCU\Software\BatonDesktop) every time it runs.
internal static class MapperApp
{
    const string Key = @"Software\BatonDesktop";
    const int LinkVersion = 6; // Shared/mapper_link.h

    public static string? InstalledPath
    {
        get
        {
            try
            {
                using var root = RegistryKey.OpenBaseKey(RegistryHive.CurrentUser, RegistryView.Registry64);
                using var k = root.OpenSubKey(Key);
                if (k?.GetValue("LinkVersion") is not int v || v != LinkVersion) return null;
                return k.GetValue("ExecutablePath") is string p && Path.IsPathFullyQualified(p) && File.Exists(p) ? p : null;
            }
            catch { return null; }
        }
    }

    // Installed, but registered for a different link version (needs updating).
    public static bool OutdatedInstall
    {
        get
        {
            try
            {
                using var root = RegistryKey.OpenBaseKey(RegistryHive.CurrentUser, RegistryView.Registry64);
                using var k = root.OpenSubKey(Key);
                return k != null && (k.GetValue("LinkVersion") is not int v || v != LinkVersion) &&
                       k.GetValue("ExecutablePath") is string p && File.Exists(p);
            }
            catch { return false; }
        }
    }

    public static bool IsRunning()
    {
        var path = InstalledPath;
        if (path == null) return false;
        try { return Process.GetProcessesByName(Path.GetFileNameWithoutExtension(path)).Length > 0; }
        catch { return false; }
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true, CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
    static extern IntPtr OpenEventW(uint access, bool inherit, string name);
    [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetEvent(IntPtr h);
    [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
    static extern bool CloseHandle(IntPtr h);

    // Asks the running Baton Desktop to exit cleanly (it un-hides its controllers and
    // unplugs its virtual controllers). Same signal its installer uses ("--exit"); the
    // event is made so a normal program can signal a copy running as administrator.
    public static void RequestExit()
    {
        const uint EVENT_MODIFY_STATE = 0x0002;
        IntPtr h = OpenEventW(EVENT_MODIFY_STATE, false, "BatonDesktop.Exit");
        if (h != IntPtr.Zero) { SetEvent(h); CloseHandle(h); return; }
        var path = InstalledPath;
        if (path == null) return;
        try { Process.Start(new ProcessStartInfo(path, "--exit") { UseShellExecute = false, WorkingDirectory = Path.GetDirectoryName(path) })?.Dispose(); }
        catch { }
    }

    // background: start minimized to the tray.
    public static bool Launch(bool background, out string? error)
    {
        error = null;
        var path = InstalledPath;
        if (path == null) { error = "Baton Desktop is not installed."; return false; }
        try
        {
            Process.Start(new ProcessStartInfo(path)
            {
                UseShellExecute = true,
                WorkingDirectory = Path.GetDirectoryName(path),
                Arguments = background ? "--background" : "--show",
            });
            return true;
        }
        catch (Exception ex) { error = "Could not start Baton Desktop: " + ex.Message; return false; }
    }
}
