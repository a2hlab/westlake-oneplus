# How a host script reaches a phone, whatever the model: which adb, fastboot and hdc to call and how (also Windows
# tools from WSL), and the two helpers every script uses. For bash; read it after the model's own values
# (ports/<codename>/model.sh), which give HDC_TARGET, the hdc target of that model's images.
# Every value can be set beforehand in the environment or in the model's local.sh.

: "${ADB:=adb}"
: "${FASTBOOT:=fastboot}"
: "${HDC:=hdc}"              # OpenHarmony device connector (from an OH SDK: toolchains/hdc)
: "${SERIAL:=}"              # adb/fastboot serial of the phone; empty = the only connected device

# Windows tools (adb.exe/fastboot.exe/hdc.exe) called from WSL need Windows paths; \\wsl.localhost paths work,
# so files never have to be copied to a Windows drive.
is_win_tool() { case "$1" in *.exe|*.EXE) return 0 ;; esac; return 1; }
tool_path() {  # tool_path TOOL FILE -> FILE as that tool can open it
  local f; f=$(readlink -f "$2")
  if is_win_tool "$1"; then wslpath -w "$f"; else printf '%s\n' "$f"; fi
}
if [ -n "${WSL_DISTRO_NAME:-}" ] && { is_win_tool "$ADB" || is_win_tool "$FASTBOOT" || is_win_tool "$HDC"; }; then
  # Long-lived WSL shells can hold a dead interop socket ("UtilAcceptVsock ... accept4 failed 110": every .exe
  # call fails). Keep the current one if it answers, otherwise take the first one under /run/WSL that does.
  interop_ok() { (cd / && WSL_INTEROP=$1 timeout 5 cmd.exe /c exit 0 </dev/null >/dev/null 2>&1); }
  if [ -z "${WSL_INTEROP:-}" ] || ! interop_ok "$WSL_INTEROP"; then
    for s in $(ls -t /run/WSL/*_interop 2>/dev/null); do interop_ok "$s" && { export WSL_INTEROP=$s; break; }; done
  fi
fi
adb_()      { "$ADB" ${SERIAL:+-s "$SERIAL"} "$@" </dev/null; }
fastboot_() { "$FASTBOOT" ${SERIAL:+-s "$SERIAL"} "$@" </dev/null; }
hdc_()      { "$HDC" -t "$HDC_TARGET" "$@" </dev/null; }

die()  { echo "ERROR: $*" >&2; exit 1; }
step() { echo; echo "=== $* ==="; }
