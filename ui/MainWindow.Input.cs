using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Threading;

namespace BatonVR;

// Controller page, PC-games page, dashboard controller card and the tray icon.
public partial class MainWindow
{
    const string HidHideUrl = "https://github.com/nefarius/HidHide/releases/latest";

    private InputSettings _input = new();
    private readonly DispatcherTimer _inputTimer = new() { Interval = TimeSpan.FromMilliseconds(50) };
    private bool _inputLoading = true;
    private InputEngine.Status? _lastStatus;
    private int _lastDeviceCount = -1;
    private DateTime _nextPickerRefresh = DateTime.MinValue, _nextMapperCheck = DateTime.MinValue;
    private bool _mapperInstalled, _mapperOutdated, _mapperLaunchTried, _lastMapperInstalled;

    // What the engine gets: PC games stays off unless a compatible mapper is installed.
    private InputSettings EffectiveSettings()
    {
        if (_mapperInstalled || !_input.PcGames) return _input;
        var copy = (InputSettings)_input.Clone();
        copy.PcGames = false;
        return copy;
    }
    private readonly Dictionary<uint, Border> _keys = new();
    private Border? _ltKey, _rtKey;
    private System.Windows.Forms.NotifyIcon? _tray;
    private bool _trayHintShown;

    // ── Start / stop ──────────────────────────────────────────────────────────
    private void InitializeInput()
    {
        _input = InputSettings.Load();
        LatchShouldersCheck.IsChecked = _input.LatchShoulders;
        SwapShouldersCheck.IsChecked = _input.SwapShoulders;
        ModeVibrationCheck.IsChecked = _input.ModeVibration;
        CloseToTrayCheck.IsChecked = _input.CloseToTray;
        StartInTrayCheck.IsChecked = _input.StartInTray;
        PcGamesCheck.IsChecked = _input.PcGames;
        LaunchMapperCheck.IsChecked = _input.LaunchMapper;
        CloseMapperCheck.IsChecked = _input.CloseMapper;

        var buttons = ButtonBits.All.Select(b => new ComboItem(ButtonBits.Name(b), b)).ToList();
        var presses = new[] { Press.Single, Press.Double, Press.Long }.Select(p => new ComboItem(ButtonBits.PressName(p), (uint)p)).ToList();
        // Guide stays headpat. The shortcut can be switched off: B + D-pad left still works.
        NextButtonCombo.ItemsSource = new[] { new ComboItem("Off (B + D-pad ← only)", 0) }
            .Concat(buttons.Where(b => b.Value != ButtonBits.Guide)).ToList();
        NextPressCombo.ItemsSource = presses;
        ShowShortcuts();
        BuildLiveKeys();
        _inputLoading = false;

        InputEngine.Start();
        InputEngine.Apply(EffectiveSettings());
        CheckMapperInstall(force: true);

        CreateTray();
        _inputTimer.Tick += (_, _) => UpdateInput();
        _inputTimer.Start();
        UpdateInput();
    }

    private void ShutdownInput()
    {
        _inputTimer.Stop();
        InputEngine.Stop();   // gives the controller back to Baton Desktop first
        if (_input.CloseMapper && MapperApp.IsRunning())
        {
            UiLog.Write("Closing Baton Desktop with Baton VR");
            MapperApp.RequestExit();
        }
        if (_tray != null) { _tray.Visible = false; _tray.Dispose(); _tray = null; }
    }

    private void CheckMapperInstall(bool force = false)
    {
        if (!force && DateTime.Now < _nextMapperCheck) return;
        _nextMapperCheck = DateTime.Now.AddSeconds(5);
        _mapperInstalled = MapperApp.InstalledPath != null;
        _mapperOutdated = !_mapperInstalled && MapperApp.OutdatedInstall;
        NavPcGames.Visibility = _mapperInstalled || _mapperOutdated ? Visibility.Visible : Visibility.Collapsed;
        MapperUpdateBanner.Visibility = _mapperOutdated ? Visibility.Visible : Visibility.Collapsed;
        // The PC-games options only make sense with a Baton Desktop that can link.
        PcGamesCheck.IsEnabled = _mapperInstalled;
        LaunchMapperCheck.IsEnabled = _mapperInstalled;
        CloseMapperCheck.IsEnabled = _mapperInstalled;
        MapperMissingText.Visibility = _mapperInstalled ? Visibility.Collapsed : Visibility.Visible;
        if (_mapperInstalled != _lastMapperInstalled) { _lastMapperInstalled = _mapperInstalled; InputEngine.Apply(EffectiveSettings()); }
        if (NavPcGames.Visibility != Visibility.Visible && NavPcGames.IsChecked == true) NavDashboard.IsChecked = true;
        // "Open Baton Desktop with Baton VR": once per session, as soon as it is installed.
        if (!_mapperLaunchTried && _mapperInstalled)
        {
            _mapperLaunchTried = true;
            if (_input.LaunchMapper && !MapperApp.IsRunning()) MapperApp.Launch(true, out _);
        }
    }

