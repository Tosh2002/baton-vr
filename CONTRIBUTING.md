# Contributing to Baton VR

Thank you for taking the time to contribute. This project exists specifically to
help people with limited mobility have a full VR experience. Every improvement
matters more than usual.

---

## Where help is most needed

**Accessibility feedback:** if you use this software and something does not
work for your specific situation, please open an issue. Your use case directly
shapes what gets built next.

**Bug reports:** especially around controller tracking, HMD detection, or
compatibility with specific SteamVR versions or headsets.

**Feature implementation:** open an issue first so the change can be discussed
before you start.

**Testing:** if you can test on hardware other than a Bigscreen Beyond,
reports on what works and what does not are very valuable.

---

## Development setup

Double-click `Setup.cmd` in the source folder and choose 1 to build and install
on your PC. It installs the build tools it needs and downloads the libraries.
See the README for details.

Developer documentation explaining how the driver, the input engine and the app
fit together is coming soon.

---

## Opening an issue

When reporting a bug please include:

1. Your Windows version and SteamVR version
2. Your headset model
3. Your controller (Xbox, PlayStation, Switch, and how it is connected)
4. The logs:
   - the lines from `Steam\logs\vrserver.txt` that contain `baton_vr`
   - `%LOCALAPPDATA%\BatonVR\input.log` and `ui.log`
5. What you expected vs what happened

---

## Pull requests

- Keep pull requests focused, one change per PR makes review faster
- If you are adding a feature, open an issue first to discuss it
- The driver, the input engine and the app talk through a named pipe and shared
  memory. A change to either protocol needs matching changes on both sides.
  `src/Shared/mapper_link.h` must stay identical to Baton Desktop's copy
- Test with a real SteamVR session before submitting

---

## Code of conduct

This project is for and by people who have been excluded from things others
take for granted. Be kind.

For anything you would rather not post publicly, email tosh220022@gmail.com.
