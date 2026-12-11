<p align="center"><img src="baton.png" width="112" alt="Baton logo"></p>

<h1 align="center">Baton VR</h1>

<p align="center"><b>One stick, everything.</b><br>Full VR Knuckles controller emulation for people with limited hand and arm mobility, using a controller.</p>

[![Download](https://img.shields.io/github/v/release/Tosh2002/baton-vr?label=download&color=brightgreen)](https://github.com/Tosh2002/baton-vr/releases/latest)
[![Documentation](https://img.shields.io/badge/documentation-read-orange)](Documentation.md)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![GitHub Sponsors](https://img.shields.io/badge/Sponsor-%E2%9D%A4-pink?logo=github-sponsors)](https://github.com/sponsors/Tosh2002)

---

## Why I built this

I have DMD, a progressive muscle condition that means I have limited arm and hand movement and can't use VR Knuckles controllers like most people.

For years in VRChat I used a single Quest controller with constant struggle, unable to do basic things other players took for granted. In March 2026 I found Driver4VR, which lets you emulate two virtual HTC Wand controllers from a gamepad. It was a step forward. I could finally play more easily. But it had real limits. No full arm extension. No proper hand rotation. And still, I couldn't give headpats.

That might sound small. For me it isn't. Headpats are how I show affection, how I comfort people, how I express care. Everyone around me could reach out and touch someone naturally. I had to trigger an animation. It always felt like expressing love through a button press rather than a gesture.

So I built this.

---

## What it does

Baton VR gives people with limited hand or arm mobility everything two Valve Index (Knuckles) controllers can do, from one controller. You move each arm, reach out and pull back, and rotate each wrist with the sticks, and your fingers move with "finger tracking" as you touch the sticks and buttons.

It goes beyond the hands:
- **HMD look** turns and tilts your view without moving your head, for limited neck mobility or to avoid neck strain.
- **HMD move** moves your headset in VR, so you can lean, bend forward and even lie down while you stay seated in your wheelchair or chair.
- **Body trackers** let you control each part of your avatar's body: hips, chest, knees and feet. You can even dance a bit.
- **Headpat mode** reaches your hand out and gives a headpat with one button press, the thing that started all of this.

The result is a VR experience that feels like your own body moving, not a workaround.

Built by someone who needed it, because nothing good enough existed.

**If you use VR with limited hand, arm or neck mobility, or from a wheelchair, this was made for you.**

---

## What is Baton?

Baton is a family of software with one purpose: controlling everything with one controller. It has different parts, and they work together.

- **Baton VR** is the first part. It controls everything in VR: your hands, your view and your body.
- **Baton Desktop** (coming soon) lets you do everything on your PC with the same controller. Used with Baton VR, it also lets you use your PC while you're in VR.

---

## Download and install

**[Download the latest installer from Releases](https://github.com/Tosh2002/baton-vr/releases/latest)**

Run `Baton-VR-Setup-1.0.exe`. It will:
- Install Baton VR to `C:\Program Files\Baton VR`
- Install [HidHide](https://github.com/nefarius/HidHide) by Nefarius if it is missing. HidHide is required: it hides your controller from games while it drives VR
- Register the driver with SteamVR (start SteamVR once before installing)
- Move old copies of the driver out of SteamVR's drivers folder

If HidHide was just installed, restart Windows. Then connect your controller and start SteamVR. The Baton VR app opens with it.

The installer is not code-signed yet, so Windows may show "Windows protected your PC". Choose **More info**, then **Run anyway**.

**Requirements:**
- Windows 10 or 11, 64-bit
- SteamVR installed through Steam
- A controller. Xbox, PlayStation and Nintendo Switch controllers are fully supported. I use the 8BitDo Lite SE myself. If yours isn't supported, [open an issue](https://github.com/Tosh2002/baton-vr/issues) and I'll work on adding it.

**Uninstall:** Settings > Apps > Baton VR. It asks whether to delete your settings and saved poses too. HidHide stays installed, because other programs may use it; remove it separately if you want.

---

## Version 1.0

- Two virtual Valve Index (Knuckles) controllers, driven from one gamepad: arm position, reach and wrist rotation in three axis stages per hand, thumbstick and trackpad modes, finger tracking and hand shapes.
- Six virtual body trackers (hip, chest, feet, knees) with per-tracker axis stages, lie down, flip and hip-to-head following.
- HMD look and HMD move: turn, tilt, move, lean and recline your view with the sticks.
- Pose mode with two banks of saved poses, a VRChat camera pose, headpat, position lock.
- Xbox, PlayStation and Nintendo Switch controllers. On PlayStation the touchpad is split into the left and right trackpads.
- Every button is remappable from the app. The controller is hidden from other programs while it drives VR.
- Works with Baton Desktop (coming soon), a separate add-on that lets you use the same controller on your PC as an Xbox gamepad and keyboard and mouse.

**[Read the full documentation](Documentation.md)**: every control, every page of the app, and the VRChat settings. You can also [download it as a PDF](Documentation.pdf).

Developer documentation is coming soon.

---

## Source layout

```
baton-vr/
├── src/                    SteamVR driver (C++)
│   ├── input/              Input engine, loaded by the app (C++, SDL2)
│   └── Shared/             Headers shared by the driver, the input engine and Baton Desktop
├── ui/                     Companion app (C#, WPF, .NET 8)
├── resources/              SteamVR input profile for the virtual controllers
├── installer/              Installer (Inno Setup script and SteamVR registration helper)
├── docs/images/            Pictures used in the documentation
├── Documentation.md        User documentation: controls, the app, VRChat
├── Documentation.pdf       The same documentation as a PDF to download
├── baton.png               Logo, also shown in SteamVR's app list
├── Setup.cmd               Developer tool: build, make the installer, install (double-click)
├── THIRD_PARTY_NOTICES.txt Licences of the components we ship
├── CMakeLists.txt
├── driver.vrdrivermanifest
└── app.vrmanifest
```

---

## Build from source

Double-click `Setup.cmd` and choose:

1. **Build and install on this PC**
2. **Build the installer**, which creates `build\installer\Baton-VR-Setup-1.0.exe`
3. **Uninstall**

It installs any missing build tools with winget: Visual Studio 2022 Build Tools (C++), CMake and the .NET 8 SDK, plus Inno Setup 6 for option 2. It downloads the OpenVR SDK and SDL2 into `deps\`. The result is in `build\package` (laid out exactly as installed) and `build\installer`.

To build without Setup.cmd, see [Build without Setup.cmd](#build-without-setupcmd) at the end.

---

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Bug reports, pull requests, and accessibility feedback all welcome.

---

## Support this project

This software is free and open source. If it helps you or someone you know, consider supporting development.

Every contribution goes directly toward building the physical controller and expanding the accessibility suite.

**[Sponsor on GitHub](https://github.com/sponsors/Tosh2002)** · **[Support on Ko-fi](https://ko-fi.com/tosh2002)**

### Personal setup session

Help is always free: [open an issue](https://github.com/Tosh2002/baton-vr/issues) or email me (see Contact below). The session is for anyone who would rather have me set it up with them, step by step.

Over a one-on-one video call we install it, fit the controls to the way you can move, and learn it together. Includes one month of support afterwards.

**$99, or pay whatever you can.** Nobody who needs this should go without it because of money. If you can't pay anything, email me and we'll sort it out.

**[Book a session on Ko-fi](https://ko-fi.com/tosh2002)**

---

## Contact

Questions, want to help test, or need help setting it up? Email **tosh220022@gmail.com**. For bugs, please [open an issue](https://github.com/Tosh2002/baton-vr/issues) so others can find the answer too.

---

## License

[MIT](LICENSE), free to use, modify, and share.

---

## Build without Setup.cmd

You need:
- Visual Studio 2022 with the C++ desktop workload
- CMake 3.16 or newer
- the .NET 8 SDK
- the [OpenVR SDK](https://github.com/ValveSoftware/openvr/releases) (2.15.6)
- the [SDL2 VC development package](https://github.com/libsdl-org/SDL/releases) (2.32.10)

[HidHide](https://github.com/nefarius/HidHide) must be installed to use it.

From the source folder:

```
cmake -S . -B obj\cmake -A x64 -DOPENVR_SDK_PATH=<openvr> -DSDL2_PATH=<sdl2>
cmake --build obj\cmake --config Release
dotnet publish ui\BatonVR.csproj -c Release -r win-x64 --self-contained true -o <out>\ui
```

Use `obj\cmake` as the build folder, because the app's project file takes the input engine and SDL2.dll from `obj\cmake\Release`.

Then, in `<out>`:
- copy `<openvr>\bin\win64\openvr_api.dll` into `ui\`
- copy `obj\cmake\Release\driver_baton_vr.dll` into `bin\win64\`
- copy `resources\`, `driver.vrdrivermanifest`, `app.vrmanifest`, `icon.ico` and `baton.png` from the source folder

If Baton VR is already installed, uninstall it first (Settings > Apps), so only one copy is registered.

Register it with SteamVR, as yourself and not as administrator:

```
"<SteamVR>\bin\win64\vrpathreg.exe" adddriver <out>
```

The app opens when SteamVR starts. To remove it, run `vrpathreg.exe removedriver <out>`.