    // ── Periodic refresh ──────────────────────────────────────────────────────
    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern uint GetGuiResources(IntPtr process, uint flags);
    private DateTime _nextHealthLog = DateTime.Now.AddMinutes(1);

    private void UpdateInput()
    {
        if (DateTime.Now >= _nextHealthLog)
        {
            _nextHealthLog = DateTime.Now.AddMinutes(1);
            var me = Process.GetCurrentProcess().Handle;
            UiLog.Write($"health: USER handles {GetGuiResources(me, 1)}, GDI {GetGuiResources(me, 0)}");
        }
        CheckMapperInstall();
        var st = InputEngine.Read();
        _lastStatus = st;
        UpdateDashboardCard(st);
        UpdateControllerPage(st);
        UpdatePcGamesPage(st);
        UpdateTrayText(st);
    }

    private static string ModeName(int mode) => mode switch { 1 => "PC gamepad", 2 => "Keyboard & mouse", _ => "VR" };

    private DateTime _nextHelperCheck = DateTime.MinValue;
    private bool _oldHelper;

    // v13 ran a separate, elevated XboxKnucklesInput.exe that read the controller and had
    // its own keyboard & mouse layer. If it is still running, both apps read the pad.
    private bool OldHelperRunning()
    {
        if (DateTime.Now < _nextHelperCheck) return _oldHelper;
        _nextHelperCheck = DateTime.Now.AddSeconds(3);
        try { _oldHelper = Process.GetProcessesByName("XboxKnucklesInput").Length > 0 || Process.GetProcessesByName("XboxKnucklesRecovery").Length > 0; }
        catch { _oldHelper = false; }
        return _oldHelper;
    }

    private void CloseOldHelper()
    {
        bool denied = false;
        foreach (var name in new[] { "XboxKnucklesInput", "XboxKnucklesRecovery" })
            foreach (var p in Process.GetProcessesByName(name))
                try { p.Kill(); } catch { denied = true; }
        if (denied)
        {
            // It ran elevated: ask once for permission to end it.
            try
            {
                Process.Start(new ProcessStartInfo("taskkill.exe", "/F /IM XboxKnucklesInput.exe /IM XboxKnucklesRecovery.exe")
                { UseShellExecute = true, Verb = "runas", WindowStyle = ProcessWindowStyle.Hidden })?.WaitForExit(5000);
            }
            catch (Win32Exception) { return; }
        }
        _nextHelperCheck = DateTime.MinValue;
        // Its recovery un-hides the controller; take it again cleanly.
        Task.Delay(3000).ContinueWith(_ => Dispatcher.BeginInvoke(new Action(() => { InputEngine.RetryHiding(); InputEngine.Reopen(); })));
    }

