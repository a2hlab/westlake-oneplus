# The N30's cameras under OpenHarmony 7.0

State on 2026-11-30, on the vendor image `vendor-bridge13-guard.img` and the system image
`system-cam2.img`.

- **Works:** the stock Camera application shows the preview of the back and of the front
  camera, takes photos with both and saves them to the media library, and records video
  with the back camera: 1920 × 1080 at 30 frames a second, with sound, encoded by the
  phone's hardware encoder ([`../venc/README.md`](../venc/README.md)). Switching between
  the cameras works. The zoom bar offers 1x, 3x and 6x; no step was tapped.
- **Which way up:** the owner looked at the camera in the evening of 2026-11-29 and
  reported "the camera app is upside down". Since then the driver gives the back camera's
  pictures a half turn, and the Camera application's packages in the system image have
  their direction tables corrected. Both are measured with the phone lying flat, by
  numbers. **Nobody has looked at the result.** The section "Which way up" says what is
  measured and what is reasoned, and names the one line to change if the back camera's
  picture now stands the wrong way.
- **Not tried:** a recording with the front camera, any position of the phone other than
  lying flat, playing a recording.

Everything here was checked from the host through the hdc shell, with numbers only: no
picture of the room was taken off the phone or looked at, and nobody looked at the screen.

## How it fits together

```
 Camera application ── camera_service ── camera_host (uid camera_host)
                                           │ stock libcamera_host_service_1.0.z.so
                                           │ loads vdi/ = libcamera_host_vdi_impl_1.0.z.so
                                           │
                        abstract socket "larry-camd", SOCK_SEQPACKET (proto/camd_proto.h)
                        requests and replies; camera buffers cross once, as file descriptors
                                           │
 ───────────── OpenHarmony above, the Android root directory below ─────────────
                                           │
                    larry-camd (android/larry_camd.c), root, chroot /vendor/android/system
                        mount namespace and binder devices of its own
                        loads the phone's /vendor/lib64/hw/camera.qcom.so (HAL3 module)
                        buffers from the phone's gralloc core (android/gralloc_shim.cpp)
                                           │
                             camera.ko, from the phone's vendor_dlkm partition
```

The phone's own camera library does all the camera work, as under Android: sensors, image
processing, focus, exposure, JPEG encoding. It is an Android program's library, so it runs
in an Android program, `larry-camd`, inside the chroot that the sensor daemon already uses
([`../vendor/stage/bin/larry-android-root.sh`](../vendor/stage/bin/larry-android-root.sh)).
OpenHarmony's side is a driver library for the stock camera host service; it translates
between OpenHarmony's driver interface and the daemon's protocol and copies each frame from
the camera's buffer into the buffer of the consumer's surface. For a recording of the stock
Camera application it also encodes the frames, on the phone's hardware encoder (item 6
below).

| Path | What |
|---|---|
| [`proto/camd_proto.h`](proto/camd_proto.h) | the messages between the daemon and its client |
| [`android/larry_camd.c`](android/larry_camd.c) | the daemon |
| [`android/gralloc_shim.cpp`](android/gralloc_shim.cpp), [`android/hal_env.c`](android/hal_env.c) | what the camera library needs around it: graphics buffers from the phone's allocator code, and a service lookup that does not wait five seconds for a service that will never come |
| [`android/thermal_stub.c`](android/thermal_stub.c), [`android/cvface_stub.c`](android/cvface_stub.c) | stand-in libraries, see below |
| [`android/camprobe.c`](android/camprobe.c), [`android/camrun.sh`](android/camrun.sh) | the first probe: the camera library alone, without daemon and without OpenHarmony's side. Last run before the daemon existed |
| [`client/`](client) | the client end of the protocol, in C; used by the driver library and by `camd-test` |
| [`vdi/`](vdi) | the driver library: `larry_camera_vdi.cpp` (the host interface), `daemon.cpp` (the connection), `device.cpp` (an open camera and its streams), `ability.cpp` (capabilities and settings, both ways), `frames.cpp` (pixel conversion, with the half turn), `encoder.cpp` (a video stream that leaves the driver as H.264); `build_vdi.py` builds it, together with [`../venc/larry_venc.c`](../venc/larry_venc.c) |
| [`app/patch_camera_app.py`](app/patch_camera_app.py) | corrects the direction tables in the stock Camera application's two packages (system image), see "Which way up" |
| [`config/camera_host_config.hcs`](config/camera_host_config.hcs) | names the driver library for the host service |
| [`vendor/`](vendor) | what goes into the vendor image as text: the two start scripts, the daemon's init service, the camera host's init service, the Camera application's capability file |
| [`build.sh`](build.sh), [`stage.sh`](stage.sh) | build of the Android side and of two test programs; layout of the files for the image |
| [`tools/`](tools) | test programs and scripts, see "Checks" |

