using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Threading;
using Microsoft.Win32;

namespace BatonVR;

public partial class MainWindow : Window
{
    // ── Colours: theme brushes (App.xaml tokens, swapped by ApplyTheme) ───────
    static Brush B(string key) => (Brush)Application.Current.Resources[key];
    static Brush Green  => B("OkBrush");
    static Brush Red    => B("DangerBrush");
    static Brush Orange => B("WarningBrush");
    static Brush Gray   => B("SubtleBrush");
    static Brush White  => B("TextBrush");


    // ── State ─────────────────────────────────────────────────────────────────
    private readonly DispatcherTimer _poll = new();
    private bool _isRunning     = false;
    private bool _suppressCombo = false;
    private bool _everConnected = false;

    // ── Init ─────────────────────────────────────────────────────────────────
    public MainWindow()
    {
        InitializeComponent();
        // The window's own icon, from the icon built into the app (not Windows' icon cache,
        // which can keep showing an older icon on the taskbar).
        try
        {
            using var iconStream = typeof(MainWindow).Assembly.GetManifestResourceStream("AppIcon.ico");
            if (iconStream != null)
                Icon = System.Windows.Media.Imaging.BitmapFrame.Create(iconStream,
                    System.Windows.Media.Imaging.BitmapCreateOptions.None, System.Windows.Media.Imaging.BitmapCacheOption.OnLoad);
        }
        catch { }
        // Starting in the notification area: never flash the window first.
        if (StartsInTray()) { ShowActivated = false; WindowState = WindowState.Minimized; }
        LoadTheme();                                   // before first paint: no flash
        SourceInitialized += (_, _) => SetDarkTitleBar(_darkNow);
        SystemEvents.UserPreferenceChanged += OnSystemPreferenceChanged;
        DriverClient.Exchanged += OnDriverExchange;
        Loaded += OnLoaded;
    }

    private void OnLoaded(object s, RoutedEventArgs e)
    {
        LoadSettings();
        InitializeInput();
        BuildLiveTiles();
        SizeChanged += (_, _) => FitLiveGrid();
        FitLiveGrid();
        ShowPage("Dashboard");

        _poll.Interval = TimeSpan.FromMilliseconds(700);
        _poll.Tick    += async (_, _) => await PollAsync();

        // "Start in the notification area": only when SteamVR is already running. Without
        // SteamVR the window stays open and tells you to start SteamVR.
        if (_input.StartInTray && _tray != null && IsSteamVRRunning())
        {
            UiLog.Write("Started in the notification area");
            Hide();
            WindowState = WindowState.Normal;
            ShowActivated = true;
        }
        else if (WindowState == WindowState.Minimized) { WindowState = WindowState.Normal; ShowActivated = true; }

        _ = ConnectFlowAsync();
        _ = SteamVRMonitorAsync();
    }

    // ── Settings ──────────────────────────────────────────────────────────────
    private const string RegKey  = @"Software\BatonVR";
    private const string RegAuto = "AutoConnect";
    private const string RegFingerTrack = "FingerTracking"; // "1" = on (default)
    private const string RegTrackpadGest = "TrackpadGestures"; // "1" = on
    private const string RegGestSticky = "StickyGestures";   // "1" = on (default)
    private const string RegGestStatic = "StaticGestures";   // "1" = gestures ignore inputs (default off)
    private const string RegFingerInputs = "FingerInputs";   // legacy: one mask for both hands
    private const string RegFingerInputsL = "FingerInputsLeft";   // bit mask, default 127 (all)
    private const string RegFingerInputsR = "FingerInputsRight";  // bit mask, default 127 (all)
    private const string RegTheme = "Theme";                 // "system" (default) | "light" | "dark"
    private const string RegDebug = "DeveloperMode";         // "1" = debug logging + console
    private const string RegRestCurl = "RestCurl";           // 0.2..0.8, default 0.5
    private const string RegExitStick = "ExitStickMode";     // "0" thumbstick (default) | "1" position | "2" previous
    private const string RegControls = "ControlsV1";         // saved button layout: GETBINDS|GETVROUTS
    private const string RegArmIdle = "ArmIdle"; // "1" = on (default)
    private const string RegModeExcl = "ModeExclusive"; // "1" = on (default)
    private const string RegIdleAmp = "IdleAmp"; // idle amplitude multiplier
    private const string RegTouchpadTrack = "TouchpadTrackpads"; // "1" = PlayStation touchpad is the trackpads (default)

    private const string RegShortArcs = "ShortLeanSuccessiveArcs";
    private const string RegSideFade = "SideTurnFade";
    private const string RegBodyStays = "BodyStays";
    private const string RegReclineFollow = "ReclineFollowsHead";
    private const string RegHeadLimit = "HeadTurnLimit";
    private const string RegStartTrackersOff = "StartTrackersOff";
    private bool _bodyStayApplied = false;
    private int _bodyStayLastHookCalls = -1;
    private readonly System.Threading.SemaphoreSlim _bodyStaySendGate = new(1, 1);

    private string? _runtimeApplied;
    private string? _driverSession;
    private bool _pollBusy;
    private readonly System.Threading.SemaphoreSlim _runtimeGate=new(1,1);
    private readonly Dictionary<string,double[]> _avatarSizes=new(StringComparer.OrdinalIgnoreCase);
    private string _selectedSize="Default";
    private double[] _dimensions={1.68,.36,.20,.37,.55,.33,.65,.65,0};
    private bool _loadingProfiles, _calibrating;
    private static readonly System.Globalization.CultureInfo Ci=System.Globalization.CultureInfo.InvariantCulture;
    private TextBox[] DimensionFields => new[]{AvatarBodySize,ShoulderWidth,ShoulderHeight,ThighLength,ShinLength,TorsoLength,LeftArmLength,RightArmLength,FootOffset};
    private static bool ValidDimensions(double[]? d) {
        if(d==null||d.Length!=9)return false;
        foreach(double v in d)if(!double.IsFinite(v))return false;
        return d[0]>=1&&d[0]<=2.2&&d[1]>=.15&&d[1]<=.8&&d[2]>=0&&d[2]<=.4&&
            d[3]>=.15&&d[3]<=.8&&d[4]>=.15&&d[4]<=.8&&d[5]>=.1&&d[5]<=.7&&
            d[6]>=.2&&d[6]<=1.2&&d[7]>=.2&&d[7]<=1.2&&d[8]>=0&&d[8]<=.2&&
            d[0]*1.6/1.68-d[8]-d[3]-d[4]-d[5]>=d[2]+.03;
    }
    private bool ReadDimensions(out double[] d) {
        d=new double[9];var fields=DimensionFields;
        for(int i=0;i<9;i++) {
            if(!double.TryParse(fields[i].Text,System.Globalization.NumberStyles.Float,Ci,out d[i])&&
               !double.TryParse(fields[i].Text,out d[i]))return false;
        }
        return ValidDimensions(d);
    }
    private void LoadAvatarSizes(RegistryKey? key) {
        try {
            var json=key?.GetValue("BodyProfilesV2") as string;
            var sizes=json==null?null:System.Text.Json.JsonSerializer.Deserialize<Dictionary<string,double[]>>(json);
            if(sizes!=null)foreach(var pair in sizes)
                if(!string.IsNullOrWhiteSpace(pair.Key)&&pair.Key.Length<=64&&ValidDimensions(pair.Value))_avatarSizes[pair.Key]=pair.Value;
            if(_avatarSizes.Count==0) {
                var old=key?.GetValue("AvatarSizesJson") as string;
                var legacy=old==null?null:System.Text.Json.JsonSerializer.Deserialize<Dictionary<string,double>>(old);
                if(legacy!=null)foreach(var pair in legacy) {
                    double scale=pair.Value/1.68;
                    var d=new[]{pair.Value,.36*scale,.20*scale,.37*scale,.55*scale,.33*scale,.65*scale,.65*scale,0};
                    if(!string.IsNullOrWhiteSpace(pair.Key)&&pair.Key.Length<=64&&ValidDimensions(d))_avatarSizes[pair.Key]=d;
                }
            }
        }catch{}
        if(_avatarSizes.Count==0) {
            if(double.TryParse(key?.GetValue("BodyYShift") as string,System.Globalization.NumberStyles.Float,Ci,out double oldHeight)&&oldHeight>=1&&oldHeight<=2.2) {
                double ratio=oldHeight/1.68;
                var migrated=new[]{oldHeight,.36*ratio,.20*ratio,.37*ratio,.55*ratio,.33*ratio,.65*ratio,.65*ratio,0};
                if(ValidDimensions(migrated))_dimensions=migrated;
            }
            _avatarSizes["Default"]=(double[])_dimensions.Clone();
        }
        string? selected=key?.GetValue("SelectedAvatarSize") as string;
        _selectedSize=selected!=null&&_avatarSizes.ContainsKey(selected)?selected:new List<string>(_avatarSizes.Keys)[0];
        _dimensions=(double[])_avatarSizes[_selectedSize].Clone();
        try {
            var current=key?.GetValue("CurrentBodyDimensionsV2") as string;
            var d=current==null?null:System.Text.Json.JsonSerializer.Deserialize<double[]>(current);
            if(ValidDimensions(d))_dimensions=d!;
        }catch{}
        RefreshAvatarSizes();
    }
    private void RefreshAvatarSizes() {
        _loadingProfiles=true;
        try {
            AvatarSizeProfile.ItemsSource=null;
            var names=new List<string>(_avatarSizes.Keys);names.Sort(StringComparer.OrdinalIgnoreCase);
            AvatarSizeProfile.ItemsSource=names;
            foreach(var name in names)if(string.Equals(name,_selectedSize,StringComparison.OrdinalIgnoreCase))AvatarSizeProfile.SelectedItem=name;
            var fields=DimensionFields;for(int i=0;i<9;i++)fields[i].Text=_dimensions[i].ToString("G",Ci);
        }finally{_loadingProfiles=false;}
    }
    private void PersistAvatarSizes() {
        using var key=Registry.CurrentUser.CreateSubKey(RegKey);
        key.SetValue("BodyProfilesV2",System.Text.Json.JsonSerializer.Serialize(_avatarSizes));
        key.SetValue("CurrentBodyDimensionsV2",System.Text.Json.JsonSerializer.Serialize(_dimensions));
        key.SetValue("SelectedAvatarSize",_selectedSize);
    }
    private void AvatarSizeProfile_Changed(object sender,SelectionChangedEventArgs e) {
        if(_loading||_loadingProfiles||AvatarSizeProfile.SelectedItem is not string name)return;
        _selectedSize=name; // Selection alone must never move the rig.
    }
    private async Task<bool> ApplyDimensionEditsAsync() {
        if(!ReadDimensions(out var d)) {
            CalibrateStatus.Text="Check dimension ranges and totals: shoulders must remain below the headset.";return false;
        }
        _dimensions=d;
        try{PersistAvatarSizes();}catch{CalibrateStatus.Text="Could not save dimensions to Windows preferences";return false;}
        return await ApplyRuntimeSettingsAsync();
    }
    private async void ApplyDimensions_Click(object sender,RoutedEventArgs e) {
        bool applied=await ApplyDimensionEditsAsync();
        if(applied)CalibrateStatus.Text="Dimensions applied and remembered. Recalibrate if needed.";
    }
    private async void CreateProfile_Click(object sender,RoutedEventArgs e) {
        string name=NewProfileName.Text.Trim();
        if(name.Length==0||name.Length>64||_avatarSizes.ContainsKey(name)) {
            CalibrateStatus.Text="Enter a new, unique profile name (1–64 characters).";return;
        }
        if(!ReadDimensions(out var d)){CalibrateStatus.Text="Check the dimensions before creating a profile.";return;}
        _avatarSizes[name]=(double[])d.Clone();_selectedSize=name;_dimensions=d;
        RefreshAvatarSizes();NewProfileName.Clear();await ApplyDimensionEditsAsync();
    }
    private async void SaveAvatarSize_Click(object sender,RoutedEventArgs e) {
        if(!ReadDimensions(out var d)){CalibrateStatus.Text="Check dimension ranges and totals.";return;}
        _avatarSizes[_selectedSize]=(double[])d.Clone();
        bool applied=await ApplyDimensionEditsAsync();
        if(applied)CalibrateStatus.Text="Profile saved and dimensions applied.";
    }
    private async void LoadProfile_Click(object sender,RoutedEventArgs e) {
        if(!_avatarSizes.TryGetValue(_selectedSize,out var d))return;
        _dimensions=(double[])d.Clone();RefreshAvatarSizes();
        bool applied=await ApplyDimensionEditsAsync();
        if(applied)CalibrateStatus.Text="Profile loaded and applied.";
    }

