# The N30's hardware H.264 encoder under OpenHarmony

State on 2026-11-30, on the vendor image `vendor-bridge13-guard.img`.

- **Works:** the stock Camera application records video: 1920 × 1080 at 30 frames a
  second with sound, into an MP4 file in the media library. OpenHarmony's codec service
  encodes H.264 for any application that asks through the public codec interface, from
  pictures handed over in buffers and from pictures drawn into the encoder's input surface.
- **Limits:** H.264 only, tried up to 1920 × 1080 either way, no B frames. H.265 is not
  bridged. The decoder side was not looked at: nobody has played a recording on the
  phone. See "Known gaps".
- **Speed:** 16 ms a picture at 1920 × 1080.

Everything here was checked from the host through the hdc shell, on generated test
pictures and on numbers about recordings (tracks, sample counts, sizes, unit types). No
recording of the room was taken off the phone or looked at.

## Why there was no encoder

This OpenHarmony build is the open-source tree, built for another phone.

- Its codec list names Rockchip hardware encoders (`OMX.rk.video_encoder.avc`), which do
  not exist here. The codec service tries that one first and skips it when it fails to
  start (`Skip init failure. name: OMX.rk.video_encoder.avc` in the log).
- Its own H.264 encoder, `OH.Media.Codec.Encoder.Video.AVC`, takes care of buffers,
  surfaces and colour conversion and leaves the encoding to a library that it opens by
  name, `libavcenc_ohos.z.so`. That library is not part of the open-source tree.
- The stock Camera application does not use the codec service for its recordings at all.
  It asks the recorder for the video source "surface ES": the camera driver is expected to
  deliver finished H.264 into the recorder's surface.

So a recording had sound and no picture, whoever was asked to encode.

## How it fits together

```
 Camera application ── recorder, video source "surface ES"
                          │ surface "EncoderSurface": one H.264 access unit per buffer
                          │
        camera driver (../camera/vdi/encoder.cpp), in the camera host
                          │ frames from the camera, one at a time
                          │
 any other recorder ── codec service ── libavc_encoder.z.so (the tree's own)
                          │ opens by name
                          │
        libavcenc_ohos.z.so (avcenc_ohos.c): InitEncoder, EncodeProcess, ReleaseEncoder
                          │
                 larry_venc.c: one picture in, its access unit out
                          │
        /dev/video33, the encoder node of the phone's own video driver (msm_vidc, "Venus")
        firmware from the phone's modem partition, loaded by the kernel on first use
```

[`larry_venc.c`](larry_venc.c) talks to the kernel driver directly and needs nothing of
Android: no Codec2 service, no Android library. Its first comment says how the driver
wants to be used; that was read from the driver's source in the phone's kernel tree and
tried on the phone. Three things cost time:

- the buffers are dma-bufs from the kernel's ION allocator, passed in fields that V4L2
  calls reserved, on queues that are declared as user-pointer queues;
- the raw picture is NV12 with the chip's own padding (rows of 512 bytes, the colour plane
  starting at a multiple of 512 rows): a 1920 × 1080 picture travels in a 2048 × 1536
  buffer;
- an encoder that is fed one picture at a time, each waited for, has to say so. Left alone
  the driver takes the idle time for slack and clocks the chip down: 55 ms a picture at
  1920 × 1080. With its low-latency mode and an operating rate of twice the picture rate:
  16 ms.

Two users stand on it:

| Path | What |
|---|---|
| [`../camera/vdi/encoder.cpp`](../camera/vdi/encoder.cpp) | the camera driver's side: a thread per recording that takes the camera's frames, encodes them and fills the recorder's surface: size, time and key-frame flag with every buffer, the parameter sets in front of the first one |
| [`avcenc_ohos.c`](avcenc_ohos.c) | `libavcenc_ohos.z.so`: the three functions the codec service's encoder calls. It keeps the service's own count of where the key frames fall and asks the hardware for each of them by name |
| [`larry_venc.c`](larry_venc.c), [`larry_venc.h`](larry_venc.h) | the encoder itself, for both |
| [`venc-probe.c`](venc-probe.c), [`avcenc-test.c`](avcenc-test.c), [`oh-venc-test.c`](oh-venc-test.c) | tests at the three levels: the device node alone, the library the way the service drives it, the service's public interface. All on generated pictures |
| [`mp4stat.c`](mp4stat.c) | numbers about an MP4 file, on the phone: tracks, durations, sample counts, the rotation a player is told to apply, H.264 unit types, samples that do not parse |
| [`build.sh`](build.sh) | builds the library and the four tools |

