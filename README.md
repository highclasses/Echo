# Echo

A small, accurate macro recorder for Windows, in the style of TinyTask.

## Install

Download **EchoSetup.exe** from the [latest release](https://github.com/highclasses/Echo/releases/latest) and run it.
It installs Echo to `%LOCALAPPDATA%\Programs\Echo` (no admin needed), adds Start menu and desktop shortcuts,
and makes a `customMacros` folder for picture folders. Running it again updates Echo and keeps your macros,
scripts, pictures and settings. Uninstall from Windows Settings > Apps.

Windows may warn about an unknown publisher the first time, because the exe isn't code-signed:
click **More info > Run anyway**.

## Updates

Every time Echo opens, it checks this repo's latest release (never while it's running, and it gives up after a few
seconds if the internet is slow). If there's a newer version, an **Update available** window shows what's new;
**Update now** downloads it, swaps it in and restarts Echo. Compiled macro exes never update themselves.

## Use

- **Record** (F9): records keys, clicks, wheel and mouse movement. Press F9 again or click Stop.
- **Play** (F10): plays the macro. F10 or a real Esc press stops it.
- **Open / Save**: `.echo` macro files (saved in `macros\` by default). You can also drag a file onto the window.
- **Compile**: makes a stand-alone `.exe` that plays the macro with your current speed and loop settings.
- **Settings**: speed (0.1x to 100x), continuous playback, repeat count, delay between loops, mouse mode,
  always on top, hotkeys, webhook, and loading or saving configs (`configs\*.ini`).
- Command line: `Echo.exe --play file.echo` plays a file once without showing a window.

## Accuracy

- Recording uses low-level hooks (every event, nothing sampled) with microsecond timestamps.
- Playback schedules each event against the loop start with a high-resolution timer, so it doesn't drift.
  In testing, 300 cursor moves all landed on the exact pixel, with 0.02 ms average and 0.17 ms worst-case timing error.
- **Mouse mode: Desktop** replays exact screen positions. **Games (raw)** replays raw mouse movement, for games that lock the cursor.

## Safety

- When playback stops, every held key and mouse button is released.
- Only a physical Esc press stops playback, so a macro can't trigger it by accident.
- **Listen to injected input** (Hotkeys tab, off by default): also record and react to input sent by software,
  such as other macros, on-screen keyboards or Echo's own playback. Then a macro can press your hotkeys or Esc.
  This only changes what Echo listens to; Windows still marks Echo's own playback as injected.
- Echo never records its own hotkeys, needs no admin rights, and only one copy runs at a time.
- Input from Echo is marked by Windows as injected (like every macro tool). Games with anti-cheat can see it,
  and many game rules ban macros.

## Webhook

Settings > Webhook: paste a Discord webhook URL. After every N loops Echo posts an "Echo" embed with the loop number,
elapsed time, loop time, average loop time, time left, speed, macro name and event count, plus a screenshot.
Screenshots use ffmpeg (auto-detected, or **Download ffmpeg** installs it to `ffmpeg\`), or Windows' built-in capture.
The webhook URL is stored in `echo.ini` and in saved configs, never in compiled exes.

## Scripts (picture macros)

Settings > Scripts runs `.steps` files from `scripts\` (F8 runs or stops, Esc stops). `Token.steps` is included.
Each run writes a log to `logs\<name>.log`. `Echo.exe --script file.steps` runs one without a window.

Pictures are compared in grayscale, so small colour differences don't matter. Each picture is tried at sizes from
50% to 200%, so it works at other resolutions. Once one picture is found, the script remembers your screen's scale.
Crop pictures with some detail (text, icons); tiny plain patches can match the wrong thing. **Test images**
shows which pictures are on screen and how closely they match.

```
images customMacros\tokenResources   # picture folder
match 0.90                 # how close a match must be (0-1)
scan 0.3                   # seconds between screen checks
sizes 50-200               # sizes to try, percent
find Play                  # wait until Play.png is on screen
find MapCheck SecondMap    # wait until either one is on screen
find Cancel timeout 4 else retry   # give up after 4 s and jump to "retry:"
click Play                 # click where Play was last seen  (also: click last, click Play right / double)
wait 10-18                 # random wait
tap space                  # press a key  (keys together: tap w+s)
hold w+s 1-15              # hold keys for a random time
randomkey w|a|s|d 0.2-1.9  # hold one random key  (leave the time off to just tap it)
watch Dead goto dead       # from now on, jump to "dead:" as soon as Dead.png appears
unwatch   goto name   log text   stop
```

## Build

Run `build.bat` (needs Visual Studio Build Tools with the C++ workload). It renders the logo into
`res\echo.ico`, then builds `Echo.exe` and `EchoSetup.exe` (the installer, which carries the Echo.exe just built).

## Releasing an update

1. Bump `ECHO_VERSION` and `ECHO_VERSION_NUM` in `src\version.h`.
2. Write what changed in `notes.md` (shown in the Update available window).
3. Run `release.bat`: it builds, commits, pushes, and publishes a GitHub release with `Echo.exe` and `EchoSetup.exe`.

Everyone's Echo offers the update the next time it opens.

`tools\accuracy.cpp` is the playback accuracy test.