    private (string Text, string Button, Action? Act)? Problem(InputEngine.Status? st)
    {
        if (OldHelperRunning())
            return ("The old v13 input helper (XboxKnucklesInput.exe) is still running. It reads the controller too, which causes double input and its own keyboard & mouse mode.",
                    "Close it", (Action)CloseOldHelper);
        if (st == null)
            return (InputEngine.StartError ?? "Controller input is not running.", "Retry", () => { InputEngine.Start(); InputEngine.Apply(EffectiveSettings()); });
        var s = st.Value;
        if (s.State == (int)InputEngine.EngineState.Error) return (s.Message, "", null);
        return (InputEngine.HideState)s.Hide switch
        {
            InputEngine.HideState.NotInstalled => ("HidHide is not installed, so games and Steam also see this controller and may react twice.", "Get HidHide", (Action)OpenHidHide),
            InputEngine.HideState.Outdated => ("Your HidHide is too old to hide the controller automatically. Install the latest HidHide.", "Get HidHide", (Action)OpenHidHide),
            InputEngine.HideState.Inactive => ("Device hiding is switched off in HidHide.", "Turn on hiding", (Action)InputEngine.ActivateHiding),
            InputEngine.HideState.Inverse => ("HidHide is in inverse mode. Turn it off in HidHide Configuration Client, then retry.", "Retry", (Action)InputEngine.RetryHiding),
            InputEngine.HideState.Busy => ("HidHide settings are open in another program. Close HidHide Configuration Client.", "Retry", (Action)InputEngine.RetryHiding),
            InputEngine.HideState.Failed => ("The controller could not be hidden. " + s.HideDetail, "Retry", (Action)InputEngine.RetryHiding),
            _ => s.MayNeedRestart != 0 && !_restartHintDismissed
                ? ("Steam was already running when the controller was hidden, so Steam can still see it. Restart the controller once (or switch it off and on).", "Restart controller…", (Action)RestartController)
                : null,
        };
    }

    private static void OpenHidHide()
    {
        try { Process.Start(new ProcessStartInfo(HidHideUrl) { UseShellExecute = true }); } catch { }
    }

    private void UpdateDashboardCard(InputEngine.Status? st)
    {
        var s = st ?? default;
        bool active = st != null && s.State == (int)InputEngine.EngineState.Active;
        DashPadDot.Fill = active ? Green : st != null && s.State == (int)InputEngine.EngineState.Disconnected ? Orange : Gray;
        DashPadName.Text = st == null ? "Controller input stopped" : string.IsNullOrEmpty(s.Name) ? "Looking for a controller…" : s.Name;
        DashPadState.Text = st == null ? "" : s.Message;
        bool linked = st != null && s.ShortcutsActive != 0;
        DashModePill.Visibility = active && linked ? Visibility.Visible : Visibility.Collapsed;
        DashModeText.Text = ModeName(s.Mode);
        var p = Problem(st);
        DashBanner.Visibility = p != null ? Visibility.Visible : Visibility.Collapsed;
        if (p != null) { DashBannerText.Text = p.Value.Text; DashBannerBtn.Content = p.Value.Act != null ? p.Value.Button : "Controller settings"; }
    }

    private void UpdateControllerPage(InputEngine.Status? st)
    {
        var s = st ?? default;
        bool active = st != null && s.State == (int)InputEngine.EngineState.Active;
        PadDot.Fill = active ? Green : st != null && s.State == (int)InputEngine.EngineState.Disconnected ? Orange : Gray;
        PadName.Text = st == null ? "Controller input stopped" : string.IsNullOrEmpty(s.Name) ? "No controller yet" : s.Name;
        if (DateTime.Now >= _noteUntil) PadState.Text = st == null ? (InputEngine.StartError ?? "") : s.Message;

        PadConnPill.Visibility = active ? Visibility.Visible : Visibility.Collapsed;
        PadConnText.Text = s.Bluetooth != 0 ? "Bluetooth" : "USB";
        // Battery: the percentage when the controller reports one, else the coarse level.
        bool hasPercent = s.BatteryPercent is >= 0 and <= 100;
        PadBatteryPill.Visibility = active && (hasPercent || s.Battery >= 0) ? Visibility.Visible : Visibility.Collapsed;
        PadBatteryText.Text = hasPercent
            ? $"Battery {s.BatteryPercent} %" + (s.BatteryCharging ? " (charging)" : "")
            : s.Battery switch { 0 => "Battery empty", 1 => "Battery low", 2 => "Battery medium", 3 => "Battery full", 4 => "Charging / wired", _ => "" };
        PadBatteryText.Foreground = (hasPercent ? s.BatteryPercent <= 20 && !s.BatteryCharging : s.Battery <= 1) ? Orange : White;
        bool hidden = st != null && s.Hide == (int)InputEngine.HideState.Hidden && !string.IsNullOrEmpty(s.Container);
        PadHiddenPill.Visibility = active ? Visibility.Visible : Visibility.Collapsed;
        PadHiddenText.Text = hidden ? "Hidden from other apps" : "Visible to other apps";
        PadHiddenText.Foreground = hidden ? Green : Orange;
        PadRestartBtn.IsEnabled = active && hidden;

        // Hiding card
        var hide = st == null ? InputEngine.HideState.Unknown : (InputEngine.HideState)s.Hide;
        (string text, Brush color) = hide switch
        {
            InputEngine.HideState.Hidden => ("Hidden", Green),
            InputEngine.HideState.NoController => ("Ready", Green),
            InputEngine.HideState.NotInstalled => ("HidHide missing", Orange),
            InputEngine.HideState.Outdated => ("Update HidHide", Orange),
            InputEngine.HideState.Inactive => ("Hiding off", Orange),
            InputEngine.HideState.Busy => ("HidHide busy", Orange),
            InputEngine.HideState.Unknown => ("Checking…", Gray),
            _ => ("Not hidden", Red),
        };
        HideStateText.Text = text;
        HideStateText.Foreground = color;
        var p = Problem(st);
        HideDetailText.Visibility = p != null ? Visibility.Visible : Visibility.Collapsed;
        HideActions.Visibility = p != null && p.Value.Act != null ? Visibility.Visible : Visibility.Collapsed;
        if (p != null) { HideDetailText.Text = p.Value.Text; HideActionBtn.Content = p.Value.Button; }

        PadBanner.Visibility = Visibility.Collapsed;

        RefreshPicker(st);
        UpdateLiveKeys(st);
    }

