# OpenHarmony 7.0 on the OnePlus Nord N30 5G (`larry`)

OpenHarmony 7.0.0.38 runs on one OnePlus Nord N30 5G (model CPH2513, SoC SM6375), on the
phone's own 5.4 kernel. It was installed beside LineageOS; since the evening of 2026-11-29
it is the only system on the phone: Android's system partitions, its data and its boot
images are gone. The hardware is driven by the phone's own vendor kernel modules and
firmware, used from the driver partitions where LineageOS kept them. This page is the
state on 2026-11-29.

| Page | What it is |
|---|---|
| [`docs/FLASHING.md`](docs/FLASHING.md) | the whole procedure, from an unlocked phone on LineageOS to the images below, with the ways back, and the last step that takes Android off the phone (section 10). It is the record of one phone written as a procedure: nobody has repeated it from start to end |
| [`docs/BINARIES.md`](docs/BINARIES.md) | every binary the port puts on the phone: its source, the script that builds it, what was rebuilt and compared |
| [`docs/notes/gpu.md`](docs/notes/gpu.md) | working notes of the GPU part: decisions, the 27 Mesa patches, defects found, tests |
| [`camera/README.md`](camera/README.md) | the cameras: how the phone's own camera library is run for OpenHarmony, the build, the checks, what is missing |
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
| Cameras | preview and photos, back and front camera, in the stock Camera application | the application's preview stream (1440 × 1080) and photo stream (4000 × 3000 back, 2304 × 1728 front) are configured and the shutter saves JPEGs to the media library: five photos on the boot of the image that is on the phone now. The preview rectangle of the scan-out buffer is not black and changes; a photo's coarse brightness grid fits the preview's in one orientation. Numbers only: no picture was taken off the phone or looked at, and nobody looked at the screen. Photos of this application come out a quarter turn off, and video recording does not work: see the next table and [`camera/README.md`](camera/README.md) | host |
| User storage, media library | the user's storage is mounted and the account counts as unlocked | `acm dump -i 100` says `Verified: true` after a boot, `/storage/media/100/local` is mounted, the media library process stays up and takes the Camera application's photos. Before the parameter of known issues, table 2, none of this held, and the Camera application froze waiting for the media library. Gallery and the file picker were not tried | host |

The owner's observations of 2026-11-29 (the picture, Wi-Fi, the camera) were all reported
during one boot, the one from 11:31 to 12:18. It ran the vendor image from before the fix
of known issue 1 (`vendor-bridge4-gpu.img`), and the host had set a one-hour screen
timeout, so the panel was not powered down while the owner looked. With the vendor image
that is on the phone now, the picture on the glass after a wake is measured by the host
(known issue 1). The owner then woke the phone with the power key, at 14:12 that day,
and reported "finger swipe worked. camera is nt working". The cameras were brought up after
that report; the owner has not tried them since.

### Does not work, or is open

| Part | State |
|---|---|
| Video recording | the recording has sound and no picture. The camera delivers the video frames, but this OpenHarmony build has no H.264 encoder that works on the phone: its codec list names Rockchip hardware encoders, and the software fallback needs a library the open-source tree does not have ([`camera/README.md`](camera/README.md), known gap 1) |
| Photo rotation in the stock Camera application | photos are saved a quarter turn off: the application's substitute for the motion service asks for the wrong rotation in every position the phone was measured in. The driver turns a photo as the interface defines, and an application that asks for the standard rotation gets an upright photo ([`camera/README.md`](camera/README.md), known gap 2). Not seen with the phone held upright: nobody held it |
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
| Westlake | launching an Android app through Westlake has not been tried on this phone |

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
between white and black above an electrode. [`tools/fbpaint.c`](tools/fbpaint.c) paints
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
| `ohroot_a` | `system-gpu.img`: the build's system image, adapted, with developer mode and the GPU libraries | `e8f417d7c6b90525dcd0e17f43f61a89b57ed1d937104e9f76fc55e942fadbbc` |
| `ohvendor_a` | `vendor-bridge11-layout.img`: the bridge layer, the GPU libraries, the composer with the fix of known issue 1, the cameras, and `/data` on the phone's data partition | `67385e77a6dd85c39de00e430d4aa92c4b67fd774e5039f73f5609f87a6ae132` |
| `ohcompat_a` | `compat.img`: the C library, linker and native libraries of the phone's Android build, for its driver programs to run on (328 MiB) | `39f7abc3ebc578b027b28ec541e23206ec2811011baca21f7638d412b4ea8012` |
| `userdata` | OpenHarmony's data (104 GiB) | |
| `ohdata_a` | the spare for `/data`: the data as they were when they moved to `userdata` | |

The partitions with a hash were read back on the phone after they were written, on
2026-11-29, and hash to these images. The images themselves are kept outside the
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
| [`camera/`](camera) | the cameras: the daemon that runs the phone's Android camera library, OpenHarmony's driver library for it, the start scripts and configuration for the vendor image, test programs; its own [`README.md`](camera/README.md) |
| [`tools/`](tools) | host tools for the loop without hands (`sync_image.py`, `reboot_oh.py`, `check_drivers.sh`), `move_data.sh` for the move of `/data` to the phone's data partition, the backup of the device-unique partitions, the partition table reader, the slot flag calculation, frame-rate and screen-dump tools, the picture check of known issue 1 (`fbpaint.c`, `panel_cycle.sh`, `tp_picture.sh`, `tp_picture.py`), and two tools that give numbers about a picture without taking it off the phone (`fbstat.c`: what the panel is being sent; `jpgstat.c`: a JPEG file) |
| [`build-ndk.sh`](build-ndk.sh) | builds everything that needs only an OpenHarmony NDK |
| `platform/peripherals/` | candidates from a parallel session, not boot-tested, not part of this commit |

Two tools that do not depend on the model are in [`common/tools/`](../../common/tools):
`patch_image.py` (files and directories into a copy of an ext4 image) and `ui.py` (the
screen by its visible text).

## Limits that the port keeps

Spelled out in [`docs/FLASHING.md`](docs/FLASHING.md#9-limits-that-were-kept-and-why):

- the modem's storage partitions, the OPLUS copies of them and `persist` are never written;
- the partition table of the boot storage unit is not written, which is why no slot is
  marked successful;
- a new kernel or first stage is not flashed with nobody at the phone;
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
