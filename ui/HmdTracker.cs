using System;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;

namespace BatonVR;

// All native session access is serialized. No saved function pointer survives
// a token change, explicit reconnect, or prolonged loss of valid HMD poses.
public sealed class HmdTracker : IDisposable
{
    [DllImport("openvr_api.dll", CharSet=CharSet.Ansi, CallingConvention=CallingConvention.Cdecl)]
    static extern uint VR_InitInternal2(ref int error, int type, string startup);
    [DllImport("openvr_api.dll", CallingConvention=CallingConvention.Cdecl, EntryPoint="VR_InitInternal")]
    static extern uint VR_InitInternal_Legacy(ref int error,int type);
    [DllImport("openvr_api.dll", CallingConvention=CallingConvention.Cdecl)]
    static extern uint VR_GetInitToken();
    [DllImport("openvr_api.dll", CallingConvention=CallingConvention.Cdecl)]
    static extern void VR_ShutdownInternal();
    [DllImport("openvr_api.dll", CharSet=CharSet.Ansi, CallingConvention=CallingConvention.Cdecl)]
    static extern IntPtr VR_GetGenericInterface(string version,ref int error);
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr LoadLibraryW(string path);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate void GetPosesFn(int origin,float prediction,IntPtr poses,uint count);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetDeviceClassFn(uint device);
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate Matrix34 GetRawToStandingFn();
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetCalibrationStateFn();

    [StructLayout(LayoutKind.Sequential)]
    public struct Matrix34 {
        public float m00,m01,m02,m03,m10,m11,m12,m13,m20,m21,m22,m23;
    }
    [StructLayout(LayoutKind.Sequential,Pack=4)]
    struct Pose {
        public float m00,m01,m02,m03,m10,m11,m12,m13,m20,m21,m22,m23;
        public float vx,vy,vz,avx,avy,avz;
        public int result;
        public byte valid,connected;
        public short pad;
    }
    public readonly record struct FloorPlane(float X,float Y,float Z,float D);
    readonly object _gate=new();
    readonly CancellationTokenSource _cts=new();
    bool _initialized, _disposed;
    uint _token;
    int _missing;
    GetPosesFn? _getPoses;
    GetDeviceClassFn? _getClass;
    GetRawToStandingFn? _rawToStanding;
    GetCalibrationStateFn? _calibrationState;
    public string Status {get;private set;}="Not started";
    public string PitchStatus => "driver hook";
    public string ChapStatus {get;private set;}="not bound";
    public static string DllStatus {get;private set;}="not attempted";
    static bool _dllPrepared;

