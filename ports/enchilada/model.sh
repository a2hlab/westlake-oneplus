# The OnePlus 6 (enchilada): the values that belong to the model, not to a checkout or a build machine.
# Read by scripts/config.sh (after scripts/local.sh). A script that only needs to reach the phone can read this
# file and common/lib/phone.sh without the build settings of config.sh.

KERNEL_RELEASE=5.10.194-sdm845
# Boot image layout of the OnePlus 6 bootloader (header v0, Image.gz + appended DTB).
# loglevel=1: only emergencies reach the screen's console. At 4, every kernel error was drawn on the framebuffer
# console (fbcon), and an app that made the kernel log ~50 errors a second (an access-token ioctl with the wrong
# magic, from apps' security SDKs probing their file descriptors) froze the phone into crash-dump mode within
# seconds, twice in a corpus round (TikTok, CapCut); at 1 the same apps ran. Boot debugging: BOOT_CMDLINE_EXTRA=ignore_loglevel.
# lsm=...,selinux,...: the kernel has SELinux built in, but its default LSM list (CONFIG_LSM) leaves it out.
BOOT_CMDLINE_BASE="console=tty0 fbcon=font:TER16x32 loglevel=1 hardware=fajita default_boot_device=soc@0/1d84000.ufshc ohos.boot.eng_mode=on lsm=lockdown,yama,loadpin,safesetid,integrity,selinux,bpf"

: "${HDC_TARGET:=A8HEV4DG4D5DH002083}"   # serial the board's USB config gives the OH gadget
SYSTEM_B_BYTES=2998927360     # OnePlus 6 system_b (sda14); the OH system image is 2684354560
VENDOR_B_BYTES=1073741824     # OnePlus 6 vendor_b (sde44)