    private async Task<bool> ApplyRuntimeSettingsAsync() {
        await _runtimeGate.WaitAsync();
        try {
            var ci=System.Globalization.CultureInfo.InvariantCulture;
            string Bit(bool on)=>on?"1":"0";
            // Snapshot after taking the gate. A subsequent edit is sent after
            // this batch, never overtaken by stale fire-and-forget writes.
            string[] commands={
                "SHORTARCS "+Bit(ShortArcsCheck.IsChecked==true),
                "TOUCHPADTRACK "+Bit(TouchpadTrackCheck.IsChecked!=false),
                "FINGERTRACK "+Bit(FingerTrackCheck.IsChecked==true),
                "TRACKPADGEST "+Bit(TrackpadGestCheck.IsChecked==true),
                "GESTSTICKY "+Bit(StickyGestCheck.IsChecked==true),
                "GESTSTATIC "+Bit(StaticGestCheck.IsChecked==true),
                "FINGERINPUTS "+FingerInputMask(true).ToString(ci)+" "+FingerInputMask(false).ToString(ci),
                "RESTCURL "+RestCurlSlider.Value.ToString("0.00",ci),
                "EXITSTICK "+ExitStickSetting().ToString(ci),
                "ARMIDLE "+Bit(ArmIdleCheck.IsChecked==true),
                "IDLEAMP "+IdleAmpSlider.Value.ToString(ci),
                "SIDEFADE "+SideFadeSlider.Value.ToString("0",ci),
                "MODEEXCL "+Bit(ModeExclCheck.IsChecked==true),
                "DEBUG "+Bit(_debugOn),
                "BODYDIM "+string.Join(" ",Array.ConvertAll(_dimensions,v=>v.ToString("R",ci)))
            };
            string key=string.Join(";",commands);
            if(_runtimeApplied==key)return true;
            foreach(string command in commands) {
                if(await DriverClient.SendAsync(command)!="OK") {
                    _runtimeApplied=null;
                    SettingsSyncStatus.Text="Settings pending — waiting for driver";
                    return false;
                }
            }
            _runtimeApplied=key;SettingsSyncStatus.Text="Settings applied to driver";
            string? fitted=await DriverClient.SendAsync("FITTEDSTATUS");
            _handModel = fitted=="LOADED" ? "Valve Index poses" : fitted=="MISSING" ? "Built-in hand" : "—";
            return true;
        }finally{_runtimeGate.Release();}
    }

    private bool _loading = true; // true through InitializeComponent + LoadSettings
    private void LoadSettings()
    {
        _loading = true;
        try
        {
            using var k = Registry.CurrentUser.OpenSubKey(RegKey);
            AutoConnectCheck.IsChecked = (k?.GetValue(RegAuto) as string) == "1";

            // Finger tracking defaults ON if never set; trackpad gestures OFF.
            object? ftRaw = k?.GetValue(RegFingerTrack);
            bool fingerTrack = ftRaw == null ? true : (ftRaw as string) == "1";
            bool trackpadGest = (k?.GetValue(RegTrackpadGest) as string) == "1";
            FingerTrackCheck.IsChecked  = fingerTrack;
            TrackpadGestCheck.IsChecked = trackpadGest;
            object? gsRaw = k?.GetValue(RegGestSticky);
            StickyGestCheck.IsChecked = gsRaw == null ? true : (gsRaw as string) == "1";
            StaticGestCheck.IsChecked = (k?.GetValue(RegGestStatic) as string) == "1";
            // Per-hand masks; older installs stored one mask for both hands.
            int legacyMask = 127;
            if (int.TryParse(k?.GetValue(RegFingerInputs) as string, out int storedMask)
                && storedMask >= 0 && storedMask <= 127) legacyMask = storedMask;
            int ReadMask(string name) =>
                int.TryParse(k?.GetValue(name) as string, out int m) && m >= 0 && m <= 127 ? m : legacyMask;
            SetFingerChecks(true,  ReadMask(RegFingerInputsL));
            SetFingerChecks(false, ReadMask(RegFingerInputsR));
            _debugOn = (k?.GetValue(RegDebug) as string) == "1";
            DebugCheck.IsChecked = _debugOn;
            NavDeveloper.Visibility = _debugOn ? Visibility.Visible : Visibility.Collapsed;
            double restCurl = 0.5;
            if (double.TryParse(k?.GetValue(RegRestCurl) as string, System.Globalization.NumberStyles.Float,
                    System.Globalization.CultureInfo.InvariantCulture, out double storedCurl)
                && storedCurl >= 0.2 && storedCurl <= 0.8) restCurl = storedCurl;
            RestCurlSlider.Value = restCurl;
            RestCurlVal.Text = restCurl.ToString("0.00", System.Globalization.CultureInfo.InvariantCulture);
            UpdateFingerUi();
            int exitStick = int.TryParse(k?.GetValue(RegExitStick) as string, out int storedExit)
                && storedExit >= 0 && storedExit <= 2 ? storedExit : 0;
            (exitStick == 1 ? ExitPosition : exitStick == 2 ? ExitPrevious : ExitThumb).IsChecked = true;
            UpdateExitStickHint();



            // Arm idle motion defaults ON if never set.
            object? aiRaw = k?.GetValue(RegArmIdle);
            bool armIdle = aiRaw == null ? true : (aiRaw as string) == "1";
            ArmIdleCheck.IsChecked = armIdle;


            // Mode exclusivity defaults ON if never set.
            object? meRaw = k?.GetValue(RegModeExcl);
            bool modeExcl = meRaw == null ? true : (meRaw as string) == "1";
            ModeExclCheck.IsChecked = modeExcl;


            ShortArcsCheck.IsChecked = (k?.GetValue(RegShortArcs) as string) == "1";
            BodyStayCheck.IsChecked = (k?.GetValue(RegBodyStays) as string) == "1";
            StartTrackersOffCheck.IsChecked = (k?.GetValue(RegStartTrackersOff) as string) == "1";
            int angle = 60;
            if (int.TryParse(k?.GetValue(RegHeadLimit) as string, out int storedAngle)
                && storedAngle >= 15 && storedAngle <= 360) angle = storedAngle;
            HeadLimitSlider.Value = angle;
            HeadLimitAngle.Text = HeadLimitText(angle);
            HeadLimitSlider.IsEnabled = BodyStayCheck.IsChecked == true;
            ReclineFollowCheck.IsChecked = (k?.GetValue(RegReclineFollow) as string) == "1";

            LoadAvatarSizes(k);

            // Idle amplitude (default 1.0).
            float idleAmp = 1.0f;
            var iaRaw = k?.GetValue(RegIdleAmp) as string;
            if (iaRaw != null) float.TryParse(iaRaw, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out idleAmp);
            if (idleAmp < 0f || idleAmp > 3.0f) idleAmp = 1.0f;
            if (IdleAmpSlider != null) IdleAmpSlider.Value = idleAmp;
            if (IdleAmpVal != null) IdleAmpVal.Text = $"{idleAmp:F2}x";

            // Side turn straightened when reclining back up (default 45°, 0 = off).
            double sideFade = 45;
            if (k?.GetValue(RegSideFade) is string sfRaw)
                double.TryParse(sfRaw, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out sideFade);
            if (sideFade < 0 || sideFade > 60) sideFade = 45;
            SideFadeSlider.Value = sideFade;
            SideFadeVal.Text = sideFade == 0 ? "Off" : $"{sideFade:0}°";



            // PlayStation touchpad as the trackpads defaults ON.
            object? ttRaw = k?.GetValue(RegTouchpadTrack);
            if (TouchpadTrackCheck != null) TouchpadTrackCheck.IsChecked = ttRaw == null || (ttRaw as string) == "1";

        }
        catch { }
        finally { _loading = false; }
    }

    private async Task ApplyBodyStayAsync()
    {
        await _bodyStaySendGate.WaitAsync();
        try {
            // Read the latest values after acquiring the gate, so quick slider
            // changes cannot finish out of order and restore an older value.
            bool enabled = BodyStayCheck.IsChecked == true;
            int degrees = (int)Math.Round(HeadLimitSlider.Value);
            var reply = await DriverClient.SetBodyStayAsync(enabled, degrees);
            if (reply == "OK" && ReclineFollowCheck != null) await DriverClient.SetReclineFollowAsync(ReclineFollowCheck.IsChecked == true);
            _bodyStayApplied = reply == "OK";
            BodyStayStatus.Text = _bodyStayApplied
                ? (enabled ? $"Body stays; the look stick turns the head up to {degrees}° each side" : "The body turns with the head")
                : "Not applied — waiting for a compatible driver";
        } finally { _bodyStaySendGate.Release(); }
    }

    private async void BodyStay_Changed(object sender, RoutedEventArgs e)
    {
        if (_loading || HeadLimitSlider == null) return;
        HeadLimitSlider.IsEnabled = BodyStayCheck.IsChecked == true;
        await SaveAndApplyBodyStayAsync();
    }

    private async void ReclineFollow_Changed(object sender, RoutedEventArgs e)
    {
        if (_loading) return;
        try {
            using var k = Registry.CurrentUser.CreateSubKey(RegKey);
            k.SetValue(RegReclineFollow, ReclineFollowCheck.IsChecked == true ? "1" : "0");
        } catch { }
        await DriverClient.SetReclineFollowAsync(ReclineFollowCheck.IsChecked == true);
    }

    // 360 (the slider's maximum) is no limit: the head turns round and round freely.
    private static string HeadLimitText(int degrees) => degrees >= 360 ? "No limit" : $"{degrees}° each side";

