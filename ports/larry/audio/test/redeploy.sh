#!/bin/sh
# Dev loop on the phone: put freshly pushed adapter libraries over the vendor ones (bind
# mounts, gone at reboot), then restart the audio HDF host and audio_server.
cd /data/local/tmp/audio
service_control stop audio_server >/dev/null 2>&1
p=$(pidof audio_host); [ -n "$p" ] && kill $p
sleep 1
for l in libaudio_render_adapter.z.so libaudio_capture_adapter.z.so; do
    while grep -q " /vendor/lib64/$l " /proc/mounts; do umount /vendor/lib64/$l; done
    cp new/$l ./$l && mount -o bind /data/local/tmp/audio/$l /vendor/lib64/$l
done
sha256sum /vendor/lib64/libaudio_render_adapter.z.so /vendor/lib64/libaudio_capture_adapter.z.so | cut -c1-16
(/vendor/bin/hdf_devhost -i 8 -n audio_host > audio_host.log 2>&1 &)
sleep 2
service_control start audio_server >/dev/null 2>&1
sleep 6
ps -ef | grep -E 'audio_server|audio_host' | grep -v grep | cut -c1-100
