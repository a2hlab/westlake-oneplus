# The N30's cameras under OpenHarmony 7.0

State on 2026-11-29, on the vendor image `vendor-bridge8-camera.img`.

- **Works:** the stock Camera application shows the preview of the back and of the front
  camera, takes photos with both and saves them to the media library; switching between
  the cameras and the video mode's preview work. The zoom bar offers 1x, 3x and 6x; no
  step was tapped.
- **Does not work:** video recording gives a file with sound and no picture, because this
  OpenHarmony build has no H.264 encoder (known gap 1). Photos from the stock Camera
  application are a quarter turn off, because of that application's direction table
  (known gap 2); an application that asks for the standard rotation gets an upright photo.

Everything here was checked from the host through the hdc shell, with numbers only: no
picture was taken off the phone or looked at, and nobody looked at the screen. The owner
has not tried the camera on this image yet.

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
the camera's buffer into the buffer of the consumer's surface.

| Path | What |
|---|---|
| [`proto/camd_proto.h`](proto/camd_proto.h) | the messages between the daemon and its client |
| [`android/larry_camd.c`](android/larry_camd.c) | the daemon |
| [`android/gralloc_shim.cpp`](android/gralloc_shim.cpp), [`android/hal_env.c`](android/hal_env.c) | what the camera library needs around it: graphics buffers from the phone's allocator code, and a service lookup that does not wait five seconds for a service that will never come |
| [`android/thermal_stub.c`](android/thermal_stub.c), [`android/cvface_stub.c`](android/cvface_stub.c) | stand-in libraries, see below |
| [`android/camprobe.c`](android/camprobe.c), [`android/camrun.sh`](android/camrun.sh) | the first probe: the camera library alone, without daemon and without OpenHarmony's side. Last run before the daemon existed |
| [`client/`](client) | the client end of the protocol, in C; used by the driver library and by `camd-test` |
| [`vdi/`](vdi) | the driver library: `larry_camera_vdi.cpp` (the host interface), `daemon.cpp` (the connection), `device.cpp` (an open camera and its streams), `ability.cpp` (capabilities and settings, both ways), `frames.cpp` (pixel conversion); `build_vdi.py` builds it |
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
OH_ROOT=OH_ROOT python3 ports/larry/camera/vdi/build_vdi.py        # -> camera/vdi/out/
OH_ROOT=OH_ROOT python3 ports/larry/camera/tools/build_ohcam.py    # -> camera/tools/out/ohcam-test
#    copy vdi/out/libcamera_host_vdi_impl_1.0.z.so to camera/out/ of the checkout of step 1

# 3. the files as they lie in the image, and the image
HCGEN=HC_GEN sh ports/larry/camera/stage.sh WORK/camera-stage
python3 common/tools/patch_image.py VENDOR.img VENDOR-camera.img WORK/camera-stage \
    "bin/=u:object_r:vendor_bin_file:s0,lib64/=u:object_r:vendor_lib_file:s0,etc/=u:object_r:vendor_etc_file:s0,sys_prod/=u:object_r:vendor_etc_file:s0"
