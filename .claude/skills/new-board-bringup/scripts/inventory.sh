#!/bin/sh
# Run ON the board under NextBSD (as admin). Prints the raw data for the hardware support matrix.
# Pipe the output on the host through the identifier filter before saving it.
echo "## no driver attached"; sudo -A dmesg | grep "no driver attached" | sed -e "s/^simplebus0: //" -e "s/^ofwbus0: //" | sort -u
echo "## attach failures"; sudo -A dmesg | grep -iE "attach returned|cannot|could not|failed|error|timeout|not found" | grep -v CTF | sort | uniq -c | sort -rn | head -40
echo "## devinfo"; devinfo
echo "## sndstat"; cat /dev/sndstat
echo "## usb"; sudo -A usbconfig list
echo "## cpu/thermal"; sysctl dev.cpu.0.freq dev.cpu.0.freq_levels 2>&1; sysctl -a 2>/dev/null | grep -iE "temperature|thermal.*[0-9]C"
echo "## timers"; sysctl kern.timecounter.hardware kern.timecounter.choice kern.eventtimer.timer
echo "## net"; ifconfig -a | grep -E "^[a-z]|media|status"
echo "## devices"; ls /dev/gpioc* /dev/iic* /dev/spigen* /dev/pwm* /dev/led* 2>/dev/null | tr "\n" " "; echo
echo "## disks"; geom disk list 2>/dev/null | grep -E "Name|Mediasize"
echo "## kexts"; kextstat 2>/dev/null || kldstat
echo "## x"; ps ax -o comm | grep -E "Xorg|WindowManager|Workspace|Menu" | sort | uniq -c