## What it took besides a driver

**1. The user's storage, and with it the media library.** Not a camera problem, and the
reason the Camera application froze whatever the cameras did (the ten freeze logs of the
first day). OpenHarmony's storage service builds the user's storage out of `hmdfs`
mounts; the phone's kernel has no `hmdfs`. Starting the user's storage failed at every
boot, the account never counted as unlocked (`acm dump -i 100`: `Verified: false`), and the
media library, which the Camera application, Gallery and the file picker all wait for,
refused to run. One product parameter makes the storage service use plain bind mounts
instead: `const.distributed_file_property.enabled=false`, in
[`../vendor/stage/etc/param/product_larry.para`](../vendor/stage/etc/param/product_larry.para).
After a boot with it: `Verified: true`, `/storage/media/100/local` is mounted, the media
library stays up.

**2. A capability file for the Camera application.** The stock application
(`com.ohos.camera`) asks the cameras for the sizes in its built-in table for a reference
phone. Its default photo size for the back camera, 4096 × 3072, is not one the N30 offers,
so the camera service refused the photo stream (`ValidateOutputProfile fail! Not in the
profiles set.`) and the application had a preview and no shutter. The application merges a
device file, `etc/camera/CameraProfiles.json`, over its table;
[`vendor/sys_prod/etc/camera/CameraProfiles.json`](vendor/sys_prod/etc/camera/CameraProfiles.json)
gives it sizes the N30 has (photo 4000 × 3000 back and 2304 × 1728 front, previews of
1440 × 1080, 1080 × 1080 and 1600 × 720, video 1920 × 1080 and 1280 × 720) and the zoom
steps 1, 3, 6 for the back camera.

An application cannot read `/vendor/etc`: its sandbox shows it `/system/etc`, parts of
`/vendor/etc` and `/sys_prod`. `/sys_prod` is the product layer of OpenHarmony's
configuration search and an empty directory of the system image on this phone. The vendor
image therefore carries the file under `sys_prod/`, and
[`larry-bridge.sh`](../vendor/stage/bin/larry-bridge.sh) mounts that directory on
`/sys_prod` early in the boot.

**3. RGBA for a preview that goes to the screen.** Mesa on this phone imports RGB buffers
only, so the render service cannot draw the YUV buffers a camera normally fills. The driver
looks at who consumes a preview stream: a display surface gets RGBA 8888 buffers and the
driver converts each frame; a consumer that reads the pixels itself gets the YUV format it
asked for. Video streams keep their format, and a photo is the JPEG the phone's camera
library made.

**4. Stand-ins for three Android libraries, for the daemon only.**
[`vendor/bin/larry-camd.sh`](vendor/bin/larry-camd.sh) binds them over the phone's files in
the daemon's own mount namespace; the phone's partitions are not written.

- `libthermalclient.so`: the real one talks to Android's thermal daemon from a thread that
  retries for ever when there is none, and closing a camera waits for that thread.
- `libcvface_api.so`, `libcvface_fd_api.so`: SenseTime's face libraries, left out at the
  owner's request. Every entry point fails at once, so nothing of SenseTime's is loaded,
  licensed or run. They served face attributes and tracking for OnePlus's own camera
  application. Qualcomm's face detection inside the camera library is untouched.

