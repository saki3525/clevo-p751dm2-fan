#!/bin/sh
# Read-only. Never loads a module, restarts a service or requests a fan speed.
set -eu
k=$(uname -r)
m=clevo_p751dm2_fan
printf 'Kernel %s\n' "$k"
cat /sys/class/dmi/id/sys_vendor /sys/class/dmi/id/board_name /sys/class/dmi/id/bios_version
mokutil --sb-state
cat /sys/kernel/security/lockdown
dkms status -m clevo-p751dm2
modinfo -k "$k" -F filename "$m"
modinfo -k "$k" -F signer "$m"
printf 'Installed / loaded versions\n'
modinfo -k "$k" -F version "$m"
cat "/sys/module/$m/version"
systemctl show p751-fan -p ActiveState -p UnitFileState -p NRestarts -p StatusText
printf 'Managed mask\n'
cat "/sys/devices/platform/$m/managed_mask"
python3 -IB /usr/local/lib/p751-fan/control.py --check
systemctl is-enabled --quiet p751-fan
systemctl is-active --quiet p751-fan
