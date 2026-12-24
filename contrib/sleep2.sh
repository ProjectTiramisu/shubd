#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Do the sensors survive sleep with the fixed driver? About 5 minutes.
# Two short sleeps with lhd, then four short and one long with shubd.
# Goes back to lhd afterwards. Nothing is installed: a reboot brings the old
# driver back. Results: sleep.txt next to this script.
[ "$(id -u)" = 0 ] || exec sudo sh "$0" "$@"
cd "$(dirname "$(readlink -f "$0")")" || exit 1
pid= stopped= bad=0 slept=0
say() { echo "$*" | tee -a sleep.txt; sync; }
back() {
	trap - EXIT INT TERM HUP
	[ -z "$pid" ] || { kill "$pid" 2>/dev/null; wait "$pid" 2>/dev/null; }
	if [ -n "$stopped" ]; then
		rc-service shub start >/dev/null 2>&1 || echo "lhd did not start, please reboot"
		sleep 12
	fi
	rc-service iio-sensor-proxy restart >/dev/null 2>&1
	{ echo "--- shubd"; cat shubd.log; echo "--- kernel"
	dmesg | sed -n "/$mark/,\$p" | grep -iE 'bcm4773|bbd|spi3|hub|PM: '; } >> sleep.txt 2>&1
	chmod 644 sleep.txt shubd.log
	echo "lhd is back"
}
resets() { cat /sys/bus/spi/drivers/bcm4773/spi*/ssp_reset_count; }
# what the daemon and the chip are doing, when a check failed
why() {
	p=$(pidof shubd || pgrep -f '^/system/bin/linker64 /vendor/bin/lhd' | head -1)
	for k in 1 2; do
		echo "  irq $(awk '/bcm4773/ { print $2 }' /proc/interrupts), daemon $p: $(cat /proc/$p/wchan 2>/dev/null) $(cat /proc/$p/syscall 2>/dev/null | cut -d' ' -f1-4)"
		grep ctxt /proc/$p/status; sleep 2
	done >> sleep.txt 2>&1
}
val() { for f in /sys/bus/iio/devices/iio:device*/$1; do cat "$f" 2>/dev/null; done; }
# every sensor answers, and the values are alive (sensor noise): waits up to 20 s
sensors() {
	t=0
	while [ $t -lt 20 ]; do
		ok=1 all=
		for f in in_accel_z_raw in_anglvel_z_raw in_magn_z_raw in_pressure_raw in_illuminance_input in_proximity_raw; do
			v=$(val $f); [ -n "$v" ] || { sleep 1; t=$((t + 1)); v=$(val $f); }
			[ -n "$v" ] || ok=
			all="$all ${v:-NOTHING}"
		done
		n=$(for k in 1 2 3 4 5 6; do echo "$(val in_accel_z_raw) $(val in_pressure_raw)"; sleep 0.3; done | sort -u | wc -l)
		[ -n "$ok" ] && [ "$n" -gt 1 ] && { say "  sensors OK:$all"; return 0; }
		sleep 1; t=$((t + 3))
	done
	say "  SENSORS BAD:$all (different samples: $n)"; bad=$((bad + 1)); why; return 1
}
nap() { # SECONDS
	s0=$(cat /sys/power/suspend_stats/success) u0=$(cut -d. -f1 /proc/uptime)
	rtcwake -m mem -s "$1" >/dev/null 2>&1
	u=$(($(cut -d. -f1 /proc/uptime) - u0)) s=$(($(cat /sys/power/suspend_stats/success) - s0))
	say "  asked for $1 s of sleep, was away $u s, slept: $([ $s -gt 0 ] && echo yes || echo NO)"
	[ $s -gt 0 ] && [ $u -ge $(($1 / 2)) ] && slept=$((slept + 1))
	sleep 3
}
mark="shubd sleep test $(date +%s)"
trap back EXIT; trap 'exit 1' INT TERM HUP
: > sleep.txt; : > shubd.log
echo "$mark" > /dev/kmsg
say "$(date), battery $(cat /sys/class/power_supply/max170xx_battery/capacity) %"
echo "The screen will go off and on by itself. Don't touch the phone."
rc-service iio-sensor-proxy stop >/dev/null 2>&1

rc-service shub stop >/dev/null 2>&1; sleep 2
rmmod bcm4773_sensorhub || { say "the driver is in use, please reboot"; exit 1; }
insmod ./bcm4773-sensorhub.ko || { say "the driver did not load, please reboot"; exit 1; }
sleep 1; rc-service shub start >/dev/null 2>&1; sleep 12

say "lhd, before sleeping"; sensors
for s in 10 10; do say "lhd, sleep"; nap $s; sensors; done
say "  resets with lhd: $(resets)"
lhdbad=$bad bad=0 slept=0

stopped=1
rc-service shub stop >/dev/null 2>&1; sleep 2
unshare -n ./shubd > shubd.log 2>&1 &
pid=$!
i=0; until grep -q 'sensor hub ready' shubd.log || [ $i -ge 40 ]; do sleep 1; i=$((i + 1)); done
sleep 2
say "shubd, before sleeping"; sensors
r0=$(resets)
for s in 10 10 10 10 90; do say "shubd, sleep"; nap $s; sensors; done
kill -0 $pid 2>/dev/null && say "shubd still running" || { say "SHUBD DIED"; bad=$((bad + 1)); }
r1=$(($(resets) - r0))
starts=$(grep -c 'sensor hub ready' shubd.log)
say "result: real sleeps $slept of 5, bad sensor checks $bad (lhd: $lhdbad), chip starts $starts, resets $r1"
if [ $bad = 0 ] && [ "$starts" = 1 ] && [ "$r1" = 0 ] && [ $slept -ge 4 ]; then say "SLEEP WORKS"
elif [ $bad = 0 ] && [ $slept -ge 4 ]; then say "SENSORS COME BACK, BUT ONLY BY RESTARTING THE CHIP"
elif [ $bad = 0 ] && [ $slept -lt 4 ]; then say "SENSORS FINE, BUT THE PHONE HARDLY SLEPT"
else say "SLEEP HAS PROBLEMS"; fi
