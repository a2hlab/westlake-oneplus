#!/usr/bin/env python3
"""Adapt OpenHarmony 7.0 (out/fajita) system.img and vendor.img for CMF Phone 1 (tetris).

Requires Linux e2fsprogs (debugfs, e2fsck, e2label, mke2fs, resize2fs) and
erofs-utils (mkfs.erofs) on PATH.
Because CMF Phone 1's super partition (9,216 MiB) has 3,499 MiB of unmapped free
tail past Android slot A + *-cow extents, this script repacks read-only ohroot
as LZ4HC EROFS (--system-erofs, ~1,360 MiB) and ohvendor as 64 MiB ext4 so
ohroot + ohvendor + ohdata (2,064 MiB) = 3,488 MiB fits inside the free tail
without touching any Android partition.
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
    "android/odm_dlkm",
    "android/firmware",
)

DEVMODE_PARA_PATH = "/system/etc/param/hdc.para"
DEVMODE_LINE = b"const.security.developermode.state=true\n"

MESA_ZINK_SYSTEM_LIBS = (
    "libEGL_mesa.so",
    "libGLESv1_CM.so.1.1.0",
    "libGLESv2.so.2.0.0",
    "libgallium_dri.so",
    "libvulkan_virtio.so",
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


def shrink_ext4(img: Path, target_mib: int) -> None:
    """Safely shrink an offline ext4 image to an exact MiB boundary and verify with e2fsck."""
    target_bytes = target_mib * 1024 * 1024
    if img.stat().st_size == target_bytes:
        return
    subprocess.run(["e2fsck", "-fy", str(img)], check=False)
    subprocess.run(["resize2fs", str(img), f"{target_mib}M"], check=True)
    with img.open("r+b") as f:
        f.truncate(target_bytes)
    subprocess.run(["e2fsck", "-fn", str(img)], check=True)


def build_devmode_hdc_para(original: bytes) -> bytes:
    params = [
        line for line in original.split(b"\n") if line.strip() and not line.lstrip().startswith(b"#")
    ]
    if not params:
        raise ValueError("unexpected empty hdc.para")
    if any(b"developermode" in line for line in params):
        raise ValueError("hdc.para already declares developermode")
    header = (
        b"# hdc parameters. CMF Phone 1 (tetris): GKI 6.1 has no /proc/dsmm/developer,\n"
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


def build_tetris_init_cfg(use_zink: bool = False) -> str:
    pre_cmds = []
    if use_zink:
        pre_cmds.extend(
            [
                "export MESA_LOADER_DRIVER_OVERRIDE zink",
                "export ZINK_VK_DRIVER libvulkan_virtio.so",
                "export MESA_GLES_VERSION_OVERRIDE 3.2",
            ]
        )
    else:
        pre_cmds.extend(
            [
                "export LIBGL_ALWAYS_SOFTWARE 1",
                "export GALLIUM_DRIVER softpipe",
            ]
        )
    pre_cmds.extend(
        [
            "wait /dev/access_token_id 5",
            "chown access_token access_token /dev/access_token_id",
            "chmod 0666 /dev/access_token_id",
            "wait /dev/bbox 5",
            "load_access_token_id ",
        ]
    )
    cfg = {
        "import": [
            "/vendor/etc/init.tetris.usb.cfg",
        ],
        "jobs": [
            {
                "name": "pre-init",
                "cmds": pre_cmds,
            },
            {
                "name": "init",
                "cmds": [
                    "chown root composer_host /sys/class/leds/lcd-backlight/brightness",
                    "chmod 0664 /sys/class/leds/lcd-backlight/brightness",
                    "chmod 0666 /dev/dma_heap/system",
                    "chmod 0666 /dev/dma_heap/system-uncached",
                    "chmod 0666 /dev/dma_heap/mtk_mm",
                    "chmod 0666 /dev/dri/card0",
                    "chmod 0666 /dev/mali0",
                ],
            },
        ],
    }
    return json.dumps(cfg, indent=2) + "\n"


def build_tetris_usb_cfg(fajita_usb_text: str) -> str:
    usb = (
        fajita_usb_text.replace("A8HEV4DG4D5DH002083", "TETRIS0000000001")
        .replace("a600000.dwc3", "11201000.usb0")
        .replace("QCOM", "Nothing")
    )
    json.loads(usb)
    return usb


def build_tetris_product_para() -> str:
    return (
        "const.product.brand=CMF\n"
        "const.build.product=tetris\n"
        "const.product.model=A015\n"
        "const.product.name=CMF Phone 1\n"
        "const.product.manufacturer=Nothing\n"
        "const.distributed_file_property.enabled=false\n"
    )


def build_tetris_hardware_para() -> str:
    return "const.product.hardwareversion=A015\n"


def build_tetris_fstab() -> str:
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
                "/vendor/bin/tetris-camera-host.sh",
                "-i",
                "9",
                "-n",
                "camera_host",
            ]
            gids = list(s.get("gid", ["camera_host"]))
            if "uhdf_driver" not in gids:
                gids.append("uhdf_driver")
            s["gid"] = gids
    return json.dumps(hosts, indent=2) + "\n"


def strip_softpipe_graphic_cfg(graphic_cfg_text: str) -> str:
    cfg = json.loads(graphic_cfg_text)
    drop_prefixes = ("export LIBGL_ALWAYS_SOFTWARE ", "export GALLIUM_DRIVER ")
    for job in cfg.get("jobs", []):
        cmds = job.get("cmds")
        if isinstance(cmds, list):
            job["cmds"] = [c for c in cmds if not any(c.startswith(p) for p in drop_prefixes)]
    return json.dumps(cfg, indent=4) + "\n"


def convert_ext4_to_erofs(
    ext4_img: Path, out_erofs: Path, label: str = "ohroot", align_mib: int = 16
) -> int:
    """Repack a read-only ext4 image as LZ4HC EROFS preserving SELinux xattrs, padded to align_mib."""
    with tempfile.TemporaryDirectory(dir=out_erofs.parent) as td:
        mnt = Path(td) / "mnt"
        mnt.mkdir()
        raw_erofs = Path(td) / "raw.erofs"
        subprocess.run(["sudo", "mount", "-o", "ro,loop", str(ext4_img), str(mnt)], check=True)
        try:
            subprocess.run(
                ["sudo", "mkfs.erofs", "-zlz4hc,9", "-L", label, str(raw_erofs), str(mnt)],
                check=True,
            )
            subprocess.run(
                ["sudo", "chown", f"{os.getuid()}:{os.getgid()}", str(raw_erofs)],
                check=True,
            )
        finally:
            subprocess.run(["sudo", "umount", str(mnt)], check=True)
        size = raw_erofs.stat().st_size
        align_bytes = align_mib * 1024 * 1024
        padded = ((size + align_bytes - 1) // align_bytes) * align_bytes
        with raw_erofs.open("r+b") as f:
            f.truncate(padded)
        os.replace(raw_erofs, out_erofs)
        return padded // (1024 * 1024)


def adapt_system_image(
    src_system: Path,
    out_system: Path,
    system_mib: int = 2368,
    mesa_zink_dir: Path | None = None,
    strip_softpipe: bool = False,
    system_erofs: bool = False,
) -> None:
    out_system.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out_system.parent) as td:
        work = Path(td)
        img = work / "system-tetris.img"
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

        if strip_softpipe:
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

        if system_erofs:
            subprocess.run(["e2fsck", "-fn", str(img)], check=True)
            erofs_out = work / "system-tetris.erofs.img"
            convert_ext4_to_erofs(img, erofs_out, label="ohroot", align_mib=16)
            os.replace(erofs_out, out_system)
        else:
            if system_mib > 0:
                shrink_ext4(img, system_mib)
            else:
                subprocess.run(["e2fsck", "-fn", str(img)], check=True)
            os.replace(img, out_system)


def adapt_vendor_image(
    oh_package: Path,
    out_vendor: Path,
    vendor_mib: int = 160,
    composer_so: Path | None = None,
    buffer_so: Path | None = None,
    audio_render_so: Path | None = None,
    audio_capture_so: Path | None = None,
    wifi_hal_so: Path | None = None,
    wpa_so: Path | None = None,
    bt_vendor_so: Path | None = None,
    sensor_vdi_so: Path | None = None,
    vibrator_vdi_so: Path | None = None,
    camd_bin: Path | None = None,
    cam_shims_dir: Path | None = None,
    cam_vdi_so: Path | None = None,
    cam_hcb: Path | None = None,
    clock_bin: Path | None = None,
    rfkill_ko: Path | None = None,
    extra_modules: list[Path] | None = None,
    virgl_server: Path | None = None,
    mali_bridge_dir: Path | None = None,
    use_zink: bool = False,
) -> None:
    out_vendor.parent.mkdir(parents=True, exist_ok=True)
    vendor_etc = oh_package / "vendor/etc"
    with tempfile.TemporaryDirectory(dir=out_vendor.parent) as td:
        work = Path(td)
        img = work / "vendor-tetris.img"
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

        hdf_text = filter_hdf_devhost((vendor_etc / "init/hdf_devhost.cfg").read_text())
        usb_text = build_tetris_usb_cfg((vendor_etc / "init.fajita.usb.cfg").read_text())

        etc_files = {
            "/etc/init/hdf_devhost.cfg": hdf_text.encode(),
            "/etc/fstab.tetris": build_tetris_fstab().encode(),
            "/etc/init.tetris.cfg": build_tetris_init_cfg(use_zink=use_zink).encode(),
            "/etc/init.tetris.usb.cfg": usb_text.encode(),
            "/etc/param/hardware_tetris.para": build_tetris_hardware_para().encode(),
            "/etc/param/product_tetris.para": build_tetris_product_para().encode(),
            "/etc/init/tetris_bridge.cfg": (VENDOR_SRC / "tetris_bridge.cfg").read_bytes(),
            "/etc/hdfconfig/alsa_adapter.json": (VENDOR_SRC / "alsa_adapter.json").read_bytes(),
            "/etc/audio/audio_volume_config.xml": (VENDOR_SRC / "audio_volume_config.xml").read_bytes(),
            "/etc/audio/audio_policy_config.xml": (VENDOR_SRC / "audio_policy_config.xml").read_bytes(),
        }
        if cam_hcb is not None:
            etc_files["/etc/hdfconfig/camera_host_config.hcb"] = cam_hcb.read_bytes()
        for path, payload in etc_files.items():
            add_file(path, payload, 0o644, 0, 0, etc_label)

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

        # Symlink mt6878 aliases so androidboot.hardware=mt6878 matches regardless of cmdline merging.
        for alias, target in (
            ("fstab.mt6878", "fstab.tetris"),
            ("init.mt6878.cfg", "init.tetris.cfg"),
        ):
            if "Inode:" in run_debugfs(img, f"stat /etc/{alias}"):
                cmds.append(f"rm /etc/{alias}")
            cmds.extend(
                [
                    f"symlink /etc/{alias} {target}",
                    f"ea_set -f {etc_label} /etc/{alias} security.selinux",
                ]
            )

        bin_files = {
            "/bin/tetris-mounts.sh": (VENDOR_SRC / "tetris-mounts.sh").read_bytes(),
            "/bin/tetris-gpu.sh": (VENDOR_SRC / "tetris-gpu.sh").read_bytes(),
            "/bin/tetris-bridge.sh": (VENDOR_SRC / "tetris-bridge.sh").read_bytes(),
            "/bin/tetris-android-root.sh": (VENDOR_SRC / "tetris-android-root.sh").read_bytes(),
        }
        for cam_sh in ("tetris-camd.sh", "tetris-camera-host.sh"):
            cam_sh_path = CAMERA_SRC / "vendor/bin" / cam_sh
            if cam_sh_path.is_file():
                bin_files[f"/bin/{cam_sh}"] = cam_sh_path.read_bytes()
        if clock_bin is not None:
            bin_files["/bin/tetris-clock"] = clock_bin.read_bytes()
        if virgl_server is not None:
            bin_files["/bin/virgl_test_server"] = virgl_server.read_bytes()
        if camd_bin is not None:
            bin_files["/bin/tetris-camd"] = camd_bin.read_bytes()
        for path, payload in bin_files.items():
            add_file(path, payload, 0o755, 0, 2000, bin_label)

        optional_libs = {
            "/lib64/libdisplay_composer_vendor.z.so": composer_so,
            "/lib64/passthrough/libdisplay_buffer_vendor.z.so": buffer_so,
            "/lib64/libaudio_render_adapter.z.so": audio_render_so,
            "/lib64/libaudio_capture_adapter.z.so": audio_capture_so,
            "/lib64/libwifi_hal_default.z.so": wifi_hal_so,
            "/lib64/libwpa.z.so": wpa_so,
            "/lib64/libbt_vendor.z.so": bt_vendor_so,
            "/lib64/libhdi_sensor_impl.z.so": sensor_vdi_so,
            "/lib64/libhdi_vibrator_impl.z.so": vibrator_vdi_so,
            "/lib64/libcamera_host_vdi_impl_1.0.z.so": cam_vdi_so,
        }
        verified_reads: dict[str, bytes] = {**etc_files, **bin_files}
        for img_path, src_path in optional_libs.items():
            if src_path is not None:
                payload = src_path.read_bytes()
                add_file(img_path, payload, 0o644, 0, 0, lib_label)
                verified_reads[img_path] = payload

        if cam_shims_dir is not None:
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
            for name in (
                "libcam_heap_shim.so",
                "libmediandk.so",
                "libmtkperf_client_vendor.so",
                "libvega_face.so",
            ):
                src = cam_shims_dir / name
                if src.is_file():
                    payload = src.read_bytes()
                    add_file(f"/lib64/android-camera/{name}", payload, 0o644, 0, 0, lib_label)
                    verified_reads[f"/lib64/android-camera/{name}"] = payload

        if mali_bridge_dir is not None:
            if "Inode:" not in run_debugfs(img, "stat /lib64/mali_bridge"):
                cmds.append("mkdir /lib64/mali_bridge")
            cmds.extend(
                [
                    "sif /lib64/mali_bridge mode 040755",
                    "sif /lib64/mali_bridge uid 0",
                    "sif /lib64/mali_bridge gid 0",
                    f"ea_set -f {lib_label} /lib64/mali_bridge security.selinux",
                ]
            )
            for name in ("libvulkan.so.1", "libmali_stub.so"):
                src = mali_bridge_dir / name
                if src.is_file():
                    payload = src.read_bytes()
                    add_file(f"/lib64/mali_bridge/{name}", payload, 0o644, 0, 0, lib_label)
                    verified_reads[f"/lib64/mali_bridge/{name}"] = payload

        ko_list: list[Path] = []
        if rfkill_ko is not None:
            ko_list.append(rfkill_ko)
        if extra_modules:
            ko_list.extend(extra_modules)
        if ko_list:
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
            for ko in ko_list:
                ko_bytes = ko.read_bytes()
                add_file(f"/lib/modules/{ko.name}", ko_bytes, 0o644, 0, 0, dir_label)
                verified_reads[f"/lib/modules/{ko.name}"] = ko_bytes

        run_debugfs_batch(img, cmds, work)
        subprocess.run(["e2label", str(img), "ohvendor"], check=True)
        if vendor_mib > 0:
            shrink_ext4(img, vendor_mib)
        else:
            subprocess.run(["e2fsck", "-fn", str(img)], check=True)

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


def build_empty_data_image(out_data: Path, size_mib: int = 960) -> None:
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
                "-m",
                "0",
                "-i",
                "8192",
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
    p.add_argument("--out", required=True, type=Path, help="Output directory for tetris images")
    p.add_argument("--system-mib", type=int, default=0)
    p.add_argument("--system-erofs", action="store_true")
    p.add_argument("--vendor-mib", type=int, default=64)
    p.add_argument("--composer-so", type=Path, default=None)
    p.add_argument("--buffer-so", type=Path, default=None)
    p.add_argument("--audio-render-so", type=Path, default=None)
    p.add_argument("--audio-capture-so", type=Path, default=None)
    p.add_argument("--wifi-hal-so", type=Path, default=None)
    p.add_argument("--wpa-so", type=Path, default=None)
    p.add_argument("--bt-vendor-so", type=Path, default=None)
    p.add_argument("--sensor-vdi-so", type=Path, default=None)
    p.add_argument("--vibrator-vdi-so", type=Path, default=None)
    p.add_argument("--camd-bin", type=Path, default=None)
    p.add_argument("--cam-shims-dir", type=Path, default=None)
    p.add_argument("--cam-vdi-so", type=Path, default=None)
    p.add_argument("--cam-hcb", type=Path, default=None)
    p.add_argument("--clock", type=Path, default=None)
    p.add_argument("--rfkill-ko", type=Path, default=None)
    p.add_argument("--extra-module", action="append", type=Path, default=[])
    p.add_argument("--virgl-server", type=Path, default=None)
    p.add_argument("--mali-bridge-dir", type=Path, default=None)
    p.add_argument("--mesa-zink-dir", type=Path, default=None)
    p.add_argument("--use-zink", action="store_true")
    p.add_argument("--vendor-only", action="store_true")
    p.add_argument("--make-data-img", action="store_true")
    p.add_argument("--data-mib", type=int, default=2016)
    args = p.parse_args()

    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    sys_out = out / "system-tetris.img"
    ven_out = out / "vendor-tetris.img"
    outputs = []
    if not args.vendor_only:
        adapt_system_image(
            args.oh_package / "images/system.img",
            sys_out,
            system_mib=args.system_mib,
            mesa_zink_dir=args.mesa_zink_dir,
            strip_softpipe=args.use_zink,
            system_erofs=args.system_erofs,
        )
        outputs.append(sys_out)
    adapt_vendor_image(
        args.oh_package,
        ven_out,
        vendor_mib=args.vendor_mib,
        composer_so=args.composer_so,
        buffer_so=args.buffer_so,
        audio_render_so=args.audio_render_so,
        audio_capture_so=args.audio_capture_so,
        wifi_hal_so=args.wifi_hal_so,
        wpa_so=args.wpa_so,
        bt_vendor_so=args.bt_vendor_so,
        sensor_vdi_so=args.sensor_vdi_so,
        vibrator_vdi_so=args.vibrator_vdi_so,
        camd_bin=args.camd_bin,
        cam_shims_dir=args.cam_shims_dir,
        cam_vdi_so=args.cam_vdi_so,
        cam_hcb=args.cam_hcb,
        clock_bin=args.clock,
        rfkill_ko=args.rfkill_ko,
        extra_modules=args.extra_module,
        virgl_server=args.virgl_server,
        mali_bridge_dir=args.mali_bridge_dir,
        use_zink=args.use_zink,
    )
    outputs.append(ven_out)
    if args.make_data_img:
        data_out = out / "ohdata-tetris.img"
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