## The device node

`/dev/video33` has to belong to both users: the camera host (user `camera_host`, 3028) and
the codec service (group `vcodec`, 3073). The system image's device rule gives every
`/dev/video*` to the camera host alone, so the vendor image carries a rule of its own in
[`../vendor/stage/etc/ueventd.config`](../vendor/stage/etc/ueventd.config)
(`/dev/video33 0660 camera_host vcodec`), and
[`larry-bridge.sh`](../vendor/stage/bin/larry-bridge.sh) sets the same owner and mode once
more at boot. After a boot: `crw-rw---- camera_host vcodec`.

## Build

```sh
# on the development host
OHOS_SDK=OHOS_NDK KERNEL_SRC=KERNEL_SRC OH_SRC=OH_ROOT sh ports/larry/venc/build.sh
#   -> venc/out/libavcenc_ohos.z.so, venc-probe, avcenc-test, oh-venc-test, mp4stat
```

`KERNEL_SRC` is read for two interface headers of the video driver
(`techpack/video/include/uapi/vidc/media/msm_vidc_utils.h`, `msm_media_info.h`), `OH_ROOT`
for the header that describes the encoder library's interface
(`foundation/multimedia/av_codec/services/engine/codec/video/avcencoder/AvcEnc_Typedef.h`).
None of the three is copied here. The camera driver compiles `larry_venc.c` in as well
([`../camera/vdi/build_vdi.py`](../camera/vdi/build_vdi.py), which needs `KERNEL_SRC` for
the same two headers).

The library goes into the vendor image as
`lib64/passthrough/indirect/libavcenc_ohos.z.so`; [`../vendor/stage-binaries.sh`](../vendor/stage-binaries.sh)
puts it there. That directory is on the library search path of the system's services and
is where OpenHarmony keeps vendor libraries that a system process loads into itself. The
plain `/vendor/lib64` is on that path too and was not tried.

Status: **done as written** with the copy here on 2026-11-30: the library it gives is, byte
for byte, the one in the image on the phone (27416 bytes, SHA-256 `5d1db0141888…`).

## Checks

All by the host, on generated pictures unless it says otherwise. The first two rows are of
the evening of 2026-11-29 and the third of the first hour of 2026-11-30, with the tools
started by hand on the phone before anything was in an image. The others are of
2026-11-30, on the boot of the image named at the top and with the tools as
[`build.sh`](build.sh) makes them from this directory.