The daemon also gets binder devices of its own (a second binderfs instance that only its
namespace sees) and runs the phone's vendor service manager on them: the camera library
asks Android's service manager for helper services, and with nobody answering it waits for
ever. OpenHarmony's own binder devices are not shared with it.

**5. The camera host waits for the daemon.** OpenHarmony starts the camera host early, and
a host without cameras tells the camera service that the phone has none. The daemon needs
the Android root directory and then six seconds for the camera library to look at its
sensors (started 12.8 s into the boot, ready at 18.9 s on the boot that was measured). The
host's init service is therefore
[`vendor/bin/larry-camera-host.sh`](vendor/bin/larry-camera-host.sh), which waits for the
daemon's socket, a minute at most, and then becomes the host.

**6. H.264 from the driver, for recordings.** The recorder behind the stock Camera
application asks for its pictures as "surface ES": every buffer of its surface (named
`EncoderSurface`) has to hold one finished H.264 access unit, with its size, its time and a
key-frame flag attached, and the first one has to begin with the parameter sets. The
camera service marks the video stream as H.264 in any case; which of the two a recorder
wants shows in the surface it brings. For this surface the driver hands every video frame
to the phone's hardware encoder ([`vdi/encoder.cpp`](vdi/encoder.cpp) on
[`../venc/larry_venc.c`](../venc/larry_venc.c)) and fills the buffers with what comes back;
a recorder that encodes for itself brings another surface and gets frames, as before.
[`../venc/README.md`](../venc/README.md) has the encoder, its device node and its checks.

## Which way up

Three things decide how a picture stands. Each was wrong in its own way, and each is
changed in the place where it is wrong.

### 1. The back camera's frames: a half turn, in the driver

A camera tells the system by how many degrees its pictures have to be turned clockwise to
stand upright while the phone is held upright: its sensor orientation. OpenHarmony turns
the viewfinder and the photos by that number, and applications count on the usual values,
90 for a back camera and 270 for a front camera.

The phone's camera library reports 90 for the back camera and 270 for the front one (the
daemon's log at start: `camera 0: back, pictures stand upright after 90 degrees clockwise`).
The frames the back camera delivers here do not fit its number: they are a half turn off.
What says so:

- the owner: "the camera app is upside down", before any of this was on the phone;
- the kernel's device tree gives the mounting of the back sensor as 270 degrees, where the
  library says 90 (for the front sensor both say 270);
- a measurement with the camera's lamp.

The measurement. The phone lay flat on a table, screen up (gravity along the phone's axes:
0.8, 2.2, 9.5 m/s²), so the back camera looked at the table from very near and saw nothing:
brightness 1 of 255 everywhere. The lamp, switched on as a torch from the application's
own menu, lights the table next to the lens, and the glow is on the side of the picture
where the lamp is. On this model the lamp sits beside the main lens, toward the middle of
the phone and lower: left of the lens and below it, for somebody who looks at the screen.
An upright picture therefore has the glow at its left edge, below the middle.

What the panel showed was read as a brightness map of 12 rows by 8 columns over the upper
1200 rows of the viewfinder ([`fbstat.c`](../../../common/tools/fbstat.c)). The viewfinder is
1920 rows high in video mode and 1440 in photo mode, so its middle is at row 960 or 720:

| Driver | Mode | Where the glow is | Brightest cell; cells away from the glow |
|---|---|---|---|
| as the library describes the camera | video | right edge, rows 400 to 1000: above the middle | 184; 8 to 17 |
| with the half turn, on trial | video | left edge, from row 800 to the lower end of the map and still rising there: below the middle | 183; 8 to 22 |
| the image on the phone | photo | left edge, rows 600 to 1200, strongest at 900 to 1000: below the middle | 220; 10 to 52 |

A photo taken in the last state, with the lamp on, has the brightest cell of its 4 × 4 grid
in the third row, first column (184 against 16 to 101,
[`jpgstat.c`](../../../common/tools/jpgstat.c)): the photo and the viewfinder agree.

The lamp's place is the model's design as it is publicly pictured. It was not measured on
this phone, and of the three arguments it is the one the test hangs on.

