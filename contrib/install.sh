#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Make shubd the sensor daemon, also at boot: ./install.sh
# Back to Samsung's lhd: ./install.sh lhd
[ "$(id -u)" = 0 ] || exec sudo sh "$0" "$@"
cd "$(dirname "$(readlink -f "$0")")" || exit 1
fail() { echo "FAILED: $*"; exit 1; }
works() { # every sensor answers, for up to 40 s
	i=0
	while [ $i -lt 40 ]; do
		ok=1
		for f in in_accel_z_raw in_anglvel_z_raw in_magn_z_raw in_pressure_raw in_illuminance_input in_proximity_raw; do
			[ -n "$(cat /sys/bus/iio/devices/iio:device*/$f 2>/dev/null)" ] || ok=
		done
		[ -n "$ok" ] && return 0
		sleep 1; i=$((i + 1))
	done
	return 1
}
use() { # NEW OLD
	rc-service iio-sensor-proxy stop >/dev/null 2>&1
	rc-service "$2" stop >/dev/null 2>&1; sleep 2
	rc-update del "$2" default >/dev/null 2>&1
	rc-update add "$1" default >/dev/null 2>&1
	rc-service "$1" start >/dev/null 2>&1; sleep 5
	works; r=$?
	rc-service iio-sensor-proxy start >/dev/null 2>&1
	return $r
}
if [ "$1" = lhd ]; then
	[ -x /etc/init.d/shub ] || fail "lhd is not installed"
	use shub shubd || fail "sensors don't answer, please reboot"
	echo "LHD IS BACK"; exit 0
fi
apk list -I 2>/dev/null | grep -q '^linux-samsung-dreamlte-7.3.0-r2 ' && uname -v | grep -q '^#3-' ||
	fail "install the new kernel and reboot first (~/update.sh), else sensors freeze after sleep"
bin=./shubd; [ -f $bin ] || bin=../shubd
[ -f $bin ] || fail "no shubd binary, build it first"
mkdir -p /usr/local/sbin
install -m 755 $bin /usr/local/sbin/shubd && install -m 755 shubd.initd /etc/init.d/shubd || fail "copying"
if use shubd shub; then
	echo "SHUBD IS LAW"
else
	tail -5 /var/log/shubd.log
	use shub shubd; fail "sensors don't answer with shubd, lhd is back"
fi
