# OpenHarmony 7.0 on the OnePlus Nord N30 5G (`larry`)

OpenHarmony 7.0.0.38 runs on one OnePlus Nord N30 5G (model CPH2513, SoC SM6375), on the
phone's own 5.4 kernel. It was installed beside LineageOS; since the evening of 2026-11-29
it is the only system on the phone: Android's system partitions, its data and its boot
images are gone. The hardware is driven by the phone's own vendor kernel modules and
firmware, used from the driver partitions where LineageOS kept them. This page is the
state on 2026-11-30.

| Page | What it is |
|---|---|
| [`docs/FLASHING.md`](docs/FLASHING.md) | the whole procedure, from an unlocked phone on LineageOS to the images below, with the ways back, and the last step that takes Android off the phone (section 10). It is the record of one phone written as a procedure: nobody has repeated it from start to end |
| [`docs/BINARIES.md`](docs/BINARIES.md) | every binary the port puts on the phone: its source, the script that builds it, what was rebuilt and compared |
| [`docs/notes/gpu.md`](docs/notes/gpu.md) | working notes of the GPU part: decisions, the 27 Mesa patches, defects found, tests |
| [`camera/README.md`](camera/README.md) | the cameras: how the phone's own camera library is run for OpenHarmony, which way up its pictures stand and why, the build, the checks, what is missing |
| [`venc/README.md`](venc/README.md) | the hardware H.264 encoder: why recordings had no picture, how the phone's video driver is used, the checks, the limits |
| [`system/README.md`](system/README.md) | the three changes to the system image of 2026-11-30: a utility library rebuilt because this kernel lacks a system call, the Camera application's corrected packages, and the C library rebuilt so that the names of memory regions stay readable on this kernel |
| [`docs/codex-bringup-record.md`](docs/codex-bringup-record.md) | the record of the first bring-up session, which this page replaced |

The system image is the OnePlus 6 build ([`ports/enchilada`](../enchilada/README.md),
product `fajita`) changed afterwards; its sources and patches are in
[`common/`](../../common/README.md). Commands in these pages are run from the top of the
repository.

## Status

The last column says who checked:

- **owner**: the owner of the phone, with the phone in hand;
- **host**: the port's working session, from the host through the hdc shell. Nobody looked
  at the phone or listened to it;
- **first session**: taken from the record of the first bring-up.

### Works