    private bool _restartHintDismissed;

    private void RefreshPicker(InputEngine.Status? st)
    {
        // Linked with Baton Desktop (1) or following it (2): Baton Desktop's
        // player 1 decides which controller is used.
        int chooser = st?.Reserved1 ?? 0;
        PadPicker.IsEnabled = chooser == 0;
        PickerNote.Visibility = chooser != 0 ? Visibility.Visible : Visibility.Collapsed;
        PickerNote.Text = chooser == 1 ? "Linked with Baton Desktop: Baton VR uses its player 1 controller. Change it there (Make player 1)."
                        : chooser == 2 ? "Link is off: the input is Baton Desktop's player 1 (its gamepad layer)." : "";
        if (PadPicker.IsDropDownOpen) return;
        int count = st?.DeviceCount ?? 0;
        if (count == _lastDeviceCount && DateTime.Now < _nextPickerRefresh) { SelectPickerItem(st); return; }
        _lastDeviceCount = count;
        _nextPickerRefresh = DateTime.Now.AddSeconds(2);
        _inputLoading = true;
        try
        {
            PadPicker.ItemsSource = InputEngine.Controllers();
            SelectPickerItem(st);
        }
        finally { _inputLoading = false; }
    }

    private DateTime _pickerHoldUntil = DateTime.MinValue;

    private void SelectPickerItem(InputEngine.Status? st)
    {
        if (DateTime.Now < _pickerHoldUntil) return; // the engine is still switching to the user's choice
        if (PadPicker.ItemsSource is not List<InputEngine.Controller> list) return;
        string container = st?.Container ?? "";
        var item = list.FirstOrDefault(c => string.Equals(c.Container, container, StringComparison.OrdinalIgnoreCase));
        if (!ReferenceEquals(PadPicker.SelectedItem, item))
        {
            _inputLoading = true;
            try { PadPicker.SelectedItem = item; } finally { _inputLoading = false; }
        }
    }

