#!/system/bin/sh
# larry-run NAME [ARGS]: run /vendor/bin/NAME as an init service with its output kept.
# init gives services no stdout; the modem helpers report what the modem asks for on
# theirs, and that is the only trace when the modem or Wi-Fi does not come up.
# The log is /data/log/larry/NAME.log, started afresh once it passes 512 KiB.
name=$1
shift
dir=/data/log/larry
log=$dir/$name.log
/system/bin/mkdir -p $dir
if [ -f $log ] && [ "$(/system/bin/stat -c %s $log)" -gt 524288 ]; then /system/bin/mv -f $log $log.old; fi
if ! echo "--- $name started at uptime $(/system/bin/cut -d' ' -f1 /proc/uptime) s" >> $log; then
    exec /vendor/bin/$name "$@" > /dev/null 2>&1        # no log is no reason not to run
fi
exec /vendor/bin/$name "$@" >> $log 2>&1
