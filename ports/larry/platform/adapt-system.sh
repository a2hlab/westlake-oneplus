#!/bin/sh
# Run against a private writable copy of the verified OH 7.0.0.38 system image.
set -eu
image=${1:?pass a writable copy of the platform system image}
echo "df083af3126118860b9eef5536affe91589f680df6ff10ef4bbd1996f7ae8e1d  $image" | sha256sum -c -
for daemon in rmtfs pd-mapper tqftpserv qrtr-ns; do
    cfg="/system/etc/init/$daemon.cfg"
    debugfs -R "stat $cfg" "$image" 2>/dev/null | grep -q 'Type: regular'
    debugfs -w -R "rm $cfg" "$image"
    if debugfs -R "stat $cfg" "$image" 2>/dev/null | grep -q 'Type: regular'; then exit 1; fi
done
e2fsck -fn "$image"
