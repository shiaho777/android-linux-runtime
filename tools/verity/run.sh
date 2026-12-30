set -eu
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir -p root/bin root/lib root/dev root/proc root/sys root/data root/modules
cp /bin/busybox.static root/bin/busybox
cp /lib/ld-musl-aarch64.so.1 root/lib/
cp "$here/init" root/init
chmod 755 root/init
gcc -I"$here/../../native" -Wall -Wextra -Werror -O2 "$here/probe.c" -o root/probe -ldl
gcc -nostdlib -fPIC -shared -Wl,-z,max-page-size=4096 "$here/library.S" -o root/libanswer.so
sha256sum root/libanswer.so | sed 's|root/|/data/|' >root/known
marker=$(strings -t d root/libanswer.so | awk '/ALR verity page fixture v1/{print $1}')
test -n "$marker"
measurement=$(fsverity digest --compact --block-size=4096 root/libanswer.so)
kernel=$(basename "$(ls -d /lib/modules/*-virt | head -1)")
i=0
for module in $(modprobe -S "$kernel" --show-depends -a virtio_mmio virtio_blk ext4 | awk '/^insmod/ && !seen[$2]++ {print $2}');do
  gzip -dc "$module" >root/modules/$(printf %03d "$i").ko
  i=$((i+1))
done
(cd root && find . |cpio -o -H newc --quiet) >initrd
truncate -s 64M disk
mkfs.ext4 -q -F -b 4096 -O verity disk
for mode in install reboot broken;do
  if [ "$mode" = broken ];then
    offset=$(strings -t d disk | awk '/ALR verity page fixture v1/{print $1}' )
    test -n "$offset"
    printf 'X' | dd of=disk bs=1 seek="$offset" conv=notrunc 2>/dev/null
  fi
  timeout 100 qemu-system-aarch64 -nodefaults -display none -machine virt -cpu max -accel tcg -m 256 -serial stdio -no-reboot \
      -kernel /boot/vmlinuz-virt -initrd initrd -append "console=ttyAMA0 quiet panic=1 mode=$mode marker=$marker measurement=$measurement" \
      -drive if=none,file=disk,id=v,format=raw -device virtio-blk-device,drive=v >"$mode.log" 2>&1 || { tail -30 "$mode.log"; exit 1; }
  cat "$mode.log"
  grep -q "PASS $mode" "$mode.log"
done