| Check | Result |
|---|---|
| The device node alone (`venc-probe`), and what a decoder makes of the streams | pictures of 176 × 144 to 1920 × 1080, among them 1080 × 1920 and sizes that are no multiple of 16 (854 × 480, 322 × 242), come back as one access unit each. At 640 × 480, 60 pictures each: constant and variable bit rate, fixed quantiser, baseline, main and high profile, a bit rate halved while it runs, with 2 key frames each where they were asked for. The streams were taken to the host and decoded with ffmpeg: as many pictures as went in, of the right size, 45.5 to 47.5 dB in brightness against the input at the six sizes. I420, NV12 and NV21 input decode to the same figures |
| Many pictures, opening and closing, several at once (`venc-probe`) | 900 pictures of 1920 × 1080 in one run, 30 key frames where asked. 40 times open, five pictures, close: no failure. Three encoders at the same time (1920 × 1080, 1280 × 720, 640 × 480): 150 access units out of 150 from each. The video core's crash count stayed 0 |
| The half turn that the camera driver uses for the back camera (`venc-probe`, mode `t`) | 12 pictures of 320 × 240, decoded on the host: with fixed quantiser 30 the decoder's output fits the input turned by a half turn (39.8 dB in brightness, 44 dB in colour) and not the input as it is (8.1 dB); with the two colour planes exchanged the colour figure drops to 13.8 dB. Without `t`: 39.5 dB against the input as it is |
| Speed (`venc-probe`) | 1920 × 1080: 16.0 ms a picture on average, 16.6 at most, over 60 pictures, with and without the half turn; 320 × 240: 2.1 ms. Before the low-latency setting: 54.7 ms at 1920 × 1080 |
| The library the way the service drives it (`avcenc-test`, with the library of the image) | 75 pictures of 1280 × 720, a key frame every 30 and one asked for at picture 40: 75 access units, key frames at 0, 30, 40 and 70, none of a type the service does not expect, none with a changed time. 24 pictures of 640 × 480 with a key frame every 10: 3 key frames |
| The device node after a boot | `crw-rw---- camera_host vcodec`, with nothing done by hand |
| The codec service, pictures in buffers (`oh-venc-test buffer`) | asked for H.264 by type, the service skips the Rockchip encoder and creates `OH.Media.Codec.Encoder.Video.AVC`, whose log then has `larry-venc: hardware encoder: …`; 1280 × 720: 45 pictures in, 45 access units out (2 key), in time order |
| The codec service, pictures drawn into its surface (`oh-venc-test surface`) | 1920 × 1080: 45 in, 45 out (2 key), in time order. On the trial of the evening before, both ways in at 1280 × 720 were decoded on the host: 45 pictures each, 48.8 dB in brightness, the same figures for both |
| Stock Camera application, back camera, about six seconds (the room, not a generated picture; nothing but numbers was read) | the driver's log: `hardware encoder: 1920 x 1080 (buffer 2048 x 1536), 30 fps, 17000000 bit/s, level 4.0` and `H.264 ended: 173 access units in 5.75 s, 12217536 bytes, 0 frames came too fast, 0 were lost`. The file (`mp4stat`): two tracks; sound, AAC, 5.87 s; picture, H.264 high profile level 4.0, 1920 × 1080, 173 samples of which 6 key, 29.91 a second, 16.9 Mbit/s; every sample parses; to be shown turned 90 degrees clockwise |
| Three earlier recordings, with the driver on trial and on the image before | 173, 171 and 173 samples at 29.91 a second, 6 key frames each, every sample parses (`mp4stat` on the files, which are still in the media library) |

## Known gaps

- **Nobody has watched a recording.** The files have the right structure and the streams
  of generated pictures decode on the host. Whether Gallery or any player on the phone
  shows them was not tried; the decoders of this build were not looked at.
- **The front camera's recording was not tried**, and neither was a recording with the
  phone held in any position but lying flat (the Camera application's rotation table for
  recordings is patched for the back camera, see
  [`../camera/README.md`](../camera/README.md)).
- **The codec list is the other phone's.** It still offers `OMX.rk.video_encoder.avc` and
  an H.265 encoder that do not exist here. An application that asks for H.264 by type gets
  the working encoder, because the service falls through to it. One that picks the listed
  hardware encoder by name, or asks for H.265, gets an error. The working encoder is listed
  as a software codec. The fix belongs in the build's codec capability file.
- **Sizes.** The encoder client takes pictures with even sides and leaves the rest to the
  kernel driver; it was tried from 176 × 144 to 1920 × 1080, upright too. The camera
  driver uses it for video streams of 128 to 1088 pixels on the shorter side and up to
  1920 on the longer one. The Camera application's capability file offers video at
  1920 × 1080, 1600 × 720 and 1280 × 720; only the first was recorded.
- **One picture at a time.** `larry_venc` waits for each access unit before it takes the
  next picture. At 16 ms a picture of 1920 × 1080 that keeps up with 30 a second. Set up
  for 60 a second, generated pictures of that size took 16.7 ms each on average and 22.7
  at most (evening of 2026-11-29): no room. A camera stream at 60 was not tried.
- **The preview while recording** is converted on the processor, as always
  ([`../camera/README.md`](../camera/README.md)); the frame rate of the preview during a
  recording was not measured on these images.
