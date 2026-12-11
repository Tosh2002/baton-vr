using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32;

namespace BatonVR;

// Thin wrapper around BatonVRInput.dll (Input/engine.cpp). The native engine owns
// the physical controller on its own thread; everything here is non-blocking.
internal static class InputEngine
{
    const string Dll = "BatonVRInput.dll";

    [StructLayout(LayoutKind.Sequential)]
    public struct Config
    {
        public int Integration;
        public uint NextButton;   // next-mode shortcut; 0 = off (B + D-pad left only)
        public int NextPress;
        public int LatchShoulders;
        public int SwapShoulders;
        public int Feedback;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct Status
    {
        public int State, Mode, Hide, Mapper, ShortcutsActive, Battery, Bluetooth, Type;
        public int HasCapture, DriverAlive, MayNeedRestart, MapperFlags, Gated, DeviceCount, Reserved0, Reserved1;
        public uint Buttons;
        public int LT, RT, LX, LY, RX, RY;
        public uint Sequence;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string Name;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string Container;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)] public string Message;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string Profile;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 160)] public string HideDetail;
        public uint BatteryPacked;   // bits 0-7 battery percent (0xFF unknown), bit 8 charging, bit 9 on a cable
        public uint Spare;
        public int BatteryPercent => (BatteryPacked & 0xFF) <= 100 ? (int)(BatteryPacked & 0xFF) : -1;
        public bool BatteryCharging => (BatteryPacked & 0x100) != 0;
    }

    // Values of Status fields (keep in sync with engine.cpp).
    public enum EngineState { Starting = 0, NoController = 1, WaitingMapper = 2, Active = 3, Disconnected = 4, Error = 5 }
    public enum HideState { Unknown = 0, Hidden = 1, NotInstalled = 2, Outdated = 3, Inactive = 4, Inverse = 5, Busy = 6, Failed = 7, NoController = 8 }
    public enum MapperState { NotRunning = 0, HandingOver = 1, Linked = 2, Unlinked = 3, Blocked = 4 }
    public enum Mode { VR = 0, Gamepad = 1, Desktop = 2 }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern int XkStart();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern void XkStop();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern void XkConfigure(ref Config config);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern int XkGetStatus(out Status status);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)] static extern int XkGetControllers(StringBuilder buffer, int capacity);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)] static extern void XkSelectController(string container);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)] static extern int XkGetLog(StringBuilder buffer, int capacity);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern void XkSetMode(int mode);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern void XkReconnectVirtual();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern void XkReopen();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern void XkRetryHiding();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] static extern void XkActivateHiding();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)] static extern int XkGetActiveDeviceIds(StringBuilder buffer, int capacity);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, CharSet = CharSet.Unicode)] static extern int XkRestartDevices(string ids, StringBuilder error, int capacity);

    public static bool Running { get; private set; }
    public static string? StartError { get; private set; }

    public static void Start()
    {
        if (Running) return;
        try
        {
            Running = XkStart() != 0;
            if (!Running) StartError = "The controller input engine could not start.";
        }
        catch (DllNotFoundException) { StartError = "BatonVRInput.dll or SDL2.dll is missing next to BatonVR.exe. Reinstall Baton VR."; }
        catch (EntryPointNotFoundException) { StartError = "BatonVRInput.dll is from a different version. Reinstall Baton VR."; }
        catch (BadImageFormatException) { StartError = "BatonVRInput.dll is not a 64-bit build."; }
    }

    public static void Stop()
    {
        if (!Running) return;
        try { XkStop(); } catch { }
        Running = false;
    }

    public static void Apply(InputSettings s)
    {
        if (!Running) return;
        var c = new Config
        {
            Integration = s.PcGames ? 1 : 0,
            NextButton = s.NextShortcut.Button,
            NextPress = (int)s.NextShortcut.Press,
            LatchShoulders = s.LatchShoulders ? 1 : 0,
            SwapShoulders = s.SwapShoulders ? 1 : 0,
            Feedback = s.ModeVibration ? 1 : 0,
        };
        XkConfigure(ref c);
    }

    public static Status? Read()
    {
        if (!Running) return null;
        return XkGetStatus(out var s) != 0 ? s : null;
    }

    public sealed record Controller(string Container, string Name, bool Bluetooth, bool Virtual)
    {
        public override string ToString() => Name + (Virtual ? "  ·  virtual (reWASD, DS4Windows…)" : Bluetooth ? "  ·  Bluetooth" : "  ·  USB");
    }

    public static List<Controller> Controllers()
    {
        var list = new List<Controller>();
        if (!Running) return list;
        var b = new StringBuilder(16384);
        if (XkGetControllers(b, b.Capacity) == 0) return list;
        foreach (var row in b.ToString().Split('\n', StringSplitOptions.RemoveEmptyEntries))
        {
            var f = row.Split('\t');
            if (f.Length >= 3) list.Add(new Controller(f[0], f[1], f[2] == "1", f.Length >= 4 && f[3] == "1"));
        }
        return list;
    }

    public static string Log()
    {
        if (!Running) return "";
        var b = new StringBuilder(65536);
        return XkGetLog(b, b.Capacity) != 0 ? b.ToString() : "";
    }

    public static void Select(string container) { if (Running) XkSelectController(container); }
    public static void SetMode(Mode m) { if (Running) XkSetMode((int)m); }
    public static void ReconnectVirtual() { if (Running) XkReconnectVirtual(); }
    public static void Reopen() { if (Running) XkReopen(); }
    public static void RetryHiding() { if (Running) XkRetryHiding(); }
    public static void ActivateHiding() { if (Running) XkActivateHiding(); }

    public static string? ActiveDeviceIds()
    {
        if (!Running) return null;
        var b = new StringBuilder(8192);
        return XkGetActiveDeviceIds(b, b.Capacity) != 0 ? b.ToString() : null;
    }

    // Called in the elevated "--restart-controller" process only.
    public static bool RestartDevices(string ids, out string error)
    {
        var b = new StringBuilder(512);
        bool ok = XkRestartDevices(ids, b, b.Capacity) != 0;
        error = b.ToString();
        return ok;
    }
}