    private async void HeadLimit_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (HeadLimitAngle != null) HeadLimitAngle.Text = HeadLimitText((int)Math.Round(e.NewValue));
        if (_loading) return;
        await SaveAndApplyBodyStayAsync();
    }

    // Read by the driver when SteamVR starts; nothing to apply while it runs.
    private void StartTrackersOff_Changed(object sender, RoutedEventArgs e)
    {
        if (_loading) return;
        try {
            using var k = Registry.CurrentUser.CreateSubKey(RegKey);
            k.SetValue(RegStartTrackersOff, StartTrackersOffCheck.IsChecked == true ? "1" : "0");
        } catch { }
    }

    private async Task SaveAndApplyBodyStayAsync()
    {
        try {
            using var k = Registry.CurrentUser.CreateSubKey(RegKey);
            k.SetValue(RegBodyStays, BodyStayCheck.IsChecked == true ? "1" : "0");
            k.SetValue(RegHeadLimit, ((int)Math.Round(HeadLimitSlider.Value)).ToString(
                System.Globalization.CultureInfo.InvariantCulture));
        } catch { }
        _bodyStayApplied = false;
        await ApplyBodyStayAsync();
    }

    private static bool AutoConnectSetting()
    {
        try {
            using var k = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(RegKey);
            return (k?.GetValue(RegAuto) as string) == "1";
        } catch { return false; }
    }

    private void SaveSettings()
    {
        try
        {
            using var k = Registry.CurrentUser.CreateSubKey(RegKey);
            k.SetValue(RegAuto, AutoConnectCheck.IsChecked == true ? "1" : "0");
        }
        catch { }
    }

    private void AutoConnectCheck_Changed(object s, RoutedEventArgs e) => SaveSettings();

    // Finger tracking is the master switch: every option below it greys out
    // when it is off. Sticky gestures only applies when trackpad gestures is on.
    private void UpdateFingerUi()
    {
        if (FingerOptionsPanel == null || FingerTrackCheck == null) return;
        bool on = FingerTrackCheck.IsChecked == true;
        FingerOptionsPanel.IsEnabled = on;
        FingerOptionsPanel.Opacity = on ? 1.0 : 0.4;
        if (StickyGestCheck != null)
            StickyGestCheck.IsEnabled = on && TrackpadGestCheck?.IsChecked == true;
    }

    // Bit order matches the driver: 1 trigger, 2 grip, 4 A, 8 B, 16 system,
    // 32 thumbstick, 64 trackpad.
    private CheckBox?[] FingerChecks(bool left) => left
        ? new CheckBox?[] { FingerTrigL, FingerGripL, FingerAL, FingerBL, FingerSysL, FingerStickL, FingerPadL }
        : new CheckBox?[] { FingerTrigR, FingerGripR, FingerAR, FingerBR, FingerSysR, FingerStickR, FingerPadR };

    private int FingerInputMask(bool left)
    {
        int m = 0; var c = FingerChecks(left);
        for (int i = 0; i < c.Length; i++) if (c[i]?.IsChecked == true) m |= 1 << i;
        return m;
    }

    private void SetFingerChecks(bool left, int mask)
    {
        var c = FingerChecks(left);
        for (int i = 0; i < c.Length; i++) if (c[i] != null) c[i]!.IsChecked = (mask & (1 << i)) != 0;
    }

    private async void FingerTrackCheck_Changed(object s, RoutedEventArgs e)
    {
        UpdateFingerUi();
        if (_loading) return;
        await ApplyRuntimeSettingsAsync();
        SaveMethodSettings();
    }

    private async void TrackpadGestCheck_Changed(object s, RoutedEventArgs e)
    {
        UpdateFingerUi();
        if (_loading) return;
        await ApplyRuntimeSettingsAsync();
        SaveMethodSettings();
    }

    // ── Where a stick lands when a mode is exited (Settings) ──────────────────
    private int ExitStickSetting() =>
        ExitPosition?.IsChecked == true ? 1 : ExitPrevious?.IsChecked == true ? 2 : 0;

    private static readonly string[] kExitStickNames = { "Thumbstick", "Position", "Mode it was in before" };

    private void UpdateExitStickHint()
    {
        if (ExitStickHint == null) return;
        ExitStickHint.Text = ExitStickSetting() switch {
            1 => "Always lands in position mode (the stick moves the arm).",
            2 => "Returns to whatever the stick was doing when you turned the mode on.",
            _ => "Always lands in thumbstick."
        };
    }

    private async void ExitStick_Changed(object s, RoutedEventArgs e)
    {
        UpdateExitStickHint();
        if (_loading) return;
        try { using var k = Registry.CurrentUser.CreateSubKey(RegKey);
              k.SetValue(RegExitStick, ExitStickSetting().ToString(System.Globalization.CultureInfo.InvariantCulture)); } catch { }
        await ApplyRuntimeSettingsAsync();
    }

    private async void StickyGest_Changed(object s, RoutedEventArgs e)
    {
        if (_loading) return;
        await ApplyRuntimeSettingsAsync();
        SaveMethodSettings();
    }

    private async void FingerInput_Changed(object s, RoutedEventArgs e)
    {
        if (_loading) return;
        await ApplyRuntimeSettingsAsync();
        SaveMethodSettings();
    }

    private async void RestCurl_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (RestCurlVal != null)
            RestCurlVal.Text = e.NewValue.ToString("0.00", System.Globalization.CultureInfo.InvariantCulture);
        if (_loading) return;
        await ApplyRuntimeSettingsAsync();
        SaveMethodSettings();
    }

    private async void ArmIdleCheck_Changed(object s, RoutedEventArgs e)
    {
        if (_loading) return;
        await ApplyRuntimeSettingsAsync();
        SaveMethodSettings();
    }

    private async void IdleAmpSlider_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (_loading) return;
        float amp = (float)e.NewValue;
        if (IdleAmpVal != null) IdleAmpVal.Text = $"{amp:F2}x";
        await ApplyRuntimeSettingsAsync();
        if (!_loading) { try { using var k = Registry.CurrentUser.CreateSubKey(RegKey); k.SetValue(RegIdleAmp, amp.ToString(System.Globalization.CultureInfo.InvariantCulture)); } catch { } }
    }

    private async void SideFadeSlider_Changed(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (SideFadeVal != null) SideFadeVal.Text = e.NewValue == 0 ? "Off" : $"{e.NewValue:0}°";
        if (_loading) return;
        try { using var k = Registry.CurrentUser.CreateSubKey(RegKey); k.SetValue(RegSideFade, e.NewValue.ToString("0", System.Globalization.CultureInfo.InvariantCulture)); } catch { }
        await ApplyRuntimeSettingsAsync();
    }

    private async void TouchpadTrack_Changed(object sender, RoutedEventArgs e)
    {
        if (_loading) return;
        try {
            using var k = Registry.CurrentUser.CreateSubKey(RegKey);
            k.SetValue(RegTouchpadTrack, TouchpadTrackCheck.IsChecked == true ? "1" : "0");
        } catch { }
        await ApplyRuntimeSettingsAsync();
    }

    private async void ShortArcs_Changed(object sender, RoutedEventArgs e)
    {
        if (_loading) return;
        try {
            using var k = Registry.CurrentUser.CreateSubKey(RegKey);
            k.SetValue(RegShortArcs, ShortArcsCheck.IsChecked == true ? "1" : "0");
        } catch { }
        await ApplyRuntimeSettingsAsync();
    }

    private async void ModeExclCheck_Changed(object s, RoutedEventArgs e)
    {
        if (_loading) return;
        await ApplyRuntimeSettingsAsync();
        SaveMethodSettings();
    }

    private async Task<string> SendFloorCommandAsync(string command) {
        if(!await ApplyRuntimeSettingsAsync())return "Driver unavailable; settings have not been applied";
        if(App.Tracker==null)return "SteamVR connection unavailable";
        if(!App.Tracker.TryGetFloor(out var floor,out var error))return error;
        var ci=System.Globalization.CultureInfo.InvariantCulture;
        string text=command+" "+floor.X.ToString(ci)+" "+floor.Y.ToString(ci)+" "+floor.Z.ToString(ci)+" "+floor.D.ToString(ci);
        var response=await DriverClient.SendAsync(text);
        return response??"Driver did not respond; calibration was not confirmed";
    }
    private async void CalibrateBtn_Click(object s, RoutedEventArgs e) {
        if(_calibrating)return;
        _calibrating=true;CalibrateBtn.IsEnabled=false;DashCalibrateBtn.IsEnabled=false;
        try {
            if(!await ApplyDimensionEditsAsync()){SetDashCalibrateStatus(CalibrateStatus.Text);return;}
            string result=await SendFloorCommandAsync("RECALIBRATE");
            if(result=="OK") {
                CalibrateStatus.Text="Calibrated. Automatic setup also runs when tracking reconnects.";
            }else CalibrateStatus.Text=result;
            SetDashCalibrateStatus(CalibrateStatus.Text);
        }finally{_calibrating=false;CalibrateBtn.IsEnabled=true;DashCalibrateBtn.IsEnabled=true;}
    }
    // The dashboard's calibration card mirrors the Body page's status lines.
    private void SetDashCalibrateStatus(string text) {
        DashCalibrateStatus.Text=text;
        DashCalibrateStatus.Visibility=string.IsNullOrEmpty(text)?Visibility.Collapsed:Visibility.Visible;
    }
    private void SetFloorState(string text) { FloorState.Text=text; DashFloorState.Text=text; }
    private async void SavePoseBtn_Click(object s, RoutedEventArgs e)
    {
        int slot = (PoseSlotCombo?.SelectedIndex ?? 0) + 1; // 1-based for the driver
        await DriverClient.SavePoseAsync(0, slot);
    }

    private async void ClearPoseBtn_Click(object s, RoutedEventArgs e)
    {
        int slot = (PoseSlotCombo?.SelectedIndex ?? 0) + 1;
        await DriverClient.ClearPoseAsync(0, slot);
    }

    private async void SavePoseBtnB_Click(object s, RoutedEventArgs e)
    {
        int slot = (PoseSlotComboB?.SelectedIndex ?? 0) + 1;
        await DriverClient.SavePoseAsync(1, slot);
    }

    private async void ClearPoseBtnB_Click(object s, RoutedEventArgs e)
    {
        int slot = (PoseSlotComboB?.SelectedIndex ?? 0) + 1;
        await DriverClient.ClearPoseAsync(1, slot);
    }

    private async void SetDefaultPoseBtn_Click(object s, RoutedEventArgs e)
    {
        await DriverClient.SetDefaultPoseAsync();
        if (DefaultPoseStatus != null) DefaultPoseStatus.Text = "Saved as default";
    }

    private async void ClearDefaultPoseBtn_Click(object s, RoutedEventArgs e)
    {
        await DriverClient.ClearDefaultPoseAsync();
        if (DefaultPoseStatus != null) DefaultPoseStatus.Text = "Using factory default";
    }

    private async void SetCamPoseBtn_Click(object s, RoutedEventArgs e)
    {
        await DriverClient.SetCamPoseAsync();
        if (CamPoseStatus != null) CamPoseStatus.Text = "Camera pose saved";
    }

    private async void ClearCamPoseBtn_Click(object s, RoutedEventArgs e)
    {
        await DriverClient.ClearCamPoseAsync();
        if (CamPoseStatus != null) CamPoseStatus.Text = "No camera pose";
    }

    // Persist the yaw and HMD-move method choices, reading current state from
    // the tracker so whichever button was last clicked is what gets saved.
    private void SaveMethodSettings()
    {
        if (_loading) return; // don't clobber not-yet-loaded values during load
        try
        {
            using var k = Registry.CurrentUser.CreateSubKey(RegKey);
            k.SetValue(RegFingerTrack, FingerTrackCheck?.IsChecked == true ? "1" : "0");
            k.SetValue(RegTrackpadGest, TrackpadGestCheck?.IsChecked == true ? "1" : "0");
            k.SetValue(RegGestSticky, StickyGestCheck?.IsChecked == true ? "1" : "0");
            k.SetValue(RegGestStatic, StaticGestCheck?.IsChecked == true ? "1" : "0");
            k.SetValue(RegFingerInputsL, FingerInputMask(true).ToString(System.Globalization.CultureInfo.InvariantCulture));
            k.SetValue(RegFingerInputsR, FingerInputMask(false).ToString(System.Globalization.CultureInfo.InvariantCulture));
            if (RestCurlSlider != null)
                k.SetValue(RegRestCurl, RestCurlSlider.Value.ToString("0.00", System.Globalization.CultureInfo.InvariantCulture));
            k.SetValue(RegArmIdle, ArmIdleCheck?.IsChecked == true ? "1" : "0");
            k.SetValue(RegModeExcl, ModeExclCheck?.IsChecked == true ? "1" : "0");
        }
        catch { }
    }

    // ── Navigation ────────────────────────────────────────────────────────────
    private static readonly Dictionary<string, (string Title, string Subtitle)> kPages = new()
    {
        ["Dashboard"] = ("Dashboard",            "Calibration, live status of every mode and the button map"),
        ["Controller"]= ("Controller",           "The physical controller, live input and hiding it from other apps"),
        ["PcGames"]   = ("PC games & desktop",   "Use the controller as an Xbox gamepad or as keyboard & mouse while in VR"),
        ["Controls"]  = ("Controls",             "VR outputs and single / double / long press actions for every button"),
        ["Fingers"]   = ("Finger tracking",      "Hand pose, per-controller finger inputs and gestures"),
        ["Movement"]  = ("Movement",             "HMD look & move, body following and arm motion"),
        ["Body"]      = ("Body & calibration",   "Avatar dimensions, profiles and standing calibration"),
        ["Poses"]     = ("Poses & camera",       "Saved pose banks, default arm pose and camera pose"),
        ["Haptics"]   = ("Haptics",              "Vibration strength and motor tests"),
        ["Settings"]  = ("Settings",             "Appearance, startup and developer options"),
        ["Developer"] = ("Developer",            "Live diagnostics and the debug console"),
    };

    private void Nav_Checked(object sender, RoutedEventArgs e)
    {
        if (sender is RadioButton { Tag: string key }) ShowPage(key);
    }

    private void ShowPage(string key)
    {
        if (PageHost == null) return;            // fires once during InitializeComponent
        foreach (var child in PageHost.Children)
            if (child is FrameworkElement fe)
                fe.Visibility = (fe.Tag as string) == key ? Visibility.Visible : Visibility.Collapsed;
        if (kPages.TryGetValue(key, out var t) && PageTitle != null)
        {
            PageTitle.Text = t.Title;
            PageSubtitle.Text = t.Subtitle;
        }
        if (key == "Controls") _ = BuildControlsPageAsync();
        if (key == "Dashboard") _ = RefreshButtonMapAsync();
    }

    // ── Theme (Light / Dark / System) ─────────────────────────────────────────
    private string _themeMode = "system";
    private bool _darkNow = true;
    private static readonly Dictionary<string, (string Dark, string Light)> kTheme = new()
    {
        ["BgBrush"]           = ("#0F1115", "#F4F6F8"),
        ["SidebarBrush"]      = ("#13161C", "#FFFFFF"),
        ["SurfaceBrush"]      = ("#181C23", "#FFFFFF"),
        ["Surface2Brush"]     = ("#20252E", "#F1F3F6"),
        ["LineBrush"]         = ("#2A303B", "#E2E6EB"),
        ["TextBrush"]         = ("#ECEDEF", "#16191D"),
        ["MutedBrush"]        = ("#A0A8B4", "#566070"),
        ["SubtleBrush"]       = ("#6E7785", "#8B94A1"),
        ["AccentBrush"]       = ("#F2B544", "#2B2F6B"),   // Baton gold on dark, indigo on light
        ["AccentSoftBrush"]   = ("#262A5C", "#E7E8F4"),
        ["OnAccentBrush"]     = ("#1E2150", "#F2B544"),
        ["DangerBrush"]       = ("#E5484D", "#D93F45"),
        ["DangerSoftBrush"]   = ("#3A1A1C", "#FCE7E8"),
        ["WarningBrush"]      = ("#F0803C", "#C2560B"),   // orange: kept apart from the gold accent
        ["WarningSoftBrush"]  = ("#3A2316", "#FCEBDD"),
        ["InfoBrush"]         = ("#6E9BF2", "#2F6FE0"),
        ["OkBrush"]           = ("#3DD68C", "#1C9A6B"),
        ["SwitchOffBrush"]    = ("#3A414D", "#C5CCD4"),
        ["TrackBrush"]        = ("#2C323C", "#DCE1E7"),
        ["HoverBrush"]        = ("#232833", "#EDF0F4"),
        ["HoverOverlayBrush"] = ("#14FFFFFF", "#0D000000"),
    };

    private void LoadTheme()
    {
        try {
            using var k = Registry.CurrentUser.OpenSubKey(RegKey);
            var mode = k?.GetValue(RegTheme) as string;
            _themeMode = mode is "light" or "dark" ? mode : "system";
        } catch { _themeMode = "system"; }
        var radio = _themeMode == "light" ? ThemeLight : _themeMode == "dark" ? ThemeDark : ThemeSystem;
        _applyingTheme = true;
        try { radio.IsChecked = true; } finally { _applyingTheme = false; }
        ApplyTheme();
    }
    private bool _applyingTheme;

    private static bool SystemUsesDark()
    {
        try {
            using var k = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize");
            return k?.GetValue("AppsUseLightTheme") is int v ? v == 0 : true;
        } catch { return true; }
    }

    private void ApplyTheme()
    {
        _darkNow = _themeMode == "dark" || (_themeMode == "system" && SystemUsesDark());
        foreach (var (key, pair) in kTheme)
        {
            var brush = new SolidColorBrush((Color)ColorConverter.ConvertFromString(_darkNow ? pair.Dark : pair.Light));
            brush.Freeze();
            Application.Current.Resources[key] = brush;
        }
        SetDarkTitleBar(_darkNow);
    }

    private void Theme_Changed(object sender, RoutedEventArgs e)
    {
        if (_applyingTheme || ThemeLight == null || ThemeDark == null) return;
        _themeMode = ThemeLight.IsChecked == true ? "light" : ThemeDark.IsChecked == true ? "dark" : "system";
        try { using var k = Registry.CurrentUser.CreateSubKey(RegKey); k.SetValue(RegTheme, _themeMode); } catch { }
        ApplyTheme();
    }

    private void OnSystemPreferenceChanged(object sender, UserPreferenceChangedEventArgs e)
    {
        if (_themeMode == "system") Dispatcher.BeginInvoke(new Action(ApplyTheme));
    }

    // Dark / light window title bar to match the theme (Windows 10 20H1+ / 11).
    [System.Runtime.InteropServices.DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attribute, ref int value, int size);
    private void SetDarkTitleBar(bool dark)
    {
        try {
            var hwnd = new System.Windows.Interop.WindowInteropHelper(this).Handle;
            if (hwnd == IntPtr.Zero) return;
            int v = dark ? 1 : 0;
            if (DwmSetWindowAttribute(hwnd, 20, ref v, sizeof(int)) != 0)
                DwmSetWindowAttribute(hwnd, 19, ref v, sizeof(int));   // pre-20H1 attribute id
        } catch { }
    }

    // ── Developer mode: debug logging + console ───────────────────────────────
    private bool _debugOn;
    private ulong _logSeq;
    private const int kConsoleMaxLines = 1500;

    private async void Debug_Changed(object sender, RoutedEventArgs e)
    {
        if (_loading || DebugCheck == null) return;
        _debugOn = DebugCheck.IsChecked == true;
        try { using var k = Registry.CurrentUser.CreateSubKey(RegKey); k.SetValue(RegDebug, _debugOn ? "1" : "0"); } catch { }
        NavDeveloper.Visibility = _debugOn ? Visibility.Visible : Visibility.Collapsed;
        if (!_debugOn && NavDeveloper.IsChecked == true) NavSettings.IsChecked = true;
        if (_debugOn) AppendConsole("[ui] developer mode on");
        await ApplyRuntimeSettingsAsync();                // sends DEBUG 0/1 to the driver
    }

    // Every pipe exchange, except the frequent polling ones.
    private void OnDriverExchange(string command, string? response)
    {
        if (!_debugOn || command == "STATUS" || command == "FITTEDSTATUS" ||
            command.StartsWith("GETLOG") || command.StartsWith("HMDPOS")) return;
        Dispatcher.BeginInvoke(new Action(() =>
            AppendConsole($"[ui] {command}  →  {response ?? "(no reply)"}")));
    }

    private async Task PullDriverLogAsync()
    {
        var raw = await DriverClient.SendAsync("GETLOG " + _logSeq.ToString(Ci));
        if (raw == null || !raw.StartsWith("{")) return;
        try {
            using var doc = System.Text.Json.JsonDocument.Parse(raw);
            ulong seq = doc.RootElement.GetProperty("seq").GetUInt64();
            if (seq < _logSeq) _logSeq = 0;                // driver restarted
            foreach (var line in doc.RootElement.GetProperty("lines").EnumerateArray())
                AppendConsole("[driver] " + line.GetString());
            _logSeq = Math.Max(_logSeq, seq);
        } catch { }
    }

    private void AppendConsole(string line)
    {
        if (DebugConsole == null) return;
        DebugConsole.AppendText($"{DateTime.Now:HH:mm:ss}  {line}\n");
        if (DebugConsole.LineCount > kConsoleMaxLines)
        {
            int cut = DebugConsole.GetCharacterIndexFromLineIndex(DebugConsole.LineCount - kConsoleMaxLines);
            if (cut > 0) DebugConsole.Text = DebugConsole.Text.Substring(cut);
        }
        if (ConsoleAutoScroll?.IsChecked == true) DebugConsole.ScrollToEnd();
        if (ConsoleInfo != null) ConsoleInfo.Text = $"{Math.Max(0, DebugConsole.LineCount - 1)} lines";
    }

    private void CopyConsole_Click(object sender, RoutedEventArgs e)
    {
        try { Clipboard.SetText(DebugConsole.Text); AppendConsole("[ui] console copied to clipboard"); } catch { }
    }

    private void ClearConsole_Click(object sender, RoutedEventArgs e)
    {
        DebugConsole.Clear();
        if (ConsoleInfo != null) ConsoleInfo.Text = "Driver events and UI commands appear here.";
    }

    // ── Connecting flow ───────────────────────────────────────────────────────
    private static bool StartsInTray()
    {
        try
        {
            using var k = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(@"Software\BatonVR\Input");
            return k?.GetValue("StartInTray") is int v && v == 1 && IsSteamVRRunning();
        }
        catch { return false; }
    }

    private static bool IsSteamVRRunning() =>
        Process.GetProcessesByName("vrserver").Length  > 0 ||
        Process.GetProcessesByName("vrmonitor").Length > 0;

    // Baton VR NEVER starts SteamVR: SteamVR starts it (the add-on opens this window).
    // Opened by hand, it waits for SteamVR for as long as it takes, then for the add-on to
    // answer, also as long as it takes. There is no Retry: nothing here can start SteamVR.
    // (Closing SteamVR closes this app: see SteamVRMonitorAsync.)
    private async Task ConnectFlowAsync()
    {
        int addonWait = 0;
        while (true)
        {
            if (!IsSteamVRRunning())
            {
                addonWait = 0;
                ShowWaitHint(null);
                SetConnStatus("Please start SteamVR. Baton VR is waiting for SteamVR to start…");
                await Task.Delay(2000);
                continue;
            }
            var st = await DriverClient.GetStatusAsync();
            if (st != null) break;
            addonWait++;
            SetConnStatus(addonWait < 4 ? "Connecting…" : "SteamVR is starting. Waiting for the Baton VR add-on…");
            if (addonWait == 45)
                ShowWaitHint("If this does not finish: open SteamVR → Settings → Add-ons and make sure " +
                             "'Baton VR' is on, or restart SteamVR. Baton VR keeps waiting.");
            await Task.Delay(1000);
        }

        _everConnected = true;
        Dispatcher.Invoke(() =>
        {
            ShowWaitHint(null);
            ConnectingOverlay.Visibility = Visibility.Collapsed;
            MainContent.Visibility       = Visibility.Visible;
            _poll.Start();
        });

        if (Dispatcher.Invoke(() => AutoConnectCheck.IsChecked == true))
        {
            for (int r = 0; r < 5; r++)
            {
                await DriverClient.StartAsync();
                await Task.Delay(300);
                var check = await DriverClient.GetStatusAsync();
                if (check?.running == true) break;
            }
        }
    }

    private async Task AutoStart()
    {
        await DriverClient.StartAsync();
        await PollAsync();
    }

    private void SetConnStatus(string msg) =>
        Dispatcher.Invoke(() => ConnectStatusText.Text = msg);

    // A hint under the waiting message (null hides it). Never a Retry: waiting continues.
    private void ShowWaitHint(string? text) => Dispatcher.Invoke(() =>
    {
        ErrorPanel.Visibility = text == null ? Visibility.Collapsed : Visibility.Visible;
        if (text != null) { ErrorTitle.Text = "Still waiting for the add-on"; ErrorText.Text = text; }
    });

    private void CloseBtnOverlay_Click(object s, RoutedEventArgs e) { App.Exiting = true; App.ExitReason = "Close on the connection screen"; Close(); }

    // ── SteamVR monitor — closes UI when SteamVR exits ───────────────────────
    private int _steamVrMisses;

    // Once SteamVR has been seen running, Baton VR closes completely (also from the
    // notification area) when SteamVR closes.
    private async Task SteamVRMonitorAsync()
    {
        while (!IsSteamVRRunning()) await Task.Delay(2000);
        while (true)
        {
            await Task.Delay(3000);
            _steamVrMisses = IsSteamVRRunning() ? 0 : _steamVrMisses + 1;
            if (_steamVrMisses >= 3) // ~9 s: ignore a momentary gap while SteamVR restarts a process
            {
                Dispatcher.Invoke(() => { App.Exiting = true; App.ExitReason = "SteamVR is no longer running"; Application.Current.Shutdown(); });
                return;
            }
        }
    }

    // ── Polling ───────────────────────────────────────────────────────────────
    private async Task PollAsync() {
        if(_pollBusy)return;
        _pollBusy=true;
        try{await PollCoreAsync();}finally{_pollBusy=false;}
    }
    private async Task PollCoreAsync()
    {
        var s = await DriverClient.GetStatusAsync();
        if (s == null)
        {
            _bodyStayApplied = false;
            _runtimeApplied=null;
            SubtitleText.Text      = "Driver not responding";
            StatusDot.Fill         = Red;
            StatusLabel.Text       = "Lost";
            StatusLabel.Foreground = Red;
            return;
        }

        if(_driverSession!=s.driverSession || s.hookCalls<_bodyStayLastHookCalls) {
            _driverSession=s.driverSession;_runtimeApplied=null;_bodyStayApplied=false;
            App.Tracker?.Reconnect();
        }
        await ApplyRuntimeSettingsAsync();
        // A new driver session starts with default controls: re-apply the saved layout.
        if(_controlsSession!=s.driverSession && await RestoreControlsAsync()) {
            _controlsSession=s.driverSession;
            await RefreshButtonMapAsync();
        }
        // Always establish a standing reference, including a fresh installation.
        // Old RestoreStandingCalibrationV2 preferences do not gate setup.
        if(!s.floorCalibrated&&!_calibrating) {
            _calibrating=true;
            try {
                string restored=await SendFloorCommandAsync("RECALIBRATE");
                SetFloorState(restored=="OK"?"Standing calibration ready using the current floor":"Waiting for automatic standing calibration: "+restored);
            }finally{_calibrating=false;}
        } else SetFloorState(s.floorCalibrated?"Standing height held — manual poses remain available":
            "Automatic standing calibration pending");
        if (!_bodyStayApplied || s.hookCalls < _bodyStayLastHookCalls)
            await ApplyBodyStayAsync();
        _bodyStayLastHookCalls = s.hookCalls;
        _isRunning = s.running;

        // Status indicator
        var dot = s.running ? Green : Gray;
        StatusDot.Fill         = dot;
        StatusLabel.Text       = s.running ? "Running" : "Stopped";
        StatusLabel.Foreground = dot;
        SubtitleText.Text      = s.running
            ? "SteamVR Driver — Controllers active"
            : "Press ▶ Start to connect controllers";


        UpdateLiveTiles(s);

        // Start / Stop button
        ConnectBtn.Content = s.running ? "■  Stop controllers" : "▶  Start controllers";
        var connectStyle = (Style)FindResource(s.running ? "DangerButton" : "PrimaryButton");
        if (!ReferenceEquals(ConnectBtn.Style, connectStyle)) ConnectBtn.Style = connectStyle;

        // HMD full-screen overlay — no dismiss option
        bool hmdOk = s.hmdConnected;
        if (hmdOk)
        {
            HmdErrorOverlay.Visibility = Visibility.Collapsed;
        }
        else
        {
            bool posIsZero = s.hmdX == 0f && s.hmdY == 0f && s.hmdZ == 0f;
            HmdWarningDetail.Text = posIsZero
                ? "No VR headset was detected by SteamVR.\n\nPosition tracking will not work until a headset is connected.\n\nCheck cables, restart SteamVR, or verify headset drivers are installed."
                : "The headset was detected but tracking appears to be lost.\n\nCheck your play area and make sure nothing is blocking the sensors.";
            HmdErrorOverlay.Visibility = Visibility.Visible;
        }

        // HMD position diagnostic (shown in Settings panel)
        bool hmdZero = s.hmdX == 0f && s.hmdY == 0f && s.hmdZ == 0f;
        string trackerStatus = App.Tracker?.Status ?? "no tracker";
        HmdPosLabel.Text = hmdZero
            ? $"HMD pos: 0,0,0 — tracker: {trackerStatus}"
            : $"HMD pos: x={s.hmdX:F2} y={s.hmdY:F2} z={s.hmdZ:F2} — {trackerStatus}";
        HmdPosLabel.Foreground = hmdZero ? Red : B("MutedBrush");

        // Arm state diagnostic (shown in Settings panel)
        // Displayed regardless of HMD connection so values are visible
        // when tuning poses with an emulator or without a headset
        LeftArmLabel.Text  = $"Left arm:  az={s.lAz:F2}  el={s.lEl:F2}  reach={s.lReach:F2}" +
                             $"  yaw={s.lYaw:F2}  pitch={s.lPitch:F2}  roll={s.lRoll:F2}";
        RightArmLabel.Text = $"Right arm: az={s.rAz:F2}  el={s.rEl:F2}  reach={s.rReach:F2}" +
                             $"  yaw={s.rYaw:F2}  pitch={s.rPitch:F2}  roll={s.rRoll:F2}";
        RightArmLabel.Text += $"   fingers: L={(s.fingersL ? "OK" : "FAIL")} R={(s.fingersR ? "OK" : "FAIL")}" +
                              $"   skeleton: L={(s.skelLeft ? "OK" : "FAIL")} R={(s.skelRight ? "OK" : "FAIL")}" +
                              $"   haptic: L={(s.hapticL ? "OK" : "FAIL")} R={(s.hapticR ? "OK" : "FAIL")}" +
                              $"   look (driver hook): yaw={s.viewYaw:F2} pitch={s.viewPitch:F2}" +
                              $"\n   dll: {HmdTracker.DllStatus}   tracker: {App.Tracker?.Status ?? "none"}" +
                              $"\n   hook: calls={s.hookCalls} poseX={s.poseX:F3} poseY={s.poseY:F3} result={s.poseResult:F0}" +
                              $"\n   hmd move: ({s.hmdPosX:F2}, {s.hmdPosY:F2}, {s.hmdPosZ:F2})";


        // Initialise the vibration slider once from the driver's stored value
        if (!_vibSliderReady) {
            VibScaleSlider.Value = s.vibScale;
            _vibSliderReady = true;
        }


        if (_debugOn) await PullDriverLogAsync();
    }

    // ── Button handlers ───────────────────────────────────────────────────────
    private async void ConnectBtn_Click(object s, RoutedEventArgs e)
    {
        if (_isRunning) await DriverClient.StopAsync();
        else            await DriverClient.StartAsync();
        await PollAsync();
    }

    private async void ResetBtn_Click(object s, RoutedEventArgs e) =>
        await DriverClient.ResetAsync();

    
    // ── Controls ─────────────────────────────────────────────────────────────
    // Button indices match the driver's Btn enum; action ids match Act.
    private static readonly string[] kBtnNames =
        { "D-pad ↑", "D-pad ↓", "D-pad ←", "D-pad →",
          "L3 (left stick click)", "R3 (right stick click)", "Guide",
          "A", "B", "X", "Y",
          "LB (left bumper)", "RB (right bumper)",
          "LT (left trigger)", "RT (right trigger)",
          "View", "Menu" };
    private static readonly string[] kVrOutNames =
        { "Left trigger", "Right trigger", "Left grip", "Right grip",
          "Left A", "Left B", "Right A", "Right B",
          "Left system", "Right system" };
    private static readonly string[] kPressNames = { "Single press", "Double press", "Long press" };
    // One entry per driver action (Act), in order.
    private static readonly string[] kActionNames =
        { "— Nothing —",
          "Cycle left arm axis", "Cycle right arm axis",
          "Left stick: position ↔ thumbstick", "Right stick: position ↔ thumbstick",
          "Left stick → trackpad", "Right stick → trackpad",
          "Reset (active mode, or the hands)", "Toggle HMD look",
          "Toggle headpat",
          "Body reset / tracker disconnect",
          "Left stick click", "Right stick click",
          "Toggle HMD move", "Toggle tracker mode", "Toggle pose mode",
          "Next pose in bank A", "Next pose in bank B",
          "Save pose to bank A", "Save pose to bank B", "Delete recalled pose",
          "Lie down (tracker mode) / position lock", "Next tracker", "Left stick ↔ left foot",
          "VRChat camera shutter" };
    // When each action does something, shown under its dropdown.
    private static readonly string[] kActionHints =
        { "",
          "Position mode: next axis set for the left arm.",
          "Position mode: next axis set for the right arm.",
          "Also exits HMD move and left-foot posing, and leaves trackpad (Settings › Leaving a mode).",
          "Also exits HMD look and tracker mode, and leaves trackpad (Settings › Leaving a mode).",
          "Also exits HMD move or left-foot posing, straight into trackpad.",
          "Also exits HMD look or tracker mode, straight into trackpad.",
          "Resets what you are editing: HMD look/move axes, the selected tracker, or the hands. Exits pose mode.",
          "The right stick turns the head (R3: look ↔ bend).",
          "The same as the Guide button.",
          "Tracker mode: disconnect / reconnect trackers. Pose mode: save to bank B. Anywhere else (also in HMD move and look): body reset (body stays on; poses are kept; works upright and, with “Follow the head while reclining a little” on, up to 30° of recline or bend, also in the lie-down; not lying, turned to the side or during a short lean).",
          "Thumbstick / trackpad mode: clicks the left stick or pad.",
          "Thumbstick / trackpad mode: clicks the right stick or pad.",
          "The left stick moves the headset (L3: up-down → depth → lean).",
          "The right stick moves the trackers (R3: next axis set).",
          "Enables the pose buttons below.",
          "Pose mode only.", "Pose mode only.", "Pose mode only.", "Pose mode only.", "Pose mode only.",
          "Tracker mode: sit → lie down → turn over → stand (tracker offsets are kept). Outside every mode: freeze the sticks (position lock).",
          "Tracker mode: hips → chest → right foot. Takes the stick back from headpat.",
          "Tracker mode only.",
          "Needs the VRChat camera open." };

    private int[]? _binds, _vrOuts;          // last read from the driver
    private string? _controlsSession;       // driver session the saved layout was applied to
    private bool _buildingControls;

    private void CustomizeBtn_Click(object sender, RoutedEventArgs e) => NavControls.IsChecked = true;

    private async Task<bool> ReadControlsAsync()
    {
        var binds = await DriverClient.GetBindsAsync();
        var outs  = await DriverClient.GetVrOutsAsync();
        if (binds == null || outs == null) return false;
        _binds = binds; _vrOuts = outs;
        return true;
    }

    // Saved layout: the driver resets controls every SteamVR start, so the UI
    // stores the layout and applies it again to each new driver session.
    private async Task SaveControlsAsync()
    {
        if (!await ReadControlsAsync()) return;
        try {
            using var k = Registry.CurrentUser.CreateSubKey(RegKey);
            k.SetValue(RegControls, string.Join(" ", _binds!) + "|" + string.Join(" ", _vrOuts!));
        } catch { }
    }

    private static int[]? ParseInts(string text, int count, int min, int max)
    {
        var parts = text.Split(' ', StringSplitOptions.RemoveEmptyEntries);
        if (parts.Length != count) return null;
        var v = new int[count];
        for (int i = 0; i < count; i++)
            if (!int.TryParse(parts[i], System.Globalization.NumberStyles.Integer, Ci, out v[i]) || v[i] < min || v[i] > max)
                return null;
        return v;
    }

    // True when the driver answered (whether or not anything needed changing).
    private async Task<bool> RestoreControlsAsync()
    {
        string? saved = null;
        try { using var k = Registry.CurrentUser.OpenSubKey(RegKey); saved = k?.GetValue(RegControls) as string; } catch { }
        if (!await ReadControlsAsync()) return false;
        if (saved == null) return true;
        var halves = saved.Split('|');
        if (halves.Length != 2) return true;
        var binds = ParseInts(halves[0], 119, 0, kActionNames.Length - 1);
        var outs  = ParseInts(halves[1], 10, -1, 16);
        if (binds == null || outs == null) return true;
        for (int b = 0; b < 17; b++) if (binds[b] > 1) return true;          // per-mode flags are 0/1
        var cur = _binds!;
        for (int b = 0; b < 17; b++)
            if (cur[b] != binds[b]) await DriverClient.SetPerModeAsync(b, binds[b] == 1);
        for (int b = 0; b < 17; b++)
            for (int pr = 0; pr < 3; pr++)
                for (int cx = 0; cx < 2; cx++) {
                    int i = 17 + b * 6 + pr * 2 + cx;
                    if (cur[i] != binds[i]) await DriverClient.SetBindAsync(b, pr, cx, binds[i]);
                }
        bool outsDiffer = false;
        for (int o = 0; o < 10; o++) if (_vrOuts![o] != outs[o]) outsDiffer = true;
        if (outsDiffer) {
            // Clear first: a button can drive only one output at a time.
            for (int o = 0; o < 10; o++) await DriverClient.SetVrOutAsync(o, -1);
            for (int o = 0; o < 10; o++) if (outs[o] >= 0) await DriverClient.SetVrOutAsync(o, outs[o]);
        }
        await ReadControlsAsync();
        return true;
    }

    // Small UI helpers for code-built pages; resource references keep the
    // light / dark theme switch working.
    private TextBlock Txt(string text, string brush = "TextBrush", double size = 13, bool semi = false)
    {
        var t = new TextBlock { Text = text, FontSize = size, TextWrapping = TextWrapping.Wrap };
        if (semi) t.FontWeight = FontWeights.SemiBold;
        t.SetResourceReference(TextBlock.ForegroundProperty, brush);
        return t;
    }
    private Border CardBox(UIElement child)
    {
        var b = new Border { Child = child };
        b.SetResourceReference(StyleProperty, "Card");
        return b;
    }
    private TextBlock Overline(string text, Thickness margin)
    {
        var t = new TextBlock { Text = text, Margin = margin };
        t.SetResourceReference(StyleProperty, "Overline");
        return t;
    }

    private async Task BuildControlsPageAsync()
    {
        if (_buildingControls || ControlsHost == null) return;
        _buildingControls = true;
        try {
            ControlsHost.Children.Clear();
            if (!await ReadControlsAsync()) {
                ControlsHost.Children.Add(CardBox(Txt("Could not read the controls. Start SteamVR and the driver, then open this page again.", "MutedBrush")));
                return;
            }
            var binds = _binds!; var outs = _vrOuts!;

            // ── Intro + reset ──
            var intro = new Grid();
            intro.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            intro.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            var introText = new StackPanel();
            var introTitle = Txt("Your controls", "TextBrush", 15, true); introTitle.Margin = new Thickness(0, 0, 0, 4);
            introText.Children.Add(introTitle);
            introText.Children.Add(Txt("Changes apply immediately and are saved: they come back every time SteamVR starts. " +
                "A button can send a VR controller input and also run actions; press types are single, double (two quick presses) and long (hold).",
                "MutedBrush", 12.5));
            intro.Children.Add(introText);
            var reset = new Button { Content = "Reset to defaults", VerticalAlignment = VerticalAlignment.Top, Margin = new Thickness(16, 0, 0, 0) };
            reset.SetResourceReference(StyleProperty, "DangerButton");
            reset.Click += async (_, _) => {
                if (MessageBox.Show("Reset every button action and VR output back to the defaults?", "Reset controls",
                        MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return;
                await DriverClient.ResetControlsAsync();
                try { using var k = Registry.CurrentUser.CreateSubKey(RegKey); k.DeleteValue(RegControls, false); } catch { }
                await BuildControlsPageAsync();
                await RefreshButtonMapAsync();
            };
            Grid.SetColumn(reset, 1);
            intro.Children.Add(reset);
            ControlsHost.Children.Add(CardBox(intro));

            // ── VR outputs ──
            var srcNames = new List<string> { "— None —" };
            for (int i = 0; i < kBtnNames.Length; i++) srcNames.Add(i == 6 ? "Guide (not available)" : kBtnNames[i]);
            var outPanel = new StackPanel();
            var outTitle = Txt("VR controller inputs", "TextBrush", 15, true); outTitle.Margin = new Thickness(0, 0, 0, 4);
            outPanel.Children.Add(outTitle);
            outPanel.Children.Add(Txt("Which Xbox button presses each Index controller input. The stick click follows the stick's mode (thumbstick click or trackpad click) and is set with L3 / R3 below.",
                "MutedBrush", 12.5));
            var outGrid = new Grid { Margin = new Thickness(0, 12, 0, 0) };
            outGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            outGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(20) });
            outGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            var leftCol = new StackPanel(); var rightCol = new StackPanel();
            leftCol.Children.Add(Overline("LEFT CONTROLLER", new Thickness(0, 0, 0, 6)));
            rightCol.Children.Add(Overline("RIGHT CONTROLLER", new Thickness(0, 0, 0, 6)));
            int[] leftOuts = { 0, 2, 4, 5, 8 }, rightOuts = { 1, 3, 6, 7, 9 };
            void AddOutRow(StackPanel col, int o)
            {
                var row = new Grid { Margin = new Thickness(0, 3, 0, 3) };
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(110) });
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
                var lbl = Txt(kVrOutNames[o].Replace("Left ", "").Replace("Right ", ""), "MutedBrush", 12.5);
                lbl.VerticalAlignment = VerticalAlignment.Center;
                row.Children.Add(lbl);
                var combo = new ComboBox { ItemsSource = srcNames, SelectedIndex = outs[o] + 1 };
                int outIdx = o;
                combo.SelectionChanged += async (_, _) => {
                    if (_buildingControls || combo.SelectedIndex < 0) return;
                    int src = combo.SelectedIndex - 1;
                    if (src == 6) { combo.SelectedIndex = outs[outIdx] + 1; return; }   // Guide is headpat only
                    await DriverClient.SetVrOutAsync(outIdx, src);
                    await SaveControlsAsync();
                    await BuildControlsPageAsync();     // another output may have lost this button
                    await RefreshButtonMapAsync();
                };
                Grid.SetColumn(combo, 1);
                row.Children.Add(combo);
                col.Children.Add(row);
            }
            foreach (int o in leftOuts) AddOutRow(leftCol, o);
            foreach (int o in rightOuts) AddOutRow(rightCol, o);
            Grid.SetColumn(rightCol, 2);
            outGrid.Children.Add(leftCol); outGrid.Children.Add(rightCol);
            outPanel.Children.Add(outGrid);
            ControlsHost.Children.Add(CardBox(outPanel));

            // ── Built-in controls (not remappable) ──
            var fixedPanel = new StackPanel();
            var fixedTitle = Txt("Built-in controls", "TextBrush", 15, true); fixedTitle.Margin = new Thickness(0, 0, 0, 8);
            fixedPanel.Children.Add(fixedTitle);
            string[][] fixedRows = {
                new[] { "Guide", "Single press in VR: headpat" },
                new[] { "Hold D-pad ← + Y", "Master reset: every sub-mode of the active modes" },
                new[] { "R3 in HMD look", "Look ↔ bend" },
                new[] { "R3 in tracker mode", "Next axis set for the selected tracker" },
                new[] { "L3 in HMD move", "Up-down → depth → lean" },
                new[] { "L3 with left foot on", "Next axis set for the left foot" },
                new[] { "D-pad ↓ double in tracker mode", "Hip follow on / off" },
                new[] { "Both triggers double press", "Apply the camera pose (VRChat camera open)" },
                new[] { "Trackpad mode, push a stick", "Pick a gesture (when trackpad gestures are on)" },
            };
            foreach (var fr in fixedRows) {
                var row = new Grid { Margin = new Thickness(0, 3, 0, 3) };
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(240) });
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
                row.Children.Add(Txt(fr[0], "TextBrush", 12.5, true));
                var d = Txt(fr[1], "MutedBrush", 12.5); Grid.SetColumn(d, 1); row.Children.Add(d);
                fixedPanel.Children.Add(row);
            }
            ControlsHost.Children.Add(CardBox(fixedPanel));

            // ── Actions per button, grouped ──
            (string Title, int[] Buttons)[] groups = {
                ("FACE BUTTONS", new[] { 7, 8, 9, 10 }),
                ("D-PAD", new[] { 0, 1, 2, 3 }),
                ("STICK CLICKS", new[] { 4, 5 }),
                ("BUMPERS AND TRIGGERS", new[] { 11, 12, 13, 14 }),
                ("VIEW AND MENU", new[] { 15, 16 }),
            };
            foreach (var group in groups) {
                ControlsHost.Children.Add(Overline(group.Title, new Thickness(2, 8, 0, 8)));
                var grid = new UniformGrid { Columns = 2, Margin = new Thickness(0, 0, -14, 0) };
                foreach (int b in group.Buttons) {
                    var card = BuildButtonCard(b, binds, outs);
                    card.Margin = new Thickness(0, 0, 14, 14);
                    grid.Children.Add(card);
                }
                ControlsHost.Children.Add(grid);
            }
        } finally { _buildingControls = false; }
    }

    private Border BuildButtonCard(int b, int[] binds, int[] outs)
    {
        var panel = new StackPanel();
        var head = new DockPanel { Margin = new Thickness(0, 0, 0, 6) };
        // VR input this button also sends, if any
        var sends = new List<string>();
        for (int o = 0; o < outs.Length; o++) if (outs[o] == b) sends.Add(kVrOutNames[o]);
        if (sends.Count > 0) {
            var chip = new Border { CornerRadius = new CornerRadius(8), Padding = new Thickness(8, 1, 8, 2), VerticalAlignment = VerticalAlignment.Center };
            chip.SetResourceReference(Border.BackgroundProperty, "AccentSoftBrush");
            var ct = Txt("Sends " + string.Join(", ", sends), "AccentBrush", 11, true);
            ct.TextWrapping = TextWrapping.NoWrap;
            chip.Child = ct;
            DockPanel.SetDock(chip, Dock.Right);
            head.Children.Add(chip);
        }
        head.Children.Add(Txt(kBtnNames[b], "TextBrush", 14, true));
        panel.Children.Add(head);

        var perMode = new CheckBox { Content = "Different actions in position mode", IsChecked = binds[b] == 1, Margin = new Thickness(0, 2, 0, 6) };
        panel.Children.Add(perMode);
        var rows = new StackPanel();
        panel.Children.Add(rows);

        void Rebuild()
        {
            rows.Children.Clear();
            bool split = perMode.IsChecked == true;
            for (int cx = 0; cx < (split ? 2 : 1); cx++) {
                if (split) rows.Children.Add(Overline(cx == 0 ? "POSITION MODE" : "THUMBSTICK / TRACKPAD MODE", new Thickness(0, 6, 0, 2)));
                for (int pr = 0; pr < 3; pr++) rows.Children.Add(BuildActionRow(b, pr, cx));
            }
        }
        perMode.Checked += async (_, _) => { await DriverClient.SetPerModeAsync(b, true); if (_binds != null) _binds[b] = 1; Rebuild(); await SaveControlsAsync(); await RefreshButtonMapAsync(); };
        perMode.Unchecked += async (_, _) => { await DriverClient.SetPerModeAsync(b, false); if (_binds != null) _binds[b] = 0; Rebuild(); await SaveControlsAsync(); await RefreshButtonMapAsync(); };
        Rebuild();

        if (b == 13 || b == 14 || b == 11 || b == 12)
            panel.Children.Add(Txt("Actions here also fire whenever you use this trigger or grip.", "WarningBrush", 11.5));
        return CardBox(panel);
    }

    private FrameworkElement BuildActionRow(int b, int pr, int cx)
    {
        int idx = 17 + b * 6 + pr * 2 + cx;
        int cur = _binds != null && idx < _binds.Length ? _binds[idx] : 0;
        var wrap = new StackPanel { Margin = new Thickness(0, 3, 0, 3) };
        var row = new Grid();
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(96) });
        row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var lbl = Txt(kPressNames[pr], "MutedBrush", 12.5); lbl.VerticalAlignment = VerticalAlignment.Center;
        row.Children.Add(lbl);
        var combo = new ComboBox { ItemsSource = kActionNames, SelectedIndex = cur >= 0 && cur < kActionNames.Length ? cur : 0 };
        Grid.SetColumn(combo, 1);
        row.Children.Add(combo);
        wrap.Children.Add(row);
        var hint = Txt(kActionHints[combo.SelectedIndex], "SubtleBrush", 11.5);
        hint.Margin = new Thickness(96, 2, 0, 0);
        hint.Visibility = hint.Text.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        wrap.Children.Add(hint);
        combo.SelectionChanged += async (_, _) => {
            if (combo.SelectedIndex < 0) return;
            int a = combo.SelectedIndex;
            hint.Text = kActionHints[a];
            hint.Visibility = hint.Text.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
            await DriverClient.SetBindAsync(b, pr, cx, a);
            if (_binds != null && idx < _binds.Length) _binds[idx] = a;
            await SaveControlsAsync();
            await RefreshButtonMapAsync();
        };
        return wrap;
    }

    // ── Dashboard: button map read from the driver ────────────────────────────
    private async Task RefreshButtonMapAsync()
    {
        if (ButtonMapGrid == null) return;
        if (!await ReadControlsAsync()) {
            ButtonMapGrid.Children.Clear(); ButtonMapGrid.RowDefinitions.Clear();
            ButtonMapEmpty.Visibility = Visibility.Visible;
            return;
        }
        ButtonMapEmpty.Visibility = Visibility.Collapsed;
        var binds = _binds!; var outs = _vrOuts!;
        ButtonMapGrid.Children.Clear(); ButtonMapGrid.RowDefinitions.Clear(); ButtonMapGrid.ColumnDefinitions.Clear();
        ButtonMapGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(150) });
        ButtonMapGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        int r = 0;
        void Add(string name, string what)
        {
            ButtonMapGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            var n = Txt(name, "TextBrush", 12.5, true); n.Margin = new Thickness(0, 4, 8, 4);
            var w = Txt(what, "MutedBrush", 12.5); w.Margin = new Thickness(0, 4, 0, 4);
            Grid.SetRow(n, r); Grid.SetRow(w, r); Grid.SetColumn(w, 1);
            ButtonMapGrid.Children.Add(n); ButtonMapGrid.Children.Add(w);
            r++;
        }
        int[] order = { 7, 8, 9, 10, 0, 1, 2, 3, 4, 5, 11, 12, 13, 14, 15, 16 };
        foreach (int b in order) {
            var parts = new List<string>();
            for (int o = 0; o < outs.Length; o++) if (outs[o] == b) parts.Add(kVrOutNames[o]);
            bool split = binds[b] == 1;
            for (int cx = 0; cx < (split ? 2 : 1); cx++) {
                var acts = new List<string>();
                for (int pr = 0; pr < 3; pr++) {
                    int a = binds[17 + b * 6 + pr * 2 + cx];
                    if (a > 0 && a < kActionNames.Length) acts.Add((pr == 0 ? "" : pr == 1 ? "double: " : "long: ") + kActionNames[a]);
                }
                if (acts.Count > 0) parts.Add((split ? (cx == 0 ? "Position — " : "Thumbstick / trackpad — ") : "") + string.Join(" · ", acts));
            }
            Add(kBtnNames[b], parts.Count == 0 ? "—" : string.Join("\n", parts));
        }
        Add("Guide", "Single press in VR: headpat");
        Add("D-pad ← + Y (hold)", "Master reset");
    }

    // ── Dashboard: live status tiles ──────────────────────────────────────────
    private sealed class LiveTile
    {
        public Border Root = null!;
        public Border PillBox = null!;
        public TextBlock Pill = null!;
        public readonly List<TextBlock> Values = new();
    }
    private readonly Dictionary<string, LiveTile> _tiles = new();
    private string _handModel = "—";

    private void BuildLiveTiles()
    {
        if (LiveGrid == null || _tiles.Count > 0) return;
        AddTile("left",    "Left stick",   "", "Used by", "Arm axis");
        AddTile("right",   "Right stick",  "", "Used by", "Arm axis", "Position lock");
        AddTile("headpat", "Headpat",      "", "Right stick", "Right gesture");
        AddTile("look",    "HMD look",     "", "Right stick", "Sub-mode (R3)", "Yaw", "Pitch", "Bend");
        AddTile("move",    "HMD move",     "", "Left stick", "Sub-mode (L3)", "Offset", "Recline");
        AddTile("tracker", "Tracker mode", "", "Right stick", "Axis (R3)", "Left foot", "Trackers", "Floor pose", "Hip follow");
        AddTile("hands",   "Hands",        "", "Left gesture", "Right gesture", "Trackpad gestures", "Hand model");
        AddTile("pose",    "Pose mode",    "", "Bank A (X)", "Bank B (D-pad →)", "Saved");
        AddTile("options", "Options",      "", "Exclusive modes", "Leaving a mode", "Calibration", "Controllers");
    }

    private void FitLiveGrid()
    {
        if (LiveGrid == null || DashboardRoot == null) return;
        double w = DashboardRoot.ActualWidth > 0 ? DashboardRoot.ActualWidth : ActualWidth - 300;
        LiveGrid.Columns = w >= 820 ? 3 : 2;
    }

    private void AddTile(string key, string title, string icon, params string[] rows)
    {
        var t = new LiveTile();
        var root = new Border { Margin = new Thickness(0, 0, 10, 10), Padding = new Thickness(14, 12, 14, 12),
                                CornerRadius = new CornerRadius(12), BorderThickness = new Thickness(1) };
        root.SetResourceReference(Border.BackgroundProperty, "SurfaceBrush");
        root.SetResourceReference(Border.BorderBrushProperty, "LineBrush");
        var sp = new StackPanel();
        var head = new DockPanel { Margin = new Thickness(0, 0, 0, 8), LastChildFill = true };
        var pillBox = new Border { CornerRadius = new CornerRadius(8), Padding = new Thickness(8, 1, 8, 2), VerticalAlignment = VerticalAlignment.Center };
        var pill = new TextBlock { FontSize = 11, FontWeight = FontWeights.SemiBold, Text = "—" };
        pillBox.Child = pill;
        DockPanel.SetDock(pillBox, Dock.Right);
        head.Children.Add(pillBox);
        var ic = new TextBlock { Text = icon, FontSize = 14, Margin = new Thickness(0, 0, 8, 0), VerticalAlignment = VerticalAlignment.Center };
        ic.SetResourceReference(StyleProperty, "Icon");
        ic.SetResourceReference(TextBlock.ForegroundProperty, "MutedBrush");
        DockPanel.SetDock(ic, Dock.Left);
        head.Children.Add(ic);
        var tt = Txt(title, "TextBrush", 13.5, true);
        tt.TextWrapping = TextWrapping.NoWrap; tt.TextTrimming = TextTrimming.CharacterEllipsis;
        tt.VerticalAlignment = VerticalAlignment.Center;
        head.Children.Add(tt);
        sp.Children.Add(head);
        foreach (var r in rows) {
            var g = new Grid { Margin = new Thickness(0, 2, 0, 2) };
            g.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            g.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            var l = Txt(r, "MutedBrush", 12); l.TextWrapping = TextWrapping.NoWrap; l.Margin = new Thickness(0, 0, 10, 0);
            var v = Txt("—", "TextBrush", 12); v.TextAlignment = TextAlignment.Right; v.FontWeight = FontWeights.Medium;
            Grid.SetColumn(v, 1);
            g.Children.Add(l); g.Children.Add(v);
            sp.Children.Add(g);
            t.Values.Add(v);
        }
        root.Child = sp;
        t.Root = root; t.PillBox = pillBox; t.Pill = pill;
        _tiles[key] = t;
        LiveGrid.Children.Add(root);
    }

    // tone: "on" (accent), "off" (grey), "info" (blue), "warn" (amber)
    private void SetTile(string key, string pill, string tone, params string[] values)
    {
        if (!_tiles.TryGetValue(key, out var t)) return;
        t.Pill.Text = pill;
        string fg = tone switch { "on" => "AccentBrush", "info" => "InfoBrush", "warn" => "WarningBrush", _ => "SubtleBrush" };
        string bg = tone == "on" ? "AccentSoftBrush" : "Surface2Brush";
        t.Pill.SetResourceReference(TextBlock.ForegroundProperty, fg);
        t.PillBox.SetResourceReference(Border.BackgroundProperty, bg);
        t.Root.SetResourceReference(Border.BorderBrushProperty, tone == "on" ? "AccentBrush" : "LineBrush");
        for (int i = 0; i < t.Values.Count; i++) t.Values[i].Text = i < values.Length ? values[i] : "—";
    }

    private static readonly string[] kStickModeNames = { "Position", "Thumbstick", "Trackpad" };
    private static readonly string[] kArmAxisNames = { "↑ Y · → X", "↑ Z · → roll", "↑ pitch · → yaw" };
    // Internal gesture ids (controller_device.h) → name (VRChat gesture number)
    private static readonly string[] kGestureNames =
        { "Neutral (0)", "Fist (1)", "Open (2)", "Hand gun (6)", "Victory (4)", "Point (3)", "Rock'n'roll (5)", "Thumbs up (7)" };
    private static readonly string[] kTrackerNames = { "Hips", "Chest", "Right foot" };
    private static readonly string[][] kTrackerAxes = {
        new[] { "→ X · ↑ Z", "→ yaw · ↑ Y", "→ roll · ↑ pitch" },                       // hips
        new[] { "→ roll · ↑ pitch", "→ yaw · ↑ Y", "→ X · ↑ Z" },                       // chest
        new[] { "→ X · ↑ Y", "→ roll · ↑ Z", "→ yaw · ↑ pitch", "Knee (swivel + bend)" } // feet
    };
    private static readonly string[] kMoveSubNames = { "↑ up / down", "↑ forward / back", "Lean (↑ recline · → flip)" };

    private static string Pick(string[] names, int i) => i >= 0 && i < names.Length ? names[i] : "—";
    private static string OnOff(bool on) => on ? "On" : "Off";
    private static string Deg(float rad) => (rad * 180.0 / Math.PI).ToString("0", Ci) + "°";

    private void UpdateLiveTiles(DriverStatus s)
    {
        if (_tiles.Count == 0) return;
        int lEff = s.leftStick >= 0 ? s.leftStick : s.globalMode;
        int rEff = s.rightStick >= 0 ? s.rightStick : s.globalMode;
        int owner = s.rightOwner;   // 0 none, 1 headpat, 2 tracker, 3 look

        string leftUser = s.hmdMoveOwnsLeft ? "HMD move" : s.fbtLeftFoot ? "Left foot" : "Arm & controller";
        SetTile("left", Pick(kStickModeNames, lEff), s.hmdMoveOwnsLeft || s.fbtLeftFoot ? "on" : "info",
            leftUser,
            lEff == 0 && !s.hmdMoveOwnsLeft && !s.fbtLeftFoot ? Pick(kArmAxisNames, s.leftAxis) : "—");

        string rightUser = owner switch { 3 => "HMD look", 2 => "Tracker mode", 1 => "Headpat hand", _ => "Arm & controller" };
        SetTile("right", Pick(kStickModeNames, rEff), owner != 0 ? "on" : "info",
            rightUser,
            rEff == 0 && (owner == 0 || owner == 1) ? Pick(kArmAxisNames, s.rightAxis) : "—",
            OnOff(s.thumbFreeze));

        string other = owner == 2 ? "Tracker mode has it" : owner == 3 ? "HMD look has it" : "—";
        SetTile("headpat", s.headpatActive ? "On" : "Off", s.headpatActive ? "on" : "off",
            s.headpatActive ? (owner == 1 ? "Has the stick" : other) : "—",
            Pick(kGestureNames, s.gestureR));

        SetTile("look", s.hmdLookActive ? "On" : "Off", s.hmdLookActive ? "on" : "off",
            s.hmdLookActive ? (owner == 3 ? "Has the stick" : "Headpat has it") : "—",
            s.hmdLookSub == 1 ? "Bend" : "Look (yaw + pitch)",
            Deg(s.viewYaw), Deg(s.viewPitch), s.bendVal.ToString("0.00", Ci));

        string moveState = s.hmdMoveOwnsLeft ? "On" : s.hmdMoveActive ? "Held" : "Off";
        SetTile("move", moveState, s.hmdMoveOwnsLeft ? "on" : s.hmdMoveActive ? "info" : "off",
            s.hmdMoveOwnsLeft ? "Has the stick" : s.hmdMoveActive ? "Released (long D-pad ← takes it)" : "—",
            Pick(kMoveSubNames, s.leanSub),
            $"{s.hmdPosX.ToString("0.00", Ci)}, {s.hmdPosY.ToString("0.00", Ci)}, {s.hmdPosZ.ToString("0.00", Ci)} m",
            s.leanVal.ToString("0.00", Ci));

        int sel = s.fbtSel is >= 0 and <= 2 ? s.fbtSel : 0;
        string trkStick = !s.fbtActive ? "—"
            : Pick(kTrackerNames, sel) + (owner == 2 ? "" : owner == 1 ? " (headpat has the stick)" : " (HMD look has the stick)");
        string lie = s.snapStep == 0 ? "Standing" : s.snapProne ? "Face down" : s.leanVal > 0.5f ? "On your back" : "Sitting";
        SetTile("tracker", s.trackersOff ? "Trackers off" : s.fbtActive ? "On" : "Off",
            s.trackersOff ? "warn" : s.fbtActive ? "on" : "off",
            trkStick,
            s.fbtActive ? Pick(kTrackerAxes[sel], s.fbtAxisR) : "—",
            s.fbtLeftFoot ? "On · " + Pick(kTrackerAxes[2], s.fbtAxisL) : "Off",
            s.trackersOff ? "Disconnected" : "Connected",
            lie, OnOff(s.hipHeadXZFollow));

        bool fingers = FingerTrackCheck?.IsChecked == true;
        bool pad = TrackpadGestCheck?.IsChecked == true;
        SetTile("hands", fingers ? "Fingers on" : "Fingers off", fingers ? "on" : "off",
            Pick(kGestureNames, s.gestureL), Pick(kGestureNames, s.gestureR),
            (!pad ? "Off" : StickyGestCheck?.IsChecked == true ? "On · sticky" : "On · while held")
                + (StaticGestCheck?.IsChecked == true ? " · static" : ""),
            _handModel);

        static int Count(int mask) { int n = 0; for (int i = 0; i < 5; i++) if ((mask & (1 << i)) != 0) n++; return n; }
        SetTile("pose", s.poseMode ? "On" : "Off", s.poseMode ? "on" : "off",
            s.poseA >= 0 ? $"Slot {s.poseA + 1}" : "—",
            s.poseB >= 0 ? $"Slot {s.poseB + 1}" : "—",
            $"A {Count(s.poseUsedA)}/5 · B {Count(s.poseUsedB)}/5");

        SetTile("options", s.running ? "Running" : "Stopped", s.running ? "info" : "warn",
            OnOff(s.modeExcl),
            Pick(kExitStickNames, s.exitStick),
            s.floorCalibrated ? "Held" : "Pending",
            s.paused ? "Paused" : s.running ? "Active" : "Stopped");
    }

    private bool _vibSliderReady = false;
    private System.Windows.Threading.DispatcherTimer? _vibPreviewTimer;
    private async void VibScaleSlider_ValueChanged(object sender,
        System.Windows.RoutedPropertyChangedEventArgs<double> e)
    {
        if (VibScaleLabel == null) return; // fires during XAML load
        int pct = (int)e.NewValue;
        VibScaleLabel.Text = $"{pct}%";
        // Always push the value to the driver -- even if status polling has
        // not initialised the slider yet, the user's intent should apply.
        await DriverClient.SetVibScaleAsync(pct);
        if (!_vibSliderReady) return;

        // Fire a preview pulse 250 ms after the user stops moving the slider,
        // so they immediately feel the new strength without buzzing on every tick
        _vibPreviewTimer ??= new System.Windows.Threading.DispatcherTimer {
            Interval = TimeSpan.FromMilliseconds(250)
        };
        _vibPreviewTimer.Stop();
        _vibPreviewTimer.Tick -= VibPreviewTimer_Tick;
        _vibPreviewTimer.Tick += VibPreviewTimer_Tick;
        _vibPreviewTimer.Start();
    }
    private async void VibPreviewTimer_Tick(object? sender, EventArgs e)
    {
        _vibPreviewTimer?.Stop();
        await DriverClient.VibrateAsync();
    }

    private async void VibrateBtn_Click(object s, RoutedEventArgs e)
    {
        await DriverClient.VibrateAsync();
        HapticResultLabel.Text       = "🎮 XInput fired — did you feel it?";
        HapticResultLabel.Foreground = Green;
    }

    private async void VibrateLeftBtn_Click(object s, RoutedEventArgs e)
    {
        await DriverClient.VibrateLeftAsync();
        HapticResultLabel.Text       = "◀ Left motor only fired — did you feel it?";
        HapticResultLabel.Foreground = Green;
    }

    private async void VibrateRightBtn_Click(object s, RoutedEventArgs e)
    {
        await DriverClient.VibrateRightAsync();
        HapticResultLabel.Text       = "Right motor only fired ▶ — did you feel it? " +
                                        "If nothing at all, even alone, this controller " +
                                        "likely has no second motor.";
        HapticResultLabel.Foreground = Green;
    }

    private async void HapticTestBtn_Click(object s, RoutedEventArgs e)
    {
        var st = await DriverClient.GetStatusAsync();
        if (st == null) return;
        if (st.totalEvents == 0)
        {
            HapticResultLabel.Text       = $"⚠ 0 total VR events — PollNextEvent is empty";
            HapticResultLabel.Foreground = Red;
        }
        else if (st.hapticCount == 0)
        {
            HapticResultLabel.Text       = $"📡 {st.totalEvents} events, 0 haptic — trigger in-game";
            HapticResultLabel.Foreground = Orange;
        }
        else
        {
            HapticResultLabel.Text       = $"✓ Pipeline OK — haptic events: {st.hapticCount}";
            HapticResultLabel.Foreground = Green;
        }
    }

    protected override void OnClosed(EventArgs e)
    {
        ShutdownInput();
        _poll.Stop();
        SystemEvents.UserPreferenceChanged -= OnSystemPreferenceChanged;
        DriverClient.Exchanged -= OnDriverExchange;
        // Disconnect controllers when UI closes
        _ = DriverClient.StopAsync();
        base.OnClosed(e);
    }
}