Reporting 270 for the back camera would have been the other way to say it. Applications
assume 90, the stock Camera application in three tables (below), so the driver turns the
pictures instead, for the cameras named in the environment variable
`LARRY_CAMERA_HALF_TURN` of the camera host
([`vendor/bin/larry-camera-host.sh`](vendor/bin/larry-camera-host.sh): `0`, the back camera):

- every frame is written into the consumer's buffer last pixel first, in the copy or
  conversion that happens anyway ([`vdi/frames.cpp`](vdi/frames.cpp)), and into the
  encoder's input likewise ([`../venc/larry_venc.c`](../venc/larry_venc.c));
- a photo is the phone's library's JPEG, and the library is asked for 180 degrees more;
- a point to focus or meter on is mirrored through the middle of the picture.

**If the back camera's picture is upside down with this image**, the lamp argument was
wrong: make that line `export LARRY_CAMERA_HALF_TURN=` and write the script into the vendor
image again. `0,1` turns the front camera's pictures too. The front camera was not
measured (it has no lamp); its two numbers agree, so it is left as the library describes
it.

### 2. How the application thinks the phone is held

This open-source build has no motion service, and the stock application's substitute
turns the accelerometer's angle into a direction through two tables that do not fit each
other: `SensorService.motionMappingDirection` returns the application's own direction
numbers, and `DirectionFunction.motionMappingDirection`, its only reader, takes them for
motion-service values. With the phone upright or flat the result was the direction the
application calls "left", the one for a phone that lies on its right edge: the controls
were drawn a quarter turn round and photos were saved a quarter turn off (the table of
2026-11-29 below, under "Checks").

[`app/patch_camera_app.py`](app/patch_camera_app.py) exchanges the four names the first
table returns for a phone, so that the reader arrives at the position the phone is in:

| Phone held | The stock application takes it for | Patched |
|---|---|---|
| upright, or lying flat | right edge down | upright |
| right edge down | upright | right edge down |
| left edge down | top edge down | left edge down |
| top edge down | left edge down | top edge down |

### 3. Three tables that were written for another back camera

Three tables of the application hold values for the back camera that are a half turn off
for a back camera whose pictures stand upright after 90 degrees:

| Table | Stock, back camera | Patched |
|---|---|---|
| the rotation of a photo in the two landscape positions (`getLockStatusRotation`, logged as `getPhoneRotation`) | right edge down 270, left edge down 90. The camera service adds the sensor's 90 to it, so with the direction corrected a landscape photo of the back camera would have come out upside down | 90 and 270 |
| the rotation written into a recording (`RecorderConfigOperation.getJpegRotation`) | upright 270, top edge down 90 | 90 and 270 |
| the turn of the blurred still that is shown while the application switches between photo and video (`BlurAnimateUtil.getScapeRotation`) | 270, and 180 in one case of the animation | 90 in both, the value the function beside it (`getLandscapeRotation`) has for the back camera |