    private void UpdatePcGamesPage(InputEngine.Status? st)
    {
        if (NavPcGames.Visibility != Visibility.Visible) return;
        var s = st ?? default;
        bool linked = st != null && s.ShortcutsActive != 0;
        var mapper = st == null ? InputEngine.MapperState.NotRunning : (InputEngine.MapperState)s.Mapper;
        string state;
        if (_mapperOutdated) state = "Baton Desktop needs an update before it can link.";
        else if (!_mapperInstalled) state = "Baton Desktop is not installed.";
        else if (mapper == InputEngine.MapperState.Unlinked || (!_input.PcGames && mapper != InputEngine.MapperState.NotRunning))
            state = "Link is off: Baton Desktop keeps the controller and its own Capture shortcut. VR uses its gamepad layer.";
        else if (!_input.PcGames) state = "Link is off. Turn it on above to switch between VR, PC gamepad and keyboard & mouse from here.";
        else if (mapper == InputEngine.MapperState.NotRunning) state = "Baton Desktop is not running. Open it to play PC games.";
        else if (mapper == InputEngine.MapperState.HandingOver) state = "Connecting to Baton Desktop…";
        else if (mapper == InputEngine.MapperState.Blocked) state = "Another copy of Baton VR is linked with Baton Desktop. Close the other copy (check the notification area).";
        else if ((s.MapperFlags & 2) != 0) state = "Baton Desktop cannot create its virtual Xbox controller. Check ViGEmBus in Baton Desktop.";
        else state = s.Mode switch
        {
            1 => "PC gamepad: games see a virtual Xbox controller. Your VR hands are paused.",
            2 => "Keyboard & mouse: the controller types and moves the pointer. Your VR hands are paused.",
            _ => "VR: the controller drives your VR hands. Use the shortcut to play PC games.",
        };
        MapperStateText.Text = state;
        ModeSwitch.IsEnabled = linked;
        bool mapperRunning = mapper != InputEngine.MapperState.NotRunning;
        bool padPlugged = (s.MapperFlags & 1) != 0;
        VirtualPadCard.Visibility = mapperRunning ? Visibility.Visible : Visibility.Collapsed;
        bool followed = (s.MapperFlags & 8) != 0;
        VirtualPadText.Text = DateTime.Now < _replugUntil ? "Reconnecting…"
            : followed ? "Unplugged while Baton VR uses Baton Desktop's gamepad layer for VR (link off)."
            : !padPlugged ? ((s.MapperFlags & 2) != 0 ? "Not available: ViGEmBus is missing or failed. Check it in Baton Desktop." : "Not plugged in.")
            : "Plugged in. Games see it as an Xbox controller" + (s.Mode == 1 && linked ? " (in use now)." : ".");
        MapperReconnectBtn.IsEnabled = mapperRunning && !followed && DateTime.Now >= _replugUntil;
        MapperProfileText.Text = mapperRunning && !string.IsNullOrEmpty(s.Profile) ? s.Profile : "—";
        var want = s.Mode switch { 1 => ModeGamepad, 2 => ModeDesktop, _ => ModeVr };
        if (want.IsChecked != true) want.IsChecked = true;
        ShortcutCard.IsEnabled = _input.PcGames && _mapperInstalled;
        UpdateShortcutHint(st);
    }

    private void UpdateTrayText(InputEngine.Status? st)
    {
        if (_tray == null) return;
        var s = st ?? default;
        string text = st == null ? "Baton VR" :
            $"Baton VR · {(string.IsNullOrEmpty(s.Name) ? "no controller" : s.Name)}" +
            (s.ShortcutsActive != 0 ? $" · {ModeName(s.Mode)}" : "");
        _tray.Text = text.Length > 63 ? text[..63] : text;
    }

    // ── Live input view ─────────────────────────────────────────────────────────
    private void BuildLiveKeys()
    {
        LiveKeys.Children.Clear();
        _keys.Clear();
        void Add(string label, uint bit)
        {
            var b = MakeKey(label);
            if (bit != 0) _keys[bit] = b;
            LiveKeys.Children.Add(b);
        }
        Add("A", ButtonBits.South); Add("B", ButtonBits.East); Add("X", ButtonBits.West); Add("Y", ButtonBits.North);
        Add("LB", ButtonBits.LeftShoulder); Add("RB", ButtonBits.RightShoulder);
        _ltKey = MakeKey("LT"); LiveKeys.Children.Add(_ltKey);
        _rtKey = MakeKey("RT"); LiveKeys.Children.Add(_rtKey);
        Add("View", ButtonBits.Back); Add("Menu", ButtonBits.Start); Add("Home", ButtonBits.Guide); Add("Capture", ButtonBits.Capture);
        Add("L3", ButtonBits.LeftStick); Add("R3", ButtonBits.RightStick);
        Add("↑", ButtonBits.DpadUp); Add("↓", ButtonBits.DpadDown); Add("←", ButtonBits.DpadLeft); Add("→", ButtonBits.DpadRight);
        Add("P1", ButtonBits.Paddle1); Add("P2", ButtonBits.Paddle2); Add("P3", ButtonBits.Paddle3); Add("P4", ButtonBits.Paddle4);
    }