// ── Saved settings for the controller and PC-game pages ───────────────────────
internal sealed class InputSettings : ICloneable
{
    public object Clone() => MemberwiseClone();

    const string Key = @"Software\BatonVR\Input";

    public bool PcGames;                 // "Use the controller for PC games while in VR"
    public bool LaunchMapper;            // "Open Baton Desktop with Baton VR"
    public bool CloseMapper;             // "Close Baton Desktop when Baton VR closes"
    // Next mode (VR -> PC gamepad -> keyboard & mouse -> VR). Holding B + D-pad left
    // together does the same on any controller and is not a setting.
    public Shortcut NextShortcut = new(ButtonBits.Capture, Press.Single);
    public bool LatchShoulders = true;
    public bool SwapShoulders = true;
    public bool ModeVibration = true;
    public bool CloseToTray = true;
    public bool StartInTray;             // "Start in the notification area when SteamVR runs"

    public static InputSettings Load()
    {
        var s = new InputSettings();
        try
        {
            using var k = Registry.CurrentUser.OpenSubKey(Key);
            if (k == null) return s;
            s.PcGames = Get(k, "PcGames", 0) == 1;
            s.LaunchMapper = Get(k, "LaunchMapper", 0) == 1;
            s.CloseMapper = Get(k, "CloseMapper", 0) == 1;
            s.LatchShoulders = Get(k, "LatchShoulders", 1) == 1;
            s.SwapShoulders = Get(k, "SwapShoulders", 1) == 1;
            s.ModeVibration = Get(k, "ModeVibration", 1) == 1;
            s.CloseToTray = Get(k, "CloseToTray", 1) == 1;
            s.StartInTray = Get(k, "StartInTray", 0) == 1;
            // NextButton/NextPress replace the old GameButton and MouseButton settings.
            var n = new Shortcut((uint)Get(k, "NextButton", (int)ButtonBits.Capture), (Press)Get(k, "NextPress", (int)Press.Single));
            if (n.Button == 0) s.NextShortcut = new Shortcut(0, Press.Single);   // switched off
            else if (n.Valid && n.Button != ButtonBits.Guide) s.NextShortcut = n;
        }
        catch { }
        return s;
    }