The tool changes ten places in `Camera.hap` and eight in `cameraPicker.hap` (the camera
that other applications call up; it has its own copy of the code and takes the blurred
still's turn from a function that is right already). Each place is one name or one jump
distance in the application's compiled code: nothing is added, moved or removed, and the
tool only accepts the two files it knows, by their SHA-256 (version 6.0.1.130). It then
corrects the code file's checksums and takes the old signature off. The open-source
application is signed with the key of OpenHarmony's public sample key store, which every
SDK carries; signing the patched package with that key and with the certificate chain and
profile of the stock package makes it the same application to the system. The steps are
under "Build" and, in full, at the top of the tool.

The packages are replaced in the system image. They cannot be installed over the stock
ones as an update on this phone as it was: that failed on a defect of its own, which is
fixed since ([`../system/README.md`](../system/README.md)), and was not tried again.

What is measured and what is not, with the phone lying flat (2026-11-30):

| | |
|---|---|
| direction | the application logs `motionMappingDirection direction is 2`, its number for upright, on the readings that were looked at; the stock package logged 0 in the same position |
| controls | the zoom bar's "1x" is drawn upright: read as characters from 90 × 90 pixels of the panel's buffer ([`fbglyph.c`](../../../common/tools/fbglyph.c), which reads no more than a control) |
| photo | the application asks for rotation 0, the camera service adds 90 (`set rotation sensor orientation 90`), the driver gets 90: a 3000 × 4000 JPEG, and its lamp glow where the viewfinder has it |
| recording | `getJpegRotation currentDirection: 2`, then `config rotation is:90`, and the file's track header says "show turned 90 degrees clockwise" (`mp4stat`). The recordings made with the stock packages say 180, the one made with the direction corrected and the recording table still stock says 270 |
| the blurred still | the function runs without error when the mode is switched. Which way the still is drawn was not measured |
| landscape and upside-down positions | not measured: nobody turned the phone. The values follow from the tables |
| the front camera | the three tables' values for it are the stock ones. Nothing about it was measured since the direction was corrected |

## Who may use the cameras

The daemon runs as root and takes a connection from root and from the user id of the
camera host (3028) only; an abstract socket has no file permissions. It serves one client:
a new connection takes the cameras away from the one before. Above the host, OpenHarmony's
camera service checks the CAMERA permission as on any device. SELinux is permissive on this
phone, and nothing here was tried in enforcing mode.

## Build

```sh
# 1. the Android side and two test programs, on the development host
#    needs (default: camera/deps/, not in the repository; docs/BINARIES.md says what each is):
#    ANDROID_SYSROOT, ANDROID_HAL_INCLUDE, PHONE_LIB, and LLVM, OHOS_NDK
sh ports/larry/camera/build.sh larry_camd camprobe
#    -> camera/out/larry_camd, camprobe, stub/*.so, camd-test, asuser

# 2. the driver library and the service-level test program, where the OpenHarmony build is
#    (the driver compiles ../venc/larry_venc.c in: KERNEL_SRC for two headers of the video driver)
OH_ROOT=OH_ROOT KERNEL_SRC=KERNEL_SRC python3 ports/larry/camera/vdi/build_vdi.py   # -> camera/vdi/out/
OH_ROOT=OH_ROOT python3 ports/larry/camera/tools/build_ohcam.py    # -> camera/tools/out/ohcam-test
#    copy vdi/out/libcamera_host_vdi_impl_1.0.z.so to camera/out/ of the checkout of step 1

# 3. the files as they lie in the image, and the image
HCGEN=HC_GEN sh ports/larry/camera/stage.sh WORK/camera-stage
python3 common/tools/patch_image.py VENDOR.img VENDOR-camera.img WORK/camera-stage \
    "bin/=u:object_r:vendor_bin_file:s0,lib64/=u:object_r:vendor_lib_file:s0,etc/=u:object_r:vendor_etc_file:s0,sys_prod/=u:object_r:vendor_etc_file:s0"
```

`VENDOR.img` has to be a vendor image whose bridge layer is the one of this repository:
`larry-bridge.sh` starts the daemon, mounts `sys_prod` and gives the encoder's device node
its owner, `product_larry.para` carries the storage parameter, and
`lib64/passthrough/indirect/libavcenc_ohos.z.so` is there for every recorder but the stock
application's ([`../venc/README.md`](../venc/README.md)).

```sh
# 4. the Camera application's packages, for the system image
#    STOCK: system/app/com.ohos.camera/ of the build's system image; SDK: an OpenHarmony SDK
#    (toolchains/lib has hap-sign-tool.jar and the sample key store); for each of
#    Camera.hap and cameraPicker.hap:
python3 ports/larry/camera/app/patch_camera_app.py STOCK/Camera.hap WORK/Camera-unsigned.hap
java -jar SDK/toolchains/lib/hap-sign-tool.jar verify-app -inFile STOCK/Camera.hap \
     -outCertChain WORK/chain.cer -outProfile WORK/profile.p7b
java -jar SDK/toolchains/lib/hap-sign-tool.jar sign-app -mode localSign -signAlg SHA256withECDSA \
     -keystoreFile SDK/toolchains/lib/OpenHarmony.p12 -keystorePwd 123456 \
     -keyAlias "openharmony application release" -keyPwd 123456 \
     -appCertFile WORK/chain.cer -profileFile WORK/profile.p7b -signCode 1 \
     -inFile WORK/Camera-unsigned.hap -outFile WORK/sys/system/app/com.ohos.camera/Camera.hap
python3 common/tools/patch_image.py OLD-SYSTEM.img NEW-SYSTEM.img WORK/sys "system/=u:object_r:system_file:s0"
```

Status. Step 1 was **done as written** in the port's working directory, whose sources are
the ones here byte for byte; it was not run again from this checkout. Step 2: the driver
was built from this checkout on 2026-11-30 and is the library in the image on the phone
apart from the 16 bytes of its build identifier, which covers the name of the directory it
was built in; the test program was not rebuilt. Step 3 was **done as written** with the
scripts of this repository on 2026-11-29: from `vendor-bridge6-plane-detach.img`, with the
two changed files of the bridge layer added to the stage, it gives an image whose 374
entries all equal `vendor-bridge8-camera.img` in type, mode, owner, size, content and
SELinux label. The files that changed on 2026-11-30 (the driver, the daemon, the host's
start script) went into the image with `patch_image.py` from a stage made by hand; with
`stage.sh` that step was not run again. Step 4 was **done as written** on 2026-11-30 with
the tool as it is here: its two packages are in the system image on the phone. A signed
package differs from the next signing of the same input by a few bytes, because the
signatures do.

## Checks

The first table is of 2026-11-29, by the host, on the boot of `vendor-bridge8-camera.img`
unless it says otherwise: the driver before the encoder and the half turn, and the stock
packages. The checks of 2026-11-30 follow it.

| Check | Result |
|---|---|
| After the boot | `camera_host` runs as user `camera_host` under init, the daemon and its service manager run, `Verified: true`, `/sys_prod` and `/storage/media/100/local` mounted; [`../tools/check_drivers.sh`](../tools/check_drivers.sh) as on the boots before |
| The daemon alone ([`tools/camd_test.c`](tools/camd_test.c)) | two cameras; 640 × 480 preview at 30.0 frames a second; a 4000 × 3000 still in 0.31 s; with rotation 90 and 270 the still is 3000 × 4000 |
| Through the camera service ([`tools/ohcam_test.cpp`](tools/ohcam_test.cpp)) | 1920 × 1080 RGBA preview, 72 frames in 3.1 s; a photo with rotation 0 is a 3000 × 4000 JPEG of 1.47 MB |
| Stock Camera application, back camera | preview stream 1440 × 1080, photo stream 4000 × 3000; the shutter saves a JPEG under `/storage/media/100/local/files/Photo/` with thumbnail and metadata; three photos on this boot, 0.55 to 0.81 MB |
| Stock Camera application, front camera | preview 1440 × 1080, photo 2304 × 1728; two photos saved, 0.56 and 0.62 MB |
| The preview on the panel ([`fbstat.c`](../../../common/tools/fbstat.c)) | the preview rectangle of the scan-out buffer is not black, has structure, and changes from one reading to the next, for both cameras |
| Preview against photo ([`tools/turncheck.py`](tools/turncheck.py)) | the 4 × 4 brightness grid of a saved photo fits the grid of the preview on the panel best in one of the eight orientations, three times out of three (correlation 0.975 to 0.988; the next best orientation 0.51 to 0.89): with the stock packages, a quarter turn off, as in the table at the end of this section |
| Camera switch, zoom bar, video mode | the other camera opens; the bar shows 1x, 3x, 6x (not tapped: zoom was not tried in the application); video mode configures a preview, a photo and a video stream of 1920 × 1080, and frames reach the preview and the recorder's surface |
| Screen off, application to the background | the camera is closed (`camera 0 closed` in the driver's log); it opens again when the application is started again |
| Idle | with no camera open, the daemon used no processor time over ten seconds and the host none over five |

On 2026-11-30, by the host, on the boot of the images named at the top:

| Check | Result |
|---|---|
| After the boot | the daemon has both cameras 18.5 s into the boot and logs their two orientation numbers; the camera host has `LARRY_CAMERA_HALF_TURN=0` in its environment; `/dev/video33` belongs to `camera_host:vcodec`; the driver check as on the boots before |
| Opening the back camera | the driver logs `camera 0 open; its pictures get a half turn here`; first preview frame 0.6 s after the streams are configured |
| Which way up | the tables of "Which way up": the lamp's glow in viewfinder and photo, the direction, the "1x" label, the rotation of a photo and of a recording |
| A photo, back camera | `photo, quality 85, turned 90`; a 3000 × 4000 JPEG in the media library |
| A recording, back camera, about six seconds | `hardware encoder: 1920 x 1080 … 30 fps, 17000000 bit/s`, then `H.264 ended: 173 access units in 5.75 s … 0 frames came too fast, 0 were lost`; an MP4 of 12 MB with a sound track and a picture track of 173 samples, to be shown turned 90 degrees. Three earlier ones, with the driver on trial and on the image before, have 173, 171 and 173 samples ([`../venc/README.md`](../venc/README.md)) |
| The turned frame converters, on the host | every converter's turned output equals its plain output turned by a half turn, for widths from 2 to 1920 pixels and both colour orders, with guard bytes around the buffers |

What the stock packages did, measured on 2026-11-29 in the three positions the phone
happened to be in (the driver then still without the half turn). It is why point 2 of
"Which way up" exists:

| Phone | The application asked for | Rotation the driver got | A right photo would have needed |
|---|---|---|---|
| flat on its back (the same value as upright) | 270 | back 0, front 180 | back 90, front 270 |
| standing on its top edge | 90 | back 180, front 0 | back 270, front 90 |
| on its right edge | 0 | back 90 | back 180 |

`camd-test` and `ohcam-test` print numbers about frames and photos and keep no picture.
`ohcam-test` needs no application: it takes a native token with the CAMERA permission the
way the camera framework's own test programs do. `camd-test` connects to the daemon and so
takes the cameras away from the camera host; the host connects again at the next open.
[`tools/camhost-test.sh`](tools/camhost-test.sh) runs a camera host with a driver library
that is not in the image yet, in a mount namespace of its own.

## Known gaps

**1. Nobody has seen any of it.** The owner's last look at the camera, in the evening of
2026-11-29 ("the camera app is upside down"), was before the half turn and the corrected
tables. Everything since is numbers and log lines. In particular:

- whether the back camera's picture stands upright now rests on the lamp measurement of
  "Which way up", point 1, and on where the lamp sits;
- the landscape positions and the upside-down position were not measured for controls,
  photos or recordings;
- the blurred still between photo and video mode was changed by reading the code;
- nobody has watched a recording.

**2. The corrected Camera application is two patched packages.** The fix belongs in the
application's source (its substitute for the motion service, and the three tables for the
back camera) and in a build of it; `app/patch_camera_app.py` knows exactly one version of
the two packages and refuses any other. An application from another source is not helped
by it, but is not harmed either: the half turn is in the driver, so every application gets
a back camera that fits its number.

**3. Smaller ones.**

- The front camera's photo is not mirrored when the application asks for it; the preview
  is.
- The light is offered as a flash for photos (off, on, automatic) and not as a torch
  outside a camera session.
- The driver reports focus, exposure and flash states when they change. That is the mode
  the camera service asks for; a client that asks for results with every frame gets them
  on change all the same.
- Before the driver writes into a buffer that comes back from a surface it waits up to
  50 ms for the consumer to be done with it, and then writes regardless; a consumer that
  is slower than that could show a torn frame. (OpenHarmony's own driver base closes that
  fence without waiting.)
- The first camera open after a boot takes 1.7 s; one camera is open at a time.
- The camera host waits a minute at most for the daemon. If the daemon comes up later than
  that, the camera service has been told that there are no cameras, and it stays that way
  until the camera host or the camera service is started again.
- The front camera's recording was not tried, and the frame rate of the preview during a
  recording was not measured on these images.
- The test photos and recordings of the port are still in the phone's media library, at
  the owner's word ("leave them"): 11 photos and 11 recordings, made with the phone lying
  on a table. Four of the recordings have a picture, four from before the encoder have
  sound only, three are empty files.