    static T ReadSlot<T>(IntPtr table,int slot) where T:Delegate =>
        Marshal.GetDelegateForFunctionPointer<T>(Marshal.ReadIntPtr(table,slot*IntPtr.Size));
    static void PrepareDll() {
        if(_dllPrepared)return;
        _dllPrepared=true;
        string path=System.IO.Path.Combine(AppContext.BaseDirectory,"openvr_api.dll");
        if(System.IO.File.Exists(path))
            DllStatus=LoadLibraryW(path)!=IntPtr.Zero?"loaded from app dir":$"LoadLibrary failed ({Marshal.GetLastWin32Error()})";
        else DllStatus="not in app dir, using search path";
    }
    void ResetSession() {
        bool wasInitialized=_initialized;
        _initialized=false;_getPoses=null;_getClass=null;_rawToStanding=null;_calibrationState=null;
        _missing=0;ChapStatus="waiting for live floor";
        if(wasInitialized)try{VR_ShutdownInternal();}catch{}
    }
    public void Reconnect() {lock(_gate){ResetSession();}}
    // SteamVR's server process. We only ever connect while it runs, and only as a
    // BACKGROUND application: any other application type (Overlay, Utility, Scene) makes
    // OpenVR start SteamVR itself, which reopened SteamVR every time the user closed it.
    // Asked at most once a second (the tracking loop runs every 50 ms).
    static long _serverCheckedAt;
    static bool _serverRunning;
    static bool SteamVRServerRunning() {
        long t=Environment.TickCount64;
        if(_serverCheckedAt!=0&&t-_serverCheckedAt<1000)return _serverRunning;
        _serverCheckedAt=t;
        try{var p=System.Diagnostics.Process.GetProcessesByName("vrserver");_serverRunning=p.Length>0;foreach(var x in p)x.Dispose();}
        catch{_serverRunning=false;}
        return _serverRunning;
    }
    bool TryInit() {
        if(_disposed)return false;
        try {
            if(!SteamVRServerRunning()) {
                if(_initialized)ResetSession();   // SteamVR closed: let go of it at once
                Status="Waiting for SteamVR";
                return false;
            }
            PrepareDll();
            if(_initialized) {
                if(VR_GetInitToken()==_token)return true;
                ResetSession();
            }
            foreach(int app in new[]{3}) {      // 3 = VRApplication_Background: never starts SteamVR
                int error=0;
                try{_token=VR_InitInternal2(ref error,app,null!);}
                catch(EntryPointNotFoundException){_token=VR_InitInternal_Legacy(ref error,app);}
                if(error!=0){Status=$"VR_Init error {error}";continue;}
                // Verified against Valve v1.26.7 (_022) and v1.9.16 (_021).
                // _022 removed ResetSeatedZeroPose: class is slot 19, NOT 20.
                foreach(var binding in new[]{("FnTable:IVRSystem_022",13,19),("FnTable:IVRSystem_021",14,20)}) {
                    int e=0;IntPtr table=VR_GetGenericInterface(binding.Item1,ref e);
                    if(table==IntPtr.Zero||e!=0)continue;
                    _getPoses=ReadSlot<GetPosesFn>(table,11);
                    _getClass=ReadSlot<GetDeviceClassFn>(table,binding.Item3);
                    _rawToStanding=ReadSlot<GetRawToStandingFn>(table,binding.Item2);
                    _initialized=true;_token=VR_GetInitToken();
                    BindChaperone();Status="Connected: "+binding.Item1;return true;
                }
                VR_ShutdownInternal();Status="No supported IVRSystem interface";
            }
        } catch(Exception ex) {Status=ex.Message;ResetSession();}
        return false;
    }
    void BindChaperone() {
        if(_calibrationState!=null)return;
        foreach(string version in new[]{"FnTable:IVRChaperone_004","FnTable:IVRChaperone_003"}) {
            int error=0;IntPtr table=VR_GetGenericInterface(version,ref error);
            if(table!=IntPtr.Zero&&error==0) {
                _calibrationState=ReadSlot<GetCalibrationStateFn>(table,0);
                ChapStatus="live standing floor (read only)";return;
            }
        }
        ChapStatus="SteamVR room calibration unavailable";
    }
    public bool TryGetFloor(out FloorPlane floor,out string error) {
        lock(_gate) {
            floor=default;error="SteamVR is not ready";
            if(!TryInit()){error=Status;return false;}
            try {
                BindChaperone();
                if(_calibrationState==null){error=ChapStatus;return false;}
                int state=_calibrationState();
                if(state!=1){error=$"SteamVR room calibration is not ready (state {state}); check Room Setup";return false;}
                if(_rawToStanding==null){error="Live standing transform unavailable";return false;}
                // The Y row of raw->standing defines the full floor plane;
                // no working-copy Chaperone matrix or mixed-origin fallback.
                var m=_rawToStanding();
                double norm=m.m10*m.m10+m.m11*m.m11+m.m12*m.m12;
                if(!double.IsFinite(norm)||!float.IsFinite(m.m13)||Math.Abs(norm-1)>.01||m.m11<.98f) {
                    error="Invalid or tilted SteamVR floor; check Room Setup";return false;
                }
                floor=new(m.m10,m.m11,m.m12,m.m13);error="";return true;
            }catch(Exception ex){error=ex.Message;ResetSession();return false;}
        }
    }
    (float x,float y,float z,float yaw)? QueryPose() {
        if(_getPoses==null||_getClass==null)return null;
        // HMD is device zero. Never accept a controller as a replacement HMD.
        if(_getClass(0)!=1)return null;
        IntPtr buffer=Marshal.AllocHGlobal(Marshal.SizeOf<Pose>());
        try {
            _getPoses(2,0,buffer,1); // raw only; never mix in Standing coordinates
            var p=Marshal.PtrToStructure<Pose>(buffer);
            if(p.valid==0||p.connected==0||p.result!=200)return null;
            if(!float.IsFinite(p.m03)||!float.IsFinite(p.m13)||!float.IsFinite(p.m23))return null;
            return(p.m03,p.m13,p.m23,MathF.Atan2(p.m02,p.m22));
        }finally{Marshal.FreeHGlobal(buffer);}
    }
    public void StartTracking() {
        _=Task.Run(async()=>{
            while(!_cts.IsCancellationRequested) {
                (float x,float y,float z,float yaw)? pose=null;
                bool ready;
                lock(_gate) {
                    ready=TryInit();
                    if(ready)try {
                        pose=QueryPose();
                        if(pose.HasValue)_missing=0;
                        else if(++_missing>=40){Status="Tracking lost; reconnecting";ResetSession();ready=false;}
                    }catch(Exception ex){Status=ex.Message;ResetSession();ready=false;}
                }
                if(pose.HasValue)await DriverClient.SendHmdPoseAsync(pose.Value.x,pose.Value.y,pose.Value.z,pose.Value.yaw).ConfigureAwait(false);
                try{await Task.Delay(ready?50:2000,_cts.Token).ConfigureAwait(false);}
                catch(OperationCanceledException){return;}
            }
        });
    }
    public void InitHapticTest(){}
    public bool TriggerHapticOnControllers(uint l,uint r)=>false;
    public void Dispose(){_cts.Cancel();lock(_gate){_disposed=true;ResetSession();}}
}
