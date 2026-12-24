#! /bin/bash
#

set -eE 
trap 'echo ERR: in $0 on line $LINENO' ERR

if test "$#" -eq 0; then
  echo "Usage: $0 [OPTION]... [message]"
  echo "  Change live-media-path will also change kernel, initrd load path. eg: kload.sh --media=exec"
  echo "options:"
  echo "  --set-arg         append/update argument in /proc/cmdline eg: --set-arg=init=/bin/bash, --set-arg=quiet"
  echo "  --del-arg         delete argument in /proc/cmdline eg: --del-arg=splash"
  echo "  --media           set value of live-media-path eg: --media=exec, --media=current"
  echo "  --background      path to background image to show during kload"
  echo "  --exec-before     execute script before kexec, use base64 -w 0 to skip quote the scripts"
  echo "  --skip            will stop both term and kill"
  exit 1
fi

echo "$@" >> /var/log/opd-start.log
source /scripts/opd-scripts/utils.sh # for function del_key, set_key

cmdline=$(cat "/proc/cmdline")
cmdline=$(del_key "${cmdline}" BOOT_IMAGE) # exclude BOOT_IMAGE parameter since incompatible with kexec
for i in "$@"; do
  case $i in
    --background=*)
      background="${i#*=}"
      shift
      ;;
    --set-arg=*)
      arg="${i#*=}"
      cmdline=$(set_key "${cmdline}" "${arg}")
      shift
      ;;
    --del-arg=*)
      arg="${i#*=}"
      cmdline=$(del_key "${cmdline}" "${arg}")
      shift
      ;;
    --media=*)
      media="${i#*=}"
      cmdline=$(set_key "${cmdline}" "live-media-path=${media}")
      shift
      ;;
    --exec-before=*)
      exec_before="${i#*=}"
      scripts=$(echo "${exec_before}" | base64 --decode)
      shift
      ;;
    --skip)
      skip="true"
      shift
      ;;
    --*)
      echo "Unknown option $i"
      exit 1
      ;;
  esac
done

live_media_path=$(get_value "${cmdline}" live-media-path)
initrd=/os/${live_media_path}/initrd
kernel=/os/${live_media_path}/vmlinuz
message="$@"

pushd .
cd "$(mktemp -d)"
unsquashfs -f /os/${live_media_path}/filesystem.squashfs etc/opd_version > /dev/null
arch=$(cat ./squashfs-root/etc/opd_version | awk '{print $2}')