| Part | What works | How it was checked | By |
|---|---|---|---|
| Boot | OpenHarmony boots from slot A to the lock screen and the desktop | the shell was usable 30 or 31 s after `fastboot reboot` on seven reboots out of seven; the owner saw the picture on the glass on the boot of 11:31 on 2026-11-29 ("worked this time", after the host had unlocked to the desktop), and the desktop on one boot in the first session | host; owner |
| hdc | root shell over USB | every host check on this page went through it | host |
| Display | 1080 × 2400 scan-out, backlight | the scan-out buffer equals a screenshot (mean absolute difference 0.9 of 255); the magnetometer sees the backlight current go off and on. After a screen-off and a wake the glass shows the picture again since the fix of known issue 1: measured through the touch sensor, and the owner used the phone after waking it with the power key | host; owner |
| GPU | Adreno 619 through Mesa zink on Turnip (KGSL) | the render service names `zink Vulkan 1.3(Turnip Adreno (TM) 619 (MESA_TURNIP))`; scrolling the Settings list ran at 73.4 fps against 4.2 fps with the software renderer, one measurement each; the kernel's GPU fault count stayed 0 on that boot | host |
| Touch | taps and swipes | with kernel patch `0002` the input service opens the touch device; taps written to that device reached the applications (a tap on the Settings icon opened Settings). While the owner had the phone on 2026-11-29, the touch device delivered events that no host test wrote; that recording was deleted unread, so it shows real touches arriving and nothing more. On the image with the fix of known issue 1 the owner woke the phone with the power key and reported "finger swipe worked". The device reports positions four times finer than the pixels (4320 × 9600) | host; owner |
| Keys | power, volume up, volume down | volume events written to the key devices changed the media volume 7 → 8 → 7. Power-key events written to the key's device switched the screen on and off five times in a row, with the panel powered down in between: backlight on 0.26 s after each key event in the kernel log. A real press of the power key woke the screen on the image before (the one that kept the panel powered) and on this one (the owner's press: the kernel log has the panel power-on and the backlight 0.22 s after it) | host; owner |
| Speaker | playback through OpenHarmony's audio service | a 1 kHz tone played through the application audio interface by the port's test player ([`audio/test/ohplay.c`](audio/test/ohplay.c)) was picked up by the phone's two microphones: −51.8 and −62.7 dBFS at 1 kHz during the tone, below −106 dBFS before and after. Nobody listened | host |
| Wi-Fi | works in the owner's own test | relayed by another session on 2026-11-29 at 11:48; what exactly was tried is not recorded. The port's own evidence: `wlan0` appears 15 s into the boot, the switch in Settings turns it on and networks are listed | owner; host |
| Bluetooth | on, low-energy scan, off | through OpenHarmony's Bluetooth service: a 6 s scan gave 489 results from 38 addresses | host |
| Sensors | 15 sensors | the sensor service lists 15 real sensors and no mock one; events arrived from accelerometer, barometer, proximity and light through the public interface, and from gyroscope and pedometer when asked for as a system service | host |
| Vibrator | effects through the vibrator service | `haptic.effect.hard` switched the motor on for 59 ms according to the kernel's state. Nobody felt it | host |
| GNSS | the engine starts and stops | through OpenHarmony's location service the modem accepted start and stop. No position indoors in 15 s; not tried under open sky | host |
| Clock | time survives a reboot | restored at 5 s of uptime from the RTC counter and a stored offset; phone and host agreed to the second | host |
| Battery | level, charging state, health, plug type, voltage, temperature | read by OpenHarmony's battery service from the kernel. Remaining energy, charge type and average current carry nothing usable | host |
| Cameras | preview and photos with the back and the front camera, video recording with the back camera, in the stock Camera application | the application's preview stream (1440 × 1080) and photo stream (4000 × 3000 back, 2304 × 1728 front) are configured and the shutter saves JPEGs to the media library. A recording of about six seconds is an MP4 file with a sound track and a picture track: H.264, 1920 × 1080, 173 samples at 29.9 a second, every sample parses. Numbers only: no picture of the room was taken off the phone or looked at, and nobody looked at the screen ([`camera/README.md`](camera/README.md)) | host |
| Cameras, which way up | the back camera's picture, the application's controls, the rotation of photos and recordings | the owner reported "the camera app is upside down" in the evening of 2026-11-29. Since then the driver turns the back camera's frames by a half turn and the application's direction tables are corrected. With the phone lying flat: the glow of the camera's lamp lies on the side of the picture where the lamp is, in the viewfinder and in a photo; the application takes the phone for upright, draws its zoom label upright, saves a photo as 3000 × 4000 and marks a recording "show turned 90 degrees". **Nobody has looked since**; landscape positions and the front camera are not measured ([`camera/README.md`](camera/README.md), "Which way up") | host |
| Video encoder | H.264 on the phone's hardware encoder, for the Camera application and through OpenHarmony's codec service | generated pictures of 320 × 240 to 1920 × 1080 come back as one access unit each and decode on the host to the pictures that went in; through the codec service 45 pictures in, 45 access units out, from buffers and from a surface ([`venc/README.md`](venc/README.md)). H.264 only; nobody has played a recording | host |
| User storage, media library | the user's storage is mounted and the account counts as unlocked | `acm dump -i 100` says `Verified: true` after a boot, `/storage/media/100/local` is mounted, the media library process stays up and takes the Camera application's photos. Before the parameter of known issues, table 2, none of this held, and the Camera application froze waiting for the media library. Gallery and the file picker were not tried | host |
| Removing directories | OpenHarmony's services can remove a directory that holds something | on this kernel the utility library's two removal functions returned "done" and removed nothing. With the library rebuilt from patched source a planted tree is gone after either function, and `bm clean` empties an application's cache, which it did not before ([`system/README.md`](system/README.md)) | host |

The owner's observations of 2026-11-29 (the picture, Wi-Fi, the camera) were all reported
during one boot, the one from 11:31 to 12:18. It ran the vendor image from before the fix
of known issue 1 (`vendor-bridge4-gpu.img`), and the host had set a one-hour screen
timeout, so the panel was not powered down while the owner looked. With the vendor image
that is on the phone now, the picture on the glass after a wake is measured by the host
(known issue 1). The owner then woke the phone with the power key, at 14:12 that day,
and reported "finger swipe worked. camera is nt working". The cameras were brought up after
that report. The owner looked at the camera once more, at 20:48 that evening, and reported
"the camera app is upside down"; what was changed for that has not been seen by anybody.

### Does not work, or is open

