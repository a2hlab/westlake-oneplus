#!/system/bin/sh
# tetris-bridge: CMF Phone 1 (A015 / MT6878, slot A) OpenHarmony 7 bring-up helper.
export PATH=/system/bin:/vendor/bin

MARK=/data/tetris-bridge-trying
SKIP=/dev/.tetris-bridge-skipped

log() {
    echo "tetris-bridge: $*" > /dev/kmsg
    line="$(cut -d' ' -f1 /proc/uptime) bridge: $*"
    echo "$line" >> /dev/.tetris.log
    if [ -d /data/log/tetris ]; then
        echo "$line" >> /data/log/tetris/boot.log
    fi
}

lock_suspend() {
    if [ -e /data/tetris-allow-suspend ]; then
        [ -w /sys/power/wake_unlock ] && echo tetris_no_suspend > /sys/power/wake_unlock 2> /dev/null || true
        [ -e /sys/power/state ] && chmod 0644 /sys/power/state 2> /dev/null || true
        return 0
    fi
    [ -w /sys/power/wake_lock ] && echo tetris_no_suspend > /sys/power/wake_lock 2> /dev/null || true
    if [ -e /sys/power/state ]; then
        chown root root /sys/power/state 2> /dev/null || true
        chmod 0444 /sys/power/state 2> /dev/null || true
    fi
}

bring_up_wifi() {
    if [ -c /dev/wmtWifi ] && [ ! -d /sys/class/net/wlan0 ]; then
        WIFI_NVRAM=/vendor/android/system/mnt/vendor/nvdata/APCFG/APRDEB/WIFI
        if [ -r "$WIFI_NVRAM" ]; then
            printf "WR-BUF:NVRAM" > /dev/.wifi_nvram.tmp
            cat "$WIFI_NVRAM" >> /dev/.wifi_nvram.tmp
            dd if=/dev/.wifi_nvram.tmp of=/dev/wmtWifi bs=16384 2> /dev/null || log "WR-BUF:NVRAM to /dev/wmtWifi failed"
            rm -f /dev/.wifi_nvram.tmp
        fi
        echo 1 > /dev/wmtWifi 2> /dev/null || log "echo 1 > /dev/wmtWifi failed"
        n=0
        while [ ! -d /sys/class/net/wlan0 ] && [ "$n" -lt 40 ]; do
            n=$((n + 1))
            sleep 0.1
        done
        if [ -d /sys/class/net/wlan0 ]; then
            log "wlan0 created cleanly"
        fi
    fi
}

refresh_battery_host() {
    n=0
    while [ "$n" -lt 150 ]; do
        cap=$(cat /sys/class/power_supply/battery/capacity 2> /dev/null)
        if [ -n "$cap" ] && [ "$cap" != "-1" ]; then
            break
        fi
        n=$((n + 1))
        sleep 0.1
    done
    cap=$(cat /sys/class/power_supply/battery/capacity 2> /dev/null)
    if [ -z "$cap" ] || [ "$cap" = "-1" ]; then
        log "battery capacity did not become valid within 15 s (cap=$cap)"
        return 1
    fi
    pid=$(pidof power_host 2> /dev/null | cut -d' ' -f1)
    if [ -z "$pid" ] || ! ls -l "/proc/$pid/fd" 2> /dev/null | grep -q '/sys/devices/.*/battery/capacity$'; then
        rm -rf /data/service/el0/battery/battery \
               /data/service/el0/battery/ohos-fgu \
               /data/service/el0/battery/ohos_charger 2> /dev/null || true
        service_control stop power_host > /dev/null 2>&1 || true
        sleep 0.5
        service_control start power_host > /dev/null 2>&1 || true
        sleep 1
        lock_suspend
    fi
    volt=$(cat /sys/class/power_supply/battery/voltage_now 2> /dev/null)
    stat=$(cat /sys/class/power_supply/battery/status 2> /dev/null)
    log "MT6878 battery ready: capacity=${cap}% status=${stat} voltage=${volt}uV"
    return 0
}

post_boot_setup() {
    bring_up_wifi || true
    refresh_battery_host || true

    n=0
    while [ "$n" -lt 30 ]; do
        if power-shell setmode 602 2> /dev/null | grep -q "Success"; then
            break
        fi
        n=$((n + 1))
        sleep 2
    done
    power-shell display -s 160 > /dev/null 2>&1 || true
    power-shell timeout -o 600000 > /dev/null 2>&1 || true

    if acm dump -a 2> /dev/null | grep -qE "Verified: false|Status: inactive|isForeground: 0"; then
        if ! hidumper -ls 2> /dev/null | grep -q "StorageDaemon"; then
            service_control stop storage_daemon > /dev/null 2>&1 || true
            sleep 1
            service_control start storage_daemon > /dev/null 2>&1 || true
            sleep 1
        fi
        acm switch -i 100 > /dev/null 2>&1 || true
        log "recovered StorageDaemon SA and activated user 100"
    fi
}

settled() {
    while [ "$(cut -d. -f1 /proc/uptime)" -lt 40 ]; do
        lock_suspend
        [ -c /dev/mali0 ] && chmod 0666 /dev/mali0 2> /dev/null || true
        [ -c /dev/dma_heap/system ] && chmod 0666 /dev/dma_heap/system 2> /dev/null || true
        [ -c /dev/dma_heap/system-uncached ] && chmod 0666 /dev/dma_heap/system-uncached 2> /dev/null || true
        [ -c /dev/dri/card0 ] && chmod 0666 /dev/dri/card0 2> /dev/null || true
        [ -S /dev/socket/virgl_test ] && chmod 0666 /dev/socket/virgl_test 2> /dev/null || true
        sleep 2
    done
    rm -f "$MARK"
    sync
    log "boot stable past 40 s; cleared crash-loop marker"
}

lock_suspend
[ -S /dev/socket/virgl_test ] && chmod 0666 /dev/socket/virgl_test 2> /dev/null || true
log "udc=$(echo /sys/class/udc/*) dri=$(echo /dev/dri/*) input=$(echo /dev/input/*)"

n=0
while ! grep -q ' /data ' /proc/mounts && [ "$n" -lt 150 ]; do
    n=$((n + 1))
    sleep 0.1
done
mkdir -p /data/log/tetris 2> /dev/null || true
if [ -e "$MARK" ]; then
    rm -f "$MARK"
    sync
    : > "$SKIP"
    log "previous boot died within 40 s: skipping extra bring-up"
elif grep -q ' /data ' /proc/mounts; then
    : > "$MARK"
    sync
fi

bring_up_wifi || true
settled
post_boot_setup
