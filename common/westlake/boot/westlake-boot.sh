#!/system/bin/sh
# westlake-boot.sh: what a phone needs after each boot for its Westlake apps to start from the home screen, without
# a PC (OnePlus 6, OH 7.0 + SceneBoard). Run by the init service westlake_boot (westlake.cfg) once boot completes.
#  - the kernel wake lock no_suspend (03-prep.sh's step; OH's suspend left the phone unreachable);
#  - the spawn router: OH asks CJAppSpawn for every managed bundle's process, and the router starts the app's
#    spawner from <registry>/<bundle>.start when none runs (all spawners are gone after a boot);
#  - Play services, kept running: apps reach it on its socket, and Android's always runs.
I=/data/local/tmp/a2hlab-installed
R=$I/router
LOG=$I/boot.log
exec >>"$LOG" 2>&1
echo "$(date '+%F %T') westlake boot"
echo no_suspend > /sys/power/wake_lock

router_running() {
  for p in $(pidof appspawn-x); do
    case "$(ps -o args= -p "$p" | tail -n 1)" in *--route*) return 0;; esac
  done
  return 1
}
if router_running; then
  echo "router already running"
elif [ -x "$R/appspawn-x" ]; then
  cd "$R" && LD_LIBRARY_PATH=$R:/system/lib64:/system/lib64/platformsdk:/system/lib64/chipset-sdk:/system/lib64/chipset-sdk-sp:/system/lib64/ndk:/vendor/lib64/chipsetsdk:/vendor/lib64/hw:/vendor/lib64 \
    WESTLAKE_SPAWN_SOCKET_CONTEXT=u:r:appspawn:s0 nohup "$R/appspawn-x" --socket-name CJAppSpawn --route \
    > /data/local/tmp/a2hlab-spawn-router.log 2>&1 < /dev/null &
  for i in $(seq 1 40); do grep -q "routing OH" /data/local/tmp/a2hlab-spawn-router.log 2>/dev/null && break; sleep 0.5; done
  echo "router: $(grep -m1 'routing OH' /data/local/tmp/a2hlab-spawn-router.log)"
else
  echo "no router at $R"
fi

# Every installed app's runtime gets the framework the Play hosts have (a restage renews only theirs); nothing
# changes when they already match.
if [ -x "$I/westlake_installd" ] && ! pidof westlake_installd > /dev/null; then
  # Bounded: a helper from before --refresh would take the flag for its requests directory and never return.
  timeout 300 "$I/westlake_installd" --refresh > /dev/null 2>&1 < /dev/null
  echo "apps' framework refreshed (rc=$?)"
fi

# Westlake's installer helper: apps the Play Store installs become apps on the home screen (westlake_installd).
if [ -x "$I/westlake_installd" ] && ! pidof westlake_installd > /dev/null; then
  nohup "$I/westlake_installd" > /dev/null 2>&1 < /dev/null &
  echo "installer helper started"
fi

# Play services and the Play Store, if this phone has them: started now and again whenever one is gone. Apps need
# both: Strava and Authenticator refused to run ("Google Play services ... not supported") while the Store was not
# running, though Play services was.
# The app in front, if it is one Westlake set up: "bundle ability" from its mission name (bundle:module:ability).
front_app() {
  aa dump -a 2>/dev/null | grep -B8 'state #FOREGROUND' |
    sed -n 's/.*mission name #\[#\([^:]*\):[^:]*:\([^]]*\)\].*/\1 \2/p' | while read -r b a; do
      case $b in com.google.android.gms|com.android.vending) continue ;; esac
      [ -f /data/service/el1/public/westlake-registry/managed/$b.start ] && { echo "$b $a"; break; }
    done
}

first=1
while :; do
  started=0
  front=""
  for host in com.google.android.gms:gms.ability com.android.vending:store.ability; do
    pkg=${host%%:*}; ability=$(cat "$I/${host#*:}" 2>/dev/null)
    [ -n "$ability" ] && [ -f /data/service/el1/public/westlake-registry/managed/$pkg.start ] || continue
    pidof $pkg > /dev/null && continue
    [ $first = 1 ] || [ -n "$front" ] || front=$(front_app)
    out=$(aa start -b $pkg -a "$ability" 2>&1); rc=$?
    echo "$(date '+%F %T') starting $pkg: rc=$rc $(echo $out)"
    started=1
    for i in $(seq 1 30); do pidof $pkg > /dev/null && break; sleep 1; done
    sleep 3
  done
  # Their abilities come to the front (Play services' as a blank starting window, the user found a white screen
  # after unlocking): at boot nothing else is in front, so HOME puts them back. A restart later brought that blank
  # window over the app in use (the D600, microG's keep-alive, 11-30): the app that was in front goes back in front.
  if [ $first = 1 ] && [ $started = 1 ]; then uinput -K -d 1 -u 1 > /dev/null 2>&1; echo "home pressed"; fi
  if [ $first = 0 ] && [ $started = 1 ] && [ -n "$front" ]; then
    out=$(aa start -b ${front%% *} -a ${front#* } 2>&1)
    echo "$(date '+%F %T') ${front%% *} back in front: $(echo $out)"
  fi
  first=0
  sleep 60
done