```

`VENDOR.img` has to be a vendor image whose bridge layer is the one of this repository:
`larry-bridge.sh` starts the daemon and mounts `sys_prod`, and `product_larry.para` carries
the storage parameter.

Status. Steps 1 and 2 were **done as written** in the port's working directory, whose
sources are the ones here byte for byte; they were not run again from this checkout.
Step 3 was **done as written** with the scripts of this repository on 2026-11-29: from
`vendor-bridge6-plane-detach.img`, with the two changed files of the bridge layer added to
the stage, it gives an image whose 374 entries all equal the image on the phone in type,
mode, owner, size, content and SELinux label.

## Checks

All on 2026-11-29, by the host, on the boot of `vendor-bridge8-camera.img` unless it says
otherwise.

| Check | Result |
|---|---|
| After the boot | `camera_host` runs as user `camera_host` under init, the daemon and its service manager run, `Verified: true`, `/sys_prod` and `/storage/media/100/local` mounted; [`../tools/check_drivers.sh`](../tools/check_drivers.sh) as on the boots before |
| The daemon alone ([`tools/camd_test.c`](tools/camd_test.c)) | two cameras; 640 × 480 preview at 30.0 frames a second; a 4000 × 3000 still in 0.31 s; with rotation 90 and 270 the still is 3000 × 4000 |
| Through the camera service ([`tools/ohcam_test.cpp`](tools/ohcam_test.cpp)) | 1920 × 1080 RGBA preview, 72 frames in 3.1 s; a photo with rotation 0 is a 3000 × 4000 JPEG of 1.47 MB |
| Stock Camera application, back camera | preview stream 1440 × 1080, photo stream 4000 × 3000; the shutter saves a JPEG under `/storage/media/100/local/files/Photo/` with thumbnail and metadata; three photos on this boot, 0.55 to 0.81 MB |
| Stock Camera application, front camera | preview 1440 × 1080, photo 2304 × 1728; two photos saved, 0.56 and 0.62 MB |
| The preview on the panel ([`../tools/fbstat.c`](../tools/fbstat.c)) | the preview rectangle of the scan-out buffer is not black, has structure, and changes from one reading to the next, for both cameras |
| Preview against photo ([`tools/turncheck.py`](tools/turncheck.py)) | see known gap 2: the 4 × 4 brightness grid of a saved photo fits the grid of the preview on the panel best in one of the eight orientations, three times out of three (correlation 0.975 to 0.988; the next best orientation 0.51 to 0.89) |
| Camera switch, zoom bar, video mode | the other camera opens; the bar shows 1x, 3x, 6x (not tapped: zoom was not tried in the application); video mode configures a preview, a photo and a video stream of 1920 × 1080, and frames reach the preview and the recorder's surface |
| Screen off, application to the background | the camera is closed (`camera 0 closed` in the driver's log); it opens again when the application is started again |
| Idle | with no camera open, the daemon used no processor time over ten seconds and the host none over five |

`camd-test` and `ohcam-test` print numbers about frames and photos and keep no picture.
`ohcam-test` needs no application: it takes a native token with the CAMERA permission the
way the camera framework's own test programs do. `camd-test` connects to the daemon and so
takes the cameras away from the camera host; the host connects again at the next open.
[`tools/camhost-test.sh`](tools/camhost-test.sh) runs a camera host with a driver library
that is not in the image yet, in a mount namespace of its own.

## Known gaps

**1. Video recording: sound, no picture.** The driver's part works: the video stream is
configured (1920 × 1080, NV21) and frames reach the recorder's surface. The recorder then
finds no encoder. The codec list of this build names Rockchip hardware encoders
(`OMX.rk.video_encoder.avc`) that do not exist on the phone, and the software fallback
needs a library, `libavcenc_ohos.z.so`, that the open-source tree does not contain. The
file that was recorded (5 s, 124 kB) has an audio track and no video track. Two ways to
close it: a bridge to the phone's own hardware encoder, the way this directory bridges the
cameras, or a software H.264 encoder behind the interface of the missing library. Neither
is started.

**2. Photos of the stock Camera application are a quarter turn off.** The driver turns a
photo clockwise by the angle the camera service hands it, which is what the interface
defines: measured for 0, 90 and 180 degrees, and for 270 by the picture's dimensions. An
application that passes rotation 0 with the phone upright gets an upright 3000 × 4000
photo.

The stock application does not pass 0. This open-source build has no motion service, and
the application's substitute turns the accelerometer's angle into a direction through two
tables that do not fit each other (`SensorService.motionMappingDirection` returns the
application's direction numbers, and `DirectionFunction.motionMappingDirection` reads them
as motion-service values). With the phone upright the result is "left", rotation 270, and
the camera service adds the sensor's 90: the photo is the sensor's own landscape frame.
The same quarter turn showed in each of the three positions the phone happened to be in:

| Phone | The application asks for | Rotation the driver got | A right photo would need |
|---|---|---|---|
| flat on its back (the same value as upright) | 270 | back 0, front 180 | back 90, front 270 |
| standing on its top edge | 90 | back 180, front 0 | back 270, front 90 |
| on its right edge | 0 | back 90 | back 180 |

Upright itself was not measured: nobody held the phone. The application in the image is a
prebuilt package, so the fix is a rebuilt Camera application with one of the two tables
corrected; that belongs to the OpenHarmony build, not to this directory.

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
- The test photos and recordings of the port are still in the phone's media library.