    public void Save()
    {
        try
        {
            using var k = Registry.CurrentUser.CreateSubKey(Key);
            k.SetValue("PcGames", PcGames ? 1 : 0, RegistryValueKind.DWord);
            k.SetValue("LaunchMapper", LaunchMapper ? 1 : 0, RegistryValueKind.DWord);
            k.SetValue("CloseMapper", CloseMapper ? 1 : 0, RegistryValueKind.DWord);
            k.SetValue("LatchShoulders", LatchShoulders ? 1 : 0, RegistryValueKind.DWord);
            k.SetValue("SwapShoulders", SwapShoulders ? 1 : 0, RegistryValueKind.DWord);
            k.SetValue("ModeVibration", ModeVibration ? 1 : 0, RegistryValueKind.DWord);
            k.SetValue("CloseToTray", CloseToTray ? 1 : 0, RegistryValueKind.DWord);
            k.SetValue("StartInTray", StartInTray ? 1 : 0, RegistryValueKind.DWord);
            k.SetValue("NextButton", unchecked((int)NextShortcut.Button), RegistryValueKind.DWord);
            k.SetValue("NextPress", (int)NextShortcut.Press, RegistryValueKind.DWord);
        }
        catch { }
    }

    static int Get(RegistryKey k, string name, int fallback) => k.GetValue(name) is int v ? v : fallback;
}

internal enum Press { Single = 1, Double = 2, Long = 3 }

internal readonly record struct Shortcut(uint Button, Press Press)
{
    public bool Valid => Button != 0 && (Button & (Button - 1)) == 0 && Array.IndexOf(ButtonBits.All, Button) >= 0 &&
                         Press is Press.Single or Press.Double or Press.Long;
}

// Positional buttons (Shared/pad_types.h). Names describe the Xbox position.
internal static class ButtonBits
{
    public const uint DpadUp = 1, DpadDown = 2, DpadLeft = 4, DpadRight = 8, Start = 16, Back = 32,
        LeftStick = 64, RightStick = 128, LeftShoulder = 256, RightShoulder = 512, Guide = 1024,
        South = 4096, East = 8192, West = 16384, North = 32768, Capture = 65536,
        Paddle1 = 1u << 17, Paddle2 = 1u << 18, Paddle3 = 1u << 19, Paddle4 = 1u << 20, Touchpad = 1u << 21;

    public static readonly uint[] All =
    {
        Guide, Capture, Back, Start, LeftStick, RightStick, LeftShoulder, RightShoulder,
        DpadUp, DpadDown, DpadLeft, DpadRight, South, East, West, North, Paddle1, Paddle2, Paddle3, Paddle4, Touchpad,
    };

    public static string Name(uint b) => b switch
    {
        Guide => "Home / Guide", Capture => "Capture / Share", Back => "View / Back / Minus",
        Start => "Menu / Start / Plus", LeftStick => "Left stick click", RightStick => "Right stick click",
        LeftShoulder => "Left bumper", RightShoulder => "Right bumper",
        DpadUp => "D-pad up", DpadDown => "D-pad down", DpadLeft => "D-pad left", DpadRight => "D-pad right",
        South => "Bottom face button", East => "Right face button", West => "Left face button", North => "Top face button",
        Paddle1 => "Back paddle 1", Paddle2 => "Back paddle 2", Paddle3 => "Back paddle 3", Paddle4 => "Back paddle 4",
        Touchpad => "Touchpad click", _ => "None",
    };

    public static string PressName(Press p) => p switch
    {
        Press.Single => "Single press", Press.Double => "Double press", Press.Long => "Long press", _ => "",
    };
}
