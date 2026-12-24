# shubd

a small daemon that boots the sensor hub in the galaxy s8 and then gets out of
the way. it replaces lhd, the closed broadcom one that samsung ships.

about a thousand lines of c, no dependencies past libc.

## why does this exist

the s8 hides its sensors behind a broadcom bcm4773/4774. that is a gps chip
which also happens to run the accelerometer, gyro, compass, barometer, light
and proximity sensors. the chip forgets everything when it loses power, so on
every boot somebody has to feed it half a megabyte of firmware, 547 pieces, and
then keep passing messages between it and the kernel.

on android that somebody is lhd. it is an android binary, so to use it on a
normal linux phone you need android's linker, android's libc and a chroot to
keep them in. i had that running. it worked. i did not enjoy knowing it was
there.

so now there is this.

## does it work

on the phone, yes. that is one sm-g950f running postmarketos with a 7.3 kernel.

- the chip is up about 4 seconds after start
- accelerometer, gyro, magnetometer, barometer, light and proximity all work
- five sleeps in a row and the sensors were still there after each one

things i have not tested:

- running it for weeks
- the s8+ and the note 8. they have the same chip, so maybe
- the other chip versions in the code. they are in the table because lhd
  accepts them. i have never seen one
- gps. it does not do gps. the chip can, shubd does not and i am done thinking
  about it for now

## what you need

1. the bcm4773 kernel driver from
   [exynos8895-mainline](https://github.com/proshiv85-byte/exynos8895-mainline).
   shubd talks to it through /dev/ttyBCM, /dev/bbd_control, /dev/bbd_sensor and
   /dev/bbd_patch.
2. a fix for that driver, if you want the sensors to survive sleep. it has to
   send the suspend command before user space is frozen. the public driver sends
   it too late and the sensors die after the first sleep. the patch is
   kernel/bcm4773-survive-sleep.patch. i lost an evening to that and it was not
   even shubd's fault.
3. the firmware patch for the chip. it belongs to samsung and broadcom, so it is
   not in here and please don't send it to me. mine came out of the stock
   boot.img of my own phone. the driver tells you the file name it wants in
   dmesg. put it in /usr/lib/firmware.

## patching the kernel

in a kernel tree that already has the exynos8895-mainline patches:

    patch -p1 < /path/to/shubd/kernel/bcm4773-survive-sleep.patch

then build and install the kernel the way you always do. it was made against
exynos8895-mainline commit 9b75dc5. if it stops applying, check if they fixed it
themselves. the patch also makes the driver ask for a chip reset when three
commands in a row get no answer, which beats failing until you reboot.

## building

    make
    make check

to also run the parser over your real firmware file:

    make check TEST_PATCH=/path/to/bcm4773-sensorhub-dream.patch

cross compiling, static, so you can just copy it over:

    make CC=aarch64-linux-gnu-gcc LDFLAGS=-static

## running

stop lhd first. only one of them can own the chip.

    sudo ./shubd

you want to see this:

    shubd: validated 547 records, 500705 bytes, ASIC 004774a1
    shubd: synchronizing with ROM
    shubd: ROM ASIC 004774a0, build 223751, patch level 0
    shubd: downloading 547 firmware records
    shubd: application version reply: ASIC 004774a0, build 223751, patch level 0, RPC 0x03, length 12
    shubd: sensor hub ready

yes, it still says patch level 0 after loading the patch. the patch hooks into
the rom instead of replacing it, so my guess is that the rom is still the one
answering. the first version of shubd treated this as an error. it is not an
error.

after that the sensors are normal iio devices in /sys/bus/iio/devices and
iio-sensor-proxy picks them up like on any other machine.

options:

    -c         check the firmware file and exit, does not touch the chip
    -p FILE    firmware file, default is /dev/bbd_patch
    -d DIR     sysfs directory of the SPI device, if it can't find it alone

it needs root because it switches the chip's power on and off. it does not need
the network, so the service runs it without one.

## installing

    sudo make install

contrib/shubd.initd is an openrc service. if you use systemd you get to write a
unit, it is one command and there is nothing clever about it.

the rest of contrib is what i used on my own phone. it assumes my kernel package
and my lhd setup, so read it before you run it.

- install.sh switches from lhd to shubd and goes back if the sensors don't answer
- test.sh checks the sensors with shubd
- sleep.sh and sleep2.sh put the phone to sleep a few times and check again
- patch2bin.py turns the firmware file into a flat image for a disassembler

## how it works

1. turn the chip off and on again. really.
2. send a run of 0x80 bytes so that it wakes up and listens.
3. agree on sequence numbers.
4. ask for the version and refuse to go on if it is a chip we don't know.
5. send the firmware, one piece at a time, waiting for an ack after each.
6. tell it to jump to the new code, then do steps 3 and 4 again.
7. tell the kernel the hub is ready.
8. carry messages between the kernel and the chip forever.

if the kernel asks for a reset it starts over from 1.

the packets look like this:

    b0 00 | sequence | size | flags | details | payload | crc | b0 01

b0 is the escape byte. the crc is a crc-8 with polynomial 0x4d and then its two
halves are swapped, for reasons nobody wrote down. the payload is a list of
calls, each with an id, a length and data. the ones that matter:

    0x00  what version are you
    0x03  this version
    0x05  write this to memory
    0x37  call this address
    0x20  message for the sensor side
    0x21  message from the sensor side, the kernel takes these itself

the rest is in shub-protocol.c. it is short.

## where it came from

the protocol was worked out by taking lhd apart, with samsung's gpl kernel
driver next to it to compare. this is not a clean room project and i won't
pretend it is. no code was copied from either, as far as i can tell.

most of the code was written by an ai and tested on real hardware by a human who
had to keep rebooting the phone. if that bothers you, fair enough, now you know.

## when it breaks

look at what shubd prints and at `dmesg | grep bcm4773`. if you open an issue,
put both in it, plus your phone model. "doesn't work" doesn't work.

"no MCU_RESP" in dmesg means the chip is not answering at all. a long list of
"instruction 0xa1: -110" means it stopped answering, most likely after sleep,
see point 2 under what you need.

## license

bsd 2-clause, see LICENSE. the exception is the kernel directory. that patch
changes a gpl driver, so it is gpl-2.0 like the driver. the firmware is neither
and not mine to give away.