    private Border MakeKey(string label)
    {
        var t = new TextBlock { Text = label, FontSize = 12, FontWeight = FontWeights.SemiBold, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        t.SetResourceReference(TextBlock.ForegroundProperty, "MutedBrush");
        var b = new Border { Child = t };
        b.SetResourceReference(StyleProperty, "Key");
        return b;
    }

    private static void Light(Border? key, bool on)
    {
        if (key == null) return;
        key.SetResourceReference(Border.BackgroundProperty, on ? "AccentSoftBrush" : "Surface2Brush");
        key.SetResourceReference(Border.BorderBrushProperty, on ? "AccentBrush" : "LineBrush");
        if (key.Child is TextBlock t) t.SetResourceReference(TextBlock.ForegroundProperty, on ? "TextBrush" : "MutedBrush");
    }

    private uint _shownButtons = uint.MaxValue;
    private int _shownLt = -1, _shownRt = -1;

    private int _shownExtras = -1;

    private void UpdateLiveKeys(InputEngine.Status? st)
    {
        var s = st ?? default;
        bool live = st != null && s.State == (int)InputEngine.EngineState.Active;
        uint buttons = live ? s.Buttons : 0;
        // Only the buttons this controller has: Capture (1), paddles (2), touchpad (4).
        if (live && s.HasCapture != _shownExtras)
        {
            _shownExtras = s.HasCapture;
            void Show(uint bit, bool on) { if (_keys.TryGetValue(bit, out var k)) k.Visibility = on ? Visibility.Visible : Visibility.Collapsed; }
            Show(ButtonBits.Capture, (s.HasCapture & 1) != 0);
            foreach (var p in new[] { ButtonBits.Paddle1, ButtonBits.Paddle2, ButtonBits.Paddle3, ButtonBits.Paddle4 }) Show(p, (s.HasCapture & 2) != 0);
        }
        if (buttons != _shownButtons)
        {
            foreach (var kv in _keys) Light(kv.Value, (buttons & kv.Key) != 0);
            _shownButtons = buttons;
        }
        int lt = live && s.LT > 40 ? 1 : 0, rt = live && s.RT > 40 ? 1 : 0;
        if (lt != _shownLt) { Light(_ltKey, lt == 1); _shownLt = lt; }
        if (rt != _shownRt) { Light(_rtKey, rt == 1); _shownRt = rt; }
        Canvas.SetLeft(LeftStickDot, 26 + (live ? s.LX : 0) / 32768.0 * 24);
        Canvas.SetTop(LeftStickDot, 26 - (live ? s.LY : 0) / 32768.0 * 24);
        Canvas.SetLeft(RightStickDot, 26 + (live ? s.RX : 0) / 32768.0 * 24);
        Canvas.SetTop(RightStickDot, 26 - (live ? s.RY : 0) / 32768.0 * 24);
    }

    // ── Shortcuts ─────────────────────────────────────────────────────────────
    private sealed record ComboItem(string Name, uint Value) { public override string ToString() => Name; }

    private void ShowShortcuts()
    {
        static void Pick(ComboBox c, uint v) => c.SelectedItem = (c.ItemsSource as IEnumerable<ComboItem>)?.FirstOrDefault(i => i.Value == v);
        Pick(NextButtonCombo, _input.NextShortcut.Button);
        Pick(NextPressCombo, (uint)_input.NextShortcut.Press);
        NextPressCombo.IsEnabled = _input.NextShortcut.Button != 0;
    }

    private void Shortcut_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (_inputLoading) return;
        if (NextButtonCombo.SelectedItem is not ComboItem nb || NextPressCombo.SelectedItem is not ComboItem np) return;
        NextPressCombo.IsEnabled = nb.Value != 0;
        _input.NextShortcut = new Shortcut(nb.Value, (Press)np.Value);
        _input.Save();
        InputEngine.Apply(EffectiveSettings());
        UpdateShortcutHint(_lastStatus);
    }

