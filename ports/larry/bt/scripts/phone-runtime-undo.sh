#!/bin/sh
# Undo phone-runtime-setup.sh: Bluetooth off, the hand-started blue_host stopped, the bind mount
# removed, the device nodes back to root.  A blue_host started by init (parent pid 1) is left alone.
HDC=${HDC:-hdc}
: "${SERIAL:?set SERIAL to the serial number of the phone, as hdc list targets shows it}"
"$HDC" -t "$SERIAL" shell "T=/system/bin/cli_tool/executable/ohos-bluetoothTool
\$T disable-bt > /dev/null 2>&1; sleep 2; \$T get-state
P=\$(pidof blue_host)
if [ -n \"\$P\" ]; then
    PP=1
    while read k v; do [ \"\$k\" = PPid: ] && PP=\$v; done < /proc/\$P/status
    if [ \"\$PP\" != 1 ]; then kill \$P; echo stopped blue_host \$P; else echo blue_host \$P belongs to init: left running; fi
fi
mount | grep -q ' /vendor/lib64/libbt_vendor.z.so ' && umount /vendor/lib64/libbt_vendor.z.so
if [ -z \"\$P\" ] || [ \"\$PP\" != 1 ]; then chown root:root /dev/ttyHS0 /dev/btpower; fi
ls -la /dev/ttyHS0 /dev/btpower /vendor/lib64/libbt_vendor.z.so"
