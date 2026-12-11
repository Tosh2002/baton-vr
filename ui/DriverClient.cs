using System;
using System.Globalization;
using System.IO;
using System.IO.Pipes;
using System.Text;
using System.Text.Json;
using System.Threading.Tasks;

namespace BatonVR;

public static class DriverClient
{
    private const string PipeName  = "BatonVRDriver";
    private const int    TimeoutMs = 1000;

    // Raised after every request/response (response null = no reply). Used by
    // the Developer console; handlers must be cheap and thread-safe.
    public static event Action<string, string?>? Exchanged;

    public static async Task<string?> SendAsync(string command)
    {
        var response = await SendCoreAsync(command).ConfigureAwait(false);
        try { Exchanged?.Invoke(command, response); } catch { }
        return response;
    }

    private static async Task<string?> SendCoreAsync(string command)
    {
        try
        {
            using var pipe = new NamedPipeClientStream(
                ".", PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
            await pipe.ConnectAsync(TimeoutMs).ConfigureAwait(false);
            using var w = new StreamWriter(pipe, Encoding.ASCII, leaveOpen: true) { AutoFlush = true };
            using var r = new StreamReader(pipe, Encoding.ASCII, leaveOpen: true);
            await w.WriteLineAsync(command).ConfigureAwait(false);
            await pipe.FlushAsync().ConfigureAwait(false);
            return await r.ReadLineAsync().WaitAsync(TimeSpan.FromMilliseconds(TimeoutMs)).ConfigureAwait(false);
        }
        catch (Exception ex)
        {
            System.Diagnostics.Debug.WriteLine($"Pipe [{command}]: {ex.Message}");
            return null;
        }
    }

    public static async Task SendHmdPoseAsync(float x, float y, float z, float yaw)
    {
        try
        {
            using var pipe = new NamedPipeClientStream(
                ".", PipeName, PipeDirection.Out, PipeOptions.Asynchronous);
            await pipe.ConnectAsync(200).ConfigureAwait(false);
            var bytes = Encoding.ASCII.GetBytes(
                string.Format(CultureInfo.InvariantCulture,
                    "HMDPOS {0:F4} {1:F4} {2:F4} {3:F4}\n", x, y, z, yaw));
            await pipe.WriteAsync(bytes).ConfigureAwait(false);
            await pipe.FlushAsync().ConfigureAwait(false);
        }
        catch { }
    }

    public static async Task<DriverStatus?> GetStatusAsync()
    {
        var raw = await SendAsync("STATUS").ConfigureAwait(false);
        if (raw == null) return null;
        try { return JsonSerializer.Deserialize<DriverStatus>(raw); }
        catch { return null; }
    }

    public static Task PauseAsync()              => SendAsync("PAUSE");
    public static Task ResumeAsync()             => SendAsync("RESUME");
    public static Task StopAsync()               => SendAsync("STOP");
    public static Task StartAsync()              => SendAsync("START");
    public static Task ResetAsync()              => SendAsync("RESET");
    public static Task VibrateAsync()            => SendAsync("VIBRATE");
    public static Task VibrateLeftAsync()         => SendAsync("VIBRATE_LEFT");
    public static Task SetFingerTrackingAsync(bool on) => SendAsync("FINGERTRACK " + (on ? "1" : "0"));
    public static Task SetTrackpadGesturesAsync(bool on) => SendAsync("TRACKPADGEST " + (on ? "1" : "0"));
    public static Task SetArmIdleAsync(bool on) => SendAsync("ARMIDLE " + (on ? "1" : "0"));
    public static Task SetIdleAmpAsync(float amp) => SendAsync("IDLEAMP " + amp.ToString(System.Globalization.CultureInfo.InvariantCulture));
    public static Task SetReclineFollowAsync(bool on) => SendAsync("RECLINEFOLLOW " + (on ? "1" : "0"));
    public static Task<string?> SetBodyStayAsync(bool enabled, int degrees) =>
        SendAsync($"BODYSTAY {(enabled ? 1 : 0)} {degrees.ToString(CultureInfo.InvariantCulture)}");
    public static Task SetModeExclusiveAsync(bool on) => SendAsync("MODEEXCL " + (on ? "1" : "0"));
    public static Task SetDefaultPoseAsync() => SendAsync("SETDEFAULTPOSE");
    public static Task ClearDefaultPoseAsync() => SendAsync("CLEARDEFAULTPOSE");
    public static Task SetCamPoseAsync() => SendAsync("SETCAMPOSE");
    public static Task ClearCamPoseAsync() => SendAsync("CLEARCAMPOSE");
    public static Task SavePoseAsync(int bank, int slot) => SendAsync($"SAVEPOSE {bank} {slot}");
    public static Task ClearPoseAsync(int bank, int slot) => SendAsync($"CLEARPOSE {bank} {slot}");
    public static Task VibrateRightAsync()        => SendAsync("VIBRATE_RIGHT");
    public static Task SetGlobalModeAsync(int m)    => SendAsync($"GLOBALMODE {m}");
    public static Task SetControllerAsync(int slot) => SendAsync($"SETCONTROLLER {slot}");
    public static Task SetVibScaleAsync(int percent)  => SendAsync($"VIBSCALE {percent}");
    public static Task SetBindAsync(int btn, int press, int ctx, int action)
        => SendAsync($"SETBIND {btn} {press} {ctx} {action}");
    public static Task SetPerModeAsync(int btn, bool perMode)
        => SendAsync($"SETPERMODE {btn} {(perMode ? 1 : 0)}");
    // Returns 15 perMode flags followed by 90 action ids
    // (index = 15 + b*6 + press*2 + ctx)
    public static async Task<int[]?> GetBindsAsync()
    {
        var raw = await SendAsync("GETBINDS").ConfigureAwait(false);
        if (raw == null) return null;
        try {
            var parts = raw.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            var vals  = new int[parts.Length];
            for (int i = 0; i < parts.Length; i++) vals[i] = int.Parse(parts[i]);
            return vals.Length == 119 ? vals : null;   // 17 flags + 17*6 actions
        } catch { return null; }
    }
    public static Task SetVrOutAsync(int output, int sourceBtn)
        => SendAsync($"SETVROUT {output} {sourceBtn}");
    public static Task ResetControlsAsync() => SendAsync("RESETCONTROLS");
    public static async Task<int[]?> GetVrOutsAsync()
    {
        var raw = await SendAsync("GETVROUTS").ConfigureAwait(false);
        if (raw == null) return null;
        try {
            var parts = raw.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            var vals  = new int[parts.Length];
            for (int i = 0; i < parts.Length; i++) vals[i] = int.Parse(parts[i]);
            return vals.Length == 10 ? vals : null;
        } catch { return null; }
    }
}

public record DriverStatus(
    string driverSession,
    bool floorCalibrated,
    float floorShiftY,
    bool  paused,
    bool  running,
    int   globalMode,
    int   leftAxis,
    int   rightAxis,
    bool  xbox,
    bool  leftOverride,
    bool  rightOverride,
    int   hapticCount,
    int   totalEvents,
    uint  leftIndex,
    uint  rightIndex,
    int   xInputIndex,
    bool  slot0,
    bool  slot1,
    bool  slot2,
    bool  slot3,
    float hmdX,
    float hmdY,
    float hmdZ,
    bool  hmdConnected,
    float viewPitch,
    float viewYaw,
    int   hookCalls,
    float poseX,
    float poseY,
    float poseResult,
    float hmdPosX,
    float hmdPosY,
    float hmdPosZ,
    bool  fingersL,
    bool  fingersR,
    bool  skelLeft,
    bool  skelRight,
    bool  hapticL,
    bool  hapticR,
    int   vibScale,
    float lAz,   float lEl,   float lReach, float lYaw,   float lPitch, float lRoll,
    float rAz,   float rEl,   float rReach, float rYaw,   float rPitch, float rRoll
)
{
    // Live mode state, as properties: System.Text.Json allows at most 64
    // constructor parameters. Older drivers leave these at their defaults.
    public bool thumbFreeze { get; init; }
    public bool hipHeadXZFollow { get; init; }
    public int fbtSel { get; init; }
    public int fbtAxisR { get; init; }
    public float leanVal { get; init; }
    public int leanSub { get; init; }
    public bool hmdMoveActive { get; init; }
    public bool hmdMoveOwnsLeft { get; init; }
    public bool hmdLookActive { get; init; }
    public int hmdLookSub { get; init; }
    public float bendVal { get; init; }
    public bool headpatActive { get; init; }
    public int rightOwner { get; init; }
    public bool fbtActive { get; init; }
    public int fbtAxisL { get; init; }
    public bool fbtLeftFoot { get; init; }
    public bool trackersOff { get; init; }
    public bool poseMode { get; init; }
    public int poseA { get; init; } = -1;
    public int poseB { get; init; } = -1;
    public int poseUsedA { get; init; }
    public int poseUsedB { get; init; }
    public int gestureL { get; init; }
    public int gestureR { get; init; }
    public int leftStick { get; init; } = -1;
    public int rightStick { get; init; } = -1;
    public int snapStep { get; init; }
    public bool snapProne { get; init; }
    public int exitStick { get; init; }
    public bool modeExcl { get; init; } = true;
}
