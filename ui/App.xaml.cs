using System;
using System.Diagnostics;
using System.Threading;
using System.Windows;

namespace BatonVR;

public partial class App : Application
{
    public static HmdTracker? Tracker { get; private set; }

    // True when the app should really quit instead of hiding in the notification area.
    public static bool Exiting { get; set; }

    // Why the app is closing, for ui.log.
    public static string ExitReason { get; set; } = "window closed";

    private static Mutex? _mutex;

    protected override void OnStartup(StartupEventArgs e)
    {
        // Elevated helper mode: "Restart controller…" relaunches us with admin rights
        // only for this. It restarts the given device nodes and exits.
        if (e.Args.Length == 2 && e.Args[0] == "--restart-controller")
        {
            bool ok = InputEngine.RestartDevices(e.Args[1].Replace('|', '\n'), out var error);
            if (!ok)
                MessageBox.Show("The controller could not be restarted.\n\n" + error +
                                "\n\nSwitch the controller off and on, or unplug and reconnect it.",
                                "Baton VR", MessageBoxButton.OK, MessageBoxImage.Warning);
            Shutdown(ok ? 0 : 1);
            return;
        }

        // Prevent more than one instance of the UI from running at a time
        // (A copy running as administrator owns a mutex a normal copy may not open: that
        // also means "already running". Two copies would both read the controller.)
        bool isNew;
        try { _mutex = new Mutex(true, "BatonVR_SingleInstance", out isNew); }
        catch (UnauthorizedAccessException) { isNew = false; }
        if (!isNew) { _mutex = null; UiLog.Write("Another Baton VR is already running; this copy exits"); Shutdown(); return; }

        // Never let one bad UI update close the app: VR controls depend on it running.
        DispatcherUnhandledException += (_, ex) =>
        {
            UiLog.Write("UI error (kept running): " + ex.Exception);
            ex.Handled = true;
        };
        AppDomain.CurrentDomain.UnhandledException += (_, ex) =>
            UiLog.Write("FATAL " + (ex.IsTerminating ? "(app ends) " : "") + ex.ExceptionObject);
        System.Threading.Tasks.TaskScheduler.UnobservedTaskException += (_, ex) =>
        {
            UiLog.Write("Background task error: " + ex.Exception);
            ex.SetObserved();
        };
        SessionEnding += (_, _) => ExitReason = "Windows is signing out / shutting down";
        UiLog.Write($"Start v{typeof(App).Assembly.GetName().Version} pid {Environment.ProcessId}");

        base.OnStartup(e);

        // Start the HMD tracker immediately. It retries internally until
        // SteamVR is available and keeps sending poses every 50 ms.
        Tracker = new HmdTracker();
        Tracker.StartTracking();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        if (_mutex != null) UiLog.Write($"Exit: {ExitReason} (code {e.ApplicationExitCode})");
        Tracker?.Dispose();
        try { _mutex?.ReleaseMutex(); } catch { }
        _mutex?.Dispose();
        base.OnExit(e);
    }
}
