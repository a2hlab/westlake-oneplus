#!/bin/sh
# Run a command on the phone (in /data/local/tmp/gpu) and keep its literal output.
#   run-phone.sh LOGNAME 'command line'
# The log lands in $ARTIFACTS/logs/LOGNAME.log with the command as its first line.
HDC=${HDC:-hdc}
: "${SERIAL:?set SERIAL to the serial number of the phone, as hdc list targets shows it}"
: "${ARTIFACTS:?set ARTIFACTS to the directory the logs go to (outside the repository)}"
name=$1; shift
log=$ARTIFACTS/logs/$name.log
mkdir -p "$ARTIFACTS/logs"
{
    echo "# $(date -u +%Y-%m-%dT%H:%M:%SZ)  cwd /data/local/tmp/gpu"
    echo "# $*"
    "$HDC" -t "$SERIAL" shell "cd /data/local/tmp/gpu && { $* ; } 2>&1; echo exit=\$?"
} | tr -d '\r' > "$log"
cat "$log"
