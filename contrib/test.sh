#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Try shubd instead of Samsung's lhd for a moment, then go back to lhd.
# Changes nothing permanently. Results: result.txt next to this script.
[ "$(id -u)" = 0 ] || exec sudo sh "$0" "$@"
cd "$(dirname "$(readlink -f "$0")")" || exit 1
pid=
back() {
	trap - EXIT INT TERM HUP
	[ -z "$pid" ] || { kill "$pid" 2>/dev/null; wait "$pid" 2>/dev/null; }
	echo "Going back to lhd..."
	rc-service shub start >/dev/null 2>&1 || echo "lhd did not start, please reboot"
	sleep 12
	rc-service iio-sensor-proxy restart >/dev/null 2>&1
	chmod 644 result.txt shubd.log 2>/dev/null
}
trap back EXIT
trap 'exit 1' INT TERM HUP

rc-service iio-sensor-proxy stop >/dev/null 2>&1
rc-service shub stop >/dev/null 2>&1
sleep 2
if pgrep -f '^/system/bin/linker64 /vendor/bin/lhd' >/dev/null; then
	echo "FAILED: lhd is still running, nothing tested"; exit 1
fi
mark="shubd test $(date +%s)"
echo "$mark" > /dev/kmsg
new() { dmesg | sed -n "/$mark/,\$p"; }

echo "Starting the sensor chip with shubd, up to 40 seconds..."
unshare -n ./shubd > shubd.log 2>&1 &
pid=$!
i=0; ok=
while [ $i -lt 40 ] && [ -z "$ok" ]; do
	sleep 1; i=$((i + 1))
	new | grep -q 'hub ready, firmware' && ok=1
done
{
	date
	if [ -n "$ok" ]; then
		echo "chip ready after $i s"
		for round in 1 2; do
			for d in /sys/bus/iio/devices/iio:device*; do
				n=$(cat "$d/name")
				case $n in ssp-*) ;; *) continue ;; esac
				for f in "$d"/in_accel_y_raw "$d"/in_accel_z_raw "$d"/in_anglvel_z_raw "$d"/in_magn_z_raw \
					"$d"/in_pressure_raw "$d"/in_illuminance_input "$d"/in_proximity_raw; do
					[ -e "$f" ] || continue
					cat "$f" >/dev/null 2>&1; sleep 1
					echo "$round $n ${f##*/}: $(cat "$f" 2>&1)"
				done
			done
		done
		kill -0 $pid 2>/dev/null && echo "shubd still running" || echo "shubd died"
	else
		echo "chip did not start"
	fi
	echo "--- shubd"; cat shubd.log
	echo "--- kernel"; new | grep -iE 'bcm4773|bbd|spi3|hub'
} > result.txt 2>&1
sed '/^---/,$d' result.txt
bad=$(grep -cE '^[12] ssp.*(rror|navailable)' result.txt)
if [ -n "$ok" ] && [ "$bad" = 0 ] && grep -q '^2 ssp-' result.txt; then echo "SHUBD WORKS"
else echo "SHUBD DID NOT FULLY WORK"; fi
