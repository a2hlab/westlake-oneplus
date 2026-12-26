#!/usr/bin/env python3
"""Adapt OpenHarmony 7.0 (out/fajita) system.img and vendor.img for OnePlus 15 (infiniti).

Requires Linux e2fsprogs (debugfs, e2fsck, e2label, mke2fs) on PATH.
Run on the Linux build server after 05-build-oh.sh completes:

  python3 platform/adapt_images.py \
      --oh-package ~/oh70/src/out/fajita/packages/phone \
      --out ~/infiniti-build/images \
      [--composer-so path/to/libdisplay_composer_vendor.z.so] \
      [--buffer-so path/to/libdisplay_buffer_vendor.z.so] \
      [--touchd path/to/infiniti-touchd] \
      [--hbp-shim-so path/to/libinfiniti_hbp_shim.so] \
      [--turnip-icd path/to/libvulkan_freedreno.so] \
      [--mesa-zink-dir path/to/mesa-25.0.7-zink-libs] \
      [--make-data-img]
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
VENDOR_SRC = HERE / "vendor"
CAMERA_SRC = HERE.parent / "camera"

FAJITA_MODEM_CFGS = (
    "/system/etc/init/rmtfs.cfg",
    "/system/etc/init/pd-mapper.cfg",
    "/system/etc/init/tqftpserv.cfg",
    "/system/etc/init/qrtr-ns.cfg",
)

FAJITA_VENDOR_REMOVE = (
    "init.fajita.cfg",
    "init.fajita.sh",
    "init.fajita.usb.cfg",
    "init.insmod.sh",
    "fstab.fajita",
    "mount-data.sh",
    "logdump.sh",
    "param/product_fajita.para",
    "param/hardware_fajita.para",
    "init/hdf_devhost.cfg",
    "init/bt_sock_service.cfg",
    "init/intelligent_voice_engine.cfg",
    "init/qpower_sa.cfg",
    "init/timekeep_sa.cfg",
)

REQUIRED_HDI_HOSTS = {
    "composer_host",
    "allocator_host",
    "input_user_host",
    "pin_auth_host",
    "user_auth_host",
    "power_host",
    "audio_host",
    "a2dp_host",
    "wifi_host",
    "wpa_host",
    "hostapd_host",
    "vibrator_host",
    "blue_host",
    "sensor_host",
    "location_host",
    "riladapter_host",
    "fingerprint_auth_host",
    "camera_host",
}

ANDROID_MOUNT_DIRS = (
    "android",
    "android/system",
    "android/vendor",
    "android/odm",
    "android/system_dlkm",
    "android/vendor_dlkm",
    "android/firmware",
)

DEVMODE_PARA_PATH = "/system/etc/param/hdc.para"
DEVMODE_LINE = b"const.security.developermode.state=true\n"

# Mesa 25.0.7 Zink-enabled system GLES/EGL libs that must replace fajita's stock
# softpipe-only Mesa 25.0.1 libs in /system/lib64/ so render_service uses Turnip.
MESA_ZINK_SYSTEM_LIBS = (
    "libEGL_mesa.so",
    "libGLESv1_CM.so.1.1.0",
    "libGLESv2.so.2.0.0",
    "libgallium_dri.so",
)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(4 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run_debugfs(img: Path, command: str) -> str:
    p = subprocess.run(["debugfs", "-R", command, str(img)], capture_output=True, text=True)
    return p.stdout + p.stderr


def run_debugfs_bytes(img: Path, command: str) -> bytes:
    return subprocess.check_output(["debugfs", "-R", command, str(img)], stderr=subprocess.DEVNULL)


def run_debugfs_batch(img: Path, commands: list[str], work: Path) -> None:
    batch = work / "debugfs.batch"
    batch.write_text("\n".join(commands) + "\n")
    p = subprocess.run(["debugfs", "-w", "-f", str(batch), str(img)], capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError(f"debugfs failed ({p.returncode}): {p.stderr}")
    errors = [
        line
        for line in (p.stdout + "\n" + p.stderr).splitlines()
        if line
        and not line.startswith("debugfs ")
        and not line.startswith("debugfs:")
        and "Allocated inode" not in line
    ]
    if errors:
        raise RuntimeError("debugfs errors: " + "; ".join(errors[:10]))


def build_devmode_hdc_para(original: bytes) -> bytes:
    """Rewrite /system/etc/param/hdc.para to the exact original byte length."""
    params = [
        line for line in original.split(b"\n") if line.strip() and not line.lstrip().startswith(b"#")
    ]
    if not params:
        raise ValueError("unexpected empty hdc.para")
    if any(b"developermode" in line for line in params):
        raise ValueError("hdc.para already declares developermode")
    header = (
        b"# hdc parameters. OnePlus 15 (infiniti): GKI 6.12 has no /proc/dsmm/developer,\n"
        b"# so declare developer mode here for early USB hdcd bring-up.\n"
    )
    body = header + DEVMODE_LINE + b"\n".join(params) + b"\n"
    pad = len(original) - len(body)
    if pad < 0:
        raise ValueError(f"new hdc.para ({len(body)}B) exceeds original ({len(original)}B)")
    while pad:
        n = min(pad, 64)
        body += b"\n" if n == 1 else (b"#" * (n - 1) + b"\n")
        pad -= n
    assert len(body) == len(original)
    return body


def build_infiniti_init_cfg() -> str:
    # Note: OpenHarmony init automatically imports /vendor/etc/init/*.cfg, so
    # do NOT list infiniti_bridge.cfg in import here or pre-init runs twice.
    cfg = {
        "import": [
            "/vendor/etc/init.infiniti.usb.cfg",
        ],
        "jobs": [
            {
                "name": "pre-init",
                "cmds": [
                    "export MESA_LOADER_DRIVER_OVERRIDE zink",
                    "wait /dev/access_token_id 5",
                    "chown access_token access_token /dev/access_token_id",
                    "chmod 0666 /dev/access_token_id",
                    "wait /dev/bbox 5",
                    "load_access_token_id ",
                ],
            },
            {
                "name": "init",
                "cmds": [
                    "chown root composer_host /sys/class/backlight/panel0-backlight/brightness",
                    "chmod 0664 /sys/class/backlight/panel0-backlight/brightness",
                    "chmod 0666 /dev/dma_heap/system",
                    "chmod 0666 /dev/dma_heap/qcom,system",
                    "chmod 0666 /dev/kgsl-3d0",
                ],
            },
        ],
    }
    return json.dumps(cfg, indent=2) + "\n"


def build_infiniti_usb_cfg(fajita_usb_text: str) -> str:
    # OnePlus 15 (SM8850) shares the exact a600000.dwc3 UDC name with fajita.
    usb = fajita_usb_text.replace("A8HEV4DG4D5DH002083", "${ohos.boot.sn}")
    json.loads(usb)  # Validate JSON syntax
    return usb


def build_infiniti_product_para() -> str:
    return (
        "const.product.brand=OnePlus\n"
        "const.build.product=infiniti\n"
        "const.product.model=CPH2747\n"
        "const.product.name=OnePlus 15\n"
        "const.product.manufacturer=OnePlus\n"
        "const.distributed_file_property.enabled=false\n"
        "const.sys.radio.vendorlib.path=/vendor/lib64/libril_vendor.z.so\n"
        "const.telephony.ril.attty.path=/dev/at_mdm0\n"
    )


def build_infiniti_hardware_para() -> str:
    return "const.product.hardwareversion=CPH2747\n"


def build_infiniti_fstab() -> str:
    return "/dev/block/mapper/ohdata /data ext4 nosuid,nodev,noatime wait\n"


def filter_hdf_devhost(fajita_hdf_text: str) -> str:
    hosts = json.loads(fajita_hdf_text)
    hosts["services"] = [s for s in hosts["services"] if s["name"] in REQUIRED_HDI_HOSTS]
    found = {s["name"] for s in hosts["services"]}
    missing = REQUIRED_HDI_HOSTS - found
    if missing:
        raise ValueError(f"missing required HDI hosts: {', '.join(sorted(missing))}")
    for s in hosts["services"]:
        if s["name"] == "vibrator_host":
            gids = list(s.get("gid", ["vibrator_host"]))
            if "input" not in gids:
                gids.append("input")
            s["gid"] = gids
        elif s["name"] == "camera_host":
            s["path"] = [
                "/system/bin/sh",
                "/vendor/bin/infiniti-camera-host.sh",
                "-i",
                "9",
                "-n",
                "camera_host",
            ]
            gids = list(s.get("gid", ["camera_host"]))
            for g in ("uhdf_driver", "vendor_mpp_driver", "vcodec"):
                if g not in gids:
                    gids.append(g)
            s["gid"] = gids
    return json.dumps(hosts, indent=2) + "\n"


def strip_softpipe_graphic_cfg(graphic_cfg_text: str) -> str:
    """Remove software-rendering overrides from /system/etc/init/graphic.cfg for Adreno 840 Zink."""
    cfg = json.loads(graphic_cfg_text)
    drop_prefixes = ("export LIBGL_ALWAYS_SOFTWARE ", "export GALLIUM_DRIVER ")
    for job in cfg.get("jobs", []):
        cmds = job.get("cmds")
        if isinstance(cmds, list):
            job["cmds"] = [c for c in cmds if not any(c.startswith(p) for p in drop_prefixes)]
    return json.dumps(cfg, indent=4) + "\n"


def adapt_system_image(
    src_system: Path,
    out_system: Path,
    turnip_icd: Path | None = None,
    mesa_zink_dir: Path | None = None,
) -> None:
    out_system.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out_system.parent) as td:
        work = Path(td)
        img = work / "system-infiniti.img"
        shutil.copyfile(src_system, img)

        cmds: list[str] = []
        for cfg in FAJITA_MODEM_CFGS:
            st = run_debugfs(img, f"stat {cfg}")
            if "Type: regular" in st:
                cmds.append(f"rm {cfg}")

        sys_lib_label = work / "label-sys-lib"
        sys_lib_label.write_bytes(b"u:object_r:system_lib_file:s0\0")
        sys_etc_label = work / "label-sys-etc"
        sys_etc_label.write_bytes(b"u:object_r:system_etc_file:s0\0")

        verified_sys_files: dict[str, bytes] = {}

        if turnip_icd is not None:
            icd_target = "/system/lib64/libvulkan_freedreno.so"
            if "Inode:" in run_debugfs(img, f"stat {icd_target}"):
                cmds.append(f"rm {icd_target}")
            icd_bytes = turnip_icd.read_bytes()
            staged_icd = work / "libvulkan_freedreno.so"
            staged_icd.write_bytes(icd_bytes)
            cmds.extend(
                [
                    f"write {staged_icd} {icd_target}",
                    f"sif {icd_target} mode 0100644",
                    f"sif {icd_target} uid 0",
                    f"sif {icd_target} gid 0",
                    f"ea_set -f {sys_lib_label} {icd_target} security.selinux",
                ]
            )
            verified_sys_files[icd_target] = icd_bytes

            graphic_cfg_path = "/system/etc/init/graphic.cfg"
            if "Type: regular" in run_debugfs(img, f"stat {graphic_cfg_path}"):
                orig_gcfg = run_debugfs_bytes(img, f"cat {graphic_cfg_path}").decode()
                new_gcfg = strip_softpipe_graphic_cfg(orig_gcfg).encode()
                staged_gcfg = work / "graphic.cfg"
                staged_gcfg.write_bytes(new_gcfg)
                cmds.extend(
                    [
                        f"rm {graphic_cfg_path}",
                        f"write {staged_gcfg} {graphic_cfg_path}",
                        f"sif {graphic_cfg_path} mode 0100644",
                        f"sif {graphic_cfg_path} uid 0",
                        f"sif {graphic_cfg_path} gid 0",
                        f"ea_set -f {sys_etc_label} {graphic_cfg_path} security.selinux",
                    ]
                )

        if mesa_zink_dir is not None:
            for name in MESA_ZINK_SYSTEM_LIBS:
                src_lib = mesa_zink_dir / name
                if not src_lib.is_file():
                    raise FileNotFoundError(f"missing Mesa Zink library: {src_lib}")
                target = f"/system/lib64/{name}"
                if "Inode:" in run_debugfs(img, f"stat {target}"):
                    cmds.append(f"rm {target}")
                lib_bytes = src_lib.read_bytes()
                staged_lib = work / f"zink-{name}"
                staged_lib.write_bytes(lib_bytes)
                cmds.extend(
                    [
                        f"write {staged_lib} {target}",
                        f"sif {target} mode 0100644",
                        f"sif {target} uid 0",
                        f"sif {target} gid 0",
                        f"ea_set -f {sys_lib_label} {target} security.selinux",
                    ]
                )
                verified_sys_files[target] = lib_bytes

        if cmds:
            run_debugfs_batch(img, cmds, work)

        for target, expected in verified_sys_files.items():
            back = work / "readback-sys"
            if back.exists():
                back.unlink()
            run_debugfs(img, f"dump {target} {back}")
            if back.read_bytes() != expected:
                raise RuntimeError(f"read-back mismatch for {target}")

        # In-place 1-block devmode patch preserving SELinux extended attributes.
        orig_para = run_debugfs_bytes(img, f"cat {DEVMODE_PARA_PATH}")
        orig_ea = run_debugfs_bytes(img, f"ea_list {DEVMODE_PARA_PATH}")
        stats = run_debugfs_bytes(img, "stats")
        if b"Block size:               4096" not in stats:
            raise RuntimeError("expected 4096-byte ext4 block size in system.img")
        block = int(run_debugfs_bytes(img, f"bmap {DEVMODE_PARA_PATH} 0").strip())
        new_para = build_devmode_hdc_para(orig_para)

        with img.open("r+b") as f:
            f.seek(block * 4096)
            prior = f.read(4096)
            if prior[: len(orig_para)] != orig_para:
                raise RuntimeError("hdc.para block content mismatch before in-place patch")
            f.seek(block * 4096)
            f.write(new_para + prior[len(orig_para) :])
            f.flush()

        if run_debugfs_bytes(img, f"cat {DEVMODE_PARA_PATH}") != new_para:
            raise RuntimeError("hdc.para read-back verification failed")
        if run_debugfs_bytes(img, f"ea_list {DEVMODE_PARA_PATH}") != orig_ea:
            raise RuntimeError("hdc.para SELinux label changed unexpectedly")

        subprocess.run(["e2fsck", "-fn", str(img)], check=True)
        os.replace(img, out_system)


def adapt_vendor_image(
    oh_package: Path,
    out_vendor: Path,
    composer_so: Path | None = None,
    buffer_so: Path | None = None,
    touchd_bin: Path | None = None,
    hbp_shim_so: Path | None = None,
    turnip_icd: Path | None = None,
    rfkill_ko: Path | None = None,
    clock_bin: Path | None = None,
    audiod_bin: Path | None = None,
    audio_render_so: Path | None = None,
    audio_capture_so: Path | None = None,
    vibrator_so: Path | None = None,
    btd_bin: Path | None = None,
    bt_vendor_so: Path | None = None,
    sensor_so: Path | None = None,
    gnss_so: Path | None = None,
    avcenc_so: Path | None = None,
    camd_bin: Path | None = None,
    cam_stubs_dir: Path | None = None,
    cam_vdi_so: Path | None = None,
    cam_hcb: Path | None = None,
) -> None:
    out_vendor.parent.mkdir(parents=True, exist_ok=True)
    vendor_etc = oh_package / "vendor/etc"
    with tempfile.TemporaryDirectory(dir=out_vendor.parent) as td:
        work = Path(td)
        img = work / "vendor-infiniti.img"
        shutil.copyfile(oh_package / "images/vendor.img", img)

        cmds: list[str] = []
        etc_label = work / "label-etc"
        etc_label.write_bytes(b"u:object_r:vendor_etc_file:s0\0")
        bin_label = work / "label-bin"
        bin_label.write_bytes(b"u:object_r:vendor_bin_file:s0\0")
        lib_label = work / "label-lib"
        lib_label.write_bytes(b"u:object_r:vendor_lib_file:s0\0")
        dir_label = work / "label-dir"
        dir_label.write_bytes(b"u:object_r:vendor_file:s0\0")

        removed: set[str] = set()
        for name in FAJITA_VENDOR_REMOVE:
            target = f"/etc/{name}"
            if "Inode:" in run_debugfs(img, f"stat {target}"):
                cmds.append(f"rm {target}")
                removed.add(target)

        def add_file(img_path: str, data: bytes, mode: int, uid: int, gid: int, label_file: Path) -> None:
            if img_path not in removed and "Inode:" in run_debugfs(img, f"stat {img_path}"):
                cmds.append(f"rm {img_path}")
                removed.add(img_path)
            staged = work / f"staged-{len(cmds)}"
            staged.write_bytes(data)
            cmds.extend(
                [
                    f"write {staged} {img_path}",
                    f"sif {img_path} mode 0{0o100000 | mode:o}",
                    f"sif {img_path} uid {uid}",
                    f"sif {img_path} gid {gid}",
                    f"ea_set -f {label_file} {img_path} security.selinux",
                ]
            )

        # Ensure /android mount points exist for infiniti-mounts.sh
        for d in ANDROID_MOUNT_DIRS:
            if "Inode:" not in run_debugfs(img, f"stat /{d}"):
                cmds.append(f"mkdir /{d}")
            cmds.extend(
                [
                    f"sif /{d} mode 040755",
                    f"sif /{d} uid 0",
                    f"sif /{d} gid 0",
                    f"ea_set -f {dir_label} /{d} security.selinux",
                ]
            )

        # Board configs & HDI host set
        hdf_text = filter_hdf_devhost((vendor_etc / "init/hdf_devhost.cfg").read_text())
        usb_text = build_infiniti_usb_cfg((vendor_etc / "init.fajita.usb.cfg").read_text())

        etc_files = {
            "/etc/init/hdf_devhost.cfg": hdf_text.encode(),
            "/etc/fstab.infiniti": build_infiniti_fstab().encode(),
            "/etc/init.infiniti.cfg": build_infiniti_init_cfg().encode(),
            "/etc/init.infiniti.usb.cfg": usb_text.encode(),
            "/etc/param/hardware_infiniti.para": build_infiniti_hardware_para().encode(),
            "/etc/param/product_infiniti.para": build_infiniti_product_para().encode(),
            "/etc/init/infiniti_bridge.cfg": (VENDOR_SRC / "infiniti_bridge.cfg").read_bytes(),
            "/etc/audio/audio_volume_config.xml": (VENDOR_SRC / "audio_volume_config.xml").read_bytes(),
            "/etc/audio/audio_policy_config.xml": (VENDOR_SRC / "audio_policy_config.xml").read_bytes(),
        }
        if cam_hcb is not None:
            etc_files["/etc/hdfconfig/camera_host_config.hcb"] = cam_hcb.read_bytes()
        for path, payload in etc_files.items():
            add_file(path, payload, 0o644, 0, 0, etc_label)

        # CameraProfiles.json mounted onto /sys_prod by infiniti-bridge.sh
        cam_profiles = CAMERA_SRC / "vendor/sys_prod/etc/camera/CameraProfiles.json"
        if cam_profiles.is_file():
            for d in ("/sys_prod", "/sys_prod/etc", "/sys_prod/etc/camera"):
                if "Inode:" not in run_debugfs(img, f"stat {d}"):
                    cmds.append(f"mkdir {d}")
                cmds.extend(
                    [
                        f"sif {d} mode 040755",
                        f"sif {d} uid 0",
                        f"sif {d} gid 0",
                        f"ea_set -f {dir_label} {d} security.selinux",
                    ]
                )
            cam_prof_bytes = cam_profiles.read_bytes()
            add_file("/sys_prod/etc/camera/CameraProfiles.json", cam_prof_bytes, 0o644, 0, 0, etc_label)
            etc_files["/sys_prod/etc/camera/CameraProfiles.json"] = cam_prof_bytes

        # Symlink qcom & canoe aliases to infiniti so vendor_boot's androidboot.hardware=qcom matches.
        for alias, target in (
            ("fstab.qcom", "fstab.infiniti"),
            ("init.qcom.cfg", "init.infiniti.cfg"),
            ("fstab.canoe", "fstab.infiniti"),
            ("init.canoe.cfg", "init.infiniti.cfg"),
        ):
            if "Inode:" in run_debugfs(img, f"stat /etc/{alias}"):
                cmds.append(f"rm /etc/{alias}")
            cmds.extend(
                [
                    f"symlink /etc/{alias} {target}",
                    f"ea_set -f {etc_label} /etc/{alias} security.selinux",
                ]
            )

        # Vendor bridge scripts & optional touchscreen / RTC / AudioReach / Camera helpers
        bin_files = {
            "/bin/infiniti-mounts.sh": (VENDOR_SRC / "infiniti-mounts.sh").read_bytes(),
            "/bin/infiniti-bridge.sh": (VENDOR_SRC / "infiniti-bridge.sh").read_bytes(),
            "/bin/infiniti-android-root.sh": (VENDOR_SRC / "infiniti-android-root.sh").read_bytes(),
            "/bin/infiniti-hbp5.sh": (VENDOR_SRC / "infiniti-hbp5.sh").read_bytes(),
        }
        for cam_sh in ("infiniti-camd.sh", "infiniti-camera-host.sh"):
            cam_sh_path = CAMERA_SRC / "vendor/bin" / cam_sh
            if cam_sh_path.is_file():
                bin_files[f"/bin/{cam_sh}"] = cam_sh_path.read_bytes()
        if touchd_bin is not None:
            bin_files["/bin/infiniti-touchd"] = touchd_bin.read_bytes()
        if clock_bin is not None:
            bin_files["/bin/infiniti-clock"] = clock_bin.read_bytes()
        if audiod_bin is not None:
            bin_files["/bin/infiniti-audiod"] = audiod_bin.read_bytes()
        if btd_bin is not None:
            bin_files["/bin/infiniti-btd"] = btd_bin.read_bytes()
        if camd_bin is not None:
            bin_files["/bin/infiniti-camd"] = camd_bin.read_bytes()
        for path, payload in bin_files.items():
            add_file(path, payload, 0o755, 0, 2000, bin_label)

        # Optional patched Qualcomm DRM display libs, Turnip Vulkan ICD, Audio, Vibrator,
        # BT, Sensor, GNSS, Hardware H.264 Encoder, and Camera VDI HALs
        optional_libs = {
            "/lib64/libdisplay_composer_vendor.z.so": composer_so,
            "/lib64/passthrough/libdisplay_buffer_vendor.z.so": buffer_so,
            "/lib64/libinfiniti_hbp_shim.so": hbp_shim_so,
            "/lib64/chipsetsdk/libvulkan_freedreno.so": turnip_icd,
            "/lib64/libaudio_render_adapter.z.so": audio_render_so,
            "/lib64/libaudio_capture_adapter.z.so": audio_capture_so,
            "/lib64/libhdi_vibrator.z.so": vibrator_so,
            "/lib64/libbt_vendor.z.so": bt_vendor_so,
            "/lib64/libhdi_sensor.z.so": sensor_so,
            "/lib64/vendorGnssAdapter.so": gnss_so,
            "/lib64/passthrough/indirect/libavcenc_ohos.z.so": avcenc_so,
            "/lib64/libcamera_host_vdi_impl_1.0.z.so": cam_vdi_so,
        }
        verified_reads: dict[str, bytes] = {**etc_files, **bin_files}
        for img_path, src_path in optional_libs.items():
            if src_path is not None:
                payload = src_path.read_bytes()
                add_file(img_path, payload, 0o644, 0, 0, lib_label)
                verified_reads[img_path] = payload

        # Optional Android-side camera stand-in libraries (/vendor/lib64/android-camera/)
        if cam_stubs_dir is not None:
            if "Inode:" not in run_debugfs(img, "stat /lib64/android-camera"):
                cmds.append("mkdir /lib64/android-camera")
            cmds.extend(
                [
                    "sif /lib64/android-camera mode 040755",
                    "sif /lib64/android-camera uid 0",
                    "sif /lib64/android-camera gid 0",
                    f"ea_set -f {dir_label} /lib64/android-camera security.selinux",
                ]
            )
            for name in ("libinfiniti_binder_env.so", "libthermalclient.so", "libcvface_api.so"):
                stub_path = cam_stubs_dir / name
                if stub_path.is_file():
                    payload = stub_path.read_bytes()
                    img_path = f"/lib64/android-camera/{name}"
                    add_file(img_path, payload, 0o644, 0, 0, lib_label)
                    verified_reads[img_path] = payload

        # Optional GKI-signed rfkill.ko required by vendor_dlkm cfg80211.ko / qca_cld3_peach_v2.ko
        if rfkill_ko is not None:
            for d in ("/lib", "/lib/modules"):
                if "Inode:" not in run_debugfs(img, f"stat {d}"):
                    cmds.append(f"mkdir {d}")
                cmds.extend(
                    [
                        f"sif {d} mode 040755",
                        f"sif {d} uid 0",
                        f"sif {d} gid 0",
                        f"ea_set -f {dir_label} {d} security.selinux",
                    ]
                )
            rfkill_bytes = rfkill_ko.read_bytes()
            add_file("/lib/modules/rfkill.ko", rfkill_bytes, 0o644, 0, 0, dir_label)
            verified_reads["/lib/modules/rfkill.ko"] = rfkill_bytes

        run_debugfs_batch(img, cmds, work)
        subprocess.run(["e2label", str(img), "ohvendor"], check=True)
        subprocess.run(["e2fsck", "-fn", str(img)], check=True)

        # Read back every written file and verify SELinux attributes
        for img_path, expected in verified_reads.items():
            back = work / "readback"
            if back.exists():
                back.unlink()
            run_debugfs(img, f"dump {img_path} {back}")
            if back.read_bytes() != expected:
                raise RuntimeError(f"read-back mismatch for {img_path}")
            ea = run_debugfs(img, f"ea_list {img_path}")
            if "u:object_r:vendor_" not in ea:
                raise RuntimeError(f"missing vendor SELinux label on {img_path}: {ea}")

        os.replace(img, out_vendor)


def build_empty_data_image(out_data: Path, size_mib: int = 2048) -> None:
    out_data.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out_data.parent) as td:
        tmp = Path(td) / "ohdata.img"
        with tmp.open("wb") as f:
            f.truncate(size_mib * 1024 * 1024)
        subprocess.run(
            [
                "mke2fs",
                "-q",
                "-t",
                "ext4",
                "-b",
                "4096",
                "-L",
                "ohdata",
                "-O",
                "^orphan_file,^metadata_csum_seed",
                str(tmp),
            ],
            check=True,
        )
        subprocess.run(["e2fsck", "-fn", str(tmp)], check=True)
        os.replace(tmp, out_data)


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--oh-package", required=True, type=Path, help="Path to out/fajita/packages/phone")
    p.add_argument("--out", required=True, type=Path, help="Output directory for infiniti images")
    p.add_argument("--composer-so", type=Path, default=None, help="Optional patched libdisplay_composer_vendor.z.so")
    p.add_argument("--buffer-so", type=Path, default=None, help="Optional patched libdisplay_buffer_vendor.z.so")
    p.add_argument("--touchd", type=Path, default=None, help="Optional compiled infiniti-touchd ARM64 binary")
    p.add_argument("--hbp-shim-so", type=Path, default=None, help="Optional compiled libinfiniti_hbp_shim.so for HBP5 touch")
    p.add_argument("--clock", type=Path, default=None, help="Optional compiled infiniti-clock ARM64 binary")
    p.add_argument("--audiod", type=Path, default=None, help="Optional compiled infiniti-audiod bionic ARM64 binary")
    p.add_argument("--audio-render-so", type=Path, default=None, help="Optional libaudio_render_adapter.z.so")
    p.add_argument("--audio-capture-so", type=Path, default=None, help="Optional libaudio_capture_adapter.z.so")
    p.add_argument("--vibrator-so", type=Path, default=None, help="Optional libhdi_vibrator.z.so (qcom-hv-haptics)")
    p.add_argument("--btd", type=Path, default=None, help="Optional compiled infiniti-btd bionic ARM64 binary")
    p.add_argument("--bt-vendor-so", type=Path, default=None, help="Optional libbt_vendor.z.so (WCN7851)")
    p.add_argument("--sensor-so", type=Path, default=None, help="Optional libhdi_sensor.z.so (Qualcomm SSC/SEE)")
    p.add_argument("--gnss-so", type=Path, default=None, help="Optional vendorGnssAdapter.so (QMI LOC GNSS)")
    p.add_argument("--avcenc-so", type=Path, default=None, help="Optional libavcenc_ohos.z.so (Iris35 H.264 encoder)")
    p.add_argument("--camd", type=Path, default=None, help="Optional compiled infiniti-camd bionic ARM64 binary")
    p.add_argument("--cam-stubs-dir", type=Path, default=None, help="Optional directory containing Android camera stub .so files")
    p.add_argument("--cam-vdi-so", type=Path, default=None, help="Optional libcamera_host_vdi_impl_1.0.z.so")
    p.add_argument("--cam-hcb", type=Path, default=None, help="Optional compiled camera_host_config.hcb")
    p.add_argument("--turnip-icd", type=Path, default=None, help="Optional Turnip A8xx libvulkan_freedreno.so")
    p.add_argument(
        "--mesa-zink-dir",
        type=Path,
        default=None,
        help="Optional directory with Mesa 25.0.7 Zink system libs (libEGL_mesa.so, libGLESv1_CM.so.1.1.0, libGLESv2.so.2.0.0, libgallium_dri.so)",
    )
    p.add_argument("--rfkill-ko", type=Path, default=None, help="Optional GKI-signed rfkill.ko for Wi-Fi")
    p.add_argument("--make-data-img", action="store_true", help="Also generate empty 2048 MiB ext4 ohdata-infiniti.img")
    p.add_argument("--data-mib", type=int, default=2048)
    args = p.parse_args()

    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    sys_out = out / "system-infiniti.img"
    ven_out = out / "vendor-infiniti.img"
    adapt_system_image(args.oh_package / "images/system.img", sys_out, args.turnip_icd, args.mesa_zink_dir)
    adapt_vendor_image(
        args.oh_package,
        ven_out,
        args.composer_so,
        args.buffer_so,
        args.touchd,
        args.hbp_shim_so,
        args.turnip_icd,
        args.rfkill_ko,
        args.clock,
        args.audiod,
        args.audio_render_so,
        args.audio_capture_so,
        args.vibrator_so,
        args.btd,
        args.bt_vendor_so,
        args.sensor_so,
        args.gnss_so,
        args.avcenc_so,
        args.camd,
        args.cam_stubs_dir,
        args.cam_vdi_so,
        args.cam_hcb,
    )

    outputs = [sys_out, ven_out]
    if args.make_data_img:
        data_out = out / "ohdata-infiniti.img"
        build_empty_data_image(data_out, size_mib=args.data_mib)
        outputs.append(data_out)

    sums = []
    for path in outputs:
        digest = sha256_file(path)
        sums.append(f"{digest}  {path.name}")
        print(f"{digest}  {path} ({path.stat().st_size} bytes)")
    (out / "SHA256SUMS").write_text("\n".join(sums) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