    private void UpdateShortcutHint(InputEngine.Status? st)
    {
        var notes = new List<string>();
        var n = _input.NextShortcut;
        var s = st ?? default;
        bool active = st != null && s.State == (int)InputEngine.EngineState.Active;
        if (active && (s.HasCapture & 1) == 0 && n.Button == ButtonBits.Capture)
            notes.Add("This controller has no Capture, Share or Mic button: hold B + D-pad ← together to change mode.");
        if (n.Button != 0 && n.Press != Press.Single)
            notes.Add("Short presses of the shortcut button still work as a normal button.");
        ShortcutHint.Text = string.Join("  ", notes);
    }

    // ── Event handlers ────────────────────────────────────────────────────────
    private void GoController_Click(object sender, RoutedEventArgs e) => NavController.IsChecked = true;

    private void DashBanner_Click(object sender, RoutedEventArgs e)
    {
        var act = Problem(_lastStatus)?.Act;
        if (act != null) act(); else NavController.IsChecked = true;
    }

    private void PadPicker_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_inputLoading || PadPicker.SelectedItem is not InputEngine.Controller c) return;
        _pickerHoldUntil = DateTime.Now.AddSeconds(3);
        InputEngine.Select(c.Container);
        _restartHintDismissed = false;
    }

    private void PadBannerBtn_Click(object sender, RoutedEventArgs e) => _restartHintDismissed = true;

    private void PadRestart_Click(object sender, RoutedEventArgs e) => RestartController();

    private void RestartController()
    {
        var ids = InputEngine.ActiveDeviceIds();
        if (string.IsNullOrEmpty(ids)) { ShowNote("No controller is open, so there is nothing to restart."); return; }
        try
        {
            var exe = Environment.ProcessPath ?? Process.GetCurrentProcess().MainModule!.FileName;
            var arg = string.Join("|", ids.Split('\n', StringSplitOptions.RemoveEmptyEntries));
            UiLog.Write("Restart controller: " + arg);
            ShowNote("Restarting the controller…");
            var p = Process.Start(new ProcessStartInfo(exe, $"--restart-controller \"{arg}\"") { UseShellExecute = true, Verb = "runas" });
            _restartHintDismissed = true;
            p?.WaitForExitAsync().ContinueWith(_ => Dispatcher.BeginInvoke(new Action(() =>
            {
                int code = -1;
                try { code = p.ExitCode; } catch { }
                UiLog.Write("Restart controller finished, exit code " + code);
                ShowNote(code == 0 ? "Controller restarted. Steam and games no longer see it." : "The controller could not be restarted. Switch it off and on instead.");
                InputEngine.Reopen();
            })));
        }
        catch (Win32Exception) { ShowNote("Restart cancelled (permission was not given)."); }
    }

    // A short note under the controller name; replaced by the live status after 8 s.
    private DateTime _noteUntil = DateTime.MinValue;
    private void ShowNote(string text) { PadState.Text = text; _noteUntil = DateTime.Now.AddSeconds(8); }

    private void CopyDiagnostics_Click(object sender, RoutedEventArgs e)
    {
        var s = _lastStatus ?? default;
        var text = $"Baton VR {typeof(MainWindow).Assembly.GetName().Version}\r\n" +
                   $"state={s.State} mode={s.Mode} hide={s.Hide} hideMethod={s.Reserved0} mapper={s.Mapper} shortcuts={s.ShortcutsActive} " +
                   $"controller=\"{s.Name}\" {s.Container} oldHelper={OldHelperRunning()} engineError={InputEngine.StartError}\r\n" +
                   $"message: {s.Message}\r\nhide detail: {s.HideDetail}\r\n\r\n" + InputEngine.Log() +
                   "\r\n--- ui.log (latest) ---\r\n" + UiLog.Tail();
        try { Clipboard.SetText(text); ShowNote("Diagnostics copied. Paste them into your message."); } catch { }
    }

    private void HideAction_Click(object sender, RoutedEventArgs e) => Problem(_lastStatus)?.Act?.Invoke();

    private void InputOption_Changed(object sender, RoutedEventArgs e)
    {
        if (_inputLoading) return;
        _input.LatchShoulders = LatchShouldersCheck.IsChecked == true;
        _input.SwapShoulders = SwapShouldersCheck.IsChecked == true;
        _input.ModeVibration = ModeVibrationCheck.IsChecked == true;
        _input.CloseToTray = CloseToTrayCheck.IsChecked == true;
        _input.StartInTray = StartInTrayCheck.IsChecked == true;
        _input.Save();
        InputEngine.Apply(EffectiveSettings());
    }

    private void PcGames_Changed(object sender, RoutedEventArgs e)
    {
        if (_inputLoading) return;
        bool launchNow = LaunchMapperCheck.IsChecked == true && !_input.LaunchMapper;
        _input.PcGames = PcGamesCheck.IsChecked == true;
        _input.LaunchMapper = LaunchMapperCheck.IsChecked == true;
        _input.CloseMapper = CloseMapperCheck.IsChecked == true;
        _input.Save();
        InputEngine.Apply(EffectiveSettings());
        if ((launchNow || (_input.PcGames && sender == PcGamesCheck)) && _mapperInstalled && !MapperApp.IsRunning())
            MapperApp.Launch(true, out _);
        UpdateInput();
    }

    private void Mode_Click(object sender, RoutedEventArgs e)
    {
        var mode = sender == ModeGamepad ? InputEngine.Mode.Gamepad : sender == ModeDesktop ? InputEngine.Mode.Desktop : InputEngine.Mode.VR;
        InputEngine.SetMode(mode);
    }

    private void MapperOpen_Click(object sender, RoutedEventArgs e)
    {
        if (!MapperApp.Launch(false, out var error)) MapperStateText.Text = error;
    }

    private DateTime _replugUntil = DateTime.MinValue;

    private void MapperReconnect_Click(object sender, RoutedEventArgs e)
    {
        _replugUntil = DateTime.Now.AddSeconds(2.5);
        InputEngine.ReconnectVirtual();
        UpdateInput();
    }

    // ── Tray ─────────────────────────────────────────────────────────────────
    // The tray icon, from the icon embedded in the app at the tray's own size. Reading it
    // from the .exe goes through Windows' icon cache, which can keep showing an older icon.
    private static System.Drawing.Icon TrayIcon(string? exe)
    {
        try
        {
            using var s = typeof(MainWindow).Assembly.GetManifestResourceStream("AppIcon.ico");
            if (s != null) return new System.Drawing.Icon(s, System.Windows.Forms.SystemInformation.SmallIconSize);
        }
        catch { }
        return exe != null ? System.Drawing.Icon.ExtractAssociatedIcon(exe) ?? System.Drawing.SystemIcons.Application
                           : System.Drawing.SystemIcons.Application;
    }

    private void CreateTray()
    {
        try
        {
            var exe = Environment.ProcessPath;
            _tray = new System.Windows.Forms.NotifyIcon
            {
                Icon = TrayIcon(exe),
                Text = "Baton VR",
                Visible = true,
            };
            var menu = new System.Windows.Forms.ContextMenuStrip();
            menu.Items.Add("Open Baton VR", null, (_, _) => Dispatcher.Invoke(ShowFromTray));
            menu.Items.Add(new System.Windows.Forms.ToolStripSeparator());
            menu.Items.Add("Exit (stops VR controllers)", null, (_, _) => Dispatcher.Invoke(() => { App.Exiting = true; App.ExitReason = "Exit from the tray menu"; Close(); }));
            _tray.ContextMenuStrip = menu;
            _tray.DoubleClick += (_, _) => Dispatcher.Invoke(ShowFromTray);
        }
        catch { _tray = null; }
    }

    private void ShowFromTray()
    {
        Show();
        if (WindowState == WindowState.Minimized) WindowState = WindowState.Normal;
        Activate();
    }

    protected override void OnClosing(CancelEventArgs e)
    {
        bool keepRunning = !App.Exiting && _input.CloseToTray && _tray != null && MainContent.Visibility == Visibility.Visible;
        if (keepRunning)
        {
            e.Cancel = true;
            Hide();
            if (!_trayHintShown)
            {
                _trayHintShown = true;
                _tray!.ShowBalloonTip(4000, "Baton VR is still running",
                    "Your VR controllers keep working. Right-click this icon and choose Exit to quit.",
                    System.Windows.Forms.ToolTipIcon.Info);
            }
            return;
        }
        base.OnClosing(e);
    }
}
