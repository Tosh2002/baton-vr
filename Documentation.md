# Baton VR: User Documentation

Prefer a file to keep or print? [Download the PDF version](Documentation.pdf).

## Contents

- [**1. Default controls**](#1-default-controls)
  - [Xbox](#xbox)
  - [Nintendo Switch](#nintendo-switch)
  - [PlayStation](#playstation)
  - [1.1 Full button list](#11-full-button-list)
  - [1.2 Axes and all the different modes](#12-axes-and-all-the-different-modes)
    - [1.2.1 Default mode](#121-default-mode)
    - [1.2.2 Arms and wrist](#122-arms-and-wrist)
    - [1.2.3 Trackers](#123-trackers)
    - [1.2.4 HMD look](#124-hmd-look)
    - [1.2.5 Body reset](#125-body-reset)
    - [1.2.6 HMD move](#126-hmd-move)
    - [1.2.7 Pose mode](#127-pose-mode)
    - [1.2.8 Camera mode](#128-camera-mode)
  - [1.3 Integration with the Baton Desktop](#13-integration-with-the-baton-desktop)
    - [1.3.1 Modes after installing the add-on](#131-modes-after-installing-the-add-on)
    - [1.3.2 Default controls for switching](#132-default-controls-for-switching)
- [**The app**](#the-app)
  - [Layout](#layout)
  - [Dashboard](#dashboard)
  - [Controller](#controller)
    - [Active controller](#active-controller)
    - [Live input](#live-input)
    - [Hidden from other apps](#hidden-from-other-apps)
    - [Options](#options)
  - [PC games & desktop](#pc-games--desktop)
  - [Finger tracking](#finger-tracking)
  - [Movement](#movement)
  - [Body & calibration](#body--calibration)
  - [Poses & camera](#poses--camera)
  - [Haptics](#haptics)
  - [Settings](#settings)
  - [Developer](#developer)
  - [Controls (beta)](#controls-beta)
- [**VRChat**](#vrchat)
  - [Full-body calibration](#full-body-calibration)
  - [Finger tracking](#finger-tracking-1)
  - [Camera](#camera)

Baton VR registers two virtual Valve Knuckles controllers with SteamVR and drives them from a standard gamepad. It exists for people with limited hand and arm mobility. This document covers the [default controls](#1-default-controls) first, then [the app](#the-app), then the settings you need in [VRChat](#vrchat).

## 1. Default controls

The diagrams show the real top-view layout of each controller. Axis stages are described in [section 1.2](#12-axes-and-all-the-different-modes). The shortcuts for switching between VR, PC gamepad and keyboard & mouse are in [section 1.3](#13-integration-with-the-baton-desktop), because they need the Baton Desktop.

*Controller artwork: Gamepad-Asset-Pack by AL2009man (github.com/AL2009man/Gamepad-Asset-Pack), MIT licence. Xbox, Nintendo Switch and PlayStation names, logos and controller designs belong to their owners and appear here only to identify the controllers.*

### Xbox

![Xbox controller with the default Baton VR controls](docs/images/controller-xbox.png)

### Nintendo Switch

![Nintendo Switch controller with the default Baton VR controls](docs/images/controller-switch.png)

### PlayStation

![PlayStation controller with the default Baton VR controls](docs/images/controller-playstation.png)

On PlayStation neither stick has a trackpad mode. The split touchpad is the trackpad, and pressing it is the trackpad click, so the double click on the right-stick button and D-pad ← is not needed. L3 and R3 never act as a trackpad click. This can be changed in [Settings](#settings) (Use the touchpad as the trackpads).

### 1.1 Full button list

Names are Xbox names. Face buttons are matched by position: Y = Switch X = PlayStation △, B = Switch A = PlayStation ○, A = Switch B = PlayStation ✕, X = Switch Y = PlayStation □.

| **Button**  | **Press**                                                                                                                                                                                       | **Double click**                                  | **Hold**                                                                                  |
|-------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|---------------------------------------------------|-------------------------------------------------------------------------------------------|
| LT / RT     | Left / right trigger                                                                                                                                                                            | LT + RT together: camera mode                     |                                                                                           |
| LB / RB     | Left / right grip                                                                                                                                                                               |                                                   |                                                                                           |
| Y           | Reset the current axis of the active mode (arms if no mode is active)                                                                                                                           | Pose mode                                         | Tracker mode                                                                              |
| B           | Right stick: position ↔ thumbstick                                                                                                                                                              | Right trackpad (not on PlayStation)               | HMD look                                                                                  |
| A           | Right controller A button                                                                                                                                                                       |                                                   | Pose mode: Save pose, bank A                                                              |
| X           | Right controller B button. Pose mode: next pose, bank A                                                                                                                                         |                                                   |                                                                                           |
| D-pad ↑     | Left controller B button. Tracker mode: next tracker                                                                                                                                            | Tracker mode: both feet                           | Pose mode: delete recalled pose                                                           |
| D-pad ↓     | Tracker mode: sit → lie down → turn over → the pose before pressing the button ([floor poses](#xk_floor)). Otherwise: position lock                                                      | Camera shutter. Tracker mode: hip follow on / off | Body reset (Body stays on). Tracker mode: tracker disconnect Pose mode: Save pose, bank B |
| D-pad ←     | Left stick: position ↔ thumbstick. Tracker mode: left stick back to thumbstick                                                                                                                  | Left trackpad (not on PlayStation)                | HMD move                                                                                  |
| D-pad →     | Left controller A button. Pose mode: next pose, bank B                                                                                                                                          |                                                   |                                                                                           |
| L3 / R3     | Position mode: change arm axis. HMD move: L3 changes the axis. HMD look and tracker mode: R3 changes the axis. Thumbstick mode: stick click. Trackpad mode: trackpad click (not on PlayStation) |                                                   |                                                                                           |
| Left stick  | Position mode: moves the left arm. HMD move mode: moves the view                                                                                                                                |                                                   |                                                                                           |
| Right stick | Position mode: moves the right arm. HMD look mode: turns the view. Tracker mode: moves the trackers                                                                                             |                                                   |                                                                                           |
| View / Menu | Left / right system button                                                                                                                                                                      |                                                   |                                                                                           |
| Guide       | Headpat on / off                                                                                                                                                                                |                                                   |                                                                                           |
| D-pad ← + Y |                                                                                                                                                                                                 |                                                   | Master reset of the active mode                                                           |

### 1.2 Axes and all the different modes

Each mode that uses a stick has its own axis stages. A stage maps stick left/right and up/down to two axes. The right stick drives the arm, HMD look and the trackers. The left stick drives the left arm, HMD move and the left foot. L3 and R3 step through the stages of whatever the stick currently controls.

#### 1.2.1 Default mode

Default mode is where you are before HMD look, tracker mode or HMD move is entered. Each stick is in one of three modes: position, thumbstick or trackpad. The driver starts with both sticks in position mode, so the sticks move the arms.

Right stick: B switches position ↔ thumbstick. Double click B switches to trackpad.

Left stick: D-pad ← switches position ↔ thumbstick. Double click D-pad ← switches to trackpad.

In position mode, L3 / R3 cycles the arm stages ([section 1.2.2](#122-arms-and-wrist)). In thumbstick or trackpad mode, L3 / R3 is the stick or trackpad click.

Leaving HMD look, tracker mode or HMD move returns the stick to thumbstick by default. The "Leaving a mode" setting in the [app](#settings) can change this to position, or to the mode the stick was in before.

PlayStation: the touchpad works as the two trackpads instead (see [PlayStation](#playstation)).

#### 1.2.2 Arms and wrist

| **Stage** | **Name**        | **Stick** ↑ **/** ↓   | **Stick** ← **/** →    |
|-----------|-----------------|-----------------------|------------------------|
| 1         | Y + X (default) | Raise / lower the arm | Swing the arm sideways |
| 2         | Z + Roll        | Extend / pull back    | Roll the wrist         |
| 3         | Pitch + Yaw     | Tilt the hand         | Turn the hand          |

#### 1.2.3 Trackers

Hold the top face button (Y on Xbox) to enter/exit the tracker mode. It is a hold because a single press resets the current axes and a double click toggles pose mode. In tracker mode the right stick drives the selected tracker. R3 steps through that tracker's axis stages.

D-pad ↑ cycles the selected tracker: hip → chest → right foot → hip. Double click D-pad ↑ puts both feet under control: the left stick drives the left foot (L3 steps its stages) and the right stick drives the right foot. D-pad ← once or long returns the left stick to thumbstick. B once returns the right stick to thumbstick and exits the tracker mode.

| **Tracker** | **Stage** | **Axes (**← **/** → **+** ↑ **/** ↓**)** | **Stick** ← **/** → | **Stick** ↑ **/** ↓  |
|-------------|-----------|------------------------------------------|---------------------|----------------------|
| Hip         | 1         | X + Z                                    | Move sideways       | Move forward / back  |
|             | 2         | Yaw + Y                                  | Turn                | Raise / lower        |
|             | 3         | Roll + Pitch                             | Roll sideways       | Pitch forward / back |
| Chest       | 1         | Roll + Pitch                             | Roll sideways       | Pitch forward / back |
|             | 2         | Yaw + Y                                  | Turn                | Raise / lower        |
|             | 3         | X + Z                                    | Move sideways       | Move forward / back  |
| Feet        | 1         | X + Y                                    | Move sideways       | Raise / lower        |
|             | 2         | Roll + Z                                 | Roll                | Move forward / back  |
|             | 3         | Yaw + Pitch                              | Turn                | Pitch                |
|             | 4 (knee)  | Knee swivel + bend                       | Swivel              | Bend                 |

*Feet apply to either foot with the same stages. Each foot has a fourth stage for the knee. Hip and chest have three stages. Chest starts on rotation because VRChat uses chest rotation in Lock Hip/Head.*

<a id="xk_floor"></a>**Floor poses (D-pad** ↓**).** In tracker mode, D-pad ↓ steps through: sit down on the floor with your legs out → lie down on your back → turn over onto your front → the pose before pressing the button. It does the same whatever pose you are in: the first press sets your current pose aside and starts from a clean body, and the last press gives that pose back. Recalling a saved floor pose continues the cycle from there.

**Hip follow (double press D-pad** ↓ **in tracker mode).** It makes poses easier to build. When it's on, moving the hip sideways or forward and back (hip stage 1) moves your head with it, so the view stays above the hips: for example, move the hip back and down to sit in a chair.

It's off when SteamVR starts. Saved poses store it. Resetting the hip, or a tracker reset, removes the head's shift.

#### 1.2.4 HMD look

Hold B to enter HMD look. The right stick drives it. R3 switches between the two stages. Press/Hold D-pad ← to exit HMD look.

| **Stage** | **Name**       | **Stick** ↑ **/** ↓                                  | **Stick** ← **/** → |
|-----------|----------------|------------------------------------------------------|---------------------|
| 1         | Look (default) | Pitch                                                | Yaw                 |
| 2         | Short lean     | Lean forward / back (up bends forward, down returns) | Nothing             |

Short lean is for small reaches, such as picking something up. Stick ↓ retraces the same path back to neutral. The app option "Short lean: successive arcs" ([Movement](#movement)) lets repeated pushes chain several arcs.

Body stays when the head turns ([Movement](#movement)): off, the stick turns your whole body with your head; on, it turns only the head, up to a limit, and the body keeps its facing until a [body reset](#125-body-reset).

#### 1.2.5 Body reset

With Body stays on, hold D-pad ↓ to set the body up again: under your head and facing where you look. Your pose and tracker edits are kept. Do it after putting the headset on, and after turning or moving your chair. A double buzz confirms.

It works anywhere except tracker mode and pose mode. It doesn't work while lying, turned to the side, or during a short lean, because a pose keeps the facing it started with until it ends. You get no buzz then.

Reclined or bent forward, it works up to 30° if “Follow the head while reclining a little” is on.

#### 1.2.6 HMD move

Hold D-pad ← to enter HMD move. The left stick drives it. L3 steps through three stages. The headset and the virtual body share the same displacement. Press/Hold D-pad ← to exit HMD move.

| **Stage** | **Name** | **Stick** ↑ **/** ↓                                  | **Stick** ← **/** → |
|-----------|----------|------------------------------------------------------|---------------------|
| 1         | X + Y    | Move up / down (vertical)                            | Move sideways       |
| 2         | X + Z    | Move forward / back (depth)                          | Move sideways       |
| 3         | Lean     | Recline the back (↑) / bend forward (↓), at the hips | Turn over           |

Stages 1 and 2 are smoothed position moves with no limit. Stage 3 turns your back at the hips, from −1 (a full forward bow) through 0 (upright) to +1 (the back lying flat). Your hips and legs stay as they are, so it works the same standing, sitting or on the floor; from standing, +1 bends the back backwards (you don't lie down). To lie down, sit first. You can do that either manually or using the [floor poses](#xk_floor) or a saved pose from the [pose mode](#127-pose-mode). Stick left/right turns the body over along the back, so you can lie on your side or face-down.

If you turned only a little onto your side (up to “Straighten a side turn”, 45° by default) and then recline back up, the turn comes off on the way, so you arrive sitting straight. A bigger turn is a real side lie and stays, so you can curl up on your side. Y in this stage resets both the recline and the turn.

#### 1.2.7 Pose mode

Pose mode saves and recalls full poses. Double click the top face button (Y on Xbox) to turn it on or off. Entering pose mode clears the "current pose" in both banks, so the first recall starts from the first saved pose.

There are two banks of five slots each. A bank is chosen by the button you use to recall from it:

|                |                 |                                                                                                                               |
|----------------|-----------------|-------------------------------------------------------------------------------------------------------------------------------|
| **Action**     | **Xbox button** | **What it does**                                                                                                              |
| Recall, bank A | X               | Jumps to the next saved pose in bank A. Empty slots are skipped.                                                              |
| Recall, bank B | D-pad →         | Jumps to the next saved pose in bank B. Empty slots are skipped.                                                              |
| Save bank A    | Hold A          | Saves the current pose into the first empty slot of bank A. If all five are full, it replaces slot 1. A double buzz confirms. |
| Save bank B    | Hold D-pad ↓    | Saves the current pose into the first empty slot of bank B. If all five are full, it replaces slot 1. A double buzz confirms. |
| Delete         | Hold D-pad ↑    | Deletes the slot you last recalled, in whichever bank. A triple buzz confirms.                                                |

Delete leaves you in the pose you are in. It only empties the saved slot, so the slot is free for a new save. Saved poses are written to the registry and survive restarts. Poses can also be saved and cleared in the app ([Poses & camera](#poses--camera)).

**What a pose contains**

Both arms: position, rotation and axis stage, plus the latched hand shape.

Tracker offsets for hip, chest, both feet and both knees. This includes the selected tracker, its axis stage, knee swivel, bend and fold, and the hip-follow state.

HMD state: manual move offset (X, Y, Z), lean and turn over, short-lean bend, look yaw and pitch, and the floor pose.

Stick modes (position, thumbstick or trackpad) for each stick.

Headpat state, if it was on when you saved. What was the position before you turned it on.

**Recalling.** A recalled pose faces where your body faces now, not the direction it was saved in: with Body stays on, the direction of your last body reset; with it off, where you look. Its shape, height, lean and turn come back exactly. It's placed around your current view, so the view never moves sideways when you recall.

#### 1.2.8 Camera mode

Camera mode: double click both triggers to put your arms in your saved camera pose, with your hand in front of you where the camera will appear. Open the VRChat camera, then double click both triggers again to switch it to flying mode. Double click D-pad ↓ for the shutter. Setting up the camera pose and the full steps are in [VRChat › Camera](#camera).

### 1.3 Integration with the Baton Desktop

**Baton Desktop** (coming soon) is a separate add-on, with its own source tree. On its own, it lets you use your controller as a virtual Xbox gamepad: it hides the real controller from Windows, lets you make control profiles that are easy to switch between, and adds a keyboard & mouse mode you can switch to with a shortcut, so you can do everything with one controller.

Linked with Baton VR, you keep all of those features. Baton VR takes over the shortcuts and adds one more mode to switch to: VR. The result is a setup where one controller does everything: VR, PC games and the desktop. The functions in this section do not work without Baton Desktop. To use it, turn on **Link with Baton Desktop** on the app's [PC games & desktop](#pc-games--desktop) page. The shortcut for switching modes can be changed there too.

#### 1.3.1 Modes after installing the add-on

| **Mode**         | **What it does**                                    |
|------------------|-----------------------------------------------------|
| VR               | The controller drives the virtual Knuckles          |
| PC gamepad       | The controller is presented to Windows as a gamepad |
| Keyboard & mouse | The controller moves the mouse and types            |

#### 1.3.2 Default controls for switching

| **Controller** | **Next mode (VR → PC gamepad → keyboard & mouse → VR)**                       | **Xbox Guide button in PC gamepad mode** |
|----------------|-------------------------------------------------------------------------------|------------------------------------------|
| Switch         | Capture                                                                       | Home                                     |
| Xbox           | Share button (Xbox Series). Older Xbox controllers: hold B + D-pad ← together | Guide                                    |
| PlayStation    | Mic button (PS5). PS4: hold ○ + D-pad ← together                              | Touchpad click                           |

Baton VR must be open for these shortcuts to work. Each press goes to the next mode: VR → PC gamepad → keyboard & mouse → VR. Holding B + D-pad ← together (○ + D-pad ← on PlayStation) is only for controllers without a Capture, Share or Mic button: older Xbox controllers and PS4 controllers.

When Baton VR is closed, Baton Desktop's own shortcut still switches between PC gamepad and keyboard & mouse, if it is turned on: by default the same Capture, Share or Mic button, set as "Change mode" in its profile. Older Xbox and PS4 controllers use the same B + D-pad ← combination (○ + D-pad ← on PS4).

Modes change only on a button press, never automatically.

Opening SteamVR keeps the mode.

Closing Baton VR keeps keyboard & mouse and Xbox gamepad.

## The app

This section goes through every page of the Baton VR app, in the order of the sidebar.

*The screenshots are recreations of the app in its dark theme. The values in them are examples.*

### Layout

The sidebar on the left lists the pages. Two pages only appear when needed: **PC games & desktop** when Baton Desktop is installed, and **Developer** when Developer mode is on. The box at the bottom of the sidebar shows whether the driver is running.

The header at the top of every page has two buttons:

**Reset arms** puts both arms back in their default position.

**Start / Stop controllers** starts or pauses your VR controllers.

Every setting is saved as soon as you change it, and comes back the next time you start SteamVR.

### Dashboard

An overview of everything that is happening right now.

![Dashboard page of the Baton VR app](docs/images/app-dashboard.png)

*Dashboard*

**Controller card:** the controller you are using, and the current mode (VR, PC gamepad or keyboard & mouse) when Baton Desktop is linked. A banner with a **Fix** button appears when something needs attention, for example when HidHide is missing. **Controller settings** opens the [Controller](#controller) page.

**Standing calibration:** the calibration state and the **Recalibrate** button. It sends your body measurements and recalibrates with the floor, so your virtual body stands on the floor at full height.

**Live status:** one tile per mode. The left and right stick tiles show the stick mode, which mode is using the stick, and the arm axis set. The other tiles show headpat, HMD look, HMD move, tracker mode, the hands, pose mode, and the general options: exclusive modes, leaving a mode, calibration, and whether the controllers are active or paused.

**Button map:** what every button does right now. A button that sends a VR controller input lists it first, then its single, double and long press actions. Buttons with different actions per stick mode show both. **Customize controls** opens the [Controls](#controls-beta) page.

### Controller

Your physical controller.

![Controller page of the Baton VR app](docs/images/app-controller.png)

*Controller*

#### Active controller
The controller's name and state, how it is connected (USB or Bluetooth), its battery, and whether it is hidden from other apps.

**Use this controller:** the app picks your controller automatically and remembers it. With several controllers connected, choose another here.

**Copy diagnostics** copies what the app saw and did, to paste into a bug report.

**Restart controller…** restarts the controller in Windows, so Steam and games let go of it. It asks for administrator permission once.

#### Live input
The two sticks and a key for every button, lit while pressed. Use it to check that your controller is read correctly. The positions follow the Xbox layout.

#### Hidden from other apps
While the app runs, games, Steam and other apps can't see your controller, so nothing reacts twice. This card shows whether that is working, and offers a fix when it isn't. Your controller is visible to other apps again as soon as the app closes, even after a crash.

#### Options
| **Option**                                                           | **Default** | **What it does**                                                                                                                             |
|----------------------------------------------------------------------|-------------|----------------------------------------------------------------------------------------------------------------------------------------------|
| **Bumpers latch in VR**                                              | On          | Press a bumper once to hold the grip, and press again to let go. You don't have to keep holding it.                                          |
| **Swap left and right bumpers and triggers in VR**                   | On          | The left bumper and trigger work the right hand, and the other way round.                                                                    |
| **Vibrate when the controller changes mode**                         | On          | 1 buzz for VR, 2 for PC gamepad, 3 for keyboard & mouse.                                                                                     |
| **Keep running in the notification area when this window is closed** | On          | Closing the window hides it instead of quitting. Use Exit on the notification area icon to quit. Quitting the app stops your VR controllers. |
| **Start in the notification area when SteamVR is running**           | Off         | The app starts without a window. When SteamVR isn't running, the window still opens and tells you to start it.                               |

### PC games & desktop

Shown only when Baton Desktop is installed ([section 1.3](#13-integration-with-the-baton-desktop)). It lets you use the same controller for PC games or the desktop without leaving VR.

![PC games & desktop page of the Baton VR app](docs/images/app-pc-games.png)

*PC games & desktop*

| **Option**                                   | **Default** | **What it does**                                                                                                                                                          |
|----------------------------------------------|-------------|---------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Link with Baton Desktop**                  | Off         | On: you can switch your controller between VR, a PC gamepad and keyboard & mouse with the shortcuts below. Off: Baton Desktop keeps the controller and its own shortcuts. |
| **Open Baton Desktop with Baton VR**         | Off         | Starts Baton Desktop when the app starts.                                                                                                                                 |
| **Close Baton Desktop when Baton VR closes** | Off         | With both on, Baton Desktop only runs while you are in VR.                                                                                                                |

**Mode:** switch between VR, PC gamepad and keyboard & mouse. Works only while linked.

**Active profile:** Baton Desktop's profile, which decides what each button does as a PC gamepad and as keyboard & mouse. **Open Baton Desktop** to change it.

**Virtual Xbox controller:** whether the gamepad that games see is plugged in. **Reconnect virtual controller** plugs it in again, for a game that didn't notice it.

The shortcuts for switching modes on each kind of controller, what each mode does, and what happens when the apps open or close are in [section 1.3](#13-integration-with-the-baton-desktop).

### Finger tracking

How your avatar's hands and fingers move. The [VRChat section](#finger-tracking-1) explains how VRChat uses this.

![Finger tracking page of the Baton VR app](docs/images/app-finger-tracking.png)

*Finger tracking*

| **Option**                       | **Default** | **What it does**                                                                                                                                                                                                                     |
|----------------------------------|-------------|--------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Finger tracking**              | On          | Turns finger and hand movement on or off. When off, nothing is sent, so other finger or gesture tools you use with SteamVR are left alone.                                                                                           |
| **Resting hand**                 | 0.50        | How curled your fingers are when you press nothing. Half-curled counts as the neutral hand in VRChat, not an open palm.                                                                                                              |
| **Move fingers on these inputs** | All on      | Choose, for each hand, which buttons move a finger: the trigger moves the index finger, the grip moves the other three, and the rest move the thumb. A button you switch off still works as a button; it just doesn't move a finger. |
| **Trackpad gestures**            | Off         | In trackpad mode, push a stick in a direction to make that hand's shape, like a fist or a point. The table on the page shows which direction makes which shape.                                                                      |
| **Sticky gestures**              | On          | The shape stays after you let go of the stick. Push the same direction again to go back to the neutral hand. Off: the shape lasts only while you push.                                                                               |
| **Static gestures**              | Off         | While a shape is on, your other buttons don't move the fingers, so the shape stays exactly as it is.                                                                                                                                 |

During headpat the right hand opens, and goes back to its previous shape when headpat ends.

### Movement

Options for HMD look and move, your body and your arms.

![Movement page of the Baton VR app](docs/images/app-movement.png)

*Movement*

| **Option**                                   | **Default**   | **What it does**                                                                                                                                                                                                                                                                                                                                                              |
|----------------------------------------------|---------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Short lean: successive arcs**              | Off           | Short lean is the small lean you do with the look stick in the Short lean stage of [HMD look](#124-hmd-look) (R3), for example to lean in and look closer at something. Off: your head leans forward in an arc, then keeps going straight, so you can reach further. On: it keeps curving, so your head keeps tilting down as you go, like bending over further.           |
| **Straighten a side turn up to**             | 45°           | When you recline back up after turning onto your side by up to this much, the turn comes off on the way. Bigger turns stay. 0° turns it off; up to 60°.                                                                                                                                                                                                                       |
| **Body stays when the head turns**           | Off           | Off: the body turns with your head and the look stick, one to one, and stays under the headset. On: like a real person, the body keeps its facing and its place; only your head turns, up to the limit below. Set the body up again with the body reset (hold D-pad down, section [1.2.5](#125-body-reset)).                                                               |
| **Head turns up to**                         | 60° each side | Only with Body stays when the head turns on. How far the look stick can turn your head away from your body, like a real neck. Around 60° looks natural; much more looks strange. At 360° there is no limit. With Body stays off, it also applies while a pose holds the body (lying, reclined beyond the follow, a short lean), so the head can't spin round on a still body. |
| **Follow the head while reclining a little** | Off           | A recline or forward bend keeps the facing it started with. On, with Body stays off: the body still turns with your head, fully upright, less and less up to 30°, and not beyond. On, with Body stays on: the body reset also works reclined or bent up to 30°.                                                                                                               |
| **Start with trackers disconnected**         | Off           | The trackers start disconnected each time SteamVR starts, as if you held D-pad down in tracker mode. Connect them the same way.                                                                                                                                                                                                                                               |
| **Arm idle motion**                          | On            | Small movements of the hands while your arms are still, so they don't look frozen.                                                                                                                                                                                                                                                                                            |
| **Idle amount**                              | 1.00x         | How much idle movement, from none to three times as much.                                                                                                                                                                                                                                                                                                                     |
| **Exclusive modes**                          | On            | On: modes that can work together stay on together, for example HMD look and HMD move. Turning on a mode that clashes with another one, for example tracker mode while HMD look is on, turns the other one off. Off: you can combine any modes you like.                                                                                                                       |

### Body & calibration

Setting the dimensions is optional: the app works fine without them. You only need them if you made your own avatar. They tell the app your avatar's proportions, so the virtual body matches it: for example, pushing the stick in position mode then never tries to stretch your arm further than your avatar's arm can reach, and the trackers never put your hips, knees and feet where your avatar's legs can't follow.

![Body & calibration page of the Baton VR app](docs/images/app-body.png)

*Body & calibration*

**Body profile:** save a set of measurements for each avatar you use. **Load** switches to the selected profile, **Save profile** saves your current measurements in it, and **Create profile** makes a new one with the name you type.

**Dimensions (metres):** your avatar's height, shoulder width, how high the shoulders are above the chest, thigh, shin and torso length, the reach of each arm, and how high the feet are above the soles. Press **Apply dimensions** to use them. The app then recalibrates by itself.

**Standing calibration (required):** keeps your avatar standing at full height on the floor, even when you are sitting, lying down or in a wheelchair. Moving with the stick, reclining and your saved sitting poses still work. It runs automatically when SteamVR is ready. Press **Recalibrate** if your avatar ends up too high or too low.

### Poses & camera

Save poses here, then use them in VR.

![Poses & camera page of the Baton VR app](docs/images/app-poses.png)

*Poses & camera*

**Pose banks:** two banks of 5 poses each. Get your arms and body into a pose, pick a slot and press **Save pose**. **Clear** deletes the pose in that slot. In VR, double press Y for [pose mode](#127-pose-mode); then X goes through bank A and D-pad → goes through bank B.

**Default arm pose:** the position your arms go back to when you press Y. Put your arms where you want them and press **Set default pose**. **Use factory default** goes back to the original.

**Camera pose:** the arm pose for taking photos in VRChat. Hold one hand out in front of you, where you want the camera to appear, and press **Set camera pose**. The [VRChat section](#camera) explains how to use it.

### Haptics

![Haptics page of the Baton VR app](docs/images/app-haptics.png)

*Haptics*

| **Option**             | **Default** | **What it does**                                                                                   |
|------------------------|-------------|----------------------------------------------------------------------------------------------------|
| **Vibration strength** | 100%        | How strong all vibration is, from off to double: in games, when you change mode, and in the tests. |

**Test buttons:**

**Test XInput** vibrates both motors.

**Left motor only** and **Right motor only** test one motor at a time. If the right motor never vibrates on its own, your controller probably has only one motor.

**Check pipeline** checks whether vibration from your game reaches the app. Make something vibrate in the game first, then press it.

### Settings

![Settings page of the Baton VR app](docs/images/app-settings.png)

*Settings*

| **Option**                                                     | **Default** | **What it does**                                                                                                                                                                                                                                                                                                              |
|----------------------------------------------------------------|-------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Appearance**                                                 | System      | Light or dark. System follows your Windows setting.                                                                                                                                                                                                                                                                           |
| **Leaving a mode**                                             | Thumbstick  | What a stick does after you leave a mode with B or D-pad ← (HMD look, tracker mode, trackpad, HMD move, left-foot posing): work as a thumbstick, move the arm (position), or go back to what it was doing before. A double press always goes straight to trackpad.                                                            |
| **Use the touchpad as the trackpads**                          | On          | PlayStation controllers only. On: the left and right halves of the touchpad are the left and right trackpads, and pressing the touchpad is the trackpad click. Off: the touchpad is ignored, and the sticks become the trackpads like on other controllers (double press B for the right, double press D-pad ← for the left). |
| **Start the controllers automatically when this window opens** | Off         | Your VR controllers start as soon as the app opens.                                                                                                                                                                                                                                                                           |
| **Developer mode**                                             | Off         | Adds the Developer page and turns on extra logging, for troubleshooting.                                                                                                                                                                                                                                                      |

Startup also shows whether your saved settings have been applied. About describes the app.

### Developer

Shown only when Developer mode is on.

![Developer page of the Baton VR app](docs/images/app-developer.png)

*Developer*

**Live diagnostics:** the headset position the driver is using, and the state of each arm. If the headset position shows 0, 0, 0, the driver can't see your headset and the controllers stay at the floor.

**Debug console:** messages from the driver and every command the app sends. **Auto-scroll**, **Copy** and **Clear**.

### Controls (beta)

**This page is in beta and doesn't work properly yet. We don't recommend using it. Use it only if you are happy to experiment.** If your controls stop making sense, press **Reset to defaults**.

![Controls (beta) page of the Baton VR app](docs/images/app-controls.png)

*Controls (the button groups continue below)*

Here you can change what each button does. Changes apply straight away and are saved.

**Reset to defaults** puts every button back the way it was.

**VR controller inputs:** which button presses each button of the virtual Index controllers (trigger, grip, A, B and system, on each hand). A button can only press one of them. The Guide button can't be used here, because it is for headpat.

**Built-in controls:** controls you can't change, listed for reference.

**One card per button:** choose what a single, double and long press does. Under each choice, a short line tells you when it works. Switch on **Different actions in position mode** to give the button other actions while the stick moves your arm.

## VRChat

Baton VR works in any SteamVR game, but a few features need settings in VRChat. This section explains what to turn on, and how the features work together with VRChat.

*VRChat moves its menus around from time to time. The menu paths below match VRChat's official documentation at the time of writing; the links lead to the official pages with up-to-date pictures.*

### Full-body calibration

Baton VR gives you six virtual body trackers: hips, chest, knees and feet. VRChat sees them as real trackers, so you can use full-body tracking with them. Like real trackers, they have to be calibrated in VRChat once per session.

**Before you calibrate:**

Start SteamVR with Baton VR running, so the trackers are there when VRChat starts. VRChat picks up full-body mode when it starts.

Make sure the standing calibration in the app shows "Standing height held" ([Dashboard](#dashboard)). Your virtual body then stands at full height on the floor, even if you are sitting or lying down.

Put your arms and body in their default position: press **the upper button (Y for Xbox) to reset the arms, then enter the tracker mode by long pressing the upper button (Y for Xbox) and press D-pad left + the upper button (Y for Xbox) to reset the trackers properly**, make sure, HMD look and HMD move are off.

**Calibrating in VRChat:**

Open the Quick Menu and select **Calibrate FBT**. Spheres appear where the trackers are.

Look straight ahead. If you look down when you confirm, your view will be off.

Press both triggers (LT and RT) at the same time.

That's it: your avatar now follows the trackers. If something looks wrong, select Calibrate FBT again and repeat.

**Turn off locomotion animation.** This is highly recommended. With it on, VRChat plays your avatar's walking animation on top of the trackers whenever you move with the stick, and after calibration that looks strange: the legs walk while the trackers try to hold them. Turn it off in **Main Menu › Tracking & IK › Body Tracking › FBT Locomotion Animation**. The setting only appears once you are calibrated in full body.

If you disconnect the trackers by holding D-pad down in tracker mode during a session, VRChat may not switch back to full body by itself. Usually, it is resolved by just opening the quick menu and closing it. If it still doesn't work: Restarting VRChat is VRChat's supported way to change between full body and half body.

[VRChat: Full-Body Tracking](https://docs.vrchat.com/docs/full-body-tracking)

[VRChat: IK 2.0 features and options](https://docs.vrchat.com/docs/ik-20-features-and-options)

### Finger tracking

Baton VR moves your avatar's fingers as you press the buttons, the way real Index controllers do. Two VRChat settings decide how VRChat uses it. Both are on by default:

**Avatars Use Finger Tracking** (Main Menu › Controls › Control Settings). Shows each finger moving on your avatar.

**Avatar Gestures** (Quick Menu or Main Menu › Avatars › your avatar). Recognises hand shapes such as a fist, a point or a thumbs up, and plays your avatar's gesture animations and facial expressions for them.

**What happens if a setting is off:**

| **VRChat setting**                  | **Result**                                                                                                                                                                                                          |
|-------------------------------------|---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| **Both on**                         | Fingers move, and hand shapes trigger your avatar's gestures and expressions. Recommended.                                                                                                                          |
| **Avatars Use Finger Tracking off** | Individual fingers no longer move. Your avatar's hands play VRChat's animated hand poses instead. Hand shapes still trigger gestures and expressions, because VRChat still reads the finger data to recognise them. |
| **Avatar Gestures off**             | Fingers still move, but hand shapes no longer trigger your avatar's gesture animations or expressions.                                                                                                              |

So finger tracking still partly works with VRChat's finger tracking off: you lose the moving fingers but keep the gestures. If Finger tracking is off in the app instead, nothing is sent at all.

**Legacy fingers.** Some avatars show the Index finger data with a slightly odd spread of the fingers. VRChat has a per-avatar **Legacy Fingers** toggle in the Expressions menu that uses its older, tidier finger handling. Try it if the hands look strange on an avatar.

[VRChat: SteamVR Input 2.0 (finger tracking)](https://docs.vrchat.com/docs/steamvr-input-20)

### Camera

The app can put your arms in a saved camera pose and switch VRChat's camera to flying, so you can take photos without holding the camera up. VRChat receives these commands through OSC, so turn it on once: open the **Action Menu › OSC › Enabled**.

Set up the camera pose once in the app ([Poses & camera](#poses--camera)): hold one hand out in front of you, where you want the camera to appear, and press **Set camera pose**.

**Taking a photo:**

**Double press both triggers** (LT and RT together, twice). Your arms move into the camera pose, with your hand in front of you. This is where VRChat will open the camera.

**Open the camera** in VRChat. It appears at your hand.

**Double press both triggers again.** The camera switches to flying mode, and you can move it around. The pose is applied again too, but you won't notice it, because your arms are already in it.

**Double press D-pad** ↓ to take the photo.

The shutter is not available in tracker mode, where the same double press turns hip follow on or off.

[VRChat: OSC overview](https://docs.vrchat.com/docs/osc-overview)