if [ "${arch}" = "arm64" ]; then
  # extract firmware related devicetree file, etc
  opd_board=$(head -1 /os/opd_board)
  unsquashfs -f /os/${live_media_path}/filesystem.squashfs firmware/${opd_board}/files/mnts > /dev/null
  dtb=$(readlink -e ./squashfs-root/firmware/${opd_board}/files/mnts/os/current/* | head -n 1)
  if [ "$(sha256sum ${dtb} | awk '{print $1}')" != "$(sha256sum /os/${live_media_path}/$(basename $dtb) | awk '{print $1}')" ]; then
    echo "Error: sha256sum for the device tree does not match"
    exit 1
  fi
  option="--dtb=/os/${live_media_path}/$(basename $dtb)"
fi

unsquashfs -f /os/${live_media_path}/filesystem.squashfs boot/vmlinuz-*${opd_board} boot/initrd.img-*${opd_board} > /dev/null

if [ "$(sha256sum ./squashfs-root/boot/vmlinuz-*${opd_board} | awk '{print $1}')" != "$(sha256sum ${kernel} | awk '{print $1}')" ]; then
  echo "Error: sha256sum for the kernel does not match"
  exit 1
fi

if [ "$(sha256sum ./squashfs-root/boot/initrd.img-*${opd_board} | awk '{print $1}')" != "$(sha256sum ${initrd} | awk '{print $1}')" ]; then
  echo "Error: sha256sum for the initrd does not match"
  exit 1
fi
popd

if [ -z "${message}" ]; then
  echo "message can't be empty"
  exit 1
fi

# switch to vt 1 make the plymouth always show
if [ "$(cat /sys/class/tty/tty0/active)" != "tty1" ]; then
  chvt 1
fi

# replace background (no need to revert because will replace with product background again during boot)
if [ -f "${background}" ]; then
  cp "${background}" /usr/share/plymouth/themes/opd-logo/background.png
fi

# signifies executable files in the DOS family and Microsoft Windows PE format and remove all whitespace
signature=$(od --format=x2 --address-radix=n --read-bytes=2 --output-duplicates "${kernel}" | tr -d '[:space:]')
if [ "${signature}" = "5a4d" ]; then
  option+=" -t bzImage --kexec-syscall-auto"
fi

if [ -f /sys/class/udc/*/function ]; then
  otg_module=$(lsmod | grep -o $(cat /sys/class/udc/*/function) || true) # g_serial or otgfs or g_*
fi

if [ -f /sys/kernel/config/usb_gadget/*/UDC ] && [ ! -z $(cat /sys/kernel/config/usb_gadget/*/UDC) ]; then
  udc_path="/sys/kernel/config/usb_gadget/*/UDC"
fi

# use reboot instead of kexec if kernel arguments are the same as /os/current/cmdline
# because Latitude 7230 Rugged Extreme Tablet hang at black screen if kexec -e 2+ times
# try magic sysreq key also make Latitude 7230 Rugged Extreme Tablet hang in bios with error
# "hard drive not installed" in 1st time or <100 times
if [ "${live_media_path}" = "current" ] && [ -f /os/current/cmdline ]; then
  normal_cmdline=$(cat /os/current/cmdline)
  boot_arguments=$(del_key "${normal_cmdline}" BOOT_IMAGE) 
  if [ "$(echo ${cmdline} | xargs -n1 | sort)" = "$(echo ${boot_arguments} | xargs -n1 | sort)" ]; then
    reboot=true
  fi
fi

# Rock 5B+ and A80R: kexec is unreliable on RK3588, so persist the next boot in
# /os/current/kload.cfg.once and let U-Boot pick it up instead. File format
# (env-import): live_media_path=, bootargs=. init-mount.sh renames it after the boot,
# which is what makes it one-shot. Both boards' boot scripts import it -- see
# fs/firmware/<board>/make_boot.sh.
if [ "$(uname -m)" = "aarch64" ] && [ "${reboot}" != "true" ]; then
    opd_board=$(head -1 /os/opd_board)
    if [ "${opd_board}" = "rock-5b-plus" ] || [ "${opd_board}" = "a80r" ]; then
        rm -f /os/current/kload.cfg.done
        {
            echo "live_media_path=${live_media_path}"
            echo "bootargs=${cmdline}"
        } > /os/current/kload.cfg.once
        sync
        reboot=true
    fi
fi

# nohup which means "no hang up". Its purpose is to execute a command such that it ignores the HUP (hangup) signal and therefore does not stop when the user logs out.
# it can protect current script be killed when script kill all process before reset data
# use nice adjust script priority [-20, 19]
nohup nice bash -s -- <<EOF >> /var/log/opd-start.log 2>&1 &
#! /bin/bash
#

set -eE 
trap 'echo ERR: in \$0 on line \$LINENO' ERR

# show message or reason
echo "${message}"
if [ "${reboot}" = "true" ]; then
  echo "reboot system because kernel arguments not change"
else
  rc=0; kexec -l ${option}  "${kernel}" --initrd="${initrd}" --append="${cmdline}" || rc=\$?
  if [ "\${rc}" != 0 ]; then
      echo "kexec failed to load kernel, fallback reboot"
      reboot --force
  fi
fi

# stop otg function
if [ ! -z "${udc_path}" ]; then
  echo reset otg udc path ${udc_path}
	echo > /sys/kernel/config/usb_gadget/*/UDC
fi

# stop otg modules
if [ ! -z "${otg_module}" ]; then
  echo stop otg module ${otg_module}
  modprobe -r ${otg_module}
fi

# graceful kill processes before kload
if [ -z "${skip}" ]; then
  kill -SIGTERM -1 # broadcast term signal
  sleep 1s # leave processes some time to exit cleanly on SIGTERM
  kill -SIGKILL -1 # broadcast kill signal
fi

# show splash
if ! plymouth --show-splash --retain-splash 2>/dev/null; then # error: unexpected disconnected from boot status deamon
  plymouth --wait quit
  plymouthd # Restart plymouth server
  plymouth --show-splash --retain-splash # Second attempt observed to fix the prior error
fi
sleep 2s # wait splash show

# exec script before kexec
${scripts}

sync
umount -a || true

if [ "${reboot}" != "true" ]; then
  kexec -e
fi
reboot --force
EOF

sleep infinity