| Part | State |
|---|---|
| The camera, seen by a person | not done since the changes of 2026-11-30. Whether the back camera's picture stands upright now rests on one measurement with the camera's lamp. Landscape positions, the front camera's recording and the blurred still between photo and video mode are not measured ([`camera/README.md`](camera/README.md), known gap 1) |
| Playing a recording, video decoders | not tried. The recordings have the right structure; whether Gallery or any player on the phone shows them is open |
| H.265, and the codec list | not bridged. The build's codec list is another phone's: an application that asks for H.264 by type gets the working encoder, one that picks a listed hardware encoder by name or asks for H.265 gets an error ([`venc/README.md`](venc/README.md)) |
| Directory removal outside the utility library | 15 more files of the system image carry a copy of the code that cannot remove directories on this kernel: 14 libraries (media framework, updater, mission manager) and the utility library's Rust binding. No use of a copy was found and none was ruled out. The complete fix is the missing system call in the kernel ([`system/README.md`](system/README.md)) |
| Updating an application that has native libraries | failed before the utility library was rebuilt (`installd rename dir failed`); not tried again since |
| Microphones through OpenHarmony | not tested. The microphones were recorded straight from ALSA only; the capture adapter is in the image |
| Earpiece, headset | no route set up; only the speaker and the two microphones |
| Bluetooth beyond scanning | classic discovery ran and found no device in any run; pairing, connections and audio were not tried |
| Telephony | not connected. The modem is online and answers on its AT channel (`+CFUN: 0`, no SIM in the phone); OpenHarmony's radio layer is not attached to it |
| Fingerprint, NFC | not started |
| Thermal policy | none from OpenHarmony: its configuration is the generic default and all eight of its sensors read 0. The kernel's own thermal zones act alone; 53 zones expect a user-space daemon that does not run |
| Kernel suspend | held off for good by a wake lock (known issues, table 2) |
| Browser sample | `ohos.samples.browser1` does not start (the desktop process logs `startFail=1`); not looked into |
| SELinux | permissive, with OpenHarmony's policy loaded; nothing was tried in enforcing mode |
| Boot slots | neither slot is marked "successful", and both hold the OpenHarmony boot image. The try counter of slot A has stood at seven through every plain reboot since slot B lost its flag, for a reason nobody here knows; if it ever runs out, `fastboot set_active a` from a computer brings the slot back. Slot B was never booted ([`docs/FLASHING.md`](docs/FLASHING.md#8-ways-back)) |
| Wi-Fi on the new layout | the radio is up and scans both bands, but the one network the phone knows was off the air when the layout was changed, so no connection has been made since |
| Updates | no update mechanism. Images are changed with development tools only |
| Westlake | runs since 2026-11-30: Play Store apps install as OpenHarmony apps and start from their icons, after a reboot too; Goodreads crashes in its Bugsnag library since then ([`westlake/README.md`](westlake/README.md)) |

## Known issues

### 1. The panel stayed black after a screen-off: cause and fix

**Symptom.** After the display had been switched off once and on again, the glass stayed
black until a reboot. The kernel ran the full panel-on sequence without errors, and the
DRM state, the backlight and the scan-out buffer were correct. The panel showed a picture
only in the state the bootloader left it in. The first session saw it, and the owner saw it
again on 2026-11-29 ("screen is black") while a screenshot looked normal.

**Cause.** The phone's display driver (msm SDE) programs a plane's hardware only when the
plane's state has changed since the last commit: `sde_plane_sspp_atomic_update()` in
`techpack/display/msm/sde/sde_plane.c` returns early when nothing is dirty. The display
controller loses that programming when it is powered down. The driver has a flag that
forces everything to be programmed again, and sets it from a power event handler that is
registered only while the CRTC is enabled (`sde_crtc.c`). So a CRTC that is switched off
and on again with the same plane still attached, same size, same format, gets nothing
programmed again, and the panel is sent black frames for as long as the plane stays
attached. OpenHarmony's composer switched the display off and on with the connector's DPMS
property and left its plane attached. Android's composer takes all planes off the CRTC in
the commit that switches it off, which is why the same kernel shows a picture after every
wake under Android.

The cause was read from the kernel source; no kernel was built to prove it. Two
measurements fit it. In the black state the panel's own invert command moved the liquid
crystal by the full white-to-black swing, so the panel was awake and showing black frames
that it was being sent. And with the planes detached at power-down the picture is there
after every power cycle that was measured, where before it was there after none.

**Fix, on the phone since 2026-11-29.**
[`platform/0008-detach-planes-at-power-down.patch`](platform/0008-detach-planes-at-power-down.patch):
for "display off" the composer makes one atomic commit that takes every plane off the CRTC
and switches the CRTC off, and then sets the DPMS state. The first frame after the wake
attaches the plane again, and that programs everything. The panel is powered down while
the screen is off, as under Android. A frame that arrives while the CRTC is off is refused
by the kernel: one `drmModeAtomicCommit failed -22` line in the log per screen-off.

**Whether the glass shows the picture cannot be read from the system.** A screenshot is
drawn again by the render service. The scan-out buffer (read with `fbdump`) is what is
sent to the panel. Two detectors were tried and gave nothing: the panel's content-adaptive
backlight shows no measurable response to black or white content, and the ambient light
sensor sees about 430 lux of drifting room light, in which backlight full against 0 makes
no consistent step.

What does see the glass is the touch sensor. It sits inside the LCD cell, and its raw
capacitance map (36 × 16 electrodes of about 800 counts, read from the touch driver's
debug file `/proc/touchpanel/debug_info/baseline`) shifts by a little under one count
between white and black above an electrode. [`fbpaint.c`](../../common/tools/fbpaint.c) paints
white, black and half-and-half patterns straight into the scan-out buffer while the
display is reported off with the panel powered and the backlight at 0, so nothing is
visible. [`tools/tp_picture.sh`](tools/tp_picture.sh) runs the patterns and the readings
on the phone, [`tools/tp_picture.py`](tools/tp_picture.py) analyses them, and
[`tools/panel_cycle.sh`](tools/panel_cycle.sh) does real power cycles and leaves the phone
in the state the reading needs. The figure used is the top/bottom contrast: per electrode,
the reading under white-over-black minus the reading under black-over-white, then the top
half of the sensor minus the bottom half.

| State of the phone, 2026-11-29 | top/bottom contrast, counts | t | Picture |
|---|---|---|---|
| composer before the fix, panel as the bootloader left it | −0.81 ± 0.03 | −23.6 | yes |
| the same, after one power-down and power-up | +0.03 ± 0.02 | +1.3 | no |
| the same, after display-on was sent again by hand | +0.03 ± 0.04 | +0.8 | no |
| the same, power cycle with the touch driver notified in Android's order | −0.10 ± 0.04 | −2.5 | no |
| composer with the fix, as booted | −0.75 ± 0.04 | −20.8 | yes |
| with the fix, after one power cycle | −0.82 ± 0.03 | −24.0 | yes |
| with the fix, after three more | −0.81 ± 0.04 | −21.8 | yes |
| with the fix, after a 5 s screen timeout and a power-key event | −0.79 ± 0.04 | −20.6 | yes |
| with the fix, one more cycle, with the tools as they are in this repository | −0.86 ± 0.04 | −21.3 | yes |

In the black state the panel's invert command (DCS `21` against `20`, sent through the
display driver's `write_panel_reg` file) gave −0.85 ± 0.02 for the whole map, the same as
white against black with a picture. The left/right pattern is weak and not repeatable on
this panel (−0.03 to −0.43 with a picture) and is not used for the verdict.

To take a reading (the test tools of [`docs/FLASHING.md`](docs/FLASHING.md#6-the-first-boot)
have to be on the phone; do not run it while someone uses the phone):

```sh
hdc -t SERIAL shell 'cd /data/local/tmp/tools && sh panel_cycle.sh 1 && sh tp_picture.sh /data/local/tmp/tpp 3;
    rm -f /data/local/tmp/larry-panel-keep-powered; cd /data/local/tmp && tar czf tpp.tgz tpp'
hdc -t SERIAL file recv /data/local/tmp/tpp.tgz WORK/tpp.tgz
tar xzf WORK/tpp.tgz -C WORK && python3 ports/larry/tools/tp_picture.py WORK/tpp
```

Each reading of the map makes the touch driver load the touch firmware again. In the runs
above that happened more than five hundred times, and the picture, where there was one,
stayed.

**Checked on the phone with the fix**, on 2026-11-29, all by the host:

| Check | Result |
|---|---|
| Composer log at each screen-off | `crtc 80 off, 4 planes detached`, then `power status 3 ret 0: panel follows dpms` |
| Kernel log | the panel is powered off after each screen-off and powered on at each wake |
| Picture after a wake | the table above: five readings, each after one or more real power cycles, all with a picture |
| Screen timeout (set to 5 s for the test), then a power-key event written to the key's device | the power manager went inactive and the panel was powered off; after the key it was awake, reason power key; reading with a picture |
| Power-key events on, off, five times | awake and asleep each time; backlight on 0.26 s after the key event (0.03 s to the start of the panel power-on, 0.22 s for the panel) |
| Touch driver | in the kernel log of the last eight power cycles it suspended at every power-off and resumed at every wake (`larry-touchd` sends the resume), 0.3 s after the key event in the one that was timed. A finger on the glass was not part of any test |
| Ten more off/on cycles | the composer and the render service hold as many open files after as before (21 and 64) |
| In all | more than twenty power cycles in one boot; no crash or freeze log was written in that boot |
| Driver check after the boot with this image | same results as on the boot before: 15 sensors, vibrator, Bluetooth, clock |

**Seen by the owner** after these measurements, once: the phone had been asleep with the
panel powered down for five and a half minutes, the owner pressed the power key and
reported "finger swipe worked". The phone's log has the key event, the panel power-on and
the backlight 0.22 s after it. That is one wake; nobody has used the phone over a day with
this image yet.

**The earlier workaround is still in the library, as a switch.**
[`platform/0007-keep-panel-powered.patch`](platform/0007-keep-panel-powered.patch) was on
the phone for an hour and a half on 2026-11-29: the composer never powered the panel down,
"display off" was backlight 0 with the panel still scanning out, and
[`larry-touchd`](vendor/src/larry-touchd.c) held the touch input device while the screen
was dark so that touches on it reached nothing. It worked (screen timeout, a real power-key
press with the backlight on 18 ms later, taps held back) at the cost of a powered panel and
display pipeline while dark. Creating `/data/local/tmp/larry-panel-keep-powered` on the
phone selects it again at the next power request, and removing the file returns to the
real power-down. The picture check above uses it for its dark state.

**For later images.**

- A vendor image built on one from before the fix loses it: on `vendor-bridge4` or older
  the black panel is back, on `vendor-bridge5-keep-powered` the panel is never powered
  down. Every later vendor image has to start from `vendor-bridge6-plane-detach` or carry
  its composer library.
- Anything that writes the backlight node in sysfs directly goes behind the composer's
  back. A test of the port did that while the phone was in use, on the image that kept the
  panel powered: the screen stayed dark and touch stayed held back until the level was
  written back by hand.

### 2. Workarounds that are in the images

| Workaround | Why it is there | Cost | Where the fix belongs |
|---|---|---|---|
| Mesa cleans the CPU cache over every new window buffer ([`gpu/patches/0023`](gpu/patches)) | the first frame drawn into a new buffer had runs of zero pixels: the kernel does not flush the cache over the new pages of such a buffer ([`docs/notes/gpu.md`](docs/notes/gpu.md), defect 2; read from the kernel source, no kernel was built to prove it) | about 3.6 ms once per 10 MB buffer in each process. It covers buffers drawn through an EGL window surface only | the kernel's `get_pages()` in `msm_gem.c`, or the buffer allocator |
| The audio service is stopped when no sound card appears within 20 s of starting the audio DSP ([`larry-bridge.sh`](vendor/stage/bin/larry-bridge.sh)) | without a sound card the desktop's calls into the audio service block, and the lock screen and desktop freeze and restart for ever | no sound on that boot | a fallback, not a fix: the audio service should cope with a missing card |
| `larry-touchd` reads three sysfs files ten times a second | the touch driver is resumed by a notification that the display driver sends only when the panel is switched on through its own power property, which OpenHarmony's composer does not use; `larry-touchd` sees the panel come on and sends that notification from user space | a wake-up every 0.1 s, and up to that long before touch follows the screen | the composer should set the panel's power property, or the kernel should send the notification on every panel power-on |
| The kernel never suspends: the wake lock `larry_no_suspend` is taken at boot and never released | nothing has shown that this kernel resumes under OpenHarmony, and a phone that does not come back needs a hand | idle drain, not measured. Screen off and on here is **not** suspend and resume: no test on this page says anything about resume | suspend and resume have to be brought up with someone at the phone |
| Developer mode is forced on in the system image ([`devmode/`](devmode)) | this kernel has no `/proc/dsmm/developer`, so OpenHarmony's init never learns the developer-mode state and the hdc daemon exits at once | the hdc daemon gives a root shell over USB, and the port's host got it with no confirmation on the phone. For development only | a developer-mode switch that works on this kernel |
| The user's storage is made of plain bind mounts: `const.distributed_file_property.enabled=false` in [`product_larry.para`](vendor/stage/etc/param/product_larry.para) | the phone's kernel has no `hmdfs`, and without it starting the user's storage failed at every boot, the account never counted as unlocked and the media library did not run | nothing of OpenHarmony's distributed file system: no files shared between devices | `hmdfs` in the kernel, which means a new boot image |
| A camera preview for the screen is converted to RGBA by the camera driver ([`camera/vdi/frames.cpp`](camera/vdi/frames.cpp)) | Mesa on this phone imports RGB buffers only, so the render service cannot draw the YUV buffers a camera normally fills | one conversion of every preview frame on the processor; not measured | YUV import in Mesa's zink/Turnip path |
| The camera daemon gets three stand-in libraries in place of the phone's ([`camera/vendor/bin/larry-camd.sh`](camera/vendor/bin/larry-camd.sh)) | the thermal client library hangs a camera close when Android's thermal daemon is not there; SenseTime's two face libraries were left out at the owner's request | no camera figures reach a thermal daemon (there is none); no face attributes or tracking from SenseTime's code. Qualcomm's face detection stays | a thermal policy of OpenHarmony's that knows about the camera |
| The camera driver turns every frame of the back camera by a half turn: `LARRY_CAMERA_HALF_TURN=0` in [`larry-camera-host.sh`](camera/vendor/bin/larry-camera-host.sh) | the frames the phone's camera library delivers here are a half turn off the orientation it reports (the owner's "upside down", the kernel's device tree, a measurement with the lamp) | none in time: the turn happens in the copy that is made anyway. If the measurement was read the wrong way, the back camera is upside down now, and that one line undoes it | whatever tells the phone's camera library how the sensor is mounted; under Android the same library delivers upright pictures |
| The stock Camera application's two packages are replaced by patched ones in the system image ([`camera/app/patch_camera_app.py`](camera/app/patch_camera_app.py)) | its substitute for the motion service takes an upright phone for one lying on its side, and three of its tables hold the rotations of another back camera | 18 places of compiled code changed without the source, for one version of the application; the packages are signed again with OpenHarmony's public sample key, as the stock ones are | the application's source |
| `libutils.z.so` in the system image is rebuilt from patched source ([`system/c_utils/`](system/c_utils)) | the kernel has no `faccessat2` system call, and OpenHarmony's directory removal asks in a way that needs it: it removed nothing and reported success | one library of the image is not the build's. 15 other files with the same code are not fixed | `faccessat2` in the kernel, which means a new boot image; and the patch in OpenHarmony's source |
| The hardware encoder is reached through the name of a library the open-source tree lacks, `libavcenc_ohos.z.so` ([`venc/avcenc_ohos.c`](venc/avcenc_ohos.c)), and the camera driver encodes the Camera application's recordings itself | this build has no encoder for the phone: its codec list is another phone's, and the Camera application expects H.264 from the camera driver | the working encoder is listed as a software codec, under a name that says nothing of the hardware; H.264 only | a codec component for the phone's video driver and a codec list of its own |
| Images are changed by writing changed blocks from the running phone ([`tools/sync_image.py`](tools/sync_image.py)) | it lets the port go on with nobody at the phone | development tooling, not an update mechanism: it writes under a mounted file system, needs the exact image that is on the phone, and depends on a reboot right after | a real update path does not exist yet |

Two more choices with a cost. The modem's storage service works on copies in RAM, so that
the partitions with the radio calibration are never written: what the modem stores is gone
at the next boot. And the sensors need the phone's own Android sensor daemon, which runs in
a chroot made of the phone's Android partitions; the cameras' daemon runs in the same
chroot.

## Images on the phone

| Partition | Image | SHA-256 |
|---|---|---|
| `boot_a`, `boot_b` | `boot-oh7-larry.img` as `platform/build-boot.py` makes it: the kernel with both patches, OpenHarmony's ramdisk, the plain first stage ([`docs/FLASHING.md`](docs/FLASHING.md#42-the-boot-image)) | `fe0cf41f05cd5680004fde1ed7dcc1222068982e9f59eb46a1b9fcf83c4bf047` |
| `ohroot_a` | `system-cam2.img`: the build's system image, adapted, with developer mode and the GPU libraries, the Camera application's corrected packages and the rebuilt `libutils.z.so` | `a2b92fba49c63e72da1c908cd423a43b1d158ea39e232d4a490f460c8648739e` |
| `ohvendor_a` | `vendor-bridge13-guard.img`: the bridge layer, the GPU libraries, the composer with the fix of known issue 1, the cameras with the half turn and the encoder, the encoder library for the codec service, and `/data` on the phone's data partition | `ec2542eb19629aa33cf653c22bd7278a0959b4ce0d3ce3d975b08eeba9c87a56` |
| `ohcompat_a` | `compat.img`: the C library, linker and native libraries of the phone's Android build, for its driver programs to run on (328 MiB) | `39f7abc3ebc578b027b28ec541e23206ec2811011baca21f7638d412b4ea8012` |
| `userdata` | OpenHarmony's data (104 GiB) | |
| `ohdata_a` | the spare for `/data`: the data as they were when they moved to `userdata` | |

The partitions with a hash were read back on the phone after they were written (the boot
and compat images on 2026-11-29, the system and vendor images on 2026-11-30) and hash to
these images. The images themselves are kept outside the
repository, which holds text only. They are not exactly what the scripts here produce:
[`docs/FLASHING.md`](docs/FLASHING.md#48-how-far-the-scripts-alone-get) lists the
differences.

What is left of Android on the phone: its driver partitions in `super` (`vendor_a`, `odm_a`,
`vendor_dlkm_a`), its firmware partitions and `persist`, which are what the port's drivers
run from, read-only ([`docs/BINARIES.md`](docs/BINARIES.md), section 5), and the compat
image. `system_a`, `system_ext_a` and `product_a` are deleted and Android's data are
erased ([`docs/FLASHING.md`](docs/FLASHING.md#10-openharmony-only-android-off-the-phone)).

## Layout of this directory

| Path | What |
|---|---|
| [`docs/`](docs) | the pages listed at the top |
| [`capture-recovery.py`](capture-recovery.py) | saves the OS partitions under LineageOS before anything is flashed |
| [`build-probe.py`](build-probe.py), [`probe-init.c`](probe-init.c) | the first session's early probe: a boot image that runs from RAM and only reports over USB |
| [`kernel/`](kernel) | the two patches to the phone's kernel |
| [`platform/`](platform) | first stage of the boot, the scripts for the boot, system and base vendor image, the first flash, the patches `0001` to `0008` (display composer and buffer allocator, Mesa's software path, power manager), the composer build, and `oh_only.py`, the two flashing sessions that take Android off the phone |
| [`devmode/`](devmode) | developer mode in the system image, and flashing a small image through fastbootd |
| [`vendor/`](vendor) | the bridge layer of the vendor image: `stage/` (boot scripts and configurations as they lie in the image), `src/` (`larry-touchd.c`, and `larry-lp.c` and `larry-reset.c` of the OpenHarmony-only layout), `build_vendor.py` |
| [`compat/`](compat) | `build_compat.sh`: the extract of Android's system partition that the phone's driver programs run on once Android is gone |
| [`bridge/qcom-daemons/`](bridge/qcom-daemons) | the N30 parts of the modem helpers (`pd-mapper`, `rmtfs`, `tqftpserv`) and the Wi-Fi firmware helper `larry-wlfw` |
| [`audio/`](audio), [`bt/`](bt), [`gnss/`](gnss), [`sensors/`](sensors), [`misc/`](misc), [`telephony/`](telephony) | per hardware area: the adapter between OpenHarmony's driver interface and the phone's driver, its build script, probes and tests. `misc/` has the vibrator and the clock; `telephony/` has two probes and nothing else |
| [`gpu/`](gpu) | the Mesa build script, the 27 patches, the scripts that put the libraries into the images, tests |
| [`camera/`](camera) | the cameras: the daemon that runs the phone's Android camera library, OpenHarmony's driver library for it, the start scripts and configuration for the vendor image, test programs, and `app/patch_camera_app.py` for the Camera application's packages; its own [`README.md`](camera/README.md) |
| [`venc/`](venc) | the hardware H.264 encoder: the client of the phone's video driver, the library the codec service opens, tests at three levels, `mp4stat.c`; its own [`README.md`](venc/README.md) |
| [`system/`](system) | changes to the system image after developer mode and the GPU libraries: `c_utils/` (the patch, the script that rebuilds `libutils.z.so` outside the tree, a test, a probe of the kernel, a search of an image for other copies); its own [`README.md`](system/README.md) |
| [`tools/`](tools) | host tools for the loop without hands (`sync_image.py`, `reboot_oh.py`, `check_drivers.sh`), `move_data.sh` for the move of `/data` to the phone's data partition, the backup of the device-unique partitions (`backup_parts.py`), the frame-rate probe (`fps_probe.py`), the GPU driver probe (`kgsl_probe.c`) and the picture check of known issue 1 (`panel_cycle.sh`, `tp_picture.sh`, `tp_picture.py`). `sync_image.py`, `backup_parts.py` and `fps_probe.py` hold only what is the N30's own (where its partitions lie, which ones a backup leaves out, the gestures) and call the tool of the same name in `common/tools`, so they need the whole repository |
| [`build-ndk.sh`](build-ndk.sh) | builds everything that needs only an OpenHarmony NDK |
| `platform/peripherals/` | candidates from a parallel session, not boot-tested, not part of this commit |

The tools that do not depend on the model are in [`common/tools/`](../../common/tools), shared
with the other models: `patch_image.py` (files and directories into a copy of an ext4 image; a
replaced file keeps its old blocks, so that the result can be written under a running phone),
`sync_image.py` (writes the changed blocks, verified), `backup_parts.py`, `lp_extents.py` (the
partition table inside `super`), `slot_flag.py` (the slot flag calculation), `fps_probe.py`,
`ui.py` (the screen by its visible text), the screen dump and its converter (`fbdump.c`,
`fb2png.py`), `fbpaint.c` of the picture check, and three tools that say something about a
picture without taking it off the phone (`fbstat.c`: numbers about what the panel is being
sent; `jpgstat.c`: numbers about a JPEG file; `fbglyph.c`: one small control of the user
interface as characters). All were written during this port; `patch_image.py` and `ui.py` have
been there since 2026-11-29, the others moved there on 2026-11-30.
[`common/README.md`](../../common/README.md) says where each has run.

## Limits that the port keeps

Spelled out in [`docs/FLASHING.md`](docs/FLASHING.md#9-limits-that-were-kept-and-why):

- the modem's storage partitions, the OPLUS copies of them and `persist` are never written;
- the partition table of the boot storage unit is not written, which is why no slot is
  marked successful;
- a new kernel or first stage is not flashed with nobody at the phone, and the C library
  of the system image is not changed that way either;
- the kernel does not suspend.

## History

- 2026-11-27 and 28, first session: capture of the LineageOS partitions, RAM-only boot
  probes, the kernel with OpenHarmony's interfaces, the first install into `super`, the
  display patches and a software renderer. The owner saw the desktop on one boot. At the
  end of that session the screen went black after the boot animation, touch was not
  verified and the hdc connection had never come up. Its full record is [`docs/codex-bringup-record.md`](docs/codex-bringup-record.md), with a
  table of what has changed since.
- 2026-11-28, late: developer mode forced on in the system image; the hdc root shell
  works from then on, and so does every later change without hands.
- 2026-11-29: the bridge to the phone's own drivers (audio, modem, Wi-Fi, Bluetooth,
  sensors, vibrator, GNSS, clock), the GPU, a check of the glass that needs nobody at the
  phone, and with it the cause of the black panel after a screen-off and its fix in the
  composer.
- 2026-11-29, later: the cameras, after the owner's "camera is nt working". The phone's
  Android camera library runs in a daemon of its own and OpenHarmony's camera host gets the
  pictures from it; the user's storage is mounted without `hmdfs`, which the media library
  had been waiting for; SenseTime's face libraries are left out at the owner's request.
  Preview and photos work in the stock Camera application, video recording does not.
- 2026-11-29, evening: Android off the phone, at the owner's "flash the entire phone with
  oh 7.0, no android". Both boot slots get the OpenHarmony boot image, now the one the
  scripts here build; a 328 MiB extract of Android's system partition replaces it for the
  driver programs; OpenHarmony's data move to the phone's data partition; Android's
  system partitions are deleted and its data erased.
- 2026-11-29, night, to 2026-11-30: video recording, at the owner's "yes do hardware
  encoder". The phone's hardware H.264 encoder is used straight from its kernel driver, by
  the camera driver for the Camera application and by a small library for OpenHarmony's
  codec service. After the owner's "the camera app is upside down": a half turn of the
  back camera's frames in the driver, and the Camera application's direction tables
  corrected in its packages. On the way, the reason why no service could remove a
  directory on this kernel (a system call from Linux 5.8), and the utility library rebuilt
  without it; the boot guard no longer needs the system image's libraries for its way
  back to the bootloader.
