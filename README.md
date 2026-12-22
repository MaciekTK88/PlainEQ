# PlainEQ

[![Latest release](https://img.shields.io/github/v/release/MaciekTK88/PlainEQ)](https://github.com/MaciekTK88/PlainEQ/releases/latest) [![License: MIT](https://img.shields.io/badge/license-MIT-blue)](LICENSE)

A free parametric equalizer for everything you hear on Windows 10 and 11, and a VST3 plugin for your DAW. One small program, without a driver of its own.

**[Download PlainEQ.exe](https://github.com/MaciekTK88/PlainEQ/releases/latest/download/PlainEQ.exe)** (1.6 MB, nothing to install)

![PlainEQ with a headphone correction curve: eight numbered bands on the graph and their exact values in the table below](docs/plaineq.png)

- **Exact values.** Type frequency, gain and Q or bandwidth, up to 32 bands: peak, shelf, pass, notch and all pass.
- **Flat means untouched.** With no active band the samples are copied, not calculated: bit for bit the original, with the equalizer on.
- **Automatic gain without compression.** An optional fixed level cut keeps boosts from clipping.
- **Works without administrator rights** and without changing how Windows protects audio. A way with no added delay is there too, if you accept an installation.
- **Headphone presets.** Reads the text format of Equalizer APO and AutoEq. Values from an oratory1990 PDF can be typed in as they are printed.
- **Live spectrum** behind the curve shows what you hear, and can be switched off.
- **Light.** Native C++, no runtime to install, no account, no internet connection.

## Start

Download [PlainEQ.exe](https://github.com/MaciekTK88/PlainEQ/releases/latest/download/PlainEQ.exe), put it in a folder where it can stay, and start it. The program is not signed, so Windows SmartScreen may warn: **More info > Run anyway**. If you would rather not trust a download, [build it yourself](#build).

Then choose how it should work. You can change this later under **... > Setup**; the current curve comes along.

| | Without installing anything | Through VB-CABLE | Inside Windows' audio engine |
| --- | --- | --- | --- |
| Administrator rights | no | once, for VB-CABLE | once |
| Driver | none | VB-CABLE's | none |
| Security setting changed | none | none | protected audio mode off |
| Added delay | 10 to 25 ms | 10 to 25 ms | none |
| Has to keep running | yes, in the notification area | yes, in the notification area | no |
| Needs | an output you do not use | VB-CABLE | nothing |

### What has been tested

PlainEQ is new, so here is what is known to work and what is not:

| | Tested |
| --- | --- |
| Without installing anything | On one Windows 11 computer with two real outputs: exact sound, volume, mute, switching outputs, and putting everything back after a crash |
| Through VB-CABLE | On the same computer with the real driver. Exact sound with its loopback option off (step 2 below) has not been measured yet |
| Inside Windows' audio engine | Only by automated tests. **It has not been installed on a real computer yet** |
| VST3 plugin | In Ableton Live on one computer, and in its own test host. Not yet in FL Studio or another DAW |

If you are unsure, start with **Without installing anything**. Reports about the other ways are welcome under [Issues](https://github.com/MaciekTK88/PlainEQ/issues).

### Without installing anything

Windows plays into an output nobody listens to, for example an unconnected digital socket. PlainEQ picks the sound up there, equalizes it and plays it on the output you listen on.

- **What changes while it runs:** the standard output in Windows, and the unused output's volume and sample rate. All of it is put back when PlainEQ ends. If it crashes, a tiny second process does it within a second; after a power cut it happens at the next sign-in.
- **Volume:** the Windows volume control and the volume keys keep working. 100 % is as loud as your output was before. **Volume limit** in the window changes what 100 % means.
- **Other output:** choose it in Windows or in PlainEQ, and the sound follows. Every output has its own curve.
- **Files:** settings in `%LOCALAPPDATA%\PlainEQ`, a few values in `HKEY_CURRENT_USER\Software\PlainEQ`, and an autostart entry if you tick it.
- **Not equalized:** programs set to a particular output, exclusive mode and ASIO. Copy-protected video may stay silent.
- If the "unused" output is one you could hear, such as a monitor with speakers, PlainEQ keeps it muted. The mute key still mutes what you listen to.

To remove it, choose **... > Uninstall** and delete the file.

### Through VB-CABLE

Works the same way, but the sound goes through the virtual sound card VB-CABLE, so none of your outputs is used up. Choose it if you have no unused output, or need the digital one.

1. Get VB-CABLE from [vb-audio.com/Cable](https://vb-audio.com/Cable/) and run its setup as administrator. It is donationware by VB-Audio, a separate program with its own driver, and not part of PlainEQ.
2. Start `C:\Program Files\VB\CABLE\VBCABLE_ControlPanel.exe` as administrator and untick **Options > Enable Loopback Streaming**. PlainEQ's setup page has a button for it.
3. Restart the computer.
4. Choose **Through VB-CABLE** in PlainEQ. It finds the cable by itself and tells you if step 2 is missing.

Step 2 matters: with that option on, VB-CABLE's driver hands out the sound itself, about 130 ms late and rounded to 19 bits (measured). With it off, Windows makes the copy, before the sound enters the cable. The cable's own latency setting does not matter then.

Windows may switch to *CABLE Input* when VB-CABLE is installed. PlainEQ sorts that out: the sound goes to the output you listen on, and when PlainEQ ends, Windows plays directly to it. A program that records from *CABLE Output* hears the sound without the equalizer.

To remove it, uninstall PlainEQ first, then VB-CABLE with its own setup.

### Inside Windows' audio engine

1. Tick the outputs it should work on.
2. Click **Install** and accept the administrator prompt. Sound stops for a few seconds.

PlainEQ then plays a moment of silence through each connected output and checks that Windows really loaded the equalizer. If it did not, that output is put back as it was and you are told so. Outputs with nothing plugged in cannot be checked this way; open **... > Setup** again once they are connected if you want to be sure.

It changes:

- `C:\Program Files\PlainEQ`, a Start menu entry, and `C:\ProgramData\PlainEQ` (current settings).
- The effect list of the outputs you ticked. The old list is saved and put back when you remove PlainEQ. Sound effects from the manufacturer stay as they were.
- `DisableProtectedAudioDG = 1` in the registry. Windows only loads effects without a Microsoft signature when its protected audio mode is off. The cost: programs with administrator rights could reach the audio stream, and some copy-protected video may refuse to play. Equalizer APO needs the same setting. It is put back when no output uses PlainEQ any more.

To remove it, use Windows Settings > Apps, or **... > Uninstall**.

### Plugin

The VST3 plugin can be added in every case. It needs administrator permission once. On its own it does not touch any sound setting.

It goes to `C:\Program Files\Common Files\VST3`, where every DAW looks. **Plugin folder** on the setup page changes that; PlainEQ moves the plugin, updates it there and removes it when you uninstall.

- **Ableton Live** finds it in another folder if you turn on *Use VST3 Plug-In Custom Folder* in its settings and choose that folder.
- **FL Studio** only looks in the standard folder.

## Use

- **Add a band**: double-click the curve, or **Add band** in the table. Drag a point for frequency and gain, use the wheel on it for Q, hold Shift for fine steps.
- **Exact values**: click any number and type. `1300`, `1.3k`, `-1,2` and `-1.2 dB` all work. Resolution is 0.001 Hz, 0.001 dB and 0.0001 Q. Bandwidth can be typed instead of Q.
- **Types**: peak, low shelf, high shelf, low pass, high pass, band pass, notch, all pass. Up to 32 bands.
- **Spectrum**: the bars show the sound after the equalizer, one per sixth of an octave. The top of the graph is full scale (0 dBFS), the bottom is -72 dB. The dB numbers on the left belong to the curve, not to the bars. **Spectrum** in the corner of the graph switches it off and on. The window calculates it from a copy of the sound, so it cannot change what you hear.
- **Presets** are text files in `%APPDATA%\PlainEQ\Presets`, in the Equalizer APO syntax. To use a `ParametricEQ.txt` from [AutoEq](https://github.com/jaakkopasanen/AutoEq), put it in that folder.
- Ctrl+Z / Ctrl+Y undo and redo, Ctrl+S saves the preset, Tab moves through the values.

### Automatic gain

Turns the level down by exactly the height of the curve's highest point, so a boost cannot push a full-scale tone past 0 dBFS. It is one fixed gain that depends only on the curve, never on the music, so it does not compress. Off, you set the preamp yourself.

Very loud music with many simultaneous peaks can, rarely, overshoot the height of the curve a little. **Worst-case headroom** covers that too, at the price of a lower level: 2.35 dB with the included HD490 preset, typically 4 dB with 41 headphone curves by oratory1990. It is off by default, because in a test with those 41 curves, noise as loud as a loud master (-14 dBFS RMS) never went over.

PlainEQ itself never clips or limits: what goes over 0 dBFS is passed on as it is, and is most likely cut off in the sound device. The window shows **clipped** when that can happen. A Windows volume below 100 % can still prevent it, because on some outputs Windows turns the sound down before that point.

### Headphone settings from an oratory1990 PDF

The columns of the table are in the same order as in the PDFs, so type the values in as they are printed. With automatic gain on, the preamp comes out by itself.

One preset is included as an example: *Sennheiser HD490 Pro (Mixing Pads)*, **by oratory1990**, from [OPRA](https://github.com/opra-project/OPRA). Its automatic gain is -5.50 dB, the figure printed in the PDF.

## FL Studio, Ableton Live and other DAWs

| Your DAW's output | What to use |
| --- | --- |
| Windows audio (WASAPI shared, DirectSound, *FL Studio ASIO*), standard output | Nothing to do, the system-wide equalizer applies |
| ASIO driver of your interface, or WASAPI exclusive | The PlainEQ VST3 plugin on the master channel |

For playing instruments live, the plugin is the better choice in any case: it adds no delay.

ASIO bypasses Windows, so no Windows equalizer can reach it. Rescan plugins once after installing. Use one or the other, not both, or the curve is applied twice. If the equalizer is only for your headphones, switch the plugin off before you export.

## Sound when flat

With no active curve the samples are copied, not calculated, so what comes out is bit for bit what went in, with the equalizer switched on. The tests check this at 44.1, 48, 96 and 192 kHz with every kind of sample value, in the Windows effect and in the plugin.

With the detour (without installing, or through VB-CABLE), more has to be taken care of:

- **Two clocks.** Two outputs can run at very slightly different speeds. PlainEQ lets the delay float by up to 10 ms instead of touching the sound, and brings it back in silence, such as between two songs. It also remembers how fast two outputs drift apart and keeps the right amount of sound in store. With typical outputs that lasts 15 minutes or more without any pause (a few minutes the very first time, before the drift is known). Only then is the speed matched, for about half a minute, with an error below -120 dB; after that the samples are untouched again. In a simulated hour without a single pause, 97 % of the samples stay bit for bit the same. The window shows when speed matching is active. Two outputs of the same sound card usually share one clock and never need it.
- **Never stretching.** If you prefer that every sample stays an original one, tick **... > Never stretch the sound, make a rare short jump instead**. Then up to 12 ms are repeated or left out at once when the store runs out or fills up, and PlainEQ takes up to 20 seconds to find a spot where the sound fits together. In the simulated hour that happens 2 or 3 times. A jump can be heard as a faint tick on sustained notes; the stretching cannot be heard. In pauses nothing changes.
- **Dither.** Windows adds its own at the 32nd bit to everything it plays. PlainEQ removes it, so 16- and 24-bit sound arrives exactly.
- **Sample rate.** PlainEQ sets the detour to the sample rate of the output you listen on, so Windows does not convert.

As always, it is exact at 100 % Windows volume; below that, Windows scales the samples.

## Delay

Inside the audio engine and in the plugin: none, 0 samples. With the detour: measured 10.3 ms with two outputs at 48 kHz, and up to about 25 ms when sound is kept in store for the two clocks. Video players do not know about it, but it is less than one frame at 30 fps.

## Limits

- 64-bit Windows 10 or 11.
- Programs that use an output in exclusive mode or through ASIO bypass the system-wide equalizer.
- A driver update can remove the installed equalizer from an output. The window then offers **Repair**.

## Build

You need Visual Studio 2022 with *Desktop development with C++*, and CMake.

```powershell
git clone https://github.com/MaciekTK88/PlainEQ.git
cd PlainEQ
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

It builds everything, runs the tests and puts the program in `dist\PlainEQ.exe`.

C++20 with the Windows SDK only; nothing is downloaded. `src/core` is the engine, `src/apo` the Windows effect, `src/vst3` the plugin, `src/ui` the window shared by both, `src/app` the program, the way without installing (`route.cpp`) and the installer. `PlainEQ.exe --sandbox <folder>` opens the window without touching the system. `route_device_test "<unused output>" "<other output>" [seconds]` checks the detour on your own hardware, inaudibly; with a time, without any pause.

## License

[MIT](LICENSE). The included headphone preset is by oratory1990, under CC BY-SA 4.0; see [third-party notices](THIRD-PARTY-NOTICES.md).

PlainEQ is not connected with Equalizer APO, FxSound, AutoEq, oratory1990, Sennheiser or VB-Audio. VST is a registered trademark of Steinberg Media Technologies GmbH.
