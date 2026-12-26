#!/bin/bash
#
# Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
#
# SPDX-License-Identifier: LGPL-3.0-or-later
#
# Full test suite: builds the kernel and boots it under qemu in every
# configuration that matters, then checks that each self test suite reported
# zero failures and that nothing panicked.
#
# The kernel's suites are opt in through the command line, so a normal boot
# stays quiet:
#
#   mm_selftest     buddy allocator, slab, vmalloc, address spaces
#   fs_selftest     path resolution, mounts, tmpfs, cpio initramfs
#   sched_selftest  scheduling, wait queues, joins, timed sleeps
#   driver_selftest driver subsystem unit and integration checks
#   memtest=<size>  the memtester patterns over real buddy and vmalloc memory
#   fork_stress_test bounded fork/COW/scheduler pressure in userspace
#
# The PID 2 kernel_main task starts /usr/bin/esysmgr as PID 1. Test boots have
# it start the ktest group, whose ktest-run unit runs the test asked for; a
# plain test boot runs /usr/bin/ktest, which covers syscalls, memory mappings and fork.
#
# Usage: utils/run-tests.sh [-q] [-k] [-b] [-j JOBS]
#   --multiarch --arm64-command CMD --x86-command CMD --logdir DIR
#     Run both native hosts in parallel, with separate O= directories.
#   -q  quiet, only the summary
#   -k  keep the logs in $O/kernel-tests.* instead of deleting them
#   -b  only test the arm64 exception backtrace
#   -j  run this many direct QEMU boots in parallel
# PREBUILT_TEST_IMAGES=1 uses verified build artifacts and fixture images when
# they are already present in the selected O= directory.
# RUN_TESTS_STALL_SECONDS=1200: fail a full boot after this much silent time.
# RUN_TESTS_FULL_LIMIT=1800: hard wall-clock cap for a full boot.
#

set -u

TOPDIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$TOPDIR" || exit 1
if [ "${1:-}" = --multiarch ];then
	shift
	exec python3 "$TOPDIR/utils/run-tests-multiarch.py" "$@"
fi
BUILD_DIR="${O:-$TOPDIR/build-agent2}"
case "$BUILD_DIR" in
	/*);;
	*)BUILD_DIR="$TOPDIR/$BUILD_DIR";;
esac
AUTOCONF="$BUILD_DIR/include/config/auto.conf"
[ ! -f "$AUTOCONF" ]||. "$AUTOCONF"

QUIET=0
KEEP=0
BACKTRACE_ONLY=0
JOBS=1
while getopts "qkbj:" opt;do
	case "$opt" in
		q)QUIET=1;;
		k)KEEP=1;;
		b)BACKTRACE_ONLY=1;;
		j)JOBS="$OPTARG";;
		*)echo "usage: $0 [-q] [-k] [-b] [-j JOBS]";exit 2;;
	esac
done

RUNNER_SLOT_DIRECTORY="${RUNNER_SLOT_DIRECTORY:-/tmp}"
RUNNER_SLOT_FDS=()
for fd_path in /proc/$$/fd/*;do
	fd_target=$(readlink "$fd_path" 2>/dev/null)||continue
	case "$fd_target" in
		"$RUNNER_SLOT_DIRECTORY"/aux-slot.*)RUNNER_SLOT_FDS+=("${fd_path##*/}");;
	esac
done
if [ "${#RUNNER_SLOT_FDS[@]}" -gt 0 ];then
	if ! read -r RUNNER_SLOT_KEEPER < <(
		python3 "$TOPDIR/utils/run-tests-isolate.py" --hold-slot "$$"
	);then
		echo 'cannot transfer the runner slot lock' >&2
		exit 2
	fi
	case "$RUNNER_SLOT_KEEPER" in
		''|*[!0-9]*)echo 'invalid runner slot keeper' >&2;exit 2;;
	esac
	for fd in "${RUNNER_SLOT_FDS[@]}";do
		eval "exec $fd>&-"
	done
fi
if [ "${ARCH:-arm64}" = x86_64 ];then
	exec bash "$TOPDIR/utils/run-tests-x86_64.sh" "$@"
fi
case "$JOBS" in
	''|*[!0-9]*)echo "invalid job count: $JOBS" >&2;exit 2;;
esac
[ "$JOBS" -ge 1 ]||{ echo "invalid job count: $JOBS" >&2;exit 2; }
FULL_STALL_SECONDS=${RUN_TESTS_STALL_SECONDS:-1200}
FULL_BOOT_LIMIT=${RUN_TESTS_FULL_LIMIT:-1800}
for spec in "RUN_TESTS_STALL_SECONDS=$FULL_STALL_SECONDS" \
	"RUN_TESTS_FULL_LIMIT=$FULL_BOOT_LIMIT";do
	name=${spec%%=*} value=${spec#*=}
	case "$value" in
		''|*[!0-9]*)echo "invalid $name: $value" >&2;exit 2;;
	esac
	[ "$value" -gt 0 ]||{ echo "invalid $name: $value" >&2;exit 2; }
done

QEMU="${QEMU:-qemu-system-aarch64}"
READELF="${READELF:-readelf}"
NM="${NM:-nm}"
QEMU_MACHINE="${QEMU_MACHINE:-virt,virtualization=off}"
if [ -z "${QEMU_ACCEL+x}" ];then
	QEMU_ACCEL="$("$TOPDIR/utils/qemu-accel.sh" "$QEMU")"
fi
GUEST_QEMU_CPU="${QEMU_CPU-}"
# QEMU_CPU is also an input to qemu-user, so never pass it to host tools.
unset QEMU_CPU QEMU_LD_PREFIX QEMU_SET_ENV QEMU_UNSET_ENV QEMU_STACK_SIZE \
	QEMU_RESERVED_VA QEMU_GDB QEMU_STRACE QEMU_LOG QEMU_LOG_FILENAME \
	QEMU_DFILTER QEMU_GUEST_BASE QEMU_ONE_INSN_PER_TB QEMU_PLUGIN \
	QEMU_MODULE_DIR QEMU_RAND_SEED QEMU_RTSIG_MAP QEMU_UNAME QEMU_TRACE \
	QEMU_ARGV0 QEMU_JITDUMP QEMU_PERFMAP QEMU_TB_SIZE
if [ -z "$GUEST_QEMU_CPU" ];then
	if [ "$QEMU_ACCEL" = kvm ];then
		GUEST_QEMU_CPU=host
	else
		GUEST_QEMU_CPU=cortex-a710
	fi
fi
MACHINE=(-machine "$QEMU_MACHINE" -accel "$QEMU_ACCEL" -cpu "$GUEST_QEMU_CPU"
	-display none -no-reboot -device virtio-rng-pci)
# A test program a signal ended, out of memory say, never reports the tests it left out.
FAILURE_LABEL_PATTERN='(^|[^[:alnum:]_])FAIL:|the test ended with (12[89]|1[3-9][0-9]|2[0-9][0-9])'
FAILURE_PATTERN='PANIC|Unhandled CPU Exception|Alloc mmu table failed|'\
'Unexpected kernel behavior|'"$FAILURE_LABEL_PATTERN"
if [ -n "${RUN_TESTS_LOGDIR:-}" ];then
	LOGDIR="$RUN_TESTS_LOGDIR"
	mkdir -p "$LOGDIR"||{ echo "cannot create log directory: $LOGDIR" >&2;exit 2; }
else
	mkdir -p "$BUILD_DIR"&&LOGDIR="$(mktemp -d "$BUILD_DIR/kernel-tests.XXXXXX")"||{ echo "cannot create log directory in $BUILD_DIR" >&2;exit 2; }
fi
SOURCE_STATUS_BEFORE="$LOGDIR/source-status.before"
SOURCE_STATUS_TRACKED=0
: >"$SOURCE_STATUS_BEFORE"
if git -C "$TOPDIR" rev-parse --is-inside-work-tree >/dev/null 2>&1;then
	SOURCE_STATUS_TRACKED=1
	git -C "$TOPDIR" status --porcelain=v1 --ignored --untracked-files=all \
		-- . ':(exclude)agents' >"$SOURCE_STATUS_BEFORE"
fi
RUN_HEAD=$(git -C "$TOPDIR" rev-parse HEAD 2>/dev/null||echo unknown)
RUN_TREE=$(git -C "$TOPDIR" rev-parse HEAD^{tree} 2>/dev/null||echo unknown)
{
	echo "HEAD=$RUN_HEAD"
	echo "TREE=$RUN_TREE"
	echo "STATUS_BEGIN"
	cat "$SOURCE_STATUS_BEFORE"
	echo "STATUS_END"
} >"$LOGDIR/source-identity.log"
echo "source HEAD=$RUN_HEAD TREE=$RUN_TREE"
check_source_tree_clean(){
	local after="$LOGDIR/source-status.after"
	[ "$SOURCE_STATUS_TRACKED" = 1 ]||return 0
	git -C "$TOPDIR" status --porcelain=v1 --ignored --untracked-files=all \
		-- . ':(exclude)agents' >"$after"
	if ! cmp -s "$SOURCE_STATUS_BEFORE" "$after";then
		echo "FAIL: build changed the source tree"
		diff -u "$SOURCE_STATUS_BEFORE" "$after" || true
		return 1
	fi
	if [ -n "$(git -C "$TOPDIR" status --porcelain=v1 --untracked-files=all \
		-- . ':(exclude)agents')" ];then
		echo "FAIL: git status is not clean after build"
		git -C "$TOPDIR" status --short --untracked-files=all -- . ':(exclude)agents'
		return 1
	fi
}
VALID_GROUPS="all arm64 arm64-mitigation dvfs gunyah panic early-panic panic-busy reboot-no-action runner-groups"
VALID_GROUPS="$VALID_GROUPS virtio ramfb video bootlogo fork product fileio private busctl ff-lifetime-close"
VALID_GROUPS="$VALID_GROUPS window-safe-area"
VALID_GROUPS="$VALID_GROUPS ff-service-idle-race"
VALID_GROUPS="$VALID_GROUPS virt-clients"
VALID_GROUPS="$VALID_GROUPS ipcbus-death"
VALID_GROUPS="$VALID_GROUPS system-monitor desktop-shell-input"
VALID_GROUPS="$VALID_GROUPS compress adb kconf esysmgr early-userspace confd confmgr savedstate httpd pkgd"
VALID_GROUPS="$VALID_GROUPS vmctl"
VALID_GROUPS="$VALID_GROUPS procfs"
VALID_GROUPS="$VALID_GROUPS bugreport"
VALID_GROUPS="$VALID_GROUPS dropbox"
VALID_GROUPS="$VALID_GROUPS text-editor"
VALID_GROUPS="$VALID_GROUPS sh script dlopen gui portal calculator ff ff-handheld settings calendar regedit bcdedit boot-config hive"
VALID_GROUPS="$VALID_GROUPS ff-task-back libc-string toolbox-limits"
VALID_GROUPS="$VALID_GROUPS bootmenu desktop-session"
VALID_GROUPS="$VALID_GROUPS notification"
VALID_GROUPS="$VALID_GROUPS gui-window-configuration"
VALID_GROUPS="$VALID_GROUPS gui-xml"
VALID_GROUPS="$VALID_GROUPS desktop-shell-taskbar"
VALID_GROUPS="$VALID_GROUPS desktop-shell-network"
VALID_GROUPS="$VALID_GROUPS desktop-shell-wallpaper"
VALID_GROUPS="$VALID_GROUPS desktop-app-e2e"
VALID_GROUPS="$VALID_GROUPS gui-cutout"
VALID_GROUPS="$VALID_GROUPS gui-rotation desktop-rotation desktop-lock"
VALID_GROUPS="$VALID_GROUPS gui-cutout-window"
VALID_GROUPS="$VALID_GROUPS gui-watch-ambient"
VALID_GROUPS="$VALID_GROUPS gui-lvgl gui-lvgl-volume gui-watch-ambient gui-image-animation"
VALID_GROUPS="$VALID_GROUPS gui-freetype"
VALID_GROUPS="$VALID_GROUPS gui-app-bar"
VALID_GROUPS="$VALID_GROUPS watch-ambient-shell userdata fscrypt"
VALID_GROUPS="$VALID_GROUPS f2fs-recovery ext4-disk"
VALID_GROUPS="$VALID_GROUPS desktop-idle desktop-app-scope"
VALID_GROUPS="$VALID_GROUPS adb-tcp"
VALID_GROUPS="$VALID_GROUPS charger-mode"
VALID_GROUPS="$VALID_GROUPS userdata-key"
VALID_GROUPS="$VALID_GROUPS registry bootmem bare initramfs driver fuse fuse-dcache fat fat-write-crash fd exec mm file-reclaim file-reclaim-numa writeback"
VALID_GROUPS="$VALID_GROUPS dcache tmpfs hardlink zipfs"
VALID_GROUPS="$VALID_GROUPS prot-none prot-none-smp4"
VALID_GROUPS="$VALID_GROUPS ff-tablet-policy"
VALID_GROUPS="$VALID_GROUPS ff-tablet-split"
VALID_GROUPS="$VALID_GROUPS ff-tablet-float ff-tablet-stylus"
VALID_GROUPS="$VALID_GROUPS ff-tv"
VALID_GROUPS="$VALID_GROUPS ff-foldable"
VALID_GROUPS="$VALID_GROUPS registry bootmem bare initramfs driver fuse fat fd exec mm"
VALID_GROUPS="$VALID_GROUPS libinstall"
VALID_GROUPS="$VALID_GROUPS auxfs-floor"
VALID_GROUPS="$VALID_GROUPS file-lock-kernel filemap-selftest i2c-selftest i2c-musts"
VALID_GROUPS="$VALID_GROUPS kreview-mm-selftest sched-joiner"
VALID_GROUPS="$VALID_GROUPS bootmgrd-firmware-result"
VALID_GROUPS="$VALID_GROUPS install-signing"
VALID_GROUPS="$VALID_GROUPS sched-yield"
VALID_GROUPS="$VALID_GROUPS of-api uefi uefi-fdt-loader all-smp1 memtest initrd irq logger drivers user zram"
VALID_GROUPS="$VALID_GROUPS shmem-uncached"
VALID_GROUPS="$VALID_GROUPS riscv-task-irq smccc irq-action-race qcom-scm-dload gunyah-wdt-early"
VALID_GROUPS="$VALID_GROUPS vsmmu-model vsmmu-contract"
VALID_GROUPS="$VALID_GROUPS bufferqueue"
VALID_GROUPS="$VALID_GROUPS signal pipe mmap poweroff bootmgrd sshd ext rofs backtrace"
VALID_GROUPS="$VALID_GROUPS arm-smmu-handoff"
VALID_GROUPS="$VALID_GROUPS boot boot-linux window sched socket serial init plain debug verbose maxcpus rwfs rwfs-gates f2fs loop fsbench efi-block toolbox"
VALID_GROUPS="$VALID_GROUPS tombstone"
VALID_GROUPS="$VALID_GROUPS uefi-gpio-musts efi-net efi-net-bootstrap efi-nv efi-el1 efi-configaccess efi-wifi bluetooth netdevice nettools image toolbox"
VALID_GROUPS="$VALID_GROUPS efi-runtime"
VALID_GROUPS="$VALID_GROUPS efi-grub"
VALID_GROUPS="$VALID_GROUPS desktop-shell-backoff"
VALID_GROUPS="$VALID_GROUPS desktop-shell terminal"
VALID_GROUPS="$VALID_GROUPS desktop-motion-panel"
VALID_GROUPS="$VALID_GROUPS dxe-load"
VALID_GROUPS="$VALID_GROUPS media audio audio-media-session"
VALID_GROUPS="$VALID_GROUPS camera"
VALID_GROUPS="$VALID_GROUPS wallpaper"
VALID_GROUPS="$VALID_GROUPS crypto"
VALID_GROUPS="$VALID_GROUPS desktop-shell-principal"
VALID_GROUPS="$VALID_GROUPS writev"
VALID_GROUPS="$VALID_GROUPS readv"
VALID_GROUPS="$VALID_GROUPS pipe-atomic"
VALID_GROUPS="$VALID_GROUPS ipcbus ipcbus-device"
VALID_GROUPS="$VALID_GROUPS evdev-readonly"
VALID_GROUPS="$VALID_GROUPS security"
VALID_GROUPS="$VALID_GROUPS role-exec"
VALID_GROUPS="$VALID_GROUPS esysmgr-config security-capability procfs"
VALID_GROUPS="$VALID_GROUPS sensor grant"
VALID_GROUPS="$VALID_GROUPS ktools-sensor-native sensor-credential-drop"
VALID_GROUPS="$VALID_GROUPS ff-eink"
VALID_GROUPS="$VALID_GROUPS gui-window-client"
VALID_GROUPS="$VALID_GROUPS auxinstall"
VALID_GROUPS="$VALID_GROUPS auxfs auxfs-provider"
VALID_GROUPS="$VALID_GROUPS auxinstall-wire auxinstall-e2e"
VALID_GROUPS="$VALID_GROUPS mbsnrtowcs wide-offset mremap"
VALID_GROUPS="$VALID_GROUPS android-images android-images-fixtures"
VALID_GROUPS="$VALID_GROUPS jobsched"
VALID_GROUPS="$VALID_GROUPS resqual"
VALID_GROUPS="$VALID_GROUPS fastboot"
VALID_GROUPS="$VALID_GROUPS desktop-radio"
VALID_GROUPS="$VALID_GROUPS ff-car"
VALID_GROUPS="$VALID_GROUPS recycler file-manager log-viewer app-dialog"
VALID_GROUPS="$VALID_GROUPS usb-accessory"
VALID_GROUPS="$VALID_GROUPS review-b1-smp1 review-b1-smp4"
VALID_GROUPS="$VALID_GROUPS review-b1-smp1 review-b1-smp4 uas"
VALID_GROUPS="$VALID_GROUPS storage usb"
VALID_GROUPS="$VALID_GROUPS all-smp4 arm64-register"
VALID_GROUPS="$VALID_GROUPS irq-route"
VALID_GROUPS="$VALID_GROUPS cgroup-smp4 cgroup-writes"
VALID_GROUPS="$VALID_GROUPS nomap display-present display-handoff"
VALID_GROUPS="$VALID_GROUPS efi-block-teardown"
VALID_GROUPS="$VALID_GROUPS display-rate console-handover"
VALID_GROUPS="$VALID_GROUPS nomap ufs-write"
VALID_GROUPS="$VALID_GROUPS efi-storage-passthru"
VALID_GROUPS="$VALID_GROUPS nomap fs-review vfs-perm"
VALID_GROUPS="$VALID_GROUPS klog klog-detach"
VALID_GROUPS="$VALID_GROUPS activity-widgets"
VALID_GROUPS="$VALID_GROUPS device-cache"
VALID_GROUPS="$VALID_GROUPS alarmd"
VALID_GROUPS="$VALID_GROUPS storage-mgmt"
VALID_GROUPS="$VALID_GROUPS all-kernel"
VALID_GROUPS="$VALID_GROUPS ufs-policy"
VALID_GROUPS="$VALID_GROUPS anr-ui"
VALID_GROUPS="$VALID_GROUPS activity-lifecycle"
VALID_GROUPS="$VALID_GROUPS emulated-input desktop-startup"
VALID_GROUPS="$VALID_GROUPS ff-idle-wakeups"
VALID_GROUPS="$VALID_GROUPS activity-compat"
VALID_GROUPS="$VALID_GROUPS apphost"
VALID_GROUPS="$VALID_GROUPS dmabuf"
VALID_GROUPS="$VALID_GROUPS vfs-parity vfs-symlink"
VALID_GROUPS="$VALID_GROUPS multiuser"
VALID_GROUPS="$VALID_GROUPS vmmgrd"
VALID_GROUPS="$VALID_GROUPS gesture"
VALID_GROUPS="$VALID_GROUPS gesture2"
VALID_GROUPS="$VALID_GROUPS fd-flags"
VALID_GROUPS="$VALID_GROUPS bare-smp1 bare-smp4"
VALID_GROUPS="$VALID_GROUPS review-sched"
VALID_GROUPS="$VALID_GROUPS review-sched-kernel"
VALID_GROUPS="$VALID_GROUPS task-ref-warn"
VALID_GROUPS="$VALID_GROUPS timer-latency"
VALID_GROUPS="$VALID_GROUPS klib"
VALID_GROUPS="$VALID_GROUPS nanosic"
VALID_GROUPS="$VALID_GROUPS libwim"
VALID_GROUPS="$VALID_GROUPS ramdisk"
GROUP_CASES=()
KNOWN_CASE_NAMES='all-kernel-smp1 all-smp1 all-smp4 efi-net nomap-smp1 nomap-smp4 nomap-failure-smp1
fmreclaim-smp1
stack-overflow stack-pages-smp4 kexec-unusable-smp1 kexec-unusable-dense kexec-unusable-single kexec-unusable-fmreclaim
kexec-unusable-marker kexec-unusable-badcrc
arm64-register-smp1 arm64-register-smp4 arm64-register-no-pmu arm64-pan
arm64-pan-feat0 gunyah-smp4 gunyah-rpc-smp4 gunyah-backend-smp4 gunyah-vmm-model
gunyah-kvm-isolation riscv-task-irq-smp1 riscv-task-irq-smp4 smccc-smp1 smccc-smp4
irq-action-race-smp1 irq-action-race-smp4 dvfs-smp1 dvfs-smp4 virtio-gpu ramfb
efi-wifi-smp1 efi-wifi-smp4 virt-clients-alone-smp1 virt-clients-after-bus-smp1
ktz8866-smp1
video-memory panic-before-timer fork-stress fileio private-file-access busctl-scale
compress-user image-user compress-kernel compress-initramfs adb-reboot adb-usb kconf
esysmgr fuse confd nettools-smp2 nettools httpd sh script dlopen gui-lvgl
gui-accessibility ff-focus-buttons gui-gfx2d settings calendar bluetooth-backend regedit
bcdedit hive-parsing registry-editor window-manager boot-config bare-smp1 bare-smp4
memtest memtestdbg uefi uefi-smp4 uefi-fdt-loader bootmgrd-startup bootmgrd-selftest
bootmgrd-writer bootmgrd-shutdown bootmgrd-warm bootmgrd-cold ff-fold-session'
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES desktopd-wm-state"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES audio"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES audio-media-session"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES gui-resource-qualifier gui-css"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES gui-window-client gui-app-host ff-stopped-draw role-exec
anr-ui-progress efi-nv-smp1 efi-el1-vhe-smp4"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES fat-crash-matrix"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES system-monitor window-latency window-seat-ime"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES window-safe-area-smp4 window-caps-smp2 window-caps-smp4"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES s2idle-pmic-rtc s2idle-ipcbus-rtc"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES efi-runtime"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES desktop-shell-input"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES security-capability"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES nanosic-keyboard"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES irq-smp1 irq-smp4 dmabuf-smp1 dmabuf-smp4
irq-route
qcom-dpu-large-smp1 qcom-dpu-animation-smp1
multiuser-catalog gui-shell-prefs wallpaperd wallpaper-shell product-programs
media-gst crypto-user gesture-seat-ownership
review-b1-smp1 review-b1-smp4 of-api-smp1 of-api-smp4
of-api-unflattened-smp1 of-api-unflattened-smp4 of-api-blob-smp1 of-api-blob-smp4
of-api-fallback-smp1 of-api-fallback-smp4 of-api-high-auto-smp1
of-api-high-auto-smp4 of-api-high-index-smp1 of-api-high-index-smp4
of-api-high-fallback-smp1 of-api-high-fallback-smp4 of-api-high-blob-smp1
of-api-high-blob-smp4 arm64-mitigation-smp1 arm64-mitigation-smp4
arm64-mitigation-a72 arm64-mitigation-a710 arm64-mitigation-max"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES alloc-ranges-failure-smp1"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES klib-crc32c klib-lzo klib-xxhash writeback-smp1"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES shmem-uncached-smp1 shmem-uncached-smp4"
KNOWN_CASE_NAMES="$KNOWN_CASE_NAMES dcache tmpfs zipfs"
OF_CASES='of-api-smp1 of-api-smp4 of-api-unflattened-smp1 of-api-unflattened-smp4
of-api-blob-smp1 of-api-blob-smp4 of-api-fallback-smp1 of-api-fallback-smp4
of-api-high-auto-smp1 of-api-high-auto-smp4 of-api-high-index-smp1
of-api-high-index-smp4 of-api-high-fallback-smp1 of-api-high-fallback-smp4
of-api-high-blob-smp1 of-api-high-blob-smp4'

case_group(){
	local name="$1"
	case "$name" in
		desktopd-wm-state) echo desktop-session;;
		all-kernel-smp1) echo all-kernel;;
		all-smp1|bootmem|initrd|bare|user|socket|init|drivers|fat) echo all-smp1;;
		exec|fd|signal|pipe|mmap|mm|logger|plain|debug) echo all-smp1;;
		nomap-failure-smp1|alloc-ranges-failure-smp1) echo mm;;
		irq|irq-smp1|irq-smp4|irq-route) echo irq;;
		all-smp4|sched|serial|verbose) echo all-smp4;;
		bare-smp1|bare-smp4) echo bare;;
		of-api|of-api-*) echo of-api;;
		bluetooth|bluetooth-backend) echo bluetooth;;
		media-gst) echo media;;
		nanosic-keyboard) echo nanosic;;
		audio) echo audio;;
		crypto-user) echo crypto;;
		userdata-qemu-fixtures) echo userdata;;
		gesture-seat-ownership) echo gesture;;
		gui-xml) echo gui;;
		gui-resource-qualifier) echo resqual;;
		uas-*) echo uas;;
		memtest|memtestdbg) echo memtest;;
		multiuser-catalog) echo multiuser;;
		dmabuf-smp*) echo dmabuf;;
		wallpaperd|wallpaper-shell) echo wallpaper;;
		gui-shell-prefs) echo settings;;
		pkgd) echo grant;;
		role-exec) echo security;;
		ktools-sensor-native|sensor-credential-drop) echo sensor;;
		bootmgrd-ovmf-firmware) echo bootmgrd-firmware-result;;
		*) echo "$name";;
	esac
}

group_is_valid(){
	case " $VALID_GROUPS " in *" $1 "*)return 0;; esac
	return 1
}

# The case names a group, or continues one after a dash.
case_has_group(){
	local group="$1"
	until group_is_valid "$group";do
		case "$group" in *-*)group="${group%-*}";; *)return 1;; esac
	done
}

case_is_known(){
	case " ${KNOWN_CASE_NAMES//$'\n'/ } " in *" $1 "*)return 0;; esac
	return 1
}

# Every selection check asks again, so keep what each case answered.
load_case_groups(){
	declare -gA CASE_GROUP_CACHE
	[ -n "${CASE_GROUP_CACHE[$1]+x}" ]||CASE_GROUP_CACHE[$1]=$(case_groups "$1")
}

case_groups(){
	local name="$1" group
	local smp1_groups='all-smp1 bootmem initrd user socket init drivers fat exec fd signal pipe mmap mm logger plain debug irq'
	local smp4_groups='all-smp4 sched serial verbose irq'
	case "$name" in
		all-kernel-smp1)
			printf '%s\n' all-kernel all-smp1;;
		window-safe-area-smp4)printf '%s\n' window-safe-area;;
		desktop-rotation)printf '%s\n' gui-rotation;;
		desktop-lock)printf '%s\n' desktop-startup;;
		all-smp1)printf '%s\n' $smp1_groups;;
		all-smp4)printf '%s\n' $smp4_groups;;
		irq)printf '%s\n' all-smp1 all-smp4;;
		irq-smp1)printf '%s\n' irq all-smp1;;
		irq-smp4)printf '%s\n' irq all-smp4;;
		bare|bare-smp1|bare-smp4)printf '%s\n' bare;;
		gesture2)printf '%s\n' gesture2;;
		of-api-*)printf '%s\n' of-api;;
		bluetooth-backend)printf '%s\n' bluetooth;;
		*)case_group "$name";;
	esac
	case "$name" in
		all-kernel-smp1)printf '%s\n' all-kernel;;
		multiuser-catalog)printf '%s\n' multiuser;;
		dmabuf-smp*)printf '%s\n' dmabuf;;
		wallpaperd|wallpaper-shell)printf '%s\n' wallpaper;;
		gui-shell-prefs)printf '%s\n' settings;;
		nettools-smp2|nettools)printf '%s\n' nettools;;
		arm64-mitigation-*)printf '%s\n' arm64-mitigation;;
		arm64-register-*)printf '%s\n' arm64-register;;
		nomap-smp*|nomap)printf '%s\n' nomap;;
		kexec-unusable-*|kexec-unusable)printf '%s\n' kexec-unusable;;
		stack-overflow|stack-pages-*)printf '%s\n' stack;;
		fmreclaim-smp1)printf '%s\n' fmreclaim;;
		fork-stress)printf '%s\n' fork;;
		gunyah-rpc-smp4|gunyah-backend-smp4|gunyah-smp4)
			printf '%s\n' gunyah;;
		gunyah-vmm-model|gunyah-kvm-isolation)
			printf '%s\n' gunyah;;
		riscv-task-irq-*)printf '%s\n' riscv-task-irq;;
		smccc-smp*)printf '%s\n' smccc;;
		irq-action-race-*)printf '%s\n' irq-action-race;;
		dvfs-smp*|dvfs)printf '%s\n' dvfs;;
		image-user|image)printf '%s\n' image;;
		compress-user|compress-kernel|compress-initramfs|compress)printf '%s\n' compress;;
		memtestdbg|memtest)printf '%s\n' memtest;;
		uefi-smp4|uefi)printf '%s\n' uefi;;
		bare-smp1|bare-smp4|bare)printf '%s\n' bare;;
		boot-config|boot)printf '%s\n' boot;;
		panic-before-timer|panic)printf '%s\n' panic;;
		product-programs|product)printf '%s\n' product;;
		private-file-access|private)printf '%s\n' private;;
		busctl-scale|busctl)printf '%s\n' busctl;;
		adb-reboot|adb)printf '%s\n' adb;;
		virtio-gpu|virtio)printf '%s\n' virtio;;
		video-memory|video)printf '%s\n' video;;
		bootlogo-handoff|bootlogo)printf '%s\n' bootlogo;;
		hive-parsing|hive)printf '%s\n' hive;;
		registry-editor|registry)printf '%s\n' registry;;
		gui-lvgl|registry-editor|file-manager|log-viewer)printf '%s\n' recycler;;
		window-manager|window)printf '%s\n' window;;
		window-seat-ime)printf '%s\n' window;;
		window-latency)printf '%s\n' timer-latency;;
		ff-focus-buttons|ff)printf '%s\n' ff;;
		gui-lvgl|gui-accessibility|gui-gfx2d|gui)printf '%s\n' gui;;
		bootmgrd-startup|bootmgrd-selftest|bootmgrd-writer|bootmgrd)printf '%s\n' bootmgrd;;
		arm64-pan|arm64-pan-feat0|arm64)printf '%s\n' arm64;;
	esac
	case "$name" in
		ff-stopped-draw|ff-idle-wakeups)printf '%s\n' activity-lifecycle;;
		ff-focus-buttons)printf '%s\n' gui;;
		# The first table already gave it the registry group.
		registry-editor)printf '%s\n' recycler;;
	esac
	group="$name"
	while [ "$group" != "${group%-*}" ];do
		group="${group%-*}"
		group_is_valid "$group"&&printf '%s\n' "$group"
	done
	return 0
}

VALID_GROUPS="$VALID_GROUPS qcom-dsi"
VALID_GROUPS="$VALID_GROUPS qcom-bam qcom-serial-dt"
# The reference tree has one known broken serial DTS, leaving 371 fixtures.
QCOM_SERIAL_DT_EXPECTED_PLATFORMS=371
VALID_GROUPS="$VALID_GROUPS geni-spi-dma"
VALID_GROUPS="$VALID_GROUPS arm64-reloc"
VALID_GROUPS="$VALID_GROUPS battmgr-handoff"
VALID_GROUPS="$VALID_GROUPS dwc3-handoff"
VALID_GROUPS="$VALID_GROUPS splitwin"
VALID_GROUPS="$VALID_GROUPS task-misc"
VALID_GROUPS="$VALID_GROUPS qcom-qmp-ufs"
VALID_GROUPS="$VALID_GROUPS qcom-dpu"
VALID_GROUPS="$VALID_GROUPS vmmgr-runtime"
VALID_GROUPS="$VALID_GROUPS security"
VALID_GROUPS="$VALID_GROUPS bootctrl auxslot"
VALID_GROUPS="$VALID_GROUPS net-sandbox"
VALID_GROUPS="$VALID_GROUPS sensor grant"
VALID_GROUPS="$VALID_GROUPS mac"
VALID_GROUPS="$VALID_GROUPS device-acl"
VALID_GROUPS="$VALID_GROUPS device-policy"
VALID_GROUPS="$VALID_GROUPS devtmpfs-snapshot"

case_dependencies(){
	local group
	case "$1" in
		irq)printf '%s\n' all-smp1 all-smp4;return;;
		irq-smp1)printf '%s\n' all-smp1;return;;
		irq-smp4)printf '%s\n' all-smp4;return;;
		all-smp1)printf '%s\n' all-kernel-smp1;return;;
		all-smp4)return;;
		gunyah-rpc-smp4|gunyah-backend-smp4)printf '%s\n' gunyah-smp4;return;;
		bootmem|initrd|user|socket|init|drivers|fat|exec|fd|signal|pipe|mmap|mm|logger|plain|debug|memtest)
			printf '%s\n' all-smp1;return;;
		*)return;;
	esac
}

of_case_selected(){
	local name
	group_selected of-api&&return 0
	for name in $OF_CASES;do
		group_selected "$name"&&return 0
	done
	return 1
}
case_is_registered(){
	local name="$1"
	case_is_known "$name"&&return 0
	case "$name" in
		nomap-smp\$cpus|arm64-register-smp\$cpus|riscv-task-irq-smp\$cpus|smccc-smp\$cpus|irq-action-race-smp\$cpus|dvfs-smp\$cpus)
			return 0;;
		of-api-*smp\$cpus)return 0;;
	esac
	case_has_group "$name"
}

case_is_selectable(){
	local name="$1"
	case_is_known "$name"&&return 0
	case "$name" in
		nomap-smp[14]|arm64-register-smp[14]|riscv-task-irq-smp[14]|smccc-smp[14]|irq-action-race-smp[14]|dvfs-smp[14]|qcom-scm-dload-default-smp1|qcom-scm-dload-off-smp1|gunyah-wdt-early-smp1|uas-*)
			return 0;;
		of-api-*-smp[14])return 0;;
	esac
	return 1
}

of_case_baseline(){
	case "$1" in
		of-api-*-smp1)printf '%s\n' of-api-smp1;;
		of-api-*-smp4)printf '%s\n' of-api-smp4;;
		*)return 1;;
	esac
}

validate_of_selection(){
	local name baseline selected selected_name
	for name in "${GROUP_SELECTIONS[@]}";do
		case "$name" in
			of-api-smp1|of-api-smp4|of-api)continue;;
			of-api-*-smp1|of-api-*-smp4)
				baseline=$(of_case_baseline "$name")||continue
				selected=0
				for selected_name in "${GROUP_SELECTIONS[@]}";do
					[ "$selected_name" = "$baseline" ]&&selected=1
				done
				[ "$selected" = 1 ]||{
					echo "exact OF case '$name' requires baseline '$baseline' in the same selection" >&2
					return 2
				}
			esac
	done
}
VALID_GROUPS="$VALID_GROUPS partmgr ktz8866"
VALID_GROUPS="$VALID_GROUPS vdisk"
VALID_GROUPS="$VALID_GROUPS block-stat"
VALID_GROUPS="$VALID_GROUPS mmc-sd mmc-emmc dm-fake-hwkm"
VALID_GROUPS="$VALID_GROUPS arm64-mmu-boundary arm64-mmu-bbm"
VALID_GROUPS="$VALID_GROUPS wakeup"
VALID_GROUPS="$VALID_GROUPS s2idle"
VALID_GROUPS="$VALID_GROUPS devpm"

VALID_GROUPS="$VALID_GROUPS kexec-unusable stack"
VALID_GROUPS="$VALID_GROUPS fmreclaim"
VALID_GROUPS="$VALID_GROUPS backlight"
VALID_GROUPS="$VALID_GROUPS standby"
VALID_GROUPS="$VALID_GROUPS remoteproc-reference"
VALID_GROUPS="$VALID_GROUPS previous-masters"
VALID_GROUPS="$VALID_GROUPS battstats trace pdeath pdeath-zombie child-autoreap child-wait"
VALID_GROUPS="$VALID_GROUPS workingset"
VALID_GROUPS="$VALID_GROUPS backup"
VALID_GROUPS="$VALID_GROUPS usb-media"

validate_group_registry(){
	local name base
	while IFS= read -r name;do
		[ -n "$name" ]||continue
		case "$name" in
			'$@'|'$profile')continue;;
			*'(){')continue;;
		esac
		base="${name%%\$*}"
		case "$base" in
			memtestdbg)base=memtest;;
			wallpaperd)base=wallpaper;;
			desktopd-wm-state)base=desktop-session;;
		esac
		if ! group_is_valid "$base"&&! case_has_group "$name";then
			echo "test case '$name' has no entry in VALID_GROUPS" >&2
			exit 2
		fi
	done < <(awk '
		/^[[:space:]]*(run_case|queue_case|expect_in|expect_count)/ ||
		/^[[:space:]]*run_uefi_case[[:space:]]+"/ {
			line=$0
			sub(/^[[:space:]]*[^[:space:]]+[[:space:]]+"/, "", line)
			sub(/".*$/, "", line)
			print line
		}
	' "$TOPDIR/utils/run-tests.sh")
}

validate_group_registry

select_groups(){
	local oldifs run_group
	RUN_GROUP_LIST=()
	GROUP_SELECTIONS=()
	if [ -n "${RUN_TEST_GROUPS+x}" ]&&[ -z "$RUN_TEST_GROUPS" ];then
		echo "requested test selection is empty" >&2
		return 2
	fi
	oldifs=$IFS
	IFS=', '
	for run_group in ${RUN_TEST_GROUPS:-all};do
		[ -n "$run_group" ]||{
			echo "requested test selection is empty" >&2
			IFS=$oldifs
			return 2
		}
		IFS=$oldifs
		if case " $VALID_GROUPS " in
			*" $run_group "*)true;;
			*)case_is_selectable "$run_group";;
		 esac
		then
			RUN_GROUP_LIST+=("$run_group")
			GROUP_SELECTIONS+=("$run_group")
		else
			echo "unknown test group: $run_group; valid groups: $VALID_GROUPS" >&2
			IFS=$oldifs
			return 2
		fi
		IFS=', '
	done
	IFS=$oldifs
	if [ "${#RUN_GROUP_LIST[@]}" = 0 ];then
		echo "requested test selection is empty" >&2
		return 2
	fi
	validate_of_selection||return $?
}

select_groups||exit $?
HOST_ONLY_USERDATA=0
if [ "${#RUN_GROUP_LIST[@]}" = 1 ]&&[ "${RUN_GROUP_LIST[0]}" = userdata ];then
	HOST_ONLY_USERDATA=1
fi

TESTS=0
FAILURES=0
CASE_REGISTRY=()
SELECTED_CASES=()
EXECUTED_CASES=()
CASE_LOGS=()

TESTS=$((TESTS+1))
if [ "$(printf 'XFAIL: expected\nFAIL: actual\n'|grep -cE "$FAILURE_LABEL_PATTERN")" = 1 ];then
	[ "$QUIET" = 1 ]||echo "  ok   failure labels do not match XFAIL annotations"
else
	echo "FAIL failure-label matcher treats XFAIL as FAIL"
	FAILURES=$((FAILURES+1))
fi

TESTS=$((TESTS+1))
if python3 "$TOPDIR/utils/atomic-warning-check.py" --self-test >"$LOGDIR/atomic-warning-check.log" 2>&1;then
	[ "$QUIET" = 1 ]||echo "  ok   atomic warnings match successful probes and stack locations"
else
	echo "FAIL atomic warning matcher"
	cat "$LOGDIR/atomic-warning-check.log"
	FAILURES=$((FAILURES+1))
fi

TESTS=$((TESTS+1))
if python3 -B "$TOPDIR/utils/check-data-tables.py" --self-test >"$LOGDIR/data-tables.log" 2>&1&&
	python3 -B "$TOPDIR/utils/check-data-tables.py" >>"$LOGDIR/data-tables.log" 2>&1;then
	[ "$QUIET" = 1 ]||echo "  ok   the source keeps its data in files, checker self-tested"
else
	echo "FAIL data tables in the source"
	cat "$LOGDIR/data-tables.log"
	FAILURES=$((FAILURES+1))
fi

say(){ [ "$QUIET" = 1 ]||echo "$@"; }

run_background(){
	python3 "$TOPDIR/utils/run-tests-isolate.py" "$@" &
}

register_case(){
	local name="$1" group group_name
	case "$name" in
		''|*[!A-Za-z0-9._-]*) echo "invalid test case name: $name" >&2; exit 2;;
	esac
	case_is_registered "$name"||{
		echo "test case '$name' has no entry in VALID_GROUPS" >&2
		exit 2
	}
	CASE_REGISTRY+=("$name")
	group_runs_case "$name"||return 0
	[ -n "${RUN_GROUP_LIST[*]:-}" ]||return 0
	SELECTED_CASES+=("$name")
}

group_selected(){
	group_matches_case "$1" exact
}

group_explicit(){
	local name="$1" group
	for group in "${RUN_GROUP_LIST[@]}";do
		[ "$group" = "$name" ]&&return 0
	done
	return 1
}

group_matches_case(){
	local name="$1" mode="${2:-}" group
	for group in "${RUN_GROUP_LIST[@]}";do
		if [ "$group" = all ];then
			case "$name" in userdata|userdata-qemu-fixtures)continue;; esac
			return 0
		fi
		case "$name" in
			"$group")return 0;;
			"$group"-*)[ "$mode" != exact ]&&return 0;;
		esac
	done
	return 1
}

f2fs_recovery_skip_reason(){
	if [ "${ARCH:-arm64}" != arm64 ];then
		printf '%s\n' "arm64 guest architecture"
		return 0
	fi
	for tool in mkfs.f2fs sload.f2fs fsck.f2fs "${QEMU:-qemu-system-aarch64}" \
		"${CC:-aarch64-linux-gnu-gcc}";do
		if ! command -v "$tool" >/dev/null 2>&1;then
			printf '%s\n' "$tool"
			return 0
		fi
	done
	return 1
}

expected_atomic_sleep_warnings(){
	python3 "$TOPDIR/utils/atomic-warning-check.py" "$1" "${CONFIG_DEBUG_ATOMIC_SLEEP:-n}"
}

expected_task_ref_warn_warnings(){
	local log="$1" total put free dead
	total=$(tr -d '\r' <"$log"|grep -c 'Unexpected kernel behavior'||true)
	[ "$total" = 3 ]||return 1
	put=$(tr -d '\r' <"$log"|grep -cE \
		'WARNING: Unexpected kernel behavior: task reference error: put task=0x[0-9a-f]+ refs=0 state=new$'||true)
	free=$(tr -d '\r' <"$log"|grep -cE \
		'WARNING: Unexpected kernel behavior: task reference error: free task=0x[0-9a-f]+ refs=0 state=new$'||true)
	dead=$(tr -d '\r' <"$log"|grep -cE \
		'WARNING: Unexpected kernel behavior: task reference error: free task=0x[0-9a-f]+ refs=1 state=dead$'||true)
	[ "$put" = 1 ]&&[ "$free" = 1 ]&&[ "$dead" = 1 ]||return 1
	echo 3
}

group_dependency_runs_case(){
	local source="$1" target="$2" seen="${3:-}" group
	case " $seen " in
		*" $source "*)return 1;;
	esac
	seen="${seen:+$seen }$source"
	[ "$source" = "$target" ]&&return 0
	for group in $(case_dependencies "$source");do
		[ "$group" = "$target" ]&&return 0
		group_dependency_runs_case "$group" "$target" "$seen"&&return 0
	done
	return 1
}

group_runs_case(){
	local name="$1" group selected
	group_matches_case "$name"&&return 0
	case "$name" in
		dropbox)group_selected toolbox&&return 0;;
		userdata-key-vector-*)group_selected userdata-key;return;;
		gesture2)group_matches_case gesture; return;;
		ff-fold-session)group_matches_case ff-foldable; return;;
	esac
	load_case_groups "$name"
	for group in ${CASE_GROUP_CACHE[$name]};do
		if group_selected "$group";then
			return 0
		fi
	done
	case "$name" in
		android-images-*)group_runs_case android-images;;
		libinstall-writer)group_runs_case libinstall;;
		auxfs-floor)group_selected auxinstall;return;;
		pkgd)group_matches_case grant;;
		ktools-sensor-native|sensor-credential-drop)group_matches_case sensor;;
		of-api-smp1|of-api-smp4|of-api-*)group_selected of-api;;
		all-smp1)group_selected drivers;;
		video-memory|video-logqr)group_matches_case video;;
		bootlogo-handoff)group_matches_case bootlogo;;
		window-manager|window-caps|window-caps-smp2|window-caps-smp4|window-seat-ime)group_matches_case window;;
		ff-tablet-split)group_matches_case window;return;;
		ff-handheld-smoke)group_matches_case ff-handheld;;
		all-smp1)group_matches_case boot;;
		all-kernel-smp1)group_matches_case all-smp1||group_matches_case all-kernel;;
		multiuser-catalog)group_matches_case multiuser;;
		nettools-smp2|nettools-masquerade)group_matches_case nettools;;
		netdevice-ipv6-idle)group_matches_case netdevice;;
		alarmd-store|alarmd-recover)group_matches_case alarmd;;
		virtio-gpu)group_matches_case virtio;;
		arm64-mitigation-smp1|arm64-mitigation-smp4|arm64-mitigation-a72|arm64-mitigation-a710|arm64-mitigation-max)group_matches_case arm64-mitigation;;
		arm64-register-smp1|arm64-register-smp4|arm64-register-no-pmu)group_matches_case arm64-register;;
		nomap-smp1|nomap-smp4)group_matches_case nomap;;
		kexec-unusable-smp1|kexec-unusable-dense|kexec-unusable-single|kexec-unusable-fmreclaim|kexec-unusable-marker|kexec-unusable-badcrc)
			group_matches_case kexec-unusable;;
		stack-overflow|stack-pages-*)group_matches_case stack;;
		gui-lvgl|registry-editor|file-manager|log-viewer)group_matches_case recycler; return;;
		gui-css|gui-window-client|gui-accessibility|ff-focus-buttons|gui-gfx2d|gui-xml|gui-rotation|gui-cutout|ff-tablet-policy)group_matches_case gui;;
		activity-widgets-portal|activity-widgets-portal-operator|activity-widgets-core|activity-widgets-gui|activity-widgets-activation)group_matches_case activity-widgets;;
		fork-stress)group_matches_case fork;;
		gunyah-rpc-smp4|gunyah-backend-smp4)group_matches_case gunyah;;
		riscv-task-irq-smp1|riscv-task-irq-smp4)group_matches_case riscv-task-irq;;
		smccc-smp1|smccc-smp4)group_matches_case smccc;;
		irq-action-race-smp1|irq-action-race-smp4)group_matches_case irq-action-race;;
		dvfs-smp1|dvfs-smp4)group_matches_case dvfs;;
		battstats-smp1|battstats-smp4)group_matches_case battstats;;
		dmabuf-smp1|dmabuf-smp4)group_matches_case dmabuf;;
		shmem-uncached-smp1|shmem-uncached-smp4)group_matches_case shmem-uncached;;
		ufs-write-smp1|ufs-write-persist-smp1|ufs-write-bench-smp1|ufs-write-lun-smp1|ufs-write-nvme)group_matches_case ufs-write;;
		image-user)group_matches_case image;;
		toolbox-partial|toolbox-bind)group_matches_case toolbox;;
		usb-media-gadget|usb-media-service)group_matches_case usb-media;;
		media-gst)group_matches_case media;;
		ff-stopped-draw|ff-idle-wakeups)group_matches_case activity-lifecycle||group_matches_case ff;;
		wallpaperd|wallpaper-shell)group_matches_case wallpaper;;
		gui-shell-prefs)group_matches_case settings;;
		crypto-user)group_matches_case crypto;;
		compress-user|compress-kernel|compress-initramfs)group_matches_case compress;;
		anr-ui-progress)group_matches_case anr-ui;;
		busctl-scale)group_selected busctl;;
		adb-usb|adb-reboot)group_matches_case adb;;
		gesture-seat-ownership)group_matches_case gesture;;
		gesture2)group_matches_case gesture; return;;
		memtestdbg)group_matches_case memtest;;
		uefi-smp4)group_matches_case uefi;;
		fat-*)group_matches_case fat;;
		efi-nv-smp1)group_matches_case efi-nv;;
		efi-el1-vhe-smp4)group_matches_case efi-el1;;
		uas-*)group_matches_case uas;;
		qcom-scm-dload-default-smp1|qcom-scm-dload-off-smp1)group_matches_case qcom-scm-dload;;
		gunyah-wdt-early-smp1)group_matches_case gunyah-wdt-early;;
		splitwin-scene-smp1|splitwin-scene-smp4)group_matches_case splitwin;;
		gui-cutout-window)group_matches_case gui-cutout;;
		bootmgrd-ovmf-firmware)
			group_matches_case bootmgrd&&return 0
			group_selected bootmgrd-firmware-result&&return 0;;
		bootmgrd-*)group_matches_case bootmgrd;;
		vmmgr-runtime-oom)group_matches_case vmmgr-runtime; return;;
		security-*)group_matches_case security;;
		product-programs)group_matches_case product;;
		of-api-*)group_matches_case of-api;;
			bootctrl-manual|bootctrl-auto|bootctrl-single|bootctrl-bad-lun|bootctrl-bad-entry|bootctrl-stale-slot)group_matches_case bootctrl;;
		bootctrl-*)group_matches_case bootctrl;;
		partmgr-live|partmgr-flock|partmgr-rescan|partmgr-ioctl|partmgr-shrink)group_matches_case partmgr;;
		emulated-input)group_matches_case gui;;
		*);;
	esac
	# Exact cases can name a producer. Follow that dependency direction only
	# for producer cases, so an assertion group such as mm does not acquire
	# unrelated irq assertions merely because it shares all-smp1.
	case "$name" in
		all-kernel-smp1|all-smp1|all-smp4|gunyah-smp4)
			for selected in "${RUN_GROUP_LIST[@]}";do
				group_dependency_runs_case "$selected" "$name"&&return 0
			done;;
		irq-smp1|irq-smp4)
			group_selected irq&&return 0;;
		gunyah-rpc-smp4|gunyah-backend-smp4)
			group_selected gunyah-smp4&&return 0;;
		storage-mgmt-cli)group_runs_case storage-mgmt;;
	esac
	return 1
}

EFI_GRUB_KVM=0
if group_selected efi-grub;then
	if [ "$QEMU_ACCEL" = kvm ];then
		EFI_GRUB_KVM=1
	else
		say "  skip efi-grub: KVM is unavailable (accel=$QEMU_ACCEL)"
	fi
fi

expected_log(){
	local log
	if [ "$#" = 1 ];then
		log="$1"
	else
		log="$2"
	fi
	case "$log" in
		"$LOGDIR"/plain.log|"$LOGDIR"/debug.log)log="$LOGDIR/all-smp1.log";;
		"$LOGDIR"/verbose.log)log="$LOGDIR/all-smp4.log";;
	esac
	printf '%s\n' "$log"
}

record_case_log(){
	local name="$1" log="$2"
	log=$(expected_log "$name" "$log")
	CASE_LOGS+=("$name:$log")
}

prepend_case_header(){
	local log="$1" first tmp
	[ -s "$log" ]||return 0
	first=$(head -n 1 "$log")
	case "$first" in HEAD=*)return 0;; esac
	tmp="$log.header"
	{
		printf 'HEAD=%s\nTREE=%s\nTIME=%s\n' "$RUN_HEAD" "$RUN_TREE" "$(date -Is)"
		cat "$log"
	} >"$tmp"||{
		rm -f "$tmp"
		return 1
	}
	mv "$tmp" "$log"
}

record_group_case(){
	local name="$1" group
	load_case_groups "$name"
	for group in ${CASE_GROUP_CACHE[$name]};do
		GROUP_CASES+=("$group:$name")
	done
	GROUP_CASES+=("$name:$name")
	GROUP_CASES+=("all:$name")
}

record_group_check(){
	local group="$1"
	GROUP_CASES+=("$group:host-check")
	GROUP_CASES+=("all:$group")
}

# Every boot may select only the adb gadget function. Drop older
# selections so a case list cannot add a second or stale one.
gadget_cmdline(){
	local out="" token count
	for token in $1;do
		case "$token" in
			usb_gadget_functions=*)continue;;
		esac
		out="${out:+$out }$token"
	done
	out="${out:+$out }usb_gadget_functions=adb"
	count=$(printf '%s\n' "$out"|tr ' ' '\n'|grep -c '^usb_gadget_functions=adb$')
	[ "$count" = 1 ]||return 1
	printf '%s\n' "$out"
}

check_cmdline(){
	awk '
		/Command line: /{
			sub(/^.*Command line: /, "");gsub(/\r/, "");seen=1;count=0
			for(i=1;i<=NF;i++)if($i~/^usb_gadget_functions=/){
				count++;if($i!="usb_gadget_functions=adb")bad=1
			}
			if(count!=1)bad=1
		}
		END{exit !(seen&&!bad)}
	' "$1"
}

NETWORK_ECHO_PID=""
cleanup(){
	[ -z "${CASE_PENDING[*]:-}" ]||flush_cases
	if [ -n "$NETWORK_ECHO_PID" ];then
		kill "$NETWORK_ECHO_PID" 2>/dev/null||true
		wait "$NETWORK_ECHO_PID" 2>/dev/null||true
	fi
	if [ "$KEEP" = 1 ]||[ -n "${RUN_TESTS_LOGDIR:-}" ];then
		echo "logs kept in $LOGDIR"
		return
	fi
	rm -rf "$LOGDIR"
}
trap cleanup EXIT

need(){
	command -v "$1" >/dev/null 2>&1||{
		echo "missing required tool: $1" >&2
		exit 2
	}
}

if [ "$HOST_ONLY_USERDATA" != 1 ];then
	need "$QEMU"
	if [ "$QEMU" = qemu-system-riscv64 ]||[ "$QEMU" = qemu-system-riscv32 ];then
		need clang
		need ld.lld
		need llvm-ar
	else
		need aarch64-linux-gnu-gcc
	fi
	need dtc
	need cpio
	need "$READELF"
	need sha256sum
	say "qemu: $QEMU (accel=$QEMU_ACCEL cpu=$GUEST_QEMU_CPU)"
fi
fixture_image_key(){
	local kind="$1" file
	local files=()
	case "$kind" in
		ext)
		files=(utils/ext-test-image.sh)
		;;
		rofs)
		files=(utils/rofs-test-image.sh utils/rofs-fixture.py
			utils/rofs-faketime.c)
		;;
		*)
			echo "unknown fixture image: $kind" >&2
			return 2
		;;
	esac
	{
		printf 'fixture-image-key-v2 %s\n' "$kind"
		for file in "${files[@]}";do
			printf '%s ' "$file"
			sha256sum "$TOPDIR/$file"|awk '{print $1}'
		done
		if [ "$kind" = ext ];then
			if [ -s "$BUILD_DIR/user/ktests.stripped.elf" ];then
				printf 'ktests-elf '
				sha256sum "$BUILD_DIR/user/ktests.stripped.elf"|awk '{print $1}'
			else
				printf 'ktests-elf absent\n'
			fi
		fi
	}|sha256sum|awk '{print $1}'
}

verify_fixture_image(){
	local image="$1" checksum="$2"
	[ -s "$image" ]&&[ -s "$checksum" ]||return 1
	(cd "$(dirname "$image")"&&
		sha256sum -c --status "$(basename "$checksum")")
}

prepare_fixture_image(){
	local kind="$1" external="${2:-}" image keyfile checksum key stored
	local script tmp external_digest external_key
	case "$kind" in
		ext)
		image="$EXT_PRISTINE"
		script="$TOPDIR/utils/ext-test-image.sh"
		;;
		rofs)
		image="$ROFS_PRISTINE"
		script="$TOPDIR/utils/rofs-test-image.sh"
		;;
		*)
			echo "unknown fixture image: $kind" >&2
			return 2
		;;
	esac
	keyfile="$image.key"
	checksum="$image.sha256"
	key=$(fixture_image_key "$kind")||return
	if [ "${PREBUILT_TEST_IMAGES:-0}" = 1 ];then
		if [ -n "$external" ];then
			if ! verify_fixture_image "$external" "$external.sha256";then
				echo "FAIL: source fixture image checksum: $external"
				return 1
			fi
			read -r external_digest _ <"$external.sha256"
			external_key="$key-$external_digest"
			image="$TEST_IMAGE_DIR/$kind-regression.img.external-$external_digest"
			keyfile="$image.key"
			checksum="$image.sha256"
			mkdir -p "$TEST_IMAGE_DIR"
			if [ ! -s "$image" ]||[ ! -s "$keyfile" ]||
				! IFS= read -r stored <"$keyfile"||
				[ "$stored" != "$external_key" ]||
				! verify_fixture_image "$image" "$checksum";then
				rm -f -- "$image" "$checksum" "$keyfile"
				if ! cp --reflink=auto "$external" "$image";then
					echo "FAIL: stage prebuilt $kind regression disk"
					return 1
				fi
				(cd "$(dirname "$image")"&&
					sha256sum "$(basename "$image")" >"$(basename "$image").sha256")
				printf '%s\n' "$external_key" >"$keyfile"
			fi
			[ "$kind" != rofs ]||ROFS_SOURCE="$image"
			return 0
		fi
		if [ -s "$keyfile" ]&&IFS= read -r stored <"$keyfile"&&
			[ "$stored" = "$key" ]&&verify_fixture_image "$image" "$checksum";then
			say "  ok   prebuilt $kind regression image (key $key)"
			return 0
		fi
		echo "FAIL: missing, stale, or invalid prebuilt $kind regression image"
		return 1
	fi
	if [ -n "$external" ];then
		if ! verify_fixture_image "$external" "$external.sha256";then
			echo "FAIL: source fixture image checksum: $external"
			return 1
		fi
		read -r external_digest _ <"$external.sha256"
		external_key="$key-$external_digest"
		image="$TEST_IMAGE_DIR/$kind-regression.img.external-$external_digest"
		keyfile="$image.key"
		checksum="$image.sha256"
		mkdir -p "$TEST_IMAGE_DIR"
		if [ ! -s "$image" ]||[ ! -s "$keyfile" ]||
			! IFS= read -r stored <"$keyfile"||[ "$stored" != "$external_key" ];then
			rm -f -- "$image" "$checksum" "$keyfile"
			if ! cp --reflink=auto "$external" "$image";then
				echo "FAIL: stage $kind regression image"
				return 1
			fi
			(cd "$(dirname "$image")"&&
				sha256sum "$(basename "$image")" >"$(basename "$image").sha256")
			printf '%s\n' "$external_key" >"$keyfile"
		fi
		[ "$kind" != rofs ]||ROFS_SOURCE="$image"
		return 0
	fi
	if [ -s "$keyfile" ]&&IFS= read -r stored <"$keyfile"&&
		[ "$stored" = "$key" ]&&verify_fixture_image "$image" "$checksum";then
		say "  ok   cached $kind regression image (key $key)"
		return 0
	fi

	mkdir -p "$TEST_IMAGE_DIR"
	tmp="$TEST_IMAGE_DIR/.$kind-regression.img.$$"
	rm -f -- "$tmp" "$tmp.sha256" "$tmp.key"
	if ! O="$BUILD_DIR" "$script" create "$tmp" >"$LOGDIR/$kind-image.log" 2>&1;then
		echo "FAIL: create $kind regression disk"
		tail -30 "$LOGDIR/$kind-image.log"
		rm -f -- "$tmp" "$tmp.sha256" "$tmp.key"
		return 1
	fi
	if ! verify_fixture_image "$tmp" "$tmp.sha256";then
		echo "FAIL: create $kind regression disk produced a bad checksum"
		rm -f -- "$tmp" "$tmp.sha256" "$tmp.key"
		return 1
	fi
	mv -f -- "$tmp" "$image"
	mv -f -- "$tmp.sha256" "$checksum"
	(cd "$(dirname "$image")"&&
		sha256sum "$(basename "$image")" >"$(basename "$checksum")")
	printf '%s\n' "$key" >"$keyfile"
	say "  ok   built $kind regression image (key $key)"
}

copy_fixture_image(){
	local source="$1" checksum="$2" destination="$3" log="$4"
	local expected
	if ! verify_fixture_image "$source" "$checksum";then
		echo "FAIL: source fixture image checksum: $source"
		return 1
	fi
	if cp --reflink=always "$source" "$destination" >>"$log" 2>&1;then
		printf 'copied %s with reflink=always\n' "$(basename "$destination")" >>"$log"
	else
		rm -f -- "$destination"
		printf 'reflink=always refused for %s; falling back to reflink=auto\n' \
			"$(basename "$destination")" >>"$log"
		say "  note   reflink=always refused for $(basename "$destination");"
		say "         using reflink=auto"
		if ! cp --reflink=auto "$source" "$destination" >>"$log" 2>&1;then
			echo "FAIL: copy fixture image: $source"
			return 1
		fi
	fi
	read -r expected _ <"$checksum"
	printf '%s  %s\n' "$expected" "$(basename "$destination")" \
		>"$destination.sha256"
	if ! verify_fixture_image "$destination" "$destination.sha256";then
		echo "FAIL: copied fixture image checksum: $destination"
		return 1
	fi
}


EXT_DISK="$LOGDIR/ext-regression.img"
DROPBOX_DISK="$LOGDIR/dropbox-regression.img"
EXT_VERIFY_DISK=""
DRIVER_INITRAMFS="$BUILD_DIR/driver-initramfs.cpio"
AUXINSTALL_INITRAMFS="$LOGDIR/auxinstall-initramfs.cpio"
AUXINSTALL_SERVICE_INITRAMFS="$LOGDIR/auxinstall-service-initramfs.cpio"
SYNC_FILE_INITRAMFS="$BUILD_DIR/test-sync-file-initramfs.cpio"
NET_INITRAMFS="$LOGDIR/net-initramfs.cpio"
NET_PROBE="$BUILD_DIR/utils/efi-fixtures/net-probe.efi"
DXE_INITRAMFS="$LOGDIR/dxe-initramfs.cpio"
ROFS_DISK="$LOGDIR/rofs-regression.img"
EROFS_DISK="$LOGDIR/fsbench-erofs.img"
	UFS_LU0_DISK="$LOGDIR/ufs-lu0.img"
	UFS_LU1_DISK="$LOGDIR/ufs-lu1.img"
	UFS_RO_DISK="$LOGDIR/ufs-ro.img"
	UFS_ERR_DISK="$LOGDIR/ufs-err.img"
	UFS_ERR_CONF="$LOGDIR/ufs-err.conf"
	UFS_FULL_DISK="$LOGDIR/ufs-full.img"
	UFS_FULL_CONF="$LOGDIR/ufs-full.conf"
	UFS_ERR2_DISK="$LOGDIR/ufs-err2.img"
	UFS_ERR2_CONF="$LOGDIR/ufs-err2.conf"
	UFS_FULL2_DISK="$LOGDIR/ufs-full2.img"
	UFS_FULL2_CONF="$LOGDIR/ufs-full2.conf"
FAT_DISK="$LOGDIR/fat-regression.img"
FAT_CRASH_PREFIX="$LOGDIR/fat-crash-matrix"
FAT_CRASH_COUNT=""
FAT_CRASH_SKIP=""
KLOG_DISK="$LOGDIR/klog-logfs.img"
KLOG_DIR_DISK="$LOGDIR/klog-logfs-dir.img"
KLOG_BAD_DISK="$LOGDIR/klog-logfs-bad.img"
KLOG_DUP_DISK="$LOGDIR/klog-logfs-duplicate.img"
KLOG_NONDIR_DISK="$LOGDIR/klog-logfs-nondir.img"
KLOG_QUOTA_DISK="$LOGDIR/klog-logfs-quota.img"
KLOG_SMALL_QUOTA_DISK="$LOGDIR/klog-logfs-quota-small.img"
KLOG_FULL_DISK="$LOGDIR/klog-logfs-full.img"
KLOG_FOREIGN_DISK="$LOGDIR/klog-logfs-foreign-fill.img"
ANDROID_FIXTURE_DISK="$LOGDIR/android-fixtures.img"
ANDROID_FIXTURE_ROOT="$LOGDIR/android-fixtures"
ANDROID_FIXTURE_TOOL="$TOPDIR/user/android-images/tests/fixture-disk.sh"
USB_DISK="$LOGDIR/usb-storage.img"
TEST_IMAGE_DIR="$BUILD_DIR/test-images"
EXT_PRISTINE="$TEST_IMAGE_DIR/ext-regression.img"
ROFS_PRISTINE="$TEST_IMAGE_DIR/rofs-regression.img"
ROFS_SOURCE="$ROFS_PRISTINE"
STORAGE_VIRTIO_DISK="$LOGDIR/storage-virtio.img"
STORAGE_MBR_DISK="$LOGDIR/storage-mbr.img"
STORAGE_ERR_DISK="$LOGDIR/storage-err.img"
STORAGE_ERR_CONF="$LOGDIR/storage-err.conf"
STORAGE_UFS_DISK="$LOGDIR/storage-ufs.img"
STORAGE_RO_DISK="$LOGDIR/storage-ro.img"

# ---------------------------------------------------------------- device tree
#
# qemu generates the device tree for the virt machine, and it patches the one
# we pass with the initrd location, so a matching dtb has to exist for each
# cpu count we want to test.
make_dtb(){
	local cpus="$1" out="$2"
	shift 2
	local machine=("$@")
	[ -n "${machine[0]:-}" ]||machine=("${MACHINE[@]}")
	[ -f "$out" ]&&return 0
	env -u QEMU_CPU bash "$TOPDIR/utils/qemu-dumpdtb.sh" \
		"$out" "$QEMU" "${machine[@]}" -smp "$cpus" >/dev/null 2>&1
	# round trip through dtc to trim the padding qemu leaves
	env -u QEMU_CPU dtc -I dtb -O dtb -o "$out" "$out" 2>/dev/null
	# a dump made for the wrong CPU loses the PMU node without any other sign
	case "${machine[*]}" in
		*pmu=off*)[ -s "$out" ];;
		*)grep -qa 'arm,armv8-pmuv3' "$out"||{
			echo "device tree lacks arm,armv8-pmuv3: $out" >&2
			rm -f -- "$out"
			return 1
		};;
	esac
}

# ---------------------------------------------------------------- one boot
#
# Boots once and checks the result. Every suite that ran has to report zero
# failures, and nothing anywhere may panic or take an unhandled exception.

# Run one boot to completion. A guest that announces its power-off has
# finished even if the runner was started with -no-shutdown and QEMU would
# otherwise sit there until the deadline; stop it as soon as the line lands.
boot_qemu(){
	local log="$1" limit="$2" qmp="" pid rc i completion=""
	local started=$SECONDS
	local hook_pid="" hook_rc=0 hook_limit=120
	if [ "${3:-}" = "--wait-pattern" ];then
		completion="${4:-}"
		shift 4
	elif [ "${3:-}" = "$QEMU" ];then
		shift 2
	else
		qmp="${3:-}"
		shift 3
	fi
	run_background timeout --foreground -k 5 "$limit" "$@" >/dev/null 2>&1
	pid=$!
	if [ -n "$qmp" ];then
		: >"$log"
		[ -n "$qmp" ]&&timeout "$hook_limit" python3 "$TOPDIR/utils/qemu-uas-hotplug.py" "$log" "$qmp" \
			>"$log.hotplug" 2>&1 &
		hook_pid=$!
	fi
	while kill -0 "$pid" 2>/dev/null;do
		if [ -s "$log" ]&&grep -aqE \
			'(selftest wait (expired|failed)|selftest join failed|FAIL: test wait)' "$log";then
			kill -TERM "$pid" 2>/dev/null||true
			wait "$pid" 2>/dev/null||true
			return 1
		fi
		if [ -n "$completion" ]&&[ -s "$log" ]&&grep -aFq "$completion" "$log";then
			for i in 1 2 3 4 5 6 7 8 9 10;do
				kill -0 "$pid" 2>/dev/null||break
				sleep 0.1
			done
			kill -0 "$pid" 2>/dev/null&&kill -TERM "$pid" 2>/dev/null
			break
		fi
		if [ -z "$completion" ]&&[ -s "$log" ]&&grep -aqE \
			'(kernel-only )?tests finished, powering off' "$log";then
			for i in 1 2 3 4 5 6 7 8 9 10;do
				kill -0 "$pid" 2>/dev/null||break
				sleep 0.1
			done
			kill -0 "$pid" 2>/dev/null&&kill -TERM "$pid" 2>/dev/null
			break
		fi
		sleep 0.2
	done
	wait "$pid"
	rc=$?
	if [ -n "$completion" ]&&{ [ ! -s "$log" ]||! grep -aFq "$completion" "$log"; };then
		printf '%s\t%s\n' "${log##*/}" "$((SECONDS-started))" >>"$LOGDIR/profile-times.tsv"
		return 1
	fi
	if [ -n "$hook_pid" ];then
		wait "$hook_pid"||hook_rc=1
	fi
	if [ -n "$completion" ];then rc=0;fi
	if [ "$rc" != 0 ]&&grep -aqE \
		'(kernel-only )?tests finished, powering off' "$log";then
		case "$rc" in
			# stopped above; 137 if it took too long to go on a busy host
			124|137|143)rc=0;;
		esac
	fi
	printf '%s\t%s\n' "${log##*/}" "$((SECONDS-started))" >>"$LOGDIR/profile-times.tsv"
	[ "$hook_rc" = 0 ]||rc=1
	return "$rc"
}

# Follow a full ktest boot by serial-log progress. A total deadline kills a
# live guest on a loaded host; only a stalled log or the absolute safety cap
# should end the run early.
stop_qemu(){
	local pid="$1" killer
	if kill -TERM "$pid" 2>/dev/null;then
		run_background bash -c \
			'sleep 2; kill -KILL "$1" 2>/dev/null||true' runner-killer "$pid"
		killer=$!
		wait "$pid" 2>/dev/null||true
		kill -TERM "$killer" 2>/dev/null||true
		wait "$killer" 2>/dev/null||true
	else
		wait "$pid" 2>/dev/null||true
	fi
}

boot_qemu_progress_run(){
	local log="$1" limit="$2" pid size start elapsed last_size=-1
	local last_change=0 scan_offset=0 scan_from powered_off=0
	shift 2
	BOOT_QEMU_REASON=
	run_background "$@" >/dev/null 2>&1
	pid=$!
	start=$SECONDS
	while kill -0 "$pid" 2>/dev/null;do
		elapsed=$((SECONDS-start))
		size=$(stat -c %s "$log" 2>/dev/null||echo 0)
		if [ "$size" -gt "$scan_offset" ];then
			scan_from=$scan_offset
			[ "$scan_from" -le 64 ]||scan_from=$((scan_from-64))
			if tail -c +$((scan_from+1)) "$log" |
				grep -aq 'Powering off';then
				powered_off=1
			fi
			scan_offset=$size
		fi
		if [ "$powered_off" = 1 ];then
			stop_qemu "$pid"
			return 0
		fi
		if [ "$size" != "$last_size" ];then
			last_size=$size
			last_change=$elapsed
		fi
		if [ "$elapsed" -ge "$limit" ];then
			BOOT_QEMU_REASON="cap"
			stop_qemu "$pid"
			return 124
		fi
		if [ $((elapsed-last_change)) -ge "$FULL_STALL_SECONDS" ];then
			BOOT_QEMU_REASON="stalled"
			stop_qemu "$pid"
			return 124
		fi
		sleep 1
	done
	wait "$pid" 2>/dev/null||true
	size=$(stat -c %s "$log" 2>/dev/null||echo 0)
	if [ "$size" -gt "$scan_offset" ];then
		scan_from=$scan_offset
		[ "$scan_from" -le 64 ]||scan_from=$((scan_from-64))
		if tail -c +$((scan_from+1)) "$log" |
			grep -aq 'Powering off';then
			powered_off=1
		fi
	fi
	if [ "$powered_off" = 1 ];then
		return 0
	fi
	BOOT_QEMU_REASON="qemu died"
	return 1
}

boot_qemu_progress(){
	local log="$1" started=$SECONDS rc=0
	boot_qemu_progress_run "$@"||rc=$?
	printf '%s\t%s\n' "${log##*/}" "$((SECONDS-started))" >>"$LOGDIR/profile-times.tsv"
	return "$rc"
}

run_case(){
	local name="$1" cpus="$2" initrd="$3" args="$4" storage="${5:-}"
	register_case "$name"
	group_runs_case "$name"||return 0
	local log="$LOGDIR/$name.log" dtb="$LOGDIR/dtb-$name-$cpus.dtb"
	local extra="" limit=90 memory=384 memory_override=""
	local rofs_disk="$ROFS_DISK" ext_disk="$EXT_DISK" fat_disk="$FAT_DISK" usb_disk="$USB_DISK"
	local erofs_disk="$EROFS_DISK"
	local boot_args machine=("${MACHINE[@]}")
	# A guest's flush must not wait for the host's disk. Not for a disk which a later
	# boot, or a check after QEMU is killed, reads back, nor for one with injected errors.
	local scratch="format=raw,cache=unsafe" fat_format="format=raw,cache=unsafe"
	local cpu_override="" progress=0 boot_rc qmp="" smp="$cpus"
	printf 'HEAD=%s\nTREE=%s\nTIME=%s\nCASE=%s\n' \
		"$RUN_HEAD" "$RUN_TREE" "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$name" >"$log"
	# KVM guests inherit the host CPU, which may predate FEAT_PAN and make
	# the policy test skip. Run it on a PAN-capable TCG model instead.
	case "$name" in
	arm64-mitigation-smp1)cpu_override=cortex-a57;;
	arm64-mitigation-smp4)cpu_override=cortex-a76;;
	arm64-mitigation-a72)cpu_override=cortex-a72;;
	arm64-mitigation-a710)cpu_override=cortex-a710;;
	arm64-mitigation-max)cpu_override=max;;
	arm64-pan)cpu_override=cortex-a710;;
	arm64-pan-feat0)cpu_override=cortex-a53;;
	arm64-register-no-pmu)cpu_override=cortex-a53,pmu=off;;
	efi-nv-smp1)cpu_override=max,sve=off,sme=off;;
	efi-el1-vhe-smp4)cpu_override=max;;
	esac
	if [ -n "$cpu_override" ];then
		machine=(-machine "virt,virtualization=on,gic-version=3,its=off" -accel tcg -cpu "$cpu_override"
			-display none -no-reboot -device virtio-rng-pci)
	fi
	case "$name" in
		audio-media-session)machine+=(-device virtio-keyboard-pci);;
	esac
	case "$args" in
		*poweroff_after_test*)limit=$FULL_BOOT_LIMIT;progress=1;;
		*driver_selftest=of-api-conformance*)limit=1200;;
		*driver_selftest*)limit=240;;
		*esysmgr_test*)limit=${RUN_TESTS_ESYSMGR_LIMIT:-300};;
	esac
	case "$name" in
		fat-crash-matrix)limit=1800;;
	esac
	# A local userspace condition guard is300s; the guest cap is a backstop.
	[ "$limit" -ge 600 ]||limit=600
	case "$name" in
		# one write larger than 32 MiB, with the buffer it comes from
		fileio)memory=512;;
		# more processes than any of the process tools first makes room for
		toolbox-limits)memory=2048;;
		file-reclaim)memory=512;;
		# Its 160 waiting children need some 47M, about 290K each; with 384M the
		# test image leaves 40M free and fork fails with ENOMEM near the 147th.
		cgroup-writes)memory=512;;
		file-reclaim-numa)
			memory=512
			smp="$cpus,sockets=$cpus,cores=1,threads=1"
			machine+=(-object memory-backend-ram,id=ram0,size=256M
				-object memory-backend-ram,id=ram1,size=256M
				-numa node,nodeid=0,memdev=ram0,cpus=0
				-numa node,nodeid=1,memdev=ram1,cpus=1);;
		of-api-high-*)memory=2048;;
		audio)memory=512;;
		of-api-*|gunyah-*)memory=512;;
		mac-services-live|mac-adb-shell)memory=512;;
		ff-stopped-draw)memory=384;;
		efi-el1-vhe-smp4)memory=512;limit=600;;
		compress-kernel|compress-initramfs|httpd)memory=384;;
		video-memory|window-safe-area-smp4)memory=512;;
		s2idle-smp1|s2idle-smp4|shmem-uncached-smp1|shmem-uncached-smp4)memory=512;;
		display-handoff)memory=512;;
		ff-stopped-draw|ff-idle-wakeups|activity-compat)memory=384;;
		ff-handheld|ff-handheld-smoke|bootlogo-handoff|desktop-startup)memory=512;;
		ufs-write-smp1|ufs-write-persist-smp1|ufs-write-bench-smp1|ufs-write-lun-smp1)memory=512;;
		fscrypt|userdata-key|userdata-key-vector-*|ufs-policy)memory=512;;
		dvfs-smp1|dvfs-smp4)memory=2048;;
		rwfs|rwfs-gates)memory=1024;;
		all-smp1)memory=768;;
		all-smp4|vfs-parity)memory=512;;
		irq-route)memory=512;;
		all-kernel-smp1|ipcbus|ipcbus-kernel|portal|cgroup-smp4|efi-wifi-smp1|efi-wifi-smp4|\
		virt-clients-alone-smp1|virt-clients-after-bus-smp1)memory=512;;
		ktz8866-smp1)memory=512;;
		qcom-dpu-large-smp1|qcom-dpu-animation-smp1)memory=768;;
		arm-smmu-handoff|adb-close-drain|adb-reboot)memory=512;;
		adb-usb)memory=768;;
		esysmgr|fork-stress|pdeath-many|bugreport)memory=512;;
		security|security-user|security-capability|security-seccomp|security-device-*|security-devtmpfs-snapshot)memory=512;;
		fat-write-crash|fat-crash-matrix)memory=512;;
		desktop-shell|terminal|desktop-shell-backoff|desktop-shell-taskbar|\
		desktop-shell-network|desktop-shell-wallpaper|desktop-shell-principal)memory=384;;
		gui-lvgl|gui-lvgl-eink|gui-app-host|gui-cutout-window|gui-gfx2d|gui-app-bar|\
		window-manager|window-caps*|window-latency)memory=512;;
		dropbox)memory=1024;;
		vfs-parity)memory=512;;
		charger-mode-policy|fuse|portal)memory=384;;
		partmgr-live|partmgr-flock|partmgr-rescan|partmgr-ioctl|partmgr-shrink|vdisk)memory=512;;
		bootctrl-*)memory=512;;
		auxinstall|auxinstall-*)memory=512;;
		efi-configaccess)memory=512;;
		registry-editor)memory=512;;
		android-images-fixtures)memory=512;;
		pkgd)memory=512;;
		bootmenu|desktop-session)memory=512;;
		ktools-sensor-native|sensor-credential-drop)memory=512;;
		usb-accessory)memory=512;;
		nettools|nettools-smp2|nettools-masquerade)memory=1024;;
	storage|device-policy|device-acl|security-user)memory=512;;
	# The bugreport group collects the diagnostics of the whole system
	# and then forks a toolbox that runs a few dozen helpers over them.
	# The default guest leaves the kernel a heap of about 59 MiB once
	# the kernel image and the initramfs have taken their share of the
	# memory, and the group needs more room than that to finish.
	bugreport)memory=256;;
		gui-shell-prefs)memory=512;;
		desktop-shell-input)memory=512;;
		desktop-app-e2e)memory=512;;
		desktop-shell-principal)memory=512;;
	esac
	[ "$storage" = uas ]&&memory=384
	case "$name" in
	pkgd)memory_override=512;;
	esac
	case "$args" in *driver_selftest=all*)memory=512;;esac
	case "$name" in all-kernel-smp1)memory=576;;esac
	# The vdisk image also carries the serial DT fixtures when both groups run.
	case "$name" in qcom-serial-dt|vdisk)memory=1024;;esac
	case "$name" in nomap-*|alloc-ranges-failure-*)memory=3072;;esac
	case "$name" in kexec-unusable-*)memory=2048;;stack-pages-*)memory=512;;esac
	case "$name" in display-present|display-rate)memory=512;;esac
	case "$name" in anr-ui-progress|watch-ambient-shell)memory=512;;esac
	[ -z "$memory" ]||machine+=(-m "$memory")
	TESTS=$((TESTS+1))
	if ! make_dtb "$smp" "$dtb" "${machine[@]}";then
		echo "FAIL $name: cannot build a device tree"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	case "$name" in nomap-*)
		if ! sh "$TOPDIR/utils/reserved-memory-fixture.sh" "$dtb";then
			echo "FAIL $name: cannot prepare reserved-memory fixture"
			FAILURES=$((FAILURES+1))
			return 1
		fi;;
	kexec-unusable-*)
		local mode=${name#kexec-unusable-}
		[ "$mode" = smp1 ]&&mode=frag
		if ! python3 "$TOPDIR/utils/kexec-unusable-fixture.py" "$mode" "$dtb" \
			"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio";then
			echo "FAIL $name: cannot prepare the kexec handover fixture"
			FAILURES=$((FAILURES+1))
			return 1
		fi;;
	esac
	[ "$initrd" = yes ]&&extra="-initrd $BUILD_DIR/test-initramfs.cpio"
	[ "$initrd" = driver ]&&extra="-initrd $DRIVER_INITRAMFS"
	[ "$initrd" = concat ]&&extra="-initrd $BUILD_DIR/test-initramfs-concat.cpio"
	[ "$initrd" = mac ]&&extra="-initrd $BUILD_DIR/test-mac-initramfs.cpio"
	[ "$initrd" = sync-file ]&&extra="-initrd $SYNC_FILE_INITRAMFS"
	[ "$initrd" = dxe ]&&extra="-initrd $DXE_INITRAMFS"
	[ "$initrd" = auxinstall ]&&extra="-initrd $AUXINSTALL_INITRAMFS"
	[ "$initrd" = auxinstall-service ]&&extra="-initrd $AUXINSTALL_SERVICE_INITRAMFS"
	case "$name" in
	ktools-sensor-native|sensor-credential-drop)extra="-initrd $DRIVER_INITRAMFS";;
	esac
	case "$args" in
		*driver_selftest=all*|*driver_selftest=vdisk*|*efi-block*)extra="-initrd $DRIVER_INITRAMFS";;
		*driver_selftest=display-handoff*)extra="-initrd $DRIVER_INITRAMFS";;
	esac
	[ "$name" != all-smp1 ]||extra="-initrd $DRIVER_INITRAMFS"
	[ "$name" != vdisk ]||extra="-initrd ${DRIVER_INITRAMFS%.cpio}.vdisk.cpio"
	case "$name" in efi-nv-smp1|efi-el1-vhe-smp4|efi-storage-passthru|efi-configaccess)extra="-initrd $DRIVER_INITRAMFS";;esac
	if [ "$name" = all-kernel-smp1 ];then
		rofs_disk="$LOGDIR/$name.rofs.img"
		ext_disk="$LOGDIR/$name.ext.img"
		if ! copy_fixture_image "$ROFS_SOURCE" "$ROFS_SOURCE.sha256" "$rofs_disk" \
			"$LOGDIR/$name-image.log"||
		   ! copy_fixture_image "$EXT_PRISTINE" "$EXT_PRISTINE.sha256" "$ext_disk" \
			"$LOGDIR/$name-image.log";then
			echo "FAIL $name: cannot copy regression disks"
			FAILURES=$((FAILURES+1))
			return 1
		fi
	fi
	if [ "$storage" = ext-copy ];then
		ext_disk="$LOGDIR/$name.ext.img"
		EXT_VERIFY_DISK="$ext_disk"
		if ! cp --reflink=auto "$EXT_DISK" "$ext_disk";then
			echo "FAIL $name: cannot copy ext regression disk"
			FAILURES=$((FAILURES+1))
			return 1
		fi
	fi
	if [ "$name" = efi-storage-passthru ];then
		local scsi_disk="$LOGDIR/$name.efi-scsi.img"
		local nvme_disk="$LOGDIR/$name.efi-nvme.img"
		if ! copy_fixture_image "$EXT_PRISTINE" "$EXT_PRISTINE.sha256" "$scsi_disk" \
			"$LOGDIR/$name-image.log"||
		   ! copy_fixture_image "$EXT_PRISTINE" "$EXT_PRISTINE.sha256" "$nvme_disk" \
			"$LOGDIR/$name-image.log";then
			echo "FAIL $name: cannot create EFI storage fixtures"
			FAILURES=$((FAILURES+1))
			return 1
		fi
		extra="$extra -device virtio-scsi-pci,id=efi-scsi"
		extra="$extra -drive if=none,id=efi-scsi-disk,file=$scsi_disk,format=raw,readonly=on"
		extra="$extra -device scsi-hd,drive=efi-scsi-disk"
		extra="$extra -drive if=none,id=efi-nvme-disk,file=$nvme_disk,format=raw,readonly=on"
		extra="$extra -device nvme,id=efi-nvme,serial=efi-test"
		extra="$extra -device nvme-ns,drive=efi-nvme-disk,nsid=1"
	fi
	if [ "$name" = all-smp1 ];then
		fat_disk="$LOGDIR/$name.fat.img"
		if ! cp --reflink=auto "$FAT_DISK" "$fat_disk";then
			echo "FAIL $name: cannot copy the FAT regression disk"
			FAILURES=$((FAILURES+1))
			return 1
		fi
	fi
	if [ "$name" = toolbox ]||[ "$name" = fsbench ]||[ "$storage" = esysmgr ];then
		fat_disk="$LOGDIR/$name.fat.img"
		if ! cp --reflink=auto "$FAT_DISK" "$fat_disk";then
			echo "FAIL toolbox: cannot copy the FAT consent disk"
			FAILURES=$((FAILURES+1))
			return 1
		fi
	fi
	case "$name" in
	fat-recover)fat_disk="$LOGDIR/fat-crash.img" fat_format="format=raw";;
	esac
	if [ "$storage" = fat ]||[ "$storage" = ext-rofs-fat ]||[ "$storage" = fat-pad ];then
		extra="$extra -drive if=none,file=$fat_disk,$fat_format,id=fatdisk"
		extra="$extra -device virtio-blk-pci,drive=fatdisk"
	fi
	if [ "$storage" = fat-matrix ];then
		extra="$extra -drive if=none,file=$FAT_CRASH_PREFIX-a.img,format=raw,id=fatmatrixta"
		extra="$extra -device virtio-blk-pci,drive=fatmatrixta"
		extra="$extra -drive if=none,file=$FAT_CRASH_PREFIX-b.img,format=raw,id=fatmatrixtb"
		extra="$extra -device virtio-blk-pci,drive=fatmatrixtb"
		extra="$extra -drive if=none,file=$FAT_CRASH_PREFIX-c.img,format=raw,id=fatmatrixtc"
		extra="$extra -device virtio-blk-pci,drive=fatmatrixtc"
	fi
	if [ "$storage" = rofs ]||[ "$storage" = ext-rofs ]||[ "$storage" = ext-rofs-fat ];then
		extra="$extra -drive if=none,file=$rofs_disk,format=raw,readonly=on,id=rofsdisk"
		extra="$extra -device virtio-blk-pci,drive=rofsdisk"
	fi
	if [ "$storage" = erofs ];then
		extra="$extra -drive if=none,file=$erofs_disk,format=raw,readonly=on,id=erofsdisk"
		extra="$extra -device virtio-blk-pci,drive=erofsdisk"
	fi
	if [ "$storage" = esysmgr ];then
		local esysmgr_gap_disk="$LOGDIR/esysmgr-middle.img"
		if ! truncate -s 512 "$esysmgr_gap_disk";then
			echo "FAIL $name: cannot create middle disk for the mount fixtures"
			FAILURES=$((FAILURES+1))
			return 1
		fi
		local esysmgr_data_disk="$DROPBOX_DISK"
		if [ "$name" != esysmgr ];then
			esysmgr_data_disk="$LOGDIR/$name.data.img"
			if ! cp --reflink=auto "$DROPBOX_DISK" "$esysmgr_data_disk";then
				echo "FAIL $name: cannot copy the data disk"
				FAILURES=$((FAILURES+1))
				return 1
			fi
		fi
		# QEMU enumerates these virtio-blk functions from the highest address
		# down: keep Dropbox at vda, the empty middle disk at vdb and FAT at vdc.
		extra="$extra -drive if=none,file=$esysmgr_data_disk,$scratch,id=esysmgr-data"
		extra="$extra -device virtio-blk-pci,drive=esysmgr-data,addr=0x05"
		extra="$extra -drive if=none,file=$esysmgr_gap_disk,format=raw,readonly=on,id=esysmgr-middle"
		extra="$extra -device virtio-blk-pci,drive=esysmgr-middle,addr=0x04"
		extra="$extra -drive if=none,file=$fat_disk,$scratch,id=esysmgr-fat"
		extra="$extra -device virtio-blk-pci,drive=esysmgr-fat,addr=0x03"
	fi
	if [ "$storage" = ext ]||[ "$storage" = ext-rofs ]||
	   [ "$storage" = ext-rofs-fat ]||[ "$storage" = ext-copy ];then
		extra="$extra -drive if=none,file=$ext_disk,$scratch,id=extdisk"
		extra="$extra -device virtio-blk-pci,drive=extdisk"
	fi
	if [ "$storage" = alarmd ];then
		extra="$extra -drive if=none,file=$LOGDIR/alarmd-state.img,format=raw,id=alarmstate"
		extra="$extra -device virtio-blk-pci,drive=alarmstate"
	fi
	if [ "$storage" = bootctrl ];then
		local mode="${name#bootctrl-}" prefix="$LOGDIR/$name"
		if ! python3 "$TOPDIR/utils/bootctrl-fixture.py" make "$prefix" "$mode";then
			echo "FAIL $name: cannot make GPT disks"
			FAILURES=$((FAILURES+1))
			return 1
		fi
		extra="$extra -drive if=none,file=$prefix-a.img,$scratch,id=gpta"
		extra="$extra -device virtio-blk-pci,drive=gpta"
		case "$mode" in
				auto|single|stale-slot) :;;
			*)
				extra="$extra -drive if=none,file=$prefix-b.img,$scratch,id=gptb"
				extra="$extra -device virtio-blk-pci,drive=gptb,logical_block_size=4096,physical_block_size=4096";;
		esac
		case "$mode" in
			bad-lun|bad-entry)
				extra="$extra -drive if=none,file=$prefix-bad.img,$scratch,id=gptbad"
				extra="$extra -device virtio-blk-pci,drive=gptbad";;
			io-error)
				extra="$extra -drive if=none,file=blkdebug:$prefix.blkdebug:$prefix-bad.img,format=raw,id=gptbad"
				extra="$extra -device virtio-blk-pci,drive=gptbad";;
		esac
	fi
	if [ "$storage" = partmgr ];then
		local partmgr_prefix="$LOGDIR/$name" sector
		if ! python3 "$TOPDIR/utils/partmgr-fixture.py" make "$partmgr_prefix";then
			echo "FAIL $name: cannot make MBR disks"
			FAILURES=$((FAILURES+1))
			return 1
		fi
		for sector in 512 4096;do
			extra="$extra -drive if=none,file=$partmgr_prefix-$sector.img,$scratch,id=mbr$sector"
			extra="$extra -device virtio-blk-pci,drive=mbr$sector,logical_block_size=$sector,physical_block_size=$sector"
		done
	fi
	if [ "$storage" = gptshrink ];then
		local gptshrink_prefix="$LOGDIR/$name"
		if ! python3 "$TOPDIR/utils/gptshrink-fixture.py" make "$gptshrink_prefix";then
			echo "FAIL $name: cannot make GPT shrink disks"
			FAILURES=$((FAILURES+1))
			return 1
		fi
		extra="$extra -drive if=none,file=$gptshrink_prefix-512.img,$scratch,id=gs512"
		extra="$extra -device virtio-blk-pci,drive=gs512,logical_block_size=512,physical_block_size=512"
		extra="$extra -drive if=none,file=$gptshrink_prefix-4096.img,$scratch,id=gs4096"
		extra="$extra -device virtio-blk-pci,drive=gs4096,logical_block_size=4096,physical_block_size=4096"
		extra="$extra -drive if=none,file=$gptshrink_prefix-mixed.img,$scratch,id=gsmixed"
		extra="$extra -device virtio-blk-pci,drive=gsmixed,logical_block_size=512,physical_block_size=4096"
		extra="$extra -drive if=none,file=$gptshrink_prefix-misaligned.img,$scratch,id=gsmis"
		extra="$extra -device virtio-blk-pci,drive=gsmis,logical_block_size=512,physical_block_size=4096"
		extra="$extra -drive if=none,file=$gptshrink_prefix-minio.img,$scratch,id=gsminio"
		extra="$extra -device virtio-blk-pci,drive=gsminio,logical_block_size=512,physical_block_size=4096,min_io_size=8192"
	fi
	if [ "$storage" = dropbox ];then
		extra="$extra -drive if=none,file=$DROPBOX_DISK,$scratch,id=dropboxdisk"
		extra="$extra -device virtio-blk-pci,drive=dropboxdisk"
	fi
	if [ "$storage" = text-editor ];then
		if ! truncate -s 4M "$LOGDIR/text-editor.img" ||
		   ! mke2fs -q -F -t ext4 -m 0 -N 16 \
			-O '^has_journal,^metadata_csum,^orphan_file,^dir_nlink' \
			"$LOGDIR/text-editor.img" >"$LOGDIR/text-editor-image.log" 2>&1;then
			echo "FAIL $name: cannot create ext4 disk"
			FAILURES=$((FAILURES+1))
			return 1
		fi
		extra="$extra -drive if=none,file=$LOGDIR/text-editor.img,format=raw,id=textdisk"
		extra="$extra -device virtio-blk-pci,drive=textdisk"
	fi
	if [ "$storage" = fat-pad ];then
		truncate -s 1M "$LOGDIR/fat-pad-a.img" "$LOGDIR/fat-pad-b.img"
		extra="$extra -drive if=none,file=$LOGDIR/fat-pad-a.img,format=raw,id=fatpada"
		extra="$extra -device virtio-blk-pci,drive=fatpada"
		extra="$extra -drive if=none,file=$LOGDIR/fat-pad-b.img,format=raw,id=fatpadb"
		extra="$extra -device virtio-blk-pci,drive=fatpadb"
	fi
	if [ "$storage" = usb ];then
		# The disk the removable-media path is tested on: it comes up on a
		# USB controller and the kernel is told that it can be taken away.
		extra="$extra -drive if=none,file=$usb_disk,$scratch,id=usbdisk"
		extra="$extra -device qemu-xhci,id=usb-xhci"
		extra="$extra -device usb-storage,bus=usb-xhci.0,drive=usbdisk,removable=on"
	fi
	if [ "$storage" = gpu ];then
		extra="$extra -device virtio-gpu-pci,xres=1024,yres=768"
	elif [ "$storage" = gpu-input ];then
		extra="$extra -device virtio-gpu-pci,xres=1024,yres=768"
		extra="$extra -device virtio-keyboard-pci -device virtio-tablet-pci"
	elif [ "$storage" = ramfb ];then
		extra="$extra -device ramfb"
	elif [ "$storage" = uas ];then
		local disk1="$LOGDIR/uas-lifecycle-0.img" disk2="$LOGDIR/uas-lifecycle-1.img"
		local disk3="$LOGDIR/uas-lifecycle-2.img"
		dd if=/dev/zero of="$disk1" bs=1M count=32 status=none
		dd if=/dev/zero of="$disk2" bs=1M count=8 status=none
		dd if=/dev/zero of="$disk3" bs=1M count=8 status=none
		extra="$extra -drive if=none,file=$disk1,$scratch,id=uas0"
		extra="$extra -drive if=none,file=$disk2,$scratch,id=uas1"
		extra="$extra -drive if=none,file=$disk3,$scratch,id=uas2"
		extra="$extra -device qemu-xhci,id=xhci"
		extra="$extra -device usb-uas,bus=xhci.0,id=uas0-usb"
		extra="$extra -device scsi-hd,bus=uas0-usb.0,drive=uas0,serial=AUX-UAS-TARGET"
		extra="$extra -device scsi-hd,bus=uas0-usb.0,drive=uas2,lun=1,serial=AUX-UAS-MULTI-LUN"
		extra="$extra -device usb-uas,bus=xhci.0,id=uas1-usb"
		extra="$extra -device scsi-hd,bus=uas1-usb.0,drive=uas1,serial=AUX-UAS-OTHER"
		qmp="$LOGDIR/uas-qmp.sock"
	elif [ "$storage" = input ];then
		extra="$extra -device virtio-keyboard-pci -device virtio-tablet-pci"
	elif [ "$storage" = net ];then
		extra="-m 512 -initrd $NET_INITRAMFS -netdev user,id=efi_net -device virtio-net-pci,netdev=efi_net"
	elif [ "$storage" = audio ];then
		extra="$extra -audiodev none,id=audio0"
		extra="$extra -device virtio-sound-pci,audiodev=audio0"
	elif [ "$storage" = nvme-io ];then
		if ! truncate -s 8M "$LOGDIR/$name.img";then
			echo "FAIL $name: cannot create the NVMe disk"
			FAILURES=$((FAILURES+1))
			return 1
		fi
		extra="$extra -drive if=none,id=nvme-io-disk,file=$LOGDIR/$name.img,$scratch"
		extra="$extra -device nvme,serial=aux-nvme-io-test,drive=nvme-io-disk"
	elif [ "$storage" = ufs-write ];then
		extra="$extra -drive if=none,file=$UFS_LU0_DISK,format=raw,id=ufslu0"
		extra="$extra -drive if=none,file=$UFS_LU1_DISK,format=raw,id=ufslu1"
		extra="$extra -drive if=none,file=$UFS_RO_DISK,format=raw,readonly=on,id=ufsro"
		extra="$extra -drive if=none,file=blkdebug:$UFS_ERR_CONF:$UFS_ERR_DISK,format=raw,id=ufserr"
		extra="$extra -drive if=none,file=blkdebug:$UFS_FULL_CONF:$UFS_FULL_DISK,format=raw,id=ufsfull"
		extra="$extra -drive if=none,file=blkdebug:$UFS_ERR2_CONF:$UFS_ERR2_DISK,format=raw,id=ufserr2"
		extra="$extra -drive if=none,file=blkdebug:$UFS_FULL2_CONF:$UFS_FULL2_DISK,format=raw,id=ufsfull2"
		extra="$extra -device ufs,id=ufs0"
		extra="$extra -device ufs-lu,bus=ufs0,drive=ufslu0,lun=0"
		extra="$extra -device ufs-lu,bus=ufs0,drive=ufslu1,lun=1"
		extra="$extra -device ufs-lu,bus=ufs0,drive=ufsro,lun=2"
		extra="$extra -device ufs-lu,bus=ufs0,drive=ufserr,lun=3"
		extra="$extra -device ufs-lu,bus=ufs0,drive=ufsfull,lun=4"
		extra="$extra -device ufs-lu,bus=ufs0,drive=ufserr2,lun=5"
		extra="$extra -device ufs-lu,bus=ufs0,drive=ufsfull2,lun=6"
	elif [ "$storage" = android-fixtures ];then
		extra="$extra -drive if=none,file=$ANDROID_FIXTURE_DISK,$scratch,id=androidfixtures"
		extra="$extra -device virtio-blk-pci,drive=androidfixtures"
	elif [ "$storage" = storage-mgmt ];then
		extra="$extra -drive if=none,file=$STORAGE_VIRTIO_DISK,$scratch,discard=unmap,id=storagevirtio"
		extra="$extra -device virtio-blk-pci,drive=storagevirtio"
		extra="$extra -drive if=none,file=$STORAGE_RO_DISK,format=raw,readonly=on,id=storagero"
		extra="$extra -device virtio-blk-pci,drive=storagero"
		extra="$extra -drive if=none,file=$STORAGE_MBR_DISK,$scratch,id=storagemgr"
		extra="$extra -device virtio-blk-pci,drive=storagemgr"
		extra="$extra -drive if=none,file=blkdebug:$STORAGE_ERR_CONF:$STORAGE_ERR_DISK,format=raw,id=storageerr"
		extra="$extra -device virtio-blk-pci,drive=storageerr"
		extra="$extra -drive if=none,file=$STORAGE_UFS_DISK,$scratch,discard=unmap,id=storageufs"
		extra="$extra -device ufs,id=ufs0"
		extra="$extra -device ufs-lu,bus=ufs0,drive=storageufs,lun=0"
	fi
	if [ "$name" = gui-app-host ];then
		extra="$extra -device virtio-tablet-pci"
	fi
	if [ "$name" = netdevice-ipv6-idle ];then
		extra="$extra -nic none"
	fi
	boot_args=$(gadget_cmdline "$args")||{
		echo "FAIL $name: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	if [ "$storage" = uas ]&&[ -n "${UAS_FAULT:-}" ];then
		boot_args="$boot_args uas_qemu_fault=$UAS_FAULT"
	fi
	[ "$name" = pkgd ]&&extra="$extra -device virtio-keyboard-pci"
	BOOT_QEMU_REASON=
	if [ "$progress" = 1 ];then
		boot_qemu_progress "$log" "$limit" "$QEMU" "${machine[@]}" -smp "$smp" \
			${memory_override:+-m "$memory_override"} \
			-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" $extra \
			-append "$boot_args" -chardev "file,id=serial0,path=$log,append=on" \
			-serial chardev:serial0
		boot_rc=$?
	else
		boot_qemu "$log" "$limit" "$qmp" "$QEMU" "${machine[@]}" -smp "$smp" \
			${memory_override:+-m "$memory_override"} \
			-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" $extra \
			-append "$boot_args" -chardev "file,id=serial0,path=$log,append=on" \
			-serial chardev:serial0 \
			${qmp:+-qmp unix:$qmp,server=on,wait=off}
		boot_rc=$?
	fi
	if [ "$boot_rc" != 0 ];then
		if [ -n "$BOOT_QEMU_REASON" ];then
			echo "FAIL $name: qemu did not complete the boot ($BOOT_QEMU_REASON)"
		else
			echo "FAIL $name: qemu did not complete the boot (status $boot_rc)"
		fi
		if grep -aqE "$FAILURE_PATTERN" "$log";then
			grep -aE "$FAILURE_PATTERN" "$log"|
				head -10|sed 's/^/      /'
		else
			tail -10 "$log" 2>/dev/null|sed 's/^/      /'
		fi
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if ! check_cmdline "$log";then
		echo "FAIL $name: running command line is not ADB-only"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if [ "$storage" = partmgr ]&&
	   ! python3 "$TOPDIR/utils/partmgr-fixture.py" check "$partmgr_prefix";then
		echo "FAIL $name: MBR disk bytes differ"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if [ "$storage" = gptshrink ]&&
	   ! python3 "$TOPDIR/utils/gptshrink-fixture.py" check "$gptshrink_prefix";then
		echo "FAIL $name: GPT shrink disk bytes differ"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if [ "$storage" = bootctrl ]&&
	   ! python3 "$TOPDIR/utils/bootctrl-fixture.py" check "$prefix" "$mode";then
		echo "FAIL $name: GPT disk bytes differ"
		FAILURES=$((FAILURES+1))
		return 1
	fi

	local problems suites bad_suites zero_suites warnings expected_sleep_warnings
	local expected_task_ref_warnings
	# Fatal faults, kernel warnings and exhausted page-table sources fail the
	# run outright. A warning means a kernel invariant was broken even when the
	# boot found enough remaining state to continue.
	problems=$(grep -cE \
		'PANIC|Unhandled CPU Exception|recursive exception|Alloc mmu table failed' \
		"$log")
	warnings=$(grep -c 'Unexpected kernel behavior' "$log")
	if expected_sleep_warnings=$(expected_atomic_sleep_warnings "$log");then
		warnings=$((warnings-expected_sleep_warnings))
	else
		# Missing, misplaced, or unexpected detector output is itself a failure.
		warnings=$((warnings+1))
	fi
	if [ "$name" = task-ref-warn ];then
		if expected_task_ref_warnings=$(expected_task_ref_warn_warnings "$log");then
			warnings=$((warnings-expected_task_ref_warnings))
		else
			warnings=$((warnings+1))
		fi
	fi
	# any suite reporting a non zero failure count fails it too
	bad_suites=$(grep -cE 'self test done: [0-9]+ passed, [1-9][0-9]* failed' "$log")
	bad_suites=$((bad_suites+$(grep -cE '(^|[^[:alnum:]_])FAIL:' "$log")))
	# an empty suite did not exercise anything, even when it reports no failure
	zero_suites=$(grep -cE \
		'(self test done|ktest|memory test done): 0( suites)? passed, [0-9]+ failed' \
		"$log")
	# and the memtester reports its own totals in its own words
	bad_suites=$((bad_suites+$(grep -cE 'memory test done: [0-9]+ passed, [1-9][0-9]* failed' "$log")))
	bad_suites=$((bad_suites+$(grep -cE 'memory test done: .*, [1-9][0-9]* bad words' "$log")))
	suites=$(grep -c 'self test done' "$log")

	if [ "$problems" != 0 ]||[ "$bad_suites" != 0 ]||
		[ "$zero_suites" != 0 ]||[ "$warnings" != 0 ];then
		echo "FAIL $name (smp=$cpus initrd=$initrd)"
		grep -E "$FAILURE_PATTERN" "$log"|
			head -10|sed 's/^/      /'
		FAILURES=$((FAILURES+1))
		return 1
	fi
	# a boot that produced no output at all did not get far enough to judge
	if [ ! -s "$log" ];then
		echo "FAIL $name: no output"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	record_case_log "$name" "$log"
	record_group_case "$name"
	EXECUTED_CASES+=("$name")
	if ! grep -aq 'Powering off' "$log";then
		echo "FAIL $name: did not reach poweroff"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if [ "$cpus" -gt 1 ]&&
	! grep -aq "started $((cpus-1))/$((cpus-1)) secondary cpus" "$log";then
		echo "FAIL $name: not all $cpus CPUs came online"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   $name (smp=$cpus initrd=$initrd, $suites kernel suites)"
	[ "$QUIET" = 1 ]||grep -hoE \
		-e '(memory management|filesystem|scheduler) self test done: [0-9]+ passed, [0-9]+ failed|ktest: [0-9]+ passed, [0-9]+ failed' \
		-e 'kernel memory test done: [0-9]+ passed, [0-9]+ failed, [0-9]+ bad words' \
		"$log"|sed 's/^/         /'
	return 0
}

run_fat_crash_case(){
	local log="$LOGDIR/fat-crash.log" dtb="$LOGDIR/dtb-fat-crash.dtb"
	local crash="$LOGDIR/fat-crash.img" pid found=0 boot_args i
	register_case "fat-crash"
	group_selected fat||return 0
	TESTS=$((TESTS+1))
	if ! cp --reflink=auto "$FAT_DISK" "$crash";then
		echo "FAIL fat-crash: cannot copy the FAT regression disk"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if ! make_dtb 1 "$dtb";then
		echo "FAIL fat-crash: cannot build a device tree"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	boot_args=$(gadget_cmdline "loglevel=6 poweroff_after_test ktest_only=fat-crash")||{
		echo "FAIL fat-crash: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	truncate -s 1M "$LOGDIR/fat-pad-a.img" "$LOGDIR/fat-pad-b.img"
	"$QEMU" "${MACHINE[@]}" -smp 1 -m 512 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$BUILD_DIR/test-initramfs.cpio" \
		-drive if=none,file="$crash",format=raw,id=fatdisk \
		-device virtio-blk-pci,drive=fatdisk \
		-drive if=none,file="$LOGDIR/fat-pad-a.img",format=raw,id=fatpada \
		-device virtio-blk-pci,drive=fatpada \
		-drive if=none,file="$LOGDIR/fat-pad-b.img",format=raw,id=fatpadb \
		-device virtio-blk-pci,drive=fatpadb \
		-append "$boot_args" -serial "file:$log" >"$LOGDIR/fat-crash-qemu.log" 2>&1 &
	pid=$!
	for i in $(seq 1 3000);do
		grep -aq 'ktest: fat crash writer ready' "$log" 2>/dev/null&&{
			found=1
			break
		}
		kill -0 "$pid" 2>/dev/null||break
		sleep 0.1
	done
	sleep 1
	kill -KILL "$pid" 2>/dev/null||true
	wait "$pid" 2>/dev/null||true
	if [ "$found" != 1 ]||grep -aqE \
		'PANIC|Unhandled CPU Exception|Alloc mmu table failed' "$log";then
		echo "FAIL fat-crash: the interrupted writer did not reach its durable marker"
		tail -20 "$log" 2>/dev/null|sed 's/^/      /'
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if ! python3 "$TOPDIR/utils/fat-test-image.py" verify-crash "$crash" \
		>"$LOGDIR/fat-crash-fsck.log" 2>&1;then
		echo "FAIL fat-crash: the interrupted image is structurally damaged"
		tail -20 "$LOGDIR/fat-crash-fsck.log"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   fat-crash: hard stop leaves the dirty bit and an fsck-clean chain"
	run_case "fat-recover" 1 yes \
		"loglevel=6 poweroff_after_test ktest_only=fat-recover" fat-pad
	TESTS=$((TESTS+1))
	if grep -qE 'FAT crash recovery: [1-9][0-9]* passed, 0 failed' \
		"$LOGDIR/fat-recover.log";then
		say "  ok   fat-recover: the dirty volume mounts, reads and clears its file"
	else
		echo "FAIL fat-recover: the dirty volume did not recover"
		tail -20 "$LOGDIR/fat-recover.log" 2>/dev/null|sed 's/^/      /'
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if python3 "$TOPDIR/utils/fat-test-image.py" verify-recovered "$crash" \
		>"$LOGDIR/fat-recover-fsck.log" 2>&1;then
		say "  ok   fat-recover: fsck is clean and the dirty bit was cleared"
	else
		echo "FAIL fat-recover: fsck or dirty-bit verification failed"
		tail -20 "$LOGDIR/fat-recover-fsck.log"
		FAILURES=$((FAILURES+1))
	fi
}

run_fat_crash_matrix_case(){
	local log="$LOGDIR/fat-crash-matrix.log"
	register_case "fat-crash-matrix"
	group_selected fat||group_selected fat-crash-matrix||return 0
	[ "${CONFIG_FULL_SELFTEST:-n}" = y ]||return 0
	if [ -n "$FAT_CRASH_SKIP" ];then
		record_group_case "fat-crash-matrix"
		say "  skip fat-crash-matrix: sfdisk is not installed"
		return 0
	fi
	if [ -z "$FAT_CRASH_COUNT" ];then
		echo "FAIL fat-crash-matrix: crash matrix image was not created"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	run_case "fat-crash-matrix" 1 yes \
		"loglevel=6 driver_selftest=fat-crash-matrix kernel_only_test fat_crash_count=$FAT_CRASH_COUNT" \
		fat-matrix
	TESTS=$((TESTS+1))
	if ! grep -aqF "FAT crash matrix: $FAT_CRASH_COUNT partitions, 0 failed" "$log";then
		echo "FAIL fat-crash-matrix: guest did not complete every crash partition"
		tail -20 "$log" 2>/dev/null|sed 's/^/      /'
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if ! python3 "$TOPDIR/utils/fat-test-image.py" verify-crash-matrix \
		"$FAT_CRASH_PREFIX" >"$LOGDIR/fat-crash-matrix-fsck.log" 2>&1;then
		echo "FAIL fat-crash-matrix: host fsck or data verification failed"
		tail -30 "$LOGDIR/fat-crash-matrix-fsck.log"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   fat-crash-matrix: $FAT_CRASH_COUNT partitions recovered with clean fsck"
}

run_backtrace_case(){
	local log="$LOGDIR/backtrace.log" dtb="$LOGDIR/dtb-backtrace.dtb" reason
	local pid size last_size=-1 stalled=0 elapsed=0 done=0
	local stall=150 limit=120
	local args="loglevel=6 driver_selftest=backtrace exception_backtrace_test"
	local boot_args
	args="$args kernel_only_test panic=-1"
	boot_args=$(gadget_cmdline "$args")||{
		echo "FAIL backtrace: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return
	}
	TESTS=$((TESTS+1))
	record_case_log "backtrace" "$LOGDIR/backtrace.log"
	record_group_case "backtrace"
	if ! make_dtb 1 "$dtb";then
		echo "FAIL backtrace: cannot build a device tree"
		FAILURES=$((FAILURES+1))
		return
	fi
	# Follow the serial log to the panic that completes the backtrace instead
	# of waiting for QEMU to exit. A loaded host can delay the reboot after
	# the frames are printed. The measured guest path is about 1.2 s, so 30 s
	# without output is a stall and 120 s is the loop's absolute backstop.
	# timeout keeps QEMU bounded when the runner itself is interrupted.
	timeout --foreground -k 5 "$((limit+10))" "$QEMU" "${MACHINE[@]}" -smp 1 -m 256 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-append "$boot_args" \
		-serial "file:$log" >"$LOGDIR/backtrace-qemu.log" 2>&1 &
	pid=$!
	while kill -0 "$pid" 2>/dev/null;do
		grep -aq 'PANIC: Unhandled CPU Exception' "$log" 2>/dev/null&&{
			done=1
			break
		}
		size=$(stat -c %s "$log" 2>/dev/null||echo 0)
		if [ "$size" = "$last_size" ];then
			stalled=$((stalled+1))
		else
			last_size=$size
			stalled=0
		fi
		[ "$stalled" -ge "$stall" ]&&break
		elapsed=$((elapsed+1))
		[ "$elapsed" -ge "$((limit*5))" ]&&break
		sleep 0.2
	done
	kill -0 "$pid" 2>/dev/null&&kill -TERM "$pid" 2>/dev/null
	wait "$pid" 2>/dev/null
	grep -aq 'PANIC: Unhandled CPU Exception' "$log" 2>/dev/null&&done=1
	if [ "$done" = 0 ];then
		echo "FAIL backtrace: qemu did not reach the deliberate abort"
		FAILURES=$((FAILURES+1))
		return
	fi
	if ! check_cmdline "$log"||! awk '
		/Catch unhandled exception in kernel/{fatal=1}
		fatal&&/Stack backtrace:/{trace=1}
		trace&&/#0 ELR .*backtrace_test_fault/{if(order==0)order=1;next}
		trace&&/#1 LR .*backtrace_test_middle/{if(order==1)order=2;next}
		trace&&/#2 .*backtrace_test_outer/{if(order==2)order=3;next}
		trace&&/Backtrace stopped: /{stop=1}
		/recursive exception/{bad=1}
		END{exit !(fatal&&order==3&&stop&&!bad)}
	' "$log"||! grep -aqE 'backtrace self test done: [1-9][0-9]* passed, 0 failed' "$log"||
		! grep -aqE 'Unhandled CPU Exception|Catch unhandled exception in kernel' "$log";then
		echo "FAIL backtrace: missing ordered exception frames or self test results"
		FAILURES=$((FAILURES+1))
		return
	fi
	for reason in "frame limit" "frame pointer did not increase" \
		"unaligned frame pointer" "frame outside current stack" "unknown stack bounds";do
		if ! grep -aq "Backtrace stopped: $reason" "$log";then
			echo "FAIL backtrace: missing stop reason: $reason"
			FAILURES=$((FAILURES+1))
			return
		fi
	done
	say "  ok   backtrace: data abort prints ELR, LR and callers in order"
}

run_early_panic_case(){
	local log="$LOGDIR/early-panic.log" dtb="$LOGDIR/dtb-early-panic.dtb"
	local args="loglevel=6 panic=1 panic_early_test bootserial=serial0"
	local boot_args
	register_case "early-panic"
	group_runs_case "early-panic"||return 0
	TESTS=$((TESTS+1))
	record_case_log "early-panic" "$LOGDIR/early-panic.log"
	record_group_case "early-panic"
	if ! make_dtb 1 "$dtb";then
		echo "FAIL early-panic: cannot build a device tree"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	boot_args=$(gadget_cmdline "$args")||{
		echo "FAIL early-panic: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	# With -no-reboot QEMU exits when the guest's PSCI reset takes effect.
	# That event, not a quiet serial log, says the fallback ran even if the
	# final reset line was still in flight. The normal full-boot limit only
	# guards a guest that never asks for its reset.
	run_background timeout --foreground -k 5 "$FULL_BOOT_LIMIT" "$QEMU" "${MACHINE[@]}" -smp 1 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-append "$boot_args" -serial "file:$log" >/dev/null 2>&1
	local panic_pid=$! rc panic_size last_size=-1 stalled=0
	while kill -0 "$panic_pid" 2>/dev/null;do
		grep -aq 'kernel boot completed' "$log" 2>/dev/null&&break
		panic_size=$(stat -c %s "$log" 2>/dev/null||echo 0)
		if [ "$panic_size" = "$last_size" ];then
			stalled=$((stalled+1))
		else
			last_size=$panic_size
			stalled=0
		fi
		[ "$stalled" -ge 150 ]&&break
		sleep 0.2
	done
	kill -0 "$panic_pid" 2>/dev/null&&kill -TERM "$panic_pid" 2>/dev/null
	wait "$panic_pid" 2>/dev/null
	rc=$?
	if
		[ "$rc" != 0 ]||
	! grep -aq 'PANIC: deliberate early panic test' "$log"||
	! grep -aq 'no clocksource, reboot in 1 seconds on the architecture counter' "$log"||
	grep -aq 'kernel boot completed' "$log";then
		echo "FAIL early-panic: the raw counter or PSCI reset fallback did not run (rc=$rc)"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   early-panic (raw counter delay and guest reset completion)"
}

# A kexec handover whose bitmap AuxOS cannot trust must stop the boot.
run_kexec_unusable_panic_case(){
	local mode=$1 reason=$2 what=$3 name="kexec-unusable-$1"
	local log="$LOGDIR/$name.log" dtb="$LOGDIR/dtb-$name.dtb" boot_args rc
	register_case "$name"
	group_runs_case "$name"||return 0
	TESTS=$((TESTS+1))
	record_case_log "$name" "$log"
	record_group_case "$name"
	if ! make_dtb 1 "$dtb" "${MACHINE[@]}" -m 2048||
	   ! python3 "$TOPDIR/utils/kexec-unusable-fixture.py" "$mode" "$dtb" \
		"$BUILD_DIR/kernel.kern" "$BUILD_DIR/test-initramfs.cpio";then
		echo "FAIL $name: cannot prepare the kexec handover fixture"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	boot_args=$(gadget_cmdline "loglevel=6 panic=1 bootserial=serial0")||{
		echo "FAIL $name: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	# -no-reboot: QEMU exits when the panic's reset takes effect
	timeout --foreground -k 5 120 "$QEMU" "${MACHINE[@]}" -m 2048 -smp 1 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-append "$boot_args" -serial "file:$log" >/dev/null 2>&1
	rc=$?
	if [ "$rc" != 0 ]||
	   ! grep -aq "PANIC: kexec handover without a usable unusable-memory bitmap ($reason)" "$log"||
	   grep -aq 'kernel boot completed' "$log";then
		echo "FAIL $name: the boot did not stop on the handover's bitmap (rc=$rc)"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   $name: $what"
}

# A thread that uses up its stack must say so and end the system, not hang it.
run_stack_overflow_case(){
	local name=stack-overflow log="$LOGDIR/stack-overflow.log" dtb="$LOGDIR/dtb-stack-overflow.dtb" boot_args rc
	register_case "$name"
	group_runs_case "$name"||return 0
	TESTS=$((TESTS+1))
	record_case_log "$name" "$log"
	record_group_case "$name"
	if ! make_dtb 2 "$dtb" "${MACHINE[@]}" -m 512||
	   ! boot_args=$(gadget_cmdline "loglevel=6 panic=1 driver_selftest=stack-overflow kernel_only_test bootserial=serial0");then
		echo "FAIL $name: cannot prepare the boot"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	# -no-reboot: QEMU exits when the panic's reset takes effect
	timeout --foreground -k 5 240 "$QEMU" "${MACHINE[@]}" -m 512 -smp 2 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-append "$boot_args" -serial "file:$log" >/dev/null 2>&1
	rc=$?
	if [ "$rc" != 0 ]||
	   ! grep -aq 'Kernel stack of task [0-9]* (stack-overflow) is used up' "$log"||
	   ! grep -aq 'Stack backtrace:' "$log"||
	   ! grep -aq 'PANIC: kernel stack overflow in task [0-9]* (stack-overflow)' "$log"||
	   grep -aq 'recursive exception\|kernel-only tests finished' "$log";then
		echo "FAIL $name: a used up kernel stack did not end in a panic that names it (rc=$rc)"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   $name: a used up kernel stack is reported, traced back and ends in a panic"
}

# An exact no-map request with no usable page must panic before the kernel
# finishes booting; continuing would return the requested range to the RAM pool.
run_nomap_failure_case(){
	local name=nomap-failure-smp1
	local log="$LOGDIR/nomap-failure-smp1.log"
	local dtb="$LOGDIR/dtb-nomap-failure-smp1.dtb" boot_args pid
	local panic_seen=0 allocation_continued=0 completed=0
	register_case "$name"
	group_runs_case "$name"||return 0
	TESTS=$((TESTS+1))
	record_case_log "$name" "$log"
	record_group_case "$name"
	if ! make_dtb 1 "$dtb" "${MACHINE[@]}" -m 3072||
	   ! sh "$TOPDIR/utils/reserved-memory-fixture.sh" "$dtb"||
	   ! sh "$TOPDIR/utils/reserved-memory-failure-fixture.sh" "$dtb" no-map;then
		echo "FAIL $name: cannot prepare the unavailable no-map range"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	boot_args=$(gadget_cmdline "loglevel=6 panic=-1 bootserial=serial0")||{
		echo "FAIL $name: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	run_background "$QEMU" "${MACHINE[@]}" -m 3072 -smp 1 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-append "$boot_args" -serial "file:$log" >/dev/null 2>&1
	pid=$!
	for _ in $(seq 1 600);do
		if grep -aq 'PANIC: PCI DMA not stopped: earlier physical memory reservation failed' "$log" 2>/dev/null;then
			panic_seen=1
			break
		fi
		if grep -aq 'no free range for dynamic reserved memory' "$log" 2>/dev/null;then
			allocation_continued=1
			break
		fi
		if grep -aq 'kernel boot completed' "$log" 2>/dev/null;then
			completed=1
			break
		fi
		kill -0 "$pid" 2>/dev/null||break
		sleep 0.2
	done
	kill -0 "$pid" 2>/dev/null&&stop_qemu "$pid"
	if [ "$panic_seen" != 1 ]||[ "$completed" = 1 ]||[ "$allocation_continued" = 1 ];then
		echo "FAIL $name: boot did not stop on the unallocatable no-map request"
		tail -20 "$log" 2>/dev/null|sed 's/^/      /'
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   $name: an unallocatable no-map reservation stops boot"
}

run_alloc_ranges_failure_case(){
	local name=alloc-ranges-failure-smp1
	local log="$LOGDIR/$name.log" dtb="$LOGDIR/dtb-$name.dtb" boot_args pid
	local warning_seen=0 panic_seen=0 completed=0
	register_case "$name"
	group_runs_case "$name"||return 0
	TESTS=$((TESTS+1))
	record_case_log "$name" "$log"
	record_group_case "$name"
	if ! make_dtb 1 "$dtb" "${MACHINE[@]}" -m 3072||
	   ! sh "$TOPDIR/utils/reserved-memory-fixture.sh" "$dtb"||
	   ! sh "$TOPDIR/utils/reserved-memory-failure-fixture.sh" "$dtb";then
		echo "FAIL $name: cannot prepare the unavailable ordinary range"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	boot_args=$(gadget_cmdline "loglevel=6 panic=-1 bootserial=serial0")||{
		echo "FAIL $name: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	run_background "$QEMU" "${MACHINE[@]}" -m 3072 -smp 1 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-append "$boot_args" -serial "file:$log" >/dev/null 2>&1
	pid=$!
	for _ in $(seq 1 600);do
		grep -aqE 'PANIC:|kernel boot completed' "$log" 2>/dev/null&&break
		kill -0 "$pid" 2>/dev/null||break
		sleep 0.2
	done
	kill -0 "$pid" 2>/dev/null&&stop_qemu "$pid"
	# Judge the finished log: QEMU may write its last lines between two checks.
	grep -aq 'WARN: mm-fdt: no free range for dynamic reserved memory' "$log" 2>/dev/null&&warning_seen=1
	grep -aq 'PANIC:' "$log" 2>/dev/null&&panic_seen=1
	grep -aq 'kernel boot completed' "$log" 2>/dev/null&&completed=1
	if [ "$warning_seen" != 1 ]||[ "$panic_seen" = 1 ]||[ "$completed" != 1 ];then
		echo "FAIL $name: an ordinary alloc-ranges failure did not warn and continue"
		tail -20 "$log" 2>/dev/null|sed 's/^/      /'
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   $name: an ordinary alloc-ranges failure warns and continues boot"
}

run_panic_busy_case(){
	local log="$LOGDIR/panic-busy.log" dtb="$LOGDIR/dtb-panic-busy.dtb"
	local args="loglevel=6 panic=-1 reboot_busy_test bootserial=serial0"
	local reset_marker='reboot notifier registry busy, requesting an architecture reset'
	local boot_args
	register_case "panic-busy"
	group_runs_case "panic-busy"||return 0
	TESTS=$((TESTS+1))
	record_case_log "panic-busy" "$log"
	record_group_case "panic-busy"
	if ! make_dtb 1 "$dtb" "${MACHINE[@]}" -m 512;then
		echo "FAIL panic-busy: cannot build a device tree"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	boot_args=$(gadget_cmdline "$args")||{
		echo "FAIL panic-busy: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	"$QEMU" "${MACHINE[@]}" -smp 1 -m 512 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-append "$boot_args" -serial "file:$log" >/dev/null 2>&1 &
	local panic_pid=$! panic_size last_size=-1 stalled=0
	while kill -0 "$panic_pid" 2>/dev/null;do
		grep -aq "$reset_marker" "$log" 2>/dev/null&&break
		grep -aq 'kernel boot completed' "$log" 2>/dev/null&&break
		panic_size=$(stat -c %s "$log" 2>/dev/null||echo 0)
		if [ "$panic_size" = "$last_size" ];then
			stalled=$((stalled+1))
		else
			last_size=$panic_size
			stalled=0
		fi
		[ "$stalled" -ge 150 ]&&break
		sleep 0.2
	done
	kill -0 "$panic_pid" 2>/dev/null&&kill -TERM "$panic_pid" 2>/dev/null
	wait "$panic_pid" 2>/dev/null
	if
	! grep -aq 'PANIC: deliberate notifier busy panic test' "$log"||
	! grep -aq 'holding notifier registry for the panic test' "$log"||
	! grep -aq "$reset_marker" "$log"||
	! grep -aq 'request PSCI SYSTEM_RESET via hvc' "$log"||
	grep -aq 'kernel boot completed' "$log";then
		echo "FAIL panic-busy: the held registry did not reach firmware reset"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   panic-busy (held notifier registry reaches firmware reset)"
}

run_charger_mode_case(){
	local name=charger-mode log="$LOGDIR/charger-mode.log" dtb="$LOGDIR/charger-mode.dtb"
	register_case "$name"
	group_runs_case "$name"||return 0
	TESTS=$((TESTS+1))
	record_case_log "$name" "$log"
	record_group_case "$name"
	# The production charger target persists. A normal boot deadline ends the guest.
	if ! make_dtb 1 "$dtb" "${MACHINE[@]}" -m 512 ||
	   ! timeout 120 "$QEMU" "${MACHINE[@]}" -smp 1 -m 512 -dtb "$dtb" \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "androidboot.mode=charger loglevel=6 reboot_timeout=30" \
		-serial "file:$log" >"$LOGDIR/charger-mode-qemu.log" 2>&1 ||
	   ! grep -aq 'charger target started' "$log" ||
	   ! grep -aq '30 seconds since boot elapsed' "$log" ||
	   grep -aqE 'init: starting|desktop-session: started|PANIC:' "$log";then
		echo "FAIL charger-mode: charger target must run alone until reset"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   charger-mode (charger target active, no normal init or desktop)"
	local event prefix args="androidboot.mode=charger loglevel=6 driver_selftest=charger-events"
	for event in key key-normal alarm unplug battery thermal;do
		prefix="$LOGDIR/charger-mode-$event"
		record_case_log "charger-mode-$event" "$prefix.log"
		TESTS=$((TESTS+1))
		if ! python3 "$TOPDIR/utils/test-charger-events.py" "$event" "$prefix" \
			"$QEMU" "${MACHINE[@]}" -smp 1 -m 512 -dtb "$dtb" \
			-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
			-append "$args charger_event=$event";then
			echo "FAIL charger-mode-$event"
			FAILURES=$((FAILURES+1))
		fi
	done
}

run_reboot_no_action_case(){
	local log="$LOGDIR/reboot-no-action.log" dtb="$LOGDIR/dtb-reboot-no-action.dtb"
	local args="loglevel=6 reboot_no_action_test kernel_only_test"
	local boot_args
	register_case "reboot-no-action"
	group_runs_case "reboot-no-action"||return 0
	TESTS=$((TESTS+1))
	record_case_log "reboot-no-action" "$LOGDIR/reboot-no-action.log"
	record_group_case "reboot-no-action"
	if ! make_dtb 1 "$dtb" "${MACHINE[@]}" -m 512;then
		echo "FAIL reboot-no-action: cannot build a device tree"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	boot_args=$(gadget_cmdline "$args")||{
		echo "FAIL reboot-no-action: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	if ! timeout 30 "$QEMU" "${MACHINE[@]}" -smp 1 -m 512 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "$boot_args" -serial "file:$log" >/dev/null 2>&1||
	! check_cmdline "$log"||
	! grep -aq 'Rebooting\.\.\.' "$log"||
	! grep -aq 'no reboot handler ran, requesting an architecture reset' "$log"||
	grep -aq 'tests finished, powering off' "$log";then
		echo "FAIL reboot-no-action: the non-panic fallback returned or did not reset"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   reboot-no-action (architecture fallback never returns)"
}

# Each child writes an atomic completion status file. Bash reaps the child;
# the case ID and status file identify the result.
CASE_PENDING=()
CASE_ORDER=()
CASE_SEQUENCE=0
declare -A CASE_PIDS=() CASE_RESULTS=() CASE_STATUS=() CASE_NAMES=()
declare -A CASE_STATUS_FILE=()
remove_pending_case(){
	local target="$1" id pending=()
	for id in "${CASE_PENDING[@]}";do
		[ "$id" = "$target" ]||pending+=("$id")
	done
	CASE_PENDING=("${pending[@]}")
}
abort_cases(){
	local id pid live
	live=$'\n'"$(jobs -pr;jobs -ps)"$'\n'
	for id in "${CASE_PENDING[@]}";do
		pid="${CASE_PIDS[$id]}"
		echo "FAIL ${CASE_NAMES[$id]}: waiting for case completion event; last id=$id pid=$pid event=missing"
		case "$live" in
			*$'\n'"$pid"$'\n'*)kill -KILL -- "-$pid" 2>/dev/null||true;;
		esac
		wait "$pid" 2>/dev/null||true
	done
	CASE_PENDING=()
	exit 1
}
reap_case(){
	local deadline=$((SECONDS+${RUN_TESTS_REAP_LIMIT:-1800})) status id status_file
	while [ "${#CASE_PENDING[@]}" -gt 0 ];do
		local reaped=0 live wait_status
		live=$'\n'"$(jobs -pr;jobs -ps)"$'\n'
		for id in "${CASE_PENDING[@]}";do
			status_file="${CASE_STATUS_FILE[$id]}"
			status_file=$(readlink -f "$status_file")
			if [ -s "$status_file" ];then
				while case "$live" in *$'\n'"${CASE_PIDS[$id]}"$'\n'*)true;; *)false;; esac;do
					[ "$SECONDS" -lt "$deadline" ]||abort_cases
					sleep 0.1
					live=$'\n'"$(jobs -pr;jobs -ps)"$'\n'
				done
				status=$(cat "$status_file")
				case "$status" in ''|*[!0-9]*)abort_cases;; esac
				[ "$status" -le 255 ]||abort_cases
				wait "${CASE_PIDS[$id]}" 2>/dev/null||status=1
				CASE_STATUS[$id]="$status"
				remove_pending_case "$id"
				reaped=1
			else
				if ! case "$live" in *$'\n'"${CASE_PIDS[$id]}"$'\n'*)true;; *)false;; esac;then
					wait_status=0
					wait "${CASE_PIDS[$id]}" 2>/dev/null||wait_status=$?
					if [ -s "$status_file" ];then
						status=$(cat "$status_file")
						case "$status" in ''|*[!0-9]*)abort_cases;; esac
						[ "$status" -le 255 ]||abort_cases
						[ "$wait_status" -eq 0 ]||status=1
					else
						status=1
						printf '%s\n' "$status" >"$status_file"
					fi
					CASE_STATUS[$id]="$status"
					remove_pending_case "$id"
					reaped=1
				fi
			fi
		done
		[ "$reaped" -eq 0 ]||return 0
		[ "$SECONDS" -lt "$deadline" ]||abort_cases
		sleep 0.1
	done
}

flush_cases(){
	local id
	while [ "${#CASE_PENDING[@]}" -gt 0 ];do reap_case;done
	for id in "${CASE_ORDER[@]}";do
		TESTS=$((TESTS+1))
		cat "${CASE_RESULTS[$id]}"
		[ "${CASE_STATUS[$id]}" = 0 ]||FAILURES=$((FAILURES+1))
		record_case_log "${CASE_NAMES[$id]}" "$LOGDIR/${CASE_NAMES[$id]}.log"
		record_group_case "${CASE_NAMES[$id]}"
		EXECUTED_CASES+=("${CASE_NAMES[$id]}")
	done
	CASE_ORDER=()
	CASE_PIDS=()
	CASE_STATUS_FILE=()
	CASE_RESULTS=()
	CASE_STATUS=()
	CASE_NAMES=()
}

finish_queued_case(){
	local status=$? watchdog="$1"
	kill "$watchdog" 2>/dev/null||true
	wait "$watchdog" 2>/dev/null||true
	return "$status"
}

queue_case(){
	local name="$1" result output pid id status_file status watchdog
	local case_pid runner_pid=$$
	register_case "$name"
	group_runs_case "$name"||return 0
	if [ "$JOBS" = 1 ];then
		run_case "$@"
		return
	fi
	CASE_SEQUENCE=$((CASE_SEQUENCE+1))
	id="$CASE_SEQUENCE"
	result="$LOGDIR/result-$id-$name"
	output="$LOGDIR/output-$id-$name"
	status_file="$LOGDIR/status-$id-$name"
	# Each child owns a process group, including its timeout/QEMU descendants.
	set -m
	(
		set +m
		case_pid=$BASHPID
		python3 "$TOPDIR/utils/run-tests-isolate.py" --watch-parent \
			"$runner_pid" "$case_pid" &
		watchdog=$!
		trap 'finish_queued_case "$watchdog"' EXIT
		run_case "$@" >"$result" 2>&1
		status=$?
		printf '%s\n' "$status" >"$status_file"
	)&
	pid=$!
	set +m
	CASE_PIDS[$id]="$pid"
	CASE_STATUS_FILE[$id]="$status_file"
	CASE_PENDING+=("$id")
	CASE_ORDER+=("$id")
	CASE_RESULTS[$id]="$result"
	CASE_STATUS[$id]=""
	CASE_NAMES[$id]="$name"
	[ "${#CASE_PENDING[@]}" -lt "$JOBS" ]||reap_case
}

# Assert that a specific line appears in a log, for behaviour that is not
# expressed as a self test counter.
expect_in(){
	local name="$1" log="$2" pattern="$3" what="$4"
	register_case "$name"
	group_runs_case "$name"||return 0
	log=$(expected_log "$name" "$log")
	record_case_log "$name" "$log"
	record_group_case "$name"
	TESTS=$((TESTS+1))
	if [ ! -s "$log" ];then
		echo "FAIL $name: missing log $log"
		FAILURES=$((FAILURES+1))
	elif grep -qE "$pattern" "$log";then
		say "  ok   $name: $what"
	else
		echo "FAIL $name: $what"
		FAILURES=$((FAILURES+1))
	fi
}

expect_literal(){
	local name="$1" log="$2" pattern="$3" what="$4"
	register_case "$name"
	group_runs_case "$name"||return 0
	log=$(expected_log "$name" "$log")
	TESTS=$((TESTS+1))
	if grep -qF "$pattern" "$log";then
		say "  ok   $name: $what"
	else
		echo "FAIL $name: $what"
		FAILURES=$((FAILURES+1))
	fi
}

fat_check_host_image(){
	local image="$1" log="$2"
	TESTS=$((TESTS+1))
	if [ ! -f "$image" ];then
		echo "FAIL fat: missing host verification image $image"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	if ! python3 "$TOPDIR/utils/fat-test-image.py" verify "$image" \
		>"$log" 2>&1;then
		echo "FAIL fat: host fsck or content verification failed"
		tail -30 "$log"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	say "  ok   FAT images pass host fsck and content verification"
	return 0
}

expect_count(){
	local name="$1" log="$2" expected="$3" pattern="$4" what="$5" count
	register_case "$name"
	group_runs_case "$name"||return 0
	log=$(expected_log "$name" "$log")
	record_case_log "$name" "$log"
	record_group_case "$name"
	TESTS=$((TESTS+1))
	if [ ! -s "$log" ];then
		echo "FAIL $name: missing log"
		FAILURES=$((FAILURES+1))
		return
	fi
	count=$(grep -cE "$pattern" "$log")
	if [ "$count" = "$expected" ];then
		say "  ok   $name: $what"
	else
		echo "FAIL $name: $what (expected $expected, found $count)"
		FAILURES=$((FAILURES+1))
	fi
}

# ---------------------------------------------------------------- uefi boot
#
# The same image booted the other way round: as a PE application started by
# firmware rather than by qemu's -kernel. The image carries both headers, so
# this is the same file, only entered through efi_post_entry.
#
# EDK2 for the virt machine describes the hardware with ACPI and publishes no
# device tree at all, so the loader picks one up from the volume it booted
# from, along with the initramfs and its command line.
UEFI_CODE="${UEFI_CODE:-/usr/share/AAVMF/AAVMF_CODE.fd}"
UEFI_VARS="${UEFI_VARS:-/usr/share/AAVMF/AAVMF_VARS.fd}"

run_uefi_case(){
	local name="$1" args="$2" cpus="${3:-1}"
	local log="$LOGDIR/$name.log" esp="$LOGDIR/esp-$name"
	register_case "$name"
	group_runs_case "$name"||return 0
	record_group_case "$name"
	TESTS=$((TESTS+1))
	if [ ! -f "$UEFI_CODE" ]||[ ! -f "$UEFI_VARS" ];then
		say "  skip $name: no uefi firmware installed"
		TESTS=$((TESTS-1))
		return
	fi
	record_case_log "$name" "$log"
	mkdir -p "$esp/EFI/BOOT"
	cp "$BUILD_DIR/kernel.kern" "$esp/EFI/BOOT/BOOTAA64.EFI"
	cp "$BUILD_DIR/test-initramfs.cpio" "$esp/initramfs.cpio"
	if ! gadget_cmdline "$args" > "$esp/cmdline.txt";then
		echo "FAIL $name: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return
	fi
	cp "$UEFI_VARS" "$LOGDIR/vars-$name.fd"
	# The firmware boots without a device tree, so ship the machine's own.
	# Generate it with the same pflash setup as the real boot: QEMU omits
	# firmware-owned devices (notably the PL061 power-button GPIO) in that
	# configuration.
	"$QEMU" "${MACHINE[@]}" -smp "$cpus" -m 512 -machine dumpdtb="$esp/dtb.dtb" \
		-drive if=pflash,format=raw,unit=0,file="$UEFI_CODE",readonly=on \
		-drive if=pflash,format=raw,unit=1,file="$LOGDIR/vars-$name.fd" \
		>/dev/null 2>&1
	env -u QEMU_CPU dtc -I dtb -O dtb -o "$esp/dtb.dtb" "$esp/dtb.dtb" 2>/dev/null
	if ! TMPDIR="$LOGDIR" timeout 300 "$QEMU" "${MACHINE[@]}" -smp "$cpus" -m 512 \
		-drive if=pflash,format=raw,unit=0,file="$UEFI_CODE",readonly=on \
		-drive if=pflash,format=raw,unit=1,file="$LOGDIR/vars-$name.fd" \
		-drive file=fat:rw:"$esp",format=raw,media=disk \
		-serial "file:$log" >/dev/null 2>&1;then
		echo "FAIL $name: qemu did not complete the UEFI boot"
		FAILURES=$((FAILURES+1))
		return
	fi
	if ! check_cmdline "$log";then
		echo "FAIL $name: running command line is not ADB-only"
		FAILURES=$((FAILURES+1))
		return
	fi

	local problems bad_suites zero_suites warnings
	problems=$(grep -acE \
		'PANIC|Unhandled CPU Exception|recursive exception|Alloc mmu table failed' \
		"$log")
	warnings=$(grep -ac 'Unexpected kernel behavior' "$log")
	if expected_sleep_warnings=$(expected_atomic_sleep_warnings "$log");then
		warnings=$((warnings-expected_sleep_warnings))
	else
		warnings=$((warnings+1))
	fi
	bad_suites=$(grep -acE 'self test done: [0-9]+ passed, [1-9][0-9]* failed' "$log")
	bad_suites=$((bad_suites+$(grep -acE "$FAILURE_LABEL_PATTERN" "$log")))
	zero_suites=$(grep -acE \
		'(self test done|ktest|memory test done): 0( suites)? passed, [0-9]+ failed' \
		"$log")
	if [ "$problems" != 0 ]||[ "$bad_suites" != 0 ]||
		[ "$zero_suites" != 0 ]||[ "$warnings" != 0 ];then
		echo "FAIL $name (uefi)"
		grep -aE "$FAILURE_PATTERN" "$log"|
			head -10|sed 's/^/      /'
		FAILURES=$((FAILURES+1))
		return
	fi
	if ! grep -aq 'Powering off' "$log";then
		echo "FAIL $name: did not reach poweroff"
		FAILURES=$((FAILURES+1))
		return
	fi
	say "  ok   $name (uefi, $(grep -ac 'self test done' "$log") kernel suites)"
	[ "$QUIET" = 1 ]||grep -haoE \
		'(memory management|filesystem|scheduler) self test done: [0-9]+ passed, [0-9]+ failed|ktest: [0-9]+ passed, [0-9]+ failed' \
		"$log"|sed 's/^/         /'
}

# Boot the firmware entry with the test image and verify the boot manager's
# caller boundary under OVMF.
run_uefi_bootmgr_case(){
	local name="$1" args="$2" cpus="${3:-1}"
	local summary="${4:-bootmgrd selftest: all checks passed}"
	local log="$LOGDIR/$name.log" esp="$LOGDIR/esp-$name" vars="$LOGDIR/vars-$name.fd"
	local started=$SECONDS
	register_case "$name"
	group_runs_case "$name"||return 0
	TESTS=$((TESTS+1))
	record_group_case "$name"
	EXECUTED_CASES+=("$name")
	if [ ! -f "$UEFI_CODE" ]||[ ! -f "$UEFI_VARS" ];then
		say "  skip $name: no uefi firmware installed"
		TESTS=$((TESTS-1))
		return
	fi
	record_case_log "$name" "$log"
	mkdir -p "$esp/EFI/BOOT"
	cp "$BUILD_DIR/kernel.kern" "$esp/EFI/BOOT/BOOTAA64.EFI"
	cp "$BUILD_DIR/test-initramfs.cpio" "$esp/initramfs.cpio"
	if ! gadget_cmdline "$args" > "$esp/cmdline.txt";then
		echo "FAIL $name: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return
	fi
	cp "$UEFI_VARS" "$vars"
	timeout 30 "$QEMU" "${MACHINE[@]}" -smp "$cpus" -m 512 -machine dumpdtb="$esp/dtb.dtb" \
		-drive if=pflash,format=raw,unit=0,file="$UEFI_CODE",readonly=on \
		-drive if=pflash,format=raw,unit=1,file="$vars" >/dev/null 2>&1
	dtc -I dtb -O dtb -o "$esp/dtb.dtb" "$esp/dtb.dtb" 2>/dev/null
	if ! TMPDIR="$LOGDIR" timeout 300 "$QEMU" "${MACHINE[@]}" -smp "$cpus" -m 512 \
		-drive if=pflash,format=raw,unit=0,file="$UEFI_CODE",readonly=on \
		-drive if=pflash,format=raw,unit=1,file="$vars" \
		-drive file=fat:rw:"$esp",format=raw,media=disk \
		-serial "file:$log" >/dev/null 2>&1;then
		echo "FAIL $name: qemu did not complete the UEFI boot"
		FAILURES=$((FAILURES+1))
		return
	fi
	local permission
	permission=$(grep -acF "$summary" "$log")
	if [ "$name" = bootmgrd-ovmf-firmware ]&&
		{ ! grep -aqF 'firmware variables: PASS real firmware readback' "$log"||
		  ! grep -aqF 'firmware variables: PASS real firmware deletion' "$log"||
		  ! grep -aqF 'firmware SetVariable returned 0x' "$log"; };then
		permission=0
	fi
	case "$name" in
		bootmgrd-shutdown|bootmgrd-warm|bootmgrd-cold):;;
		*)if ! grep -aqE 'PCI DMA stopped after EBS: [1-9][0-9]* functions' "$log";then
			permission=0
		fi;;
	esac
	if [ "$permission" = 1 ]&&! grep -aqE 'FAIL:|PANIC|Unhandled CPU Exception' "$log";then
		say "  ok   $name: OVMF acceptance passed ($((SECONDS-started))s)"
	else
		echo "FAIL $name: boot manager OVMF acceptance"
		grep -aE 'bootmgrd|EfiVariables|EfiSetVariable|Boot|FAIL' "$log"|head -20|sed 's/^/      /'
		FAILURES=$((FAILURES+1))
	fi
}

# ---------------------------------------------------------------- build
if [ "$HOST_ONLY_USERDATA" = 1 ];then
	say "  ok   host-only userdata test selection"
else
	say "building..."
	BUILD_JOBS="$(nproc)"
	[ "$BUILD_JOBS" -le 8 ]||BUILD_JOBS=8
	MAC_BUILD_OPTIONS=()
	[ "${MAC_ENFORCING_TEST:-0}" != 1 ]||MAC_BUILD_OPTIONS+=(MAC_POLICY_TEST_KEY=1)
	[ "${PREBUILT_TEST_IMAGES:-0}" != 1 ]||PREBUILT=1
	BUILD_TARGETS="all test-initramfs-concat.cpio"
	if group_selected efi-runtime;then
		BUILD_TARGETS="$BUILD_TARGETS $BUILD_DIR/utils/dump-log $BUILD_DIR/utils/efi-fixtures/runtime-fault-handoff.efi"
	fi
	AUXINSTALL_SELFTESTS="journal trust mount sessions relay wasm"
	AUXINSTALL_GOAL_DIR="$(realpath -ms "$BUILD_DIR")/user"
	if group_selected auxinstall;then
		BUILD_TARGETS="$BUILD_TARGETS $AUXINSTALL_GOAL_DIR/auxinstall-selftest.stripped.elf $AUXINSTALL_GOAL_DIR/auxfs-floor-selftest.stripped.elf"
	fi
	for selftest in $AUXINSTALL_SELFTESTS;do
		group_matches_case "auxinstall-$selftest"||continue
		BUILD_TARGETS="$BUILD_TARGETS $AUXINSTALL_GOAL_DIR/auxinstall-$selftest-selftest.stripped.elf"
	done
if [ "${PREBUILT:-0}" != 1 ]&&! env -u QEMU_CPU \
	make O="$BUILD_DIR" -j"$BUILD_JOBS" TEST_FIXTURES=1 "${MAC_BUILD_OPTIONS[@]}" \
	$BUILD_TARGETS \
			>"$LOGDIR/build.log" 2>&1;then
		echo "FAIL: build"
		tail -30 "$LOGDIR/build.log"
		exit 1
	fi
	if [ "${PREBUILT:-0}" = 1 ];then
		for artifact in kernel.kern initramfs.cpio test-initramfs.cpio test-initramfs-concat.cpio user/esysmgr.elf user/ldso.elf;do
			[ -s "$BUILD_DIR/$artifact" ]||{ echo "missing prebuilt artifact: $artifact";exit 1; }
		done
		say "  ok   prebuilt artifacts"
	else
		say "  ok   build"
	fi
fi
[ "${MAC_ENFORCING_TEST:-0}" != 1 ]||[ -s "$BUILD_DIR/test-mac-initramfs.cpio" ]||{
	echo "missing MAC test initramfs";exit 1;
}
if group_selected dmabuf&&[ ! -s "$SYNC_FILE_INITRAMFS" ];then
	echo "missing sync_file test initramfs: $SYNC_FILE_INITRAMFS"
	exit 1
fi
[ ! -f "$AUTOCONF" ]||. "$AUTOCONF"

if group_selected user||group_selected security;then
	TESTS=$((TESTS+1))
	if make -r -C "$TOPDIR" -f utils/security-fuzz/Makefile \
			TOPDIR="$TOPDIR" O="$BUILD_DIR" HOSTCC="${HOSTCC:-gcc}" \
			"$BUILD_DIR/utils/security-fuzz/security-fuzz" \
			>"$LOGDIR/security-fuzz-build.log" 2>&1&&
		"$BUILD_DIR/utils/security-fuzz/security-fuzz" \
			--iterations "${SECURITY_FUZZ_ITERATIONS:-50000}" \
			>"$LOGDIR/security-fuzz.log" 2>&1;then
		say "  ok   security parsers survive bounded host fuzzing"
	else
		echo "FAIL security-fuzz"
		cat "$LOGDIR/security-fuzz-build.log" "$LOGDIR/security-fuzz.log" 2>/dev/null
		FAILURES=$((FAILURES+1))
	fi
fi

if [ "$HOST_ONLY_USERDATA" != 1 ];then
	TESTS=$((TESTS+1))
	if "$TOPDIR/utils/check-esysmgr-network-ownership.sh" "$TOPDIR" \
			>"$LOGDIR/network-ownership.log" 2>&1&&
		"$TOPDIR/utils/check-esysmgr-network-ownership.sh" --self-test \
			>>"$LOGDIR/network-ownership.log" 2>&1;then
		say "  ok   esysmgr leaves network ownership to netd, checker self-tested"
	else
		echo "FAIL: esysmgr still owns network configuration"
		cat "$LOGDIR/network-ownership.log"
		FAILURES=$((FAILURES+1))
	fi
fi

if [ "$HOST_ONLY_USERDATA" != 1 ];then
	TESTS=$((TESTS+1))
	# A mode esysmgr does not know boots as usual and only ends at the time limit.
	modes=$(sed -n '/kernel_test_modes\[\]/,/^};/s/.*,"\(--[a-z-]*\)".*/\1/p' "$TOPDIR/kernel/kernel/test.c")
	missing=$(for mode in $modes;do grep -q "\"$mode\"" "$TOPDIR/user/esysmgr/main.c"||printf ' %s' "$mode";done)
	[ -n "$modes" ]||missing=" (no mode found in kernel/kernel/test.c)"
	if [ -z "$missing" ];then
		say "  ok   esysmgr runs every test mode the kernel passes"
	else
		echo "FAIL: esysmgr runs no test for:$missing"
		FAILURES=$((FAILURES+1))
	fi
fi

if group_selected backtrace;then
	if [ "${CONFIG_FULL_SELFTEST:-}" = y ];then
		run_backtrace_case
		register_case "backtrace"
	else
		say "  skip backtrace: CONFIG_FULL_SELFTEST is disabled"
	fi
fi

if group_selected fastboot;then
	register_case fastboot-host
	record_group_case fastboot-host
	EXECUTED_CASES+=("fastboot-host")
	record_case_log fastboot-host "$LOGDIR/fastboot-host.log"
	TESTS=$((TESTS+1))
	if sh "$TOPDIR/utils/fastboot-image-test.sh" \
			"$LOGDIR/fastboot-host" \
			>"$LOGDIR/fastboot-host.log" 2>&1;then
		say "  ok   fastboot protocol and image host tests"
	else
		echo "FAIL fastboot-host"
		tail -40 "$LOGDIR/fastboot-host.log"
		FAILURES=$((FAILURES+1))
	fi
	register_case fastboot
	record_group_case fastboot
	EXECUTED_CASES+=("fastboot")
	record_case_log fastboot "$LOGDIR/fastboot.log"
	TESTS=$((TESTS+1))
	if
		O="$BUILD_DIR" python3 "$TOPDIR/utils/test-fastboot-production.py" \
			--build "$BUILD_DIR" --work "$LOGDIR/fastboot-production" \
			>"$LOGDIR/fastboot-production.log" 2>&1 &&
		O="$BUILD_DIR" python3 "$TOPDIR/utils/test-fastboot-image.py" \
			--build "$BUILD_DIR" --work "$LOGDIR/fastboot" \
			--qemu "$QEMU" --machine "$QEMU_MACHINE" \
			--accel "$QEMU_ACCEL" --cpu "$GUEST_QEMU_CPU" \
			>"$LOGDIR/fastboot.log" 2>&1;then
		say "  ok   fastboot sparse/compressed transfer and policy"
	else
		echo "FAIL fastboot"
		tail -40 "$LOGDIR/fastboot.log"
		FAILURES=$((FAILURES+1))
	fi
fi
if [ "$BACKTRACE_ONLY" = 1 ];then
	echo "$TESTS checks, $FAILURES failures"
	[ "$FAILURES" = 0 ]
	exit $?
fi

if group_selected libwim;then
	TESTS=$((TESTS+1))
	record_group_check libwim
	if make -f user/libwim/Makefile TOPDIR="$TOPDIR" O="$LOGDIR" check-libwim \
		>"$LOGDIR/libwim.log" 2>&1;then
		say "  ok   libwim: apply, mount and unmount API lifecycle"
	else
		echo "FAIL libwim: API lifecycle"
		cat "$LOGDIR/libwim.log"
		FAILURES=$((FAILURES+1))
	fi
fi

if group_selected driver;then
	record_group_check driver
fi
if group_selected driver||group_selected sensor||group_runs_case all-smp1||
	group_runs_case all-kernel-smp1||group_selected efi-nv||
	group_selected efi-el1||group_selected efi-storage-passthru||
	group_selected efi-configaccess||group_selected display-present||
	group_selected qcom-bam||group_selected qcom-serial-dt||
	group_selected efi-block-teardown||group_selected vdisk||
	group_selected display-handoff||group_runs_case efi-block||
	group_runs_case ktools-sensor-native||
	group_runs_case sensor-credential-drop;then
	DRIVER_INITRAMFS="$LOGDIR/driver-initramfs.cpio"
	if [ "${PREBUILT_TEST_IMAGES:-0}" = 1 ];then
		DRIVER_INITRAMFS="$BUILD_DIR/driver-initramfs.cpio"
		[ -s "$DRIVER_INITRAMFS" ]||{ echo "missing prebuilt driver fixtures";exit 1; }
		if group_selected vdisk&&
			! cpio -it --quiet <"${DRIVER_INITRAMFS%.cpio}.vdisk.cpio"|
				grep -x 'vdisk-fixtures/manifest.txt' >/dev/null;then
			echo "prebuilt driver fixtures lack vdisk-fixtures; build them with VDISK_FIXTURES=1";exit 1
		fi
	else
		vdisk_fixtures=0
		if group_selected vdisk;then vdisk_fixtures=1;fi
		qcom_serial_dt_fixtures=0
		if group_selected qcom-serial-dt;then
			if ! make -r -C "$TOPDIR" \
				-f kernel/tests/drivers/qcom-serial-fixtures/Makefile \
				TOPDIR="$TOPDIR" O="$BUILD_DIR" qcom-serial-dt-cpio \
				>"$LOGDIR/qcom-serial-dt-fixtures.log" 2>&1;then
				echo "FAIL: Qualcomm serial DT fixture build"
				tail -30 "$LOGDIR/qcom-serial-dt-fixtures.log"
				exit 1
			fi
			qcom_serial_dt_manifest="$BUILD_DIR/kernel/tests/drivers"
			qcom_serial_dt_manifest="$qcom_serial_dt_manifest/qcom-serial-fixtures"
			qcom_serial_dt_manifest="$qcom_serial_dt_manifest/fixtures/PLATFORMS"
			if [ ! -s "$qcom_serial_dt_manifest" ];then
				echo "FAIL: Qualcomm serial DT fixture manifest is missing or empty"
				exit 1
			fi
			qcom_serial_dt_platforms=$(wc -l <"$qcom_serial_dt_manifest")
			if [ "$qcom_serial_dt_platforms" != \
				"$QCOM_SERIAL_DT_EXPECTED_PLATFORMS" ];then
				printf 'FAIL: Qualcomm serial DT fixture count (expected %s,'\
					' found %s)\n' \
					"$QCOM_SERIAL_DT_EXPECTED_PLATFORMS" \
					"$qcom_serial_dt_platforms"
				exit 1
			fi
			qcom_serial_dt_fixtures=1
		fi
		if ! O="$BUILD_DIR" VDISK_FIXTURES="$vdisk_fixtures" \
			QCOM_SERIAL_DT_FIXTURES="$qcom_serial_dt_fixtures" \
			bash utils/driver-selftest-initramfs.sh \
			"$DRIVER_INITRAMFS" >"$LOGDIR/driver-initramfs.log" 2>&1;then
			echo "FAIL: driver selftest fixtures"
			tail -30 "$LOGDIR/driver-initramfs.log"
			exit 1
		fi
	fi
fi

if group_selected uefi-gpio-musts;then
	run_case "uefi-gpio-musts" 4 no "loglevel=6 driver_selftest=ipcbus-gpio,ipcbus-hid,efi-net-regression,efi-unicode-collation kernel_only_test"
	expect_in "uefi-gpio-musts" "$LOGDIR/uefi-gpio-musts.log" \
		'selftest summary: 4 passed, 0 failed' "session names and firmware buffers stay private"
fi

if group_selected efi-net;then
	if [ "${PREBUILT_TEST_IMAGES:-0}" != 1 ]&&
		! env -u QEMU_CPU make O="$BUILD_DIR" ARCH=arm64 -j"$BUILD_JOBS" \
			"$NET_PROBE" >"$LOGDIR/net-probe-build.log" 2>&1;then
		echo 'FAIL: build EFI network fixture'
		tail -30 "$LOGDIR/net-probe-build.log"
		exit 1
	fi
	[ -s "$NET_PROBE" ]||{ echo 'FAIL: missing EFI network fixture';exit 1; }
	run_background env -u QEMU_CPU python3 utils/network-echo-server.py \
		--tcp-port 0 --udp-port 0 >"$LOGDIR/network-echo.log" 2>&1
	NETWORK_ECHO_PID=$!
	for attempt in $(seq 1 100);do
		grep -aq 'network echo server ready' "$LOGDIR/network-echo.log"&&break
		kill -0 "$NETWORK_ECHO_PID" 2>/dev/null||break
		sleep 0.05
	done
	if ! grep -aq 'network echo server ready' "$LOGDIR/network-echo.log";then
		echo 'FAIL: EFI network echo server did not start'
		exit 1
	fi
	read -r NET_TCP_PORT NET_UDP_PORT < <(awk '/network echo server ports/ {print $5,$6;exit}' "$LOGDIR/network-echo.log")
	if [ -z "$NET_TCP_PORT" ]||[ -z "$NET_UDP_PORT" ];then
		echo 'FAIL: EFI network echo server did not publish ports'
		exit 1
	fi
	mkdir -p "$LOGDIR/net-root/efi"
	cp "$NET_PROBE" "$LOGDIR/net-root/efi/net-probe.efi"
	chmod 755 "$LOGDIR/net-root/efi/net-probe.efi"
	printf '%s %s\n' "$NET_UDP_PORT" "$NET_TCP_PORT" >"$LOGDIR/net-root/efi/net-ports"
	cp "$BUILD_DIR/test-initramfs.cpio" "$NET_INITRAMFS"
	(cd "$LOGDIR/net-root"&&find . -mindepth 1|sort|cpio --create --quiet --format=newc) >>"$NET_INITRAMFS"
fi
if [ "${PREBUILT:-0}" != 1 ]&&! check_source_tree_clean;then
	exit 1
fi

# The DXE load applet loads and unloads images through the live EFI service,
# so it boots an initramfs that carries the fixtures it names.
if group_selected dxe-load;then
	if [ "${PREBUILT_TEST_IMAGES:-0}" != 1 ]&&
		! O="$BUILD_DIR" bash utils/build-efi-shell.sh >"$LOGDIR/shell-build.log" 2>&1;then
		echo 'FAIL: build EFI Shell';tail -30 "$LOGDIR/shell-build.log";exit 1
	fi
	[ -s "$BUILD_DIR/shell.efi" ]||{ echo 'FAIL: missing EFI Shell';exit 1; }
	if [ "${PREBUILT_TEST_IMAGES:-0}" != 1 ]&&
		! make O="$BUILD_DIR" ARCH=arm64 -j"$BUILD_JOBS" TEST_FIXTURES=1 \
			"$BUILD_DIR/utils/efi-fixtures/error.efi" \
			"$BUILD_DIR/utils/efi-fixtures/args.efi" \
			"$BUILD_DIR/utils/efi-fixtures/hold.efi" \
			"$BUILD_DIR/utils/efi-fixtures/uefi-app-result.efi" \
			"$BUILD_DIR/utils/efi-fixtures/uefi-app-error.efi" \
			>"$LOGDIR/dxe-fixtures-build.log" 2>&1;then
		echo 'FAIL: build EFI DXE load fixtures'
		tail -30 "$LOGDIR/dxe-fixtures-build.log"
		exit 1
	fi
	mkdir -p "$LOGDIR/dxe-root/efi"
	for fixture in error args hold uefi-app-result uefi-app-error;do
		[ -s "$BUILD_DIR/utils/efi-fixtures/$fixture.efi" ]||{
			echo "FAIL: missing EFI DXE load fixture $fixture.efi";exit 1; }
		cp "$BUILD_DIR/utils/efi-fixtures/$fixture.efi" \
			"$LOGDIR/dxe-root/efi/$fixture.efi"
		chmod 755 "$LOGDIR/dxe-root/efi/$fixture.efi"
	done
	cp "$BUILD_DIR/test-initramfs.cpio" "$DXE_INITRAMFS"
	(cd "$LOGDIR/dxe-root"&&find . -mindepth 1|sort|cpio --create --quiet --format=newc) >>"$DXE_INITRAMFS"
fi

# The complete userspace boot gets a partitioned ext2/ext3/ext4 disk. Create
# it only after a successful build so compile failures stay on the fast path.
if group_selected ext||group_selected efi-storage-passthru||
	group_runs_case all-smp1||group_runs_case all-kernel-smp1;then
	if ! prepare_fixture_image ext||
	   ! copy_fixture_image "$EXT_PRISTINE" "$EXT_PRISTINE.sha256" \
		"$EXT_DISK" "$LOGDIR/ext-image.log";then
		echo "FAIL: prepare ext regression disk"
		exit 1
	fi
fi
if group_selected rofs;then
	record_group_check rofs
	fi
if group_selected dropbox||group_selected toolbox||group_selected esysmgr||group_selected kexec-unusable;then
	if ! truncate -s 768M "$DROPBOX_DISK" ||
	   ! mke2fs -q -F -t ext4 \
		-O '^has_journal,^metadata_csum,^orphan_file,^dir_nlink' \
		"$DROPBOX_DISK" >"$LOGDIR/dropbox-image.log" 2>&1;then
		echo "FAIL: create Dropbox ext4 regression disk"
		tail -30 "$LOGDIR/dropbox-image.log"
		exit 1
	fi
fi
if group_explicit fsbench;then
	need mkfs.erofs
	mkdir -p "$LOGDIR/fsbench-erofs-root"
	if ! dd if=/dev/zero of="$LOGDIR/fsbench-erofs-root/fsbench-data.bin" \
		bs=1M count=1 status=none||
	   ! mkfs.erofs "$EROFS_DISK" "$LOGDIR/fsbench-erofs-root" \
		>"$LOGDIR/fsbench-erofs-image.log" 2>&1;then
		echo "FAIL: create fsbench EROFS image"
		tail -30 "$LOGDIR/fsbench-erofs-image.log"
		exit 1
	fi
fi
if group_selected usb;then
	if ! "$TOPDIR/utils/usb-storage-test-image.sh" create "$USB_DISK" \
		>"$LOGDIR/usb-image.log" 2>&1;then
		echo "FAIL: create the USB storage fixture disk"
		tail -30 "$LOGDIR/usb-image.log"
		exit 1
	fi
fi
if group_selected rofs||group_runs_case all-smp1||group_runs_case all-kernel-smp1;then
	if ! prepare_fixture_image rofs "${ROFS_TEST_DISK:-}"||
		! copy_fixture_image "$ROFS_SOURCE" "$ROFS_SOURCE.sha256" \
			"$ROFS_DISK" "$LOGDIR/rofs-image.log";then
		echo "FAIL: prepare read-only filesystem regression disk"
		exit 1
	fi
fi
if group_selected rofs||group_runs_case all-smp1||group_runs_case all-kernel-smp1;then
	sha256sum "$ROFS_DISK" >"$LOGDIR/rofs-source.sha256.before"
fi

if group_selected ufs-write;then
	TESTS=$((TESTS+1))
	if sh "$TOPDIR/utils/tests/block-raw-lock.sh" "$LOGDIR/raw-lock" \
		>"$LOGDIR/block-raw-lock.log" 2>&1;then
		say "  ok   interrupted raw write admission returns EINTR"
	else
		echo "FAIL block-raw-lock"
		cat "$LOGDIR/block-raw-lock.log"
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if sh "$TOPDIR/utils/tests/block-transaction-lock.sh" "$LOGDIR/transaction-lock" \
		>"$LOGDIR/block-transaction-lock.log" 2>&1;then
		say "  ok   transaction begin rollback releases only entered disks"
	else
		echo "FAIL block-transaction-lock"
		cat "$LOGDIR/block-transaction-lock.log"
		FAILURES=$((FAILURES+1))
	fi
	if ! sh "$TOPDIR/utils/ufs-write-image.sh" "$LOGDIR" \
		>"$LOGDIR/ufs-image.log" 2>&1;then
		echo "FAIL: create UFS write regression images"
		tail -30 "$LOGDIR/ufs-image.log"
		exit 1
	fi
fi
if group_selected fat||group_selected toolbox||group_selected fsbench||
	group_selected esysmgr||group_selected kexec-unusable||group_runs_case all-smp1;then
	if ! python3 "$TOPDIR/utils/fat-test-image.py" create "$FAT_DISK" \
		>"$LOGDIR/fat-image.log" 2>&1;then
		echo "FAIL: create FAT regression disk"
		tail -30 "$LOGDIR/fat-image.log"
		exit 1
	fi
fi
if { group_selected fat||group_selected fat-crash-matrix; }&&
	[ "${CONFIG_FULL_SELFTEST:-n}" = y ];then
	if ! command -v sfdisk >/dev/null 2>&1;then
		FAT_CRASH_SKIP=1
	elif ! python3 "$TOPDIR/utils/fat-test-image.py" create-crash-matrix \
		"$FAT_CRASH_PREFIX" >"$LOGDIR/fat-crash-matrix-image.log" 2>&1;then
		echo "FAIL: create FAT crash matrix disks"
		tail -30 "$LOGDIR/fat-crash-matrix-image.log"
		exit 1
	fi
	if [ -z "$FAT_CRASH_SKIP" ];then
		FAT_CRASH_COUNT=$(sed -n 's/^matrix partitions=\([0-9][0-9]*\)$/\1/p' \
			"$LOGDIR/fat-crash-matrix-image.log"|tail -1)
		if [ -z "$FAT_CRASH_COUNT" ];then
			echo "FAIL: FAT crash matrix image count is missing"
			tail -30 "$LOGDIR/fat-crash-matrix-image.log"
			exit 1
		fi
	fi
fi
if group_selected klog||group_selected all;then
	if ! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_DISK" \
		>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_DIR_DISK" --directory \
		>>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_DUP_DISK" --duplicate \
		>>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_NONDIR_DISK" --directory-file \
		>>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_QUOTA_DISK" --quota-seed \
		>>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_SMALL_QUOTA_DISK" \
		>>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_FOREIGN_DISK" --foreign-fill \
		>>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_FULL_DISK" --full \
		>>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" create "$KLOG_BAD_DISK" \
		>>"$LOGDIR/klog-image.log" 2>&1||
		! python3 "$TOPDIR/utils/klog-logfs-test.py" corrupt "$KLOG_BAD_DISK" \
		>>"$LOGDIR/klog-image.log" 2>&1;then
		echo "FAIL: create klog logfs regression disks"
		tail -30 "$LOGDIR/klog-image.log"
		exit 1
	fi
fi

if group_explicit ext;then
	run_case "ext" 1 yes \
		"loglevel=6 poweroff_after_test driver_selftest=ext4-journal ktest_only=ext" ext-copy
	expect_in "ext" "$LOGDIR/ext.log" \
		'ktest: [1-9][0-9]* passed, 0 failed' \
		"focused ext filesystem checks pass"
	expect_in "ext" "$LOGDIR/ext.log" \
		'ext2/ext3/ext4 integration: [1-9][0-9]* passed, 0 failed' \
		"the ext write, checksum and journal regression passes"
	expect_in "ext" "$LOGDIR/ext.log" \
		'=== ext4 journal self test: [1-9][0-9]* passed, 0 failed ===' \
		"the ext journal barrier and fault-injection selftest passes"
fi

if group_selected initramfs;then
	record_group_check initramfs
	# the archive has to be a real newc cpio, not just something we produced
	TESTS=$((TESTS+1))
	if cpio -itv <"$BUILD_DIR/test-initramfs.cpio" >"$LOGDIR/cpio.list" 2>/dev/null;then
		say "  ok   initramfs is a readable cpio archive"
	else
		echo "FAIL: initramfs is not a readable cpio archive"
		FAILURES=$((FAILURES+1))
	fi
fi

# "storage" runs these cases too
if group_runs_case storage-mgmt;then
	if ! sh "$TOPDIR/utils/storage-mgmt-image.sh" "$LOGDIR" \
		>"$LOGDIR/storage-image.log" 2>&1;then
		echo "FAIL: create storage management regression images"
		tail -30 "$LOGDIR/storage-image.log"
		exit 1
	fi
fi

if group_selected esysmgr;then
	# Apps are dynamically linked; the interpreter itself must stay static.
	TESTS=$((TESTS+1))
	if ! "$READELF" -l "$BUILD_DIR/user/esysmgr.elf" 2>/dev/null|grep -q INTERP;then
		echo "FAIL: esysmgr.elf is missing PT_INTERP (expected /lib/ld.so)"
		FAILURES=$((FAILURES+1))
	elif "$READELF" -l "$BUILD_DIR/user/ldso.elf" 2>/dev/null|grep -q INTERP;then
		echo "FAIL: ldso.elf must not request an interpreter"
		FAILURES=$((FAILURES+1))
	else
		say "  ok   esysmgr.elf is dynamically linked; ld.so is static"
	fi
fi

if group_selected bootmgrd;then
	TESTS=$((TESTS+1))
	if bash "$TOPDIR/utils/test-efi-runtime.sh" "$LOGDIR" >"$LOGDIR/efi-runtime.log" 2>&1;then
		say "  ok   RTC and variable services share the native runtime lock"
	else
		echo "FAIL efi-runtime"
		cat "$LOGDIR/efi-runtime.log"
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if cc -fshort-wchar -Wall -Wextra -Wno-unused-function -Wno-misleading-indentation -I"$TOPDIR/include" \
		"$TOPDIR/utils/test-efi-variable-list.c" -o "$LOGDIR/test-efi-variable-list" >"$LOGDIR/efi-list.log" 2>&1&&
		"$LOGDIR/test-efi-variable-list" >>"$LOGDIR/efi-list.log" 2>&1;then
		say "  ok   firmware list read policy, long names and exhaustion"
	else
		echo "FAIL efi-list"
		cat "$LOGDIR/efi-list.log"
		FAILURES=$((FAILURES+1))
	fi
	of_flags=(-Wall -Wextra -Werror -Wno-unused-function -Wno-unused-variable -Wno-sign-compare -fshort-wchar
		-ffunction-sections -fdata-sections -fshort-wchar
		-include "$TOPDIR/utils/of-host.h" -I"$TOPDIR/include" -idirafter "$TOPDIR/include/stdc"
		-I"$TOPDIR/libs/libfdt/upstream/libfdt")
	cc "${of_flags[@]}" -c "$TOPDIR/utils/test-of-host.c" -o "$LOGDIR/test-of-host.o" \
		>"$LOGDIR/test-of-host.log" 2>&1 || { cat "$LOGDIR/test-of-host.log"; FAILURES=$((FAILURES+1)); }
	for source in test-uefi-pci-dma test-uefi-pci-loader test-uefi-memory;do
		TESTS=$((TESTS+1))
		flags=(-ffunction-sections -fdata-sections -Wl,--gc-sections
			-I"$TOPDIR/include" -idirafter "$TOPDIR/include/stdc"
			-I"$TOPDIR/libs/libfdt/upstream/libfdt" "$LOGDIR/test-of-host.o" -lfdt)
		if [ "$source" != test-uefi-pci-dma ];then
			flags+=(-Wno-unused-function -Wno-clobbered -fshort-wchar
				-I"$TOPDIR/include/arch" -I"$TOPDIR/include/arch/arm64")
		fi
		[ "$source" != test-uefi-pci-loader ]||flags+=(-DUEFI_MEMORY_NO_MAIN "$TOPDIR/utils/test-uefi-memory.c")
		if cc -Wall -Wextra -Werror "$TOPDIR/utils/$source.c" "${flags[@]}" -o "$LOGDIR/$source" \
			>"$LOGDIR/$source.log" 2>&1&&"$LOGDIR/$source" >>"$LOGDIR/$source.log" 2>&1;then
			say "  ok   $source"
		else
			echo "FAIL $source"
			cat "$LOGDIR/$source.log"
			FAILURES=$((FAILURES+1))
		fi
		if [ "$source" = test-uefi-memory ];then
			for scenario in map-validation unsorted stale-map;do
				TESTS=$((TESTS+1))
				if "$LOGDIR/$source" "$scenario" >>"$LOGDIR/$source.log" 2>&1;then
					say "  ok   $source $scenario"
				else
					echo "FAIL $source $scenario"
					tail -30 "$LOGDIR/$source.log"
					FAILURES=$((FAILURES+1))
				fi
			done
		fi
	done
	TESTS=$((TESTS+1))
	if ! grep -aqE '/kernel/efi|aux_efi_' "$BUILD_DIR/user/bootmenu.stripped.elf";then
		say "  ok   bootmenu reaches EFI only through bootmgrd"
	else
		echo "FAIL: bootmenu accesses the kernel EFI interface directly"
		FAILURES=$((FAILURES+1))
	fi
fi

if group_selected bootmgrd;then
	TESTS=$((TESTS+1))
	if ! "$NM" -D "$BUILD_DIR/user/libc.so" 2>/dev/null|grep -q ' aux_efi_';then
		say "  ok   the EFI kernel client is not part of libc"
	else
		echo "FAIL: libc exports the EFI kernel client"
		FAILURES=$((FAILURES+1))
	fi
fi

if group_selected partmgr;then
	TESTS=$((TESTS+1))
	if make -f user/libgpt/tests/native.mk O="$LOGDIR" test >"$LOGDIR/libgpt.log" 2>&1;then
		say "  ok   GPT fixtures and transaction failures"
	else
		echo "FAIL libgpt"
		cat "$LOGDIR/libgpt.log"
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if make -f user/libpartmgr/tests/native.mk O="$LOGDIR" test >"$LOGDIR/libpartmgr.log" 2>&1;then
		say "  ok   MBR fixtures and transaction failures"
	else
		echo "FAIL libpartmgr"
		cat "$LOGDIR/libpartmgr.log"
		FAILURES=$((FAILURES+1))
	fi
fi

if [ "$HOST_ONLY_USERDATA" != 1 ];then
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU python3 "$TOPDIR/utils/test-kconfig.py" \
		>"$LOGDIR/kconfig.log" 2>&1;then
		say "  ok   Kconfig profiles and RPMh supply callers"
	else
		echo "FAIL kconfig"
		cat "$LOGDIR/kconfig.log"
		FAILURES=$((FAILURES+1))
	fi

	TESTS=$((TESTS+1))
	if env -u QEMU_CPU python3 "$TOPDIR/utils/test-kconfig-host.py" \
		>"$LOGDIR/kconfig-host.log" 2>&1;then
		say "  ok   Kconfig fixtures build host-native tools"
	else
		echo "FAIL kconfig-host"
		cat "$LOGDIR/kconfig-host.log"
		FAILURES=$((FAILURES+1))
	fi

	TESTS=$((TESTS+1))
	if env -u QEMU_CPU python3 "$TOPDIR/utils/test-dtb-compatibles.py" \
		>"$LOGDIR/dtb-compatibles.log" 2>&1;then
		say "  ok   DTB coverage checks skip unavailable and helper nodes"
	else
		echo "FAIL dtb-compatibles"
		cat "$LOGDIR/dtb-compatibles.log"
		FAILURES=$((FAILURES+1))
	fi

	TESTS=$((TESTS+1))
	if env -u QEMU_CPU python3 "$TOPDIR/utils/test-aux-app.py" \
		>"$LOGDIR/aux-app.log" 2>&1;then
		say "  ok   package checks tell whole script names from appended ones"
	else
		echo "FAIL aux-app"
		cat "$LOGDIR/aux-app.log"
		FAILURES=$((FAILURES+1))
	fi
fi

if group_selected userdata;then
	local_case="userdata-qemu-fixtures"
	register_case "$local_case"
	record_group_case "$local_case"
	EXECUTED_CASES+=("$local_case")
	TESTS=$((TESTS+1))
	USERDATA_FIXTURE_READY=1
	if [ -z "${USERDATA_FIXTURE_DIR:-}" ]||
	   [ -z "${USERDATA_QEMU_RUN_DIR:-}" ];then
		echo "FAIL $local_case: USERDATA_FIXTURE_DIR and USERDATA_QEMU_RUN_DIR are required"
		USERDATA_FIXTURE_READY=0
		FAILURES=$((FAILURES+1))
	fi
	if [ "$USERDATA_FIXTURE_READY" = 1 ]&&{
	   [ ! -s "$USERDATA_FIXTURE_DIR/manifest-ext4-fscrypt.json" ]||
	   [ ! -s "$USERDATA_FIXTURE_DIR/manifest-ext4-android-stock.json" ]||
	   [ ! -s "$USERDATA_FIXTURE_DIR/manifest-ext4-android-metadata-csum.json" ]||
	   [ ! -s "$USERDATA_FIXTURE_DIR/manifest-f2fs-fscrypt.json" ]||
	   [ ! -s "$USERDATA_FIXTURE_DIR/manifest-f2fs-default-key.json" ];};then
		if ! python3 "$TOPDIR/utils/userdata-image.py" create \
			"$USERDATA_FIXTURE_DIR" --format all \
			>"$LOGDIR/userdata-image-create.log" 2>&1;then
			echo "FAIL $local_case: cannot generate filesystem images"
			tail -40 "$LOGDIR/userdata-image-create.log"
			FAILURES=$((FAILURES+1))
			USERDATA_FIXTURE_READY=0
		fi
	fi
	if [ "$USERDATA_FIXTURE_READY" = 1 ]&&
	   [ -s "$USERDATA_FIXTURE_DIR/manifest-ext4-fscrypt.json" ]&&
	   [ -s "$USERDATA_FIXTURE_DIR/manifest-ext4-android-stock.json" ]&&
	   [ -s "$USERDATA_FIXTURE_DIR/manifest-ext4-android-metadata-csum.json" ]&&
	   [ -s "$USERDATA_FIXTURE_DIR/manifest-f2fs-fscrypt.json" ]&&
	   [ -s "$USERDATA_FIXTURE_DIR/manifest-f2fs-default-key.json" ]&&
	   python3 -B "$TOPDIR/utils/test-userdata-crypto.py" \
		>"$LOGDIR/userdata-crypto.log" 2>&1&&
	   python3 -B "$TOPDIR/utils/test-userdata-rw-fixture.py" \
		>"$LOGDIR/userdata-p0-fixture.log" 2>&1&&
	   python3 -B "$TOPDIR/utils/test-userdata-images.py" \
		>"$LOGDIR/userdata-images.log" 2>&1&&
	   python3 -B "$TOPDIR/utils/userdata-image.py" verify \
		"$USERDATA_FIXTURE_DIR/manifest-ext4-android-stock.json" \
		>"$LOGDIR/userdata-ext4-android-stock.log" 2>&1&&
	   python3 -B "$TOPDIR/utils/userdata-image.py" verify \
		"$USERDATA_FIXTURE_DIR/manifest-ext4-android-metadata-csum.json" \
		>"$LOGDIR/userdata-ext4-android-metadata-csum.log" 2>&1&&
	   python3 -B "$TOPDIR/utils/userdata-image.py" verify \
		"$USERDATA_FIXTURE_DIR/manifest-f2fs-default-key.json" \
		>"$LOGDIR/userdata-default-key-verify.log" 2>&1&&
	   python3 -B "$TOPDIR/utils/userdata-qemu-test.py" \
		--images "$USERDATA_FIXTURE_DIR" \
		--run-dir "$USERDATA_QEMU_RUN_DIR" \
		--filesystems "${USERDATA_QEMU_FILESYSTEMS:-ext4,f2fs}" \
		>"$LOGDIR/userdata-qemu-fixtures.log" 2>&1;then
		say "  ok   $local_case (fscrypt guest read/write)"
	else
		if [ "$USERDATA_FIXTURE_READY" = 1 ];then
			echo "FAIL $local_case"
			for log in "$LOGDIR/userdata-image-create.log" \
				"$LOGDIR/userdata-crypto.log" \
				"$LOGDIR/userdata-p0-fixture.log" \
				"$LOGDIR/userdata-images.log" \
				"$LOGDIR/userdata-ext4-android-stock.log" \
				"$LOGDIR/userdata-ext4-android-metadata-csum.log" \
				"$LOGDIR/userdata-default-key-verify.log" \
				"$LOGDIR/userdata-qemu-fixtures.log";do
				[ -f "$log" ]&&tail -40 "$log"
			done
			FAILURES=$((FAILURES+1))
		fi
	fi
fi

if [ "$HOST_ONLY_USERDATA" = 1 ];then
	echo "$TESTS checks, $FAILURES failures"
	[ "$FAILURES" = 0 ]
	exit $?
fi

# The nested fixture runs select focused groups, so they do not run this check.
if group_selected runner-groups;then
	EXECUTED_CASES+=("runner-groups")
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU O="$BUILD_DIR" \
		python3 "$TOPDIR/utils/test-run-tests-groups.py" \
		>"$LOGDIR/runner-groups.log" 2>&1&&
		python3 "$TOPDIR/utils/test-ipcbus-method-policy-checker.py" >>"$LOGDIR/runner-groups.log" 2>&1&&
		O="$BUILD_DIR" python3 "$TOPDIR/utils/test-ipcbus-window-policy.py" >>"$LOGDIR/runner-groups.log" 2>&1&&
		O="$BUILD_DIR" python3 "$TOPDIR/utils/test-ipcbus-session-policy.py" >>"$LOGDIR/runner-groups.log" 2>&1&&
		O="$BUILD_DIR" python3 "$TOPDIR/utils/test-ipcbus-vm-policy.py" >>"$LOGDIR/runner-groups.log" 2>&1&&
			python3 "$TOPDIR/utils/test-ipcbus-method-policy.py" >>"$LOGDIR/runner-groups.log" 2>&1&&
			python3 "$TOPDIR/utils/test-confd-desktop-harness.py" >>"$LOGDIR/runner-groups.log" 2>&1&&
			python3 "$TOPDIR/utils/test-account-tables.py" >>"$LOGDIR/runner-groups.log" 2>&1;then
		say "  ok   runner-groups: test selection and prebuilt fixtures"
	else
		echo "FAIL runner-groups"
		cat "$LOGDIR/runner-groups.log"
		FAILURES=$((FAILURES+1))
	fi
fi

if group_selected efi-grub;then
	record_group_check efi-grub
	TESTS=$((TESTS+1))
	if python3 -B utils/test-efi-grub-console.py >"$LOGDIR/efi-grub-console.log" 2>&1;then
		say "  ok   efi-grub-console: echo alone cannot prove shell execution"
	else
		echo "FAIL efi-grub-console: serial result marker validation"
		cat "$LOGDIR/efi-grub-console.log"
		FAILURES=$((FAILURES+1))
	fi
fi

TESTS=$((TESTS+1))
if ! group_selected efi-grub||[ "$EFI_GRUB_KVM" != 1 ];then
	TESTS=$((TESTS-1))
elif env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
	GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
	python3 "$TOPDIR/utils/run-efi-grub-compat.py" \
	--kernel "$BUILD_DIR/kernel.kern" \
	--initramfs "$BUILD_DIR/test-initramfs.cpio" \
	--linux "$BUILD_DIR/linux-efi-build/arch/arm64/boot/Image" \
	--busybox "${GRUB_BUSYBOX:-/usr/bin/busybox}" \
	--grub-source "${GRUB_SOURCE:-$TOPDIR/utils/efi-fixtures/grub/upstream}" \
	--grub-gnulib "${GRUB_GNULIB:-$TOPDIR/utils/efi-fixtures/grub/gnulib}" \
	--require-kvm \
	--output "$LOGDIR/efi-grub" >"$LOGDIR/efi-grub.log" 2>&1;then
	say "  ok   efi-grub: GRUB menu, storage, chainload, grubenv and Linux initrd"
else
	echo "FAIL efi-grub: GRUB UEFI compatibility"
	tail -80 "$LOGDIR/efi-grub.log"
	FAILURES=$((FAILURES+1))
fi

# ---------------------------------------------------------------- boots
say ""
say "booting..."

if [ "${CONFIG_ARM_SMMU:-}" = y ]&&[ "${CONFIG_FULL_SELFTEST:-}" = y ];then
	run_case "vsmmu-model" 1 yes "loglevel=6 driver_selftest=vsmmu-model kernel_only_test"
	expect_in "vsmmu-model" "$LOGDIR/vsmmu-model.log" \
		'Virtual SMMU model: [1-9][0-9]* passed, 0 failed' "the virtual SMMU model passes"
	if group_selected vsmmu-contract;then
		run_case "vsmmu-contract" 1 yes "loglevel=6 driver_selftest=vsmmu-contract kernel_only_test"
		expect_in "vsmmu-contract" "$LOGDIR/vsmmu-contract.log" \
			'Virtual SMMU handoff contract: [1-9][0-9]* passed, 0 failed' "the provider meets the handoff contract"
		run_case "vsmmu-contract-stop" 1 yes "loglevel=6 driver_selftest=vsmmu-contract-stop kernel_only_test"
		expect_in "vsmmu-contract-stop" "$LOGDIR/vsmmu-contract-stop.log" \
			'Virtual SMMU stop transaction: 6 passed, 0 failed' "translator stop records its sync failure"
		run_case "vsmmu-contract-release" 1 yes "loglevel=6 driver_selftest=vsmmu-contract-release kernel_only_test"
		expect_in "vsmmu-contract-release" "$LOGDIR/vsmmu-contract-release.log" \
			'Virtual SMMU release transaction: 8 passed, 0 failed' "consumer release records its sync failure"
		run_case "vsmmu-contract-producer" 1 yes "loglevel=6 driver_selftest=vsmmu-contract-producer kernel_only_test"
		expect_in "vsmmu-contract-producer" "$LOGDIR/vsmmu-contract-producer.log" \
			'Virtual SMMU producer transaction: [1-9][0-9]* passed, 0 failed' "producer stop leaves consumers faulting"
		run_case "vsmmu-contract-producer-identity" 1 yes "loglevel=6 driver_selftest=vsmmu-contract-producer-identity kernel_only_test"
		expect_in "vsmmu-contract-producer-identity" "$LOGDIR/vsmmu-contract-producer-identity.log" \
			'Virtual SMMU identity producer transaction: [1-9][0-9]* passed, 0 failed' "identity producer stop leaves consumers faulting"
		run_case "vsmmu-contract-producer-enospc" 1 yes "loglevel=6 driver_selftest=vsmmu-contract-producer-enospc kernel_only_test"
		expect_in "vsmmu-contract-producer-enospc" "$LOGDIR/vsmmu-contract-producer-enospc.log" \
			'Virtual SMMU ENOSPC producer transaction: [1-9][0-9]* passed, 0 failed' "retained route exhaustion fails the producer stop closed"
	fi
fi

if group_selected display-present;then
	run_case "display-present" 1 yes "loglevel=7 driver_selftest=display-present,block,efi-block,optical,range-compaction kernel_only_test"
	expect_in "display-present" "$LOGDIR/display-present.log" \
		'PASS: fenced present rejects an unfinished GFX2D writer without acquire' \
		"the production present path rejects an unfinished writer without acquire"
fi

if group_selected display-handoff;then
	run_case "display-handoff" 1 yes "loglevel=6 driver_selftest=display-handoff kernel_only_test"
	expect_in "display-handoff" "$LOGDIR/display-handoff.log" \
		'display handoff self test done: 55 passed, 0 failed' \
		"display handoff preserves its scanout context"
fi

if group_selected efi-block-teardown;then
	run_case "efi-block-teardown" 1 yes \
		"loglevel=6 driver_selftest=efi-block-teardown kernel_only_test"
	expect_in "efi-block-teardown" "$LOGDIR/efi-block-teardown.log" \
		'EFI block teardown self test done: [1-9][0-9]* passed, 0 failed' \
		"domain teardown cancels block I/O before discovery waits"
fi

if group_selected display-rate;then
	run_case "display-rate" 1 yes "loglevel=7 driver_selftest=display,qcom-dsi-width kernel_only_test"
	expect_in "display-rate" "$LOGDIR/display-rate.log" \
		'Display pipeline self test passed' \
		'the bounded rate transaction and pipeline selftests pass'
	expect_in "display-rate" "$LOGDIR/display-rate.log" \
		'Qualcomm DSI width self test done: [1-9][0-9]* passed, 0 failed' \
		"DSI rollback verifies the restored mode timing"
fi

if group_selected console-handover;then
	run_case "console-handover" 1 yes "loglevel=6 driver_selftest=console-handover kernel_only_test"
	expect_in "console-handover" "$LOGDIR/console-handover.log" \
		'console handover self test done: [1-9][0-9]* passed, 0 failed' \
		"/dev/console, tty0 and tty follow a console that is left"
fi

# The complete userspace suite currently takes about 170 seconds under TCG.
# Run it once at the most verbose level, then use the kernel-only fast path for
# topology, root-filesystem, debug and memtest variations.  This keeps the
# same kernel matrix without multiplying one userspace result by every row.
KERNEL="mm_selftest fs_selftest sched_selftest kernel_only_test"
FULL="driver_selftest=input,network,usb,i2c,spi,mtd,scsi,ahci,pmu,ext4-journal poweroff_after_test"

if group_runs_case irq-route;then
	run_case "irq-route" 4 yes "loglevel=6 driver_selftest=irq,efi-native-transition kernel_only_test"
	expect_in "irq-route" "$LOGDIR/irq-route.log" \
		'IRQ route self test passed: mask=0x[0-9a-f]+' \
		"shared IRQ affinity stays on the live CPUs"
	expect_in "irq-route" "$LOGDIR/irq-route.log" \
		'selftest summary: 2 passed, 0 failed' \
		"native prepare and release transitions stay serialized"
fi

run_klog_boot(){
	local name="$1" disk="$2" args="$3" log="$LOGDIR/$1.log"
	local dtb="$LOGDIR/dtb-$name.dtb" boot_args
	local completion=() drive=()
	TESTS=$((TESTS+1))
	if ! make_dtb 1 "$dtb";then
		echo "FAIL $name: cannot build a device tree"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	boot_args=$(gadget_cmdline "$args")||{
		echo "FAIL $name: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return 1
	}
	case "$args" in
		*klog_persist=*)completion=(--wait-pattern "klog-persist: reboot notifier complete");;
	esac
	if [ -n "$disk" ];then
		drive=(-drive "if=none,file=$disk,format=raw,id=klogdisk" -device virtio-blk-pci,drive=klogdisk)
	fi
	if ! boot_qemu "$log" "${RUN_TESTS_KLOG_LIMIT:-360}" "${completion[@]}" "$QEMU" "${MACHINE[@]}" -smp 1 -m 512 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" \
		-initrd "$BUILD_DIR/test-initramfs.cpio" \
		"${drive[@]}" \
		-append "$boot_args" -serial "file:$log";then
		echo "FAIL $name: QEMU did not complete"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	local fault=0 warnings expected_sleep_warnings
	if ! check_cmdline "$log";then
		fault=1
	else
		warnings=$(grep -ac 'Unexpected kernel behavior' "$log")
		if expected_sleep_warnings=$(expected_atomic_sleep_warnings "$log");then
			warnings=$((warnings-expected_sleep_warnings))
		else
			warnings=$((warnings+1))
		fi
		if [ "$warnings" -gt 0 ];then
			fault=1
		elif [ "$name" = klog-detach ];then
			if grep -aqE \
				'Unhandled CPU Exception|Alloc mmu table failed|FAIL:|self test done: [0-9]+ passed, [1-9][0-9]* failed' \
				"$log";then
				fault=1
			elif grep -a 'PANIC' "$log"|
				grep -avE 'PANIC: logfs-selftest (complete ramoops message|ring fallback)'|
				grep -q .;then
				fault=1
			fi
		elif grep -aqE \
			'PANIC|Unhandled CPU Exception|Alloc mmu table failed|FAIL:|self test done: [0-9]+ passed, [1-9][0-9]* failed' \
			"$log";then
			fault=1
		fi
	fi
	if [ "$fault" = 1 ];then
		echo "FAIL $name: kernel fault"
		FAILURES=$((FAILURES+1))
		return 1
	fi
	record_case_log "$name" "$log"
	record_group_case "$name"
	return 0
}

run_klog_detach_case(){
	if ! group_selected klog&& ! group_selected klog-detach&& ! group_selected all;then return;fi
	if run_klog_boot klog-detach "" "loglevel=6 klog_persist=logfs driver_selftest=klog-detach kernel_only_test";then
		if grep -aq 'klog detach selftest: PASS' "$LOGDIR/klog-detach.log";then
			say "  ok   klog-detach: durable records, write faults, observer and panic isolation"
		else
			echo "FAIL klog-detach: missing kernel selftest result"
			FAILURES=$((FAILURES+1))
		fi
	fi
}

klog_drop_accounting(){
	awk '
		/klog-persist: dropped [0-9]+ records \(total [0-9]+\)/{
			for(i=1;i<=NF;i++)if($i=="dropped"&&$(i+2)=="records"&&$(i+3)=="(total"){
				delta=$(i+1)+0
				total=$(i+4)
				sub(/\).*$/, "", total)
				total+=0
				if(!delta||total!=last+delta)bad=1
				last=total
				found++
			}
		}
		END{
			if(!found||bad)exit 1
			printf "%u\n",last
		}
	' "$1"
}

klog_printk_latency(){
	local baseline stress limit
	baseline=$(sed -nE 's/.*printk latency burst: 1024 records took ([0-9]+) ms.*/\1/p' "$1"|tail -1)
	stress=$(sed -nE 's/.*printk latency burst: 1024 records took ([0-9]+) ms.*/\1/p' "$2"|tail -1)
	if [[ ! "$baseline" =~ ^[0-9]+$ ]]||[[ ! "$stress" =~ ^[0-9]+$ ]];then
		echo "FAIL klog-stress: missing printk latency measurements"
		return 1
	fi
	limit=$((baseline*3+250))
	if [ "$stress" -gt "$limit" ];then
		echo "FAIL klog-stress: printk burst took ${stress} ms, baseline ${baseline} ms"
		return 1
	fi
	say "  ok   printk latency: ${stress} ms with logfs, ${baseline} ms without logfs (limit ${limit} ms)"
}

run_klog_persist_cases(){
	local root_args dir_args invalid_args duplicate_hash bad_hash off_hash stress_drops
	local missing_log="$LOGDIR/klog-missing.log" dtb="$LOGDIR/dtb-klog-missing.dtb" boot_args
	if ! group_selected klog&& ! group_selected all;then return;fi
	printf 'HEAD=%s STATUS=%s\n' "$(git rev-parse HEAD)" "$(git status --porcelain)" >"$LOGDIR/klog-test-header.log"
	TESTS=$((TESTS+1))
	if ! make_dtb 1 "$dtb";then
		echo "FAIL klog-missing: cannot build a device tree"
		FAILURES=$((FAILURES+1))
		return
	fi
	TESTS=$((TESTS+1))
	invalid_args=$(gadget_cmdline "loglevel=6 klog_persist=logfs,dir=/AUXOS/../KLOG kernel_only_test")||{
		echo "FAIL klog-invalid-dir: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return
	}
	if boot_qemu "$LOGDIR/klog-invalid-dir.log" "${RUN_TESTS_KLOG_LIMIT:-360}" "$QEMU" \
		"${MACHINE[@]}" -smp 1 -m 512 -dtb "$dtb" \
		-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "$invalid_args" -serial "file:$LOGDIR/klog-invalid-dir.log"&&
		grep -aq 'klog-persist: invalid klog_persist command line' "$LOGDIR/klog-invalid-dir.log";then
		say "  ok   klog-invalid-dir: traversal path disables persistence"
	else
		echo "FAIL klog-invalid-dir: invalid dir was not rejected cleanly"
		FAILURES=$((FAILURES+1))
	fi
	boot_args=$(gadget_cmdline "loglevel=6 klog_persist=logfs $KERNEL")||{
		echo "FAIL klog-missing: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		return
	}
	if ! boot_qemu "$missing_log" "${RUN_TESTS_KLOG_LIMIT:-360}" --wait-pattern \
		"klog-persist: reboot notifier complete" "$QEMU" "${MACHINE[@]}" -smp 1 -m 512 \
		-dtb "$dtb" -kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
		-append "$boot_args" -serial "file:$missing_log"||
		! grep -aq 'GPT partition logfs not found; persistence skipped' "$missing_log";then
		echo "FAIL klog-missing: absent partition was not skipped cleanly"
		FAILURES=$((FAILURES+1))
	else
		say "  ok   klog-missing: absent partition skips persistence and boots"
	fi
	if run_klog_boot klog-signal "$KLOG_DISK" \
		"loglevel=6 driver_selftest=klog-signal $KERNEL"&&
		grep -aq 'klog signal property: PASS; reboot: PASS' "$LOGDIR/klog-signal.log";then
		say "  ok   klog-signal: pending signals cannot bypass persistence mutexes"
	else
		echo "FAIL klog-signal: mutex signal guard selftest"
		FAILURES=$((FAILURES+1))
	fi
	local panic_disk="$LOGDIR/klog-panic.img" panic_log="$LOGDIR/klog-panic.log" panic_hash=""
	local panic_pass=0 panic_attempt
	boot_args=$(gadget_cmdline "loglevel=6 klog_persist=logfs driver_selftest=panic-immediate panic=1")||{
		echo "FAIL klog-panic: cannot assemble a boot command line"
		FAILURES=$((FAILURES+1))
		boot_args=""
	}
	if [ -n "$boot_args" ];then
		for((panic_attempt=1;panic_attempt<=3;panic_attempt++));do
			if ! cp --reflink=auto "$KLOG_DISK" "$panic_disk";then
				echo "FAIL klog-panic: cannot copy the FAT fixture"
				break
			fi
			: > "$panic_log"
			panic_hash=""
			make_dtb 1 "$dtb"||true
			"$QEMU" "${MACHINE[@]}" -smp 1 -m 512 -dtb "$dtb" \
				-kernel "$BUILD_DIR/kernel.kern" -initrd "$BUILD_DIR/test-initramfs.cpio" \
				-drive "if=none,file=$panic_disk,format=raw,id=klogpanic" \
				-device virtio-blk-pci,drive=klogpanic -append "$boot_args" \
				-serial "file:$panic_log" >/dev/null 2>&1 &
			local panic_pid=$! panic_active=0 panic_marker=0
			for((unsigned=0;unsigned<300;unsigned++));do
				grep -aq 'logfs active:' "$panic_log"&&panic_active=1
				grep -aq 'PANIC-ARMED: deliberate immediate persistence panic test' "$panic_log"&&panic_marker=1
				if [ "$panic_active" -eq 1 ]&&[ "$panic_marker" -eq 1 ];then
					panic_hash=$(sha256sum "$panic_disk"|awk '{print $1}')
					break
				fi
				kill -0 "$panic_pid" 2>/dev/null||break
				sleep 0.2
			done
			kill -TERM "$panic_pid" 2>/dev/null||true
			wait "$panic_pid" 2>/dev/null||true
			local panic_seen=0 panic_reason=0 panic_crlf=0
			grep -aq 'logfs active:' "$panic_log"&&panic_active=1
			grep -aq 'PANIC-ARMED: deliberate immediate persistence panic test' "$panic_log"&&panic_marker=1
			for((unsigned=0;unsigned<10;unsigned++));do
				if grep -aqE 'PANIC(-ARMED)?:' "$panic_log" 2>/dev/null;then
					panic_seen=1
				fi
				grep -aq 'PANIC-ARMED: deliberate immediate persistence panic test' "$panic_log"&&panic_marker=1
				grep -aq 'PANIC: deliberate immediate persistence panic test' "$panic_log"&&panic_reason=1
				if python3 - "$panic_log" <<'PY'
import pathlib,sys
data=pathlib.Path(sys.argv[1]).read_bytes()
raise SystemExit(0 if b"PANIC-ARMED: deliberate immediate persistence panic test\r\n" in data and b"PANIC: deliberate immediate persistence panic test\r\n" in data else 1)
PY
				then panic_crlf=1;fi
				[ "$panic_seen" -eq 1 ]&&[ "$panic_marker" -eq 1 ]&&[ "$panic_reason" -eq 1 ]&&[ "$panic_crlf" -eq 1 ]&&break
				sleep 0.5
			done
			local panic_after=$(sha256sum "$panic_disk"|awk '{print $1}')
			if [ "$panic_active" -eq 1 ]&&[ "$panic_seen" -eq 1 ]&&[ "$panic_marker" -eq 1 ]&&[ "$panic_reason" -eq 1 ]&&[ "$panic_crlf" -eq 1 ]&&[ -n "$panic_hash" ]&&[ "$panic_hash" = "$panic_after" ];then
				panic_pass=1
				break
			fi
		done
		TESTS=$((TESTS+1))
		if [ "$panic_pass" -eq 1 ];then
			say "  ok   klog-panic: active logfs panic marker and reason reached serial, image unchanged"
		else
			echo "FAIL klog-panic: missing active logfs, panic marker/reason/CRLF, or logfs changed (attempts=3)"
			cp --reflink=auto "$panic_disk" "$LOGDIR/klog-panic-failed.img" 2>/dev/null||true
			FAILURES=$((FAILURES+1))
		fi
		unlink "$panic_disk"
	fi
	root_args="loglevel=6 klog_persist=logfs $KERNEL"
	duplicate_hash=$(sha256sum "$KLOG_DUP_DISK"|awk '{print $1}')
	if run_klog_boot klog-duplicate "$KLOG_DUP_DISK" "$root_args"&&
		grep -aq 'klog-persist: multiple GPT partitions named logfs; persistence skipped' \
		"$LOGDIR/klog-duplicate.log";then
		if [ "$duplicate_hash" = "$(sha256sum "$KLOG_DUP_DISK"|awk '{print $1}')" ];then
			say "  ok   klog-duplicate: refuses multiple logfs partitions without disk writes"
		else
			echo "FAIL klog-duplicate: ambiguous logfs disk contents changed"
			FAILURES=$((FAILURES+1))
		fi
	else
		echo "FAIL klog-duplicate: multiple logfs partitions were not skipped"
		FAILURES=$((FAILURES+1))
	fi
	run_klog_boot klog-root-1 "$KLOG_DISK" "$root_args"||return
	run_klog_boot klog-root-2 "$KLOG_DISK" "$root_args"||return
	off_hash=$(sha256sum "$KLOG_DISK"|awk '{print $1}')
	if run_klog_boot klog-default-off "$KLOG_DISK" "loglevel=8 klog_printk_test $KERNEL"&&
		[ "$off_hash" = "$(sha256sum "$KLOG_DISK"|awk '{print $1}')" ];then
		say "  ok   klog-default-off: a disk with logfs is unchanged"
	else
		echo "FAIL klog-default-off: disk changed or boot failed"
		FAILURES=$((FAILURES+1))
	fi
	stress_drops=""
	if run_klog_boot klog-stress "$KLOG_DISK" \
		"loglevel=8 klog_persist=logfs klog_printk_test $KERNEL"&&
		stress_drops=$(klog_drop_accounting "$LOGDIR/klog-stress.log")&&
		klog_printk_latency "$LOGDIR/klog-default-off.log" "$LOGDIR/klog-stress.log";then
		say "  ok   klog-stress: $stress_drops overwritten ring records accounted for"
	else
		echo "FAIL klog-stress: ring drop accounting was not reported"
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if python3 "$TOPDIR/utils/klog-logfs-test.py" verify "$KLOG_DISK" --minimum 4 \
		--minimum-sequence 42 --contiguous --check-clock --stress-drops "${stress_drops:-0}" \
		>"$LOGDIR/klog-root-verify.log" 2>&1;then
		say "  ok   klog-root: two boots persist ordered logs and preserve firmware hash"
	else
		echo "FAIL klog-root: persistent log verification"
		tail -30 "$LOGDIR/klog-root-verify.log"
		FAILURES=$((FAILURES+1))
	fi
	bad_hash=$(sha256sum "$KLOG_BAD_DISK"|awk '{print $1}')
	if run_klog_boot klog-corrupt "$KLOG_BAD_DISK" "$root_args"&&
		grep -aq 'klog-persist: disabled' "$LOGDIR/klog-corrupt.log";then
		if [ "$bad_hash" = "$(sha256sum "$KLOG_BAD_DISK"|awk '{print $1}')" ];then
			say "  ok   klog-corrupt: damaged FAT disables persistence without writes"
		else
			echo "FAIL klog-corrupt: damaged logfs contents changed during startup"
			FAILURES=$((FAILURES+1))
		fi
	else
		echo "FAIL klog-corrupt: damaged FAT was not isolated"
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if run_klog_boot klog-volume-full "$KLOG_FULL_DISK" "$root_args"&&
		grep -aq 'klog-persist: disabled: No space left on device' "$LOGDIR/klog-volume-full.log"&&
		python3 "$TOPDIR/utils/klog-logfs-test.py" verify-full "$KLOG_FULL_DISK" \
		>"$LOGDIR/klog-full-verify.log" 2>&1;then
		say "  ok   klog-volume-full: stops writing and preserves firmware on a full FAT volume"
	else
		echo "FAIL klog-volume-full: did not stop cleanly or changed firmware data"
		tail -30 "$LOGDIR/klog-full-verify.log" 2>/dev/null||true
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if run_klog_boot klog-quota-small "$KLOG_SMALL_QUOTA_DISK" \
		"loglevel=6 klog_persist=logfs,quota=1 $KERNEL"&&
		grep -aq 'klog-persist: disabled: No space left on device' \
			"$LOGDIR/klog-quota-small.log"&&
		python3 "$TOPDIR/utils/klog-logfs-test.py" verify-small-quota "$KLOG_SMALL_QUOTA_DISK" \
			>"$LOGDIR/klog-quota-small-verify.log" 2>&1;then
		say "  ok   klog-quota-small: sub-header quota rejects without deleting the seed log"
	else
		echo "FAIL klog-quota-small: invalid quota changed existing logfs files"
		tail -30 "$LOGDIR/klog-quota-small-verify.log" 2>/dev/null||true
		FAILURES=$((FAILURES+1))
	fi
	dir_args="loglevel=6 klog_persist=logfs,dir=/AUXOS/KLOG,keep=2,quota=128K $KERNEL"
	run_klog_boot klog-dir-1 "$KLOG_DIR_DISK" "$dir_args"||return
	run_klog_boot klog-dir-2 "$KLOG_DIR_DISK" "$dir_args"||return
	run_klog_boot klog-dir-3 "$KLOG_DIR_DISK" "$dir_args"||return
	TESTS=$((TESTS+1))
	if python3 "$TOPDIR/utils/klog-logfs-test.py" verify "$KLOG_DIR_DISK" \
		--minimum 2 --minimum-sequence 2 --keep 2 --quota 131072 \
		>"$LOGDIR/klog-dir-verify.log" 2>&1;then
		say "  ok   klog-dir: configured directory, quota and rotation preserve firmware hash"
	else
		echo "FAIL klog-dir: persistent log verification"
		tail -30 "$LOGDIR/klog-dir-verify.log"
		FAILURES=$((FAILURES+1))
	fi
	run_klog_boot klog-quota "$KLOG_QUOTA_DISK" "loglevel=6 klog_persist=logfs,quota=64K $KERNEL"||return
	TESTS=$((TESTS+1))
	if python3 "$TOPDIR/utils/klog-logfs-test.py" verify "$KLOG_QUOTA_DISK" \
		--minimum 1 --minimum-sequence 43 --keep 1 --quota 65536 \
		>"$LOGDIR/klog-quota-verify.log" 2>&1;then
		say "  ok   klog-quota: oldest log was removed to fit the byte quota"
	else
		echo "FAIL klog-quota: byte quota or eviction verification"
		tail -30 "$LOGDIR/klog-quota-verify.log"
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if run_klog_boot klog-foreign-fill "$KLOG_FOREIGN_DISK" "$root_args"&&
		grep -aqE 'klog-persist: (disabled|logfs quota or free space exhausted; persistence stopped)' \
			"$LOGDIR/klog-foreign-fill.log"&&
		python3 "$TOPDIR/utils/klog-logfs-test.py" verify-foreign "$KLOG_FOREIGN_DISK" \
		>"$LOGDIR/klog-foreign-verify.log" 2>&1;then
		say "  ok   klog-foreign-fill: foreign files stay intact when free space runs out"
	else
		echo "FAIL klog-foreign-fill: foreign files changed or no clean stop"
		tail -20 "$LOGDIR/klog-foreign-verify.log" 2>/dev/null||true
		FAILURES=$((FAILURES+1))
	fi
	TESTS=$((TESTS+1))
	if run_klog_boot klog-dir-nondir "$KLOG_NONDIR_DISK" \
		"loglevel=6 klog_persist=logfs,dir=/AUXOS/KLOG mm_selftest fs_selftest sched_selftest kernel_only_test"&&
		grep -aq 'klog-persist: disabled: Not a directory' "$LOGDIR/klog-dir-nondir.log"&&
		python3 "$TOPDIR/utils/klog-logfs-test.py" verify-nondir "$KLOG_NONDIR_DISK" \
		>"$LOGDIR/klog-dir-nondir-verify.log" 2>&1;then
		say "  ok   klog-dir-nondir: preserves files and disables a non-directory path"
	else
		echo "FAIL klog-dir-nondir: existing file was modified or accepted as a directory"
		FAILURES=$((FAILURES+1))
		tail -30 "$LOGDIR/klog-dir-nondir-verify.log" 2>/dev/null||true
	fi
}

if group_selected wakeup;then
	run_case "wakeup-smp1" 1 yes "loglevel=6 driver_selftest=wakeup kernel_only_test"
	expect_in "wakeup-smp1" "$LOGDIR/wakeup-smp1.log" \
		'wakeup self test done: [1-9][0-9]* passed, 0 failed' \
		"bounded wake sources and leases pass their selftest"
fi

if [ "${CONFIG_FULL_SELFTEST:-n}" = y ]&&group_selected s2idle;then
	S2IDLE_ARGS="loglevel=6 reboot_no_action_test s2idle_backend driver_selftest=s2idle poweroff_after_test ktest_only=s2idle"
	run_case "s2idle-smp1" 1 yes "$S2IDLE_ARGS"
	run_case "s2idle-smp4" 4 yes "$S2IDLE_ARGS"
	run_case "s2idle-no-backend" 1 yes "loglevel=6 poweroff_after_test ktest_only=s2idle-unsupported"
	for profile in s2idle-smp1 s2idle-smp4;do
		expect_in "$profile" "$LOGDIR/$profile.log" 's2idle self test done: [1-9][0-9]* passed, 0 failed' \
			"three RTC interrupts thaw EL0 and every secondary CPU"
	done
	for profile in s2idle-smp1 s2idle-smp4 s2idle-no-backend;do
		expect_in "$profile" "$LOGDIR/$profile.log" 'ktest: [1-9][0-9]* passed, 0 failed' \
			"suspend bus ownership, quotas and failure paths"
	done
fi

if [ "${CONFIG_SELFTEST:-n}" = y ]&&group_selected devpm;then
	for profile in devpm-smp1 devpm-smp4;do
		run_case "$profile" "${profile#devpm-smp}" yes "loglevel=6 driver_selftest=devpm kernel_only_test"
		expect_in "$profile" "$LOGDIR/$profile.log" 'devpm self test done: [1-9][0-9]* passed, 0 failed' \
			"device suspend order, rollback and lifecycle window"
	done
fi

if [ "${CONFIG_FULL_SELFTEST:-n}" = y ]&&group_matches_case s2idle-pmic-rtc;then
	run_case "s2idle-pmic-rtc" 1 yes "loglevel=6 s2idle_backend driver_selftest=qcom-pmic-rtc kernel_only_test"
	expect_in "s2idle-pmic-rtc" "$LOGDIR/s2idle-pmic-rtc.log" \
		'Qualcomm PMIC RTC: [1-9][0-9]* passed, 0 failed, wake checked, deadline checked' \
		"a usable PMIC alarm arms, signals once and withdraws its wake IRQ"
fi

if [ "${CONFIG_FULL_SELFTEST:-n}" = y ]&&group_matches_case s2idle-ipcbus-rtc;then
	run_case "s2idle-ipcbus-rtc" 1 yes "loglevel=6 s2idle_backend driver_selftest=ipcbus-rtc kernel_only_test"
	expect_in "s2idle-ipcbus-rtc" "$LOGDIR/s2idle-ipcbus-rtc.log" 'RTC wake IRQ tickets checked' \
		"an RTC alarm event finishes its wake IRQ ticket"
	expect_in "s2idle-ipcbus-rtc" "$LOGDIR/s2idle-ipcbus-rtc.log" \
		'IPCBUS RTC self test done: [1-9][0-9]* passed, 0 failed' \
		"the RTC object publishes time and alarm changes"
fi

# Preserve the complete kernel test context while userspace runs separately.
# The short kernel guest userspace exit follows the normal init handshake.
if group_selected writeback;then
	run_case "writeback-smp1" 1 no "loglevel=6 driver_selftest=writeback kernel_only_test"
	expect_in "writeback-smp1" "$LOGDIR/writeback-smp1.log" \
		'writeback self test done: [1-9][0-9]* passed, 0 failed' \
		"delayed writeback policy selftest passes"
fi
if group_selected shmem-uncached;then
	if [ "${CONFIG_FULL_SELFTEST:-n}" != y ];then
		echo "FAIL shmem-uncached: CONFIG_FULL_SELFTEST is required"
		FAILURES=$((FAILURES+1))
	else
		run_case "shmem-uncached-smp1" 1 yes \
			"loglevel=6 driver_selftest=shmem-uncached poweroff_after_test kernel_only_test"
		expect_in "shmem-uncached-smp1" "$LOGDIR/shmem-uncached-smp1.log" \
			'Uncached SHM self test: [1-9][0-9]* passed, 0 failed' \
			"uncached shared memory and alias reuse pass with smp1"
		run_case "shmem-uncached-smp4" 4 yes \
			"loglevel=6 driver_selftest=shmem-uncached poweroff_after_test kernel_only_test"
		expect_in "shmem-uncached-smp4" "$LOGDIR/shmem-uncached-smp4.log" \
			'Uncached SHM self test: [1-9][0-9]* passed, 0 failed' \
			"uncached shared memory and alias reuse pass with smp4"
	fi
fi
queue_case "all-kernel-smp1" 1 yes \
	"loglevel=6 mm_selftest fs_selftest sched_selftest driver_selftest=all poweroff_after_test ktest_only=sched-yield" ext-rofs
queue_case "all-smp1" 1 yes \
	"loglevel=7 $FULL tombstone_test_allow_tmpfs tombstone_ready_delay_ms=2000" ext-rofs-fat
run_case "device-cache-smp1" 1 no \
	"loglevel=6 driver_selftest=device-cache-production,device-cache-conflict,device-cache-mapping,device-cache-range kernel_only_test"

if [ "${CONFIG_ARM_SMMU:-}" = y ]&&[ "${CONFIG_FULL_SELFTEST:-}" = y ];then
	run_case "arm-smmu-handoff" 1 yes "loglevel=7 driver_selftest=arm-smmu-handoff,arm-smmu,arm-smmu-irq kernel_only_test"
	expect_in "arm-smmu-handoff" "$LOGDIR/arm-smmu-handoff.log" \
		'ARM SMMU handoff self test done: [1-9][0-9]* passed, 0 failed' "stream handoff preserves the selected policy"
	expect_in "arm-smmu-handoff" "$LOGDIR/arm-smmu-handoff.log" \
		'=== ARM SMMU self test: [1-9][0-9]* passed, 0 failed ===' "handoff table changes keep translation enabled"
	expect_in "arm-smmu-handoff" "$LOGDIR/arm-smmu-handoff.log" \
		'SMMU IRQs honor global, context, firmware and teardown ownership' "unpublished IRQ-owned contexts are serviced"
fi

if [ "${CONFIG_FULL_SELFTEST:-}" = y ];then
	run_case "fat-write-crash" 1 yes \
		"loglevel=6 driver_selftest=fat-write-crash kernel_only_test"
fi

if [ "${CONFIG_UFS:-n}" = y ]&&[ "${CONFIG_FULL_SELFTEST:-n}" = y ];then
	run_case "ufs-policy" 2 yes "loglevel=6 driver_selftest=storage-readonly,ufs-qcom-protocol,ufs-staged-write-policy kernel_only_test"
	for test in 'Storage read-only' 'Qualcomm UFS protocol' 'UFS staged write policy';do
		expect_in "ufs-policy" "$LOGDIR/ufs-policy.log" \
			"$test self test: [1-9][0-9]* passed, 0 failed" "$test selftest passes"
	done
elif group_selected ufs-policy;then
	echo "FAIL ufs-policy: CONFIG_UFS and CONFIG_FULL_SELFTEST are required"
	FAILURES=$((FAILURES+1))
fi

for cpus in 1 4;do
	run_case "dmabuf-smp$cpus" "$cpus" sync-file \
		"loglevel=6 driver_selftest=sync-file,sync-file-linux,sync-file-race,media-buffers kernel_only_test"
	expect_in "dmabuf-smp$cpus" "$LOGDIR/dmabuf-smp$cpus.log" \
		'sync-file self test: [1-9][0-9]* passed, 0 failed' "DMA fence core and sync_file ioctls pass"
	expect_in "dmabuf-smp$cpus" "$LOGDIR/dmabuf-smp$cpus.log" \
		'Linux sync_file probe: [1-9][0-9]* passed, 0 failed' "system Linux sync_file ABI passes"
	expect_in "dmabuf-smp$cpus" "$LOGDIR/dmabuf-smp$cpus.log" \
		'sync-file close/signal race: 256 passed, 0 failed' "concurrent close and signal retain callback storage"
	expect_in "dmabuf-smp$cpus" "$LOGDIR/dmabuf-smp$cpus.log" \
		'media buffer self test: [1-9][0-9]* passed, 0 failed' "shared media buffer lifetime and DMA retirement pass"
done

run_case "battstats-help" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=ktools"
expect_in "battstats-help" "$LOGDIR/battstats-help.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"battstats accepts help after an ignored operand"

run_case "pdeath-zombie" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=pdeath-zombie"
expect_in "pdeath-zombie" "$LOGDIR/pdeath-zombie.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"parent death notification survives a zombie child and reparenting"

run_case "child-autoreap" 4 yes \
	"loglevel=6 poweroff_after_test ktest_only=child-autoreap"
expect_in "child-autoreap" "$LOGDIR/child-autoreap.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"children of a process that ignores SIGCHLD or set SA_NOCLDWAIT leave no zombie"

run_case "child-wait" 4 yes "loglevel=6 poweroff_after_test ktest_only=child-wait"
expect_in "child-wait" "$LOGDIR/child-wait.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"every change of a child wakes a parent asleep in a wait for it"

run_case "pdeath-many" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=pdeath-many"
expect_in "pdeath-many" "$LOGDIR/pdeath-many.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"parent death batching covers multiple children"
if group_selected ufs-write;then
	run_case "ufs-write-smp1" 2 yes \
		"loglevel=6 driver_selftest=ufs-write ufs_write_phase=write poweroff_after_test ktest_only=ufs-write-image" ufs-write
	run_case "ufs-write-persist-smp1" 2 yes \
		"loglevel=6 driver_selftest=ufs-write ufs_write_phase=verify poweroff_after_test ktest_only=sched-yield" ufs-write
	run_case "ufs-write-bench-smp1" 1 yes \
		"loglevel=6 poweroff_after_test ktest_only=ufs-io-bench" ufs-write
	run_case "ufs-write-lun-smp1" 1 yes \
		"loglevel=6 driver_selftest=scsi,scsi-rescan,block-txn-close,ufs-qcom-protocol,ufs-qcom-mcq,storage-readonly poweroff_after_test" ufs-write
	run_case "ufs-write-nvme" 2 yes \
		"loglevel=6 driver_selftest=nvme-io kernel_only_test" nvme-io
	expect_in "ufs-write" "$LOGDIR/ufs-write-nvme.log" \
		'NVMe I/O self test done: 1 passed, 0 failed' \
		"NVMe writes read back through every PRP form"
	expect_in "ufs-write" "$LOGDIR/ufs-write-smp1.log" \
		'UFS write self test done: [1-9][0-9]* passed, 0 failed' \
		"UFS partition write, error and concurrency checks execute"
	expect_in "ufs-write" "$LOGDIR/ufs-write-smp1.log" \
		'ktest: [1-9][0-9]* passed, 0 failed' \
		"the root image writer streams, verifies and rejects oversized images"
	expect_in "ufs-write" "$LOGDIR/ufs-write-persist-smp1.log" \
		'UFS write self test done: [1-9][0-9]* passed, 0 failed' \
		"UFS partition contents survive a reboot"
	expect_in "ufs-write" "$LOGDIR/ufs-write-bench-smp1.log" \
		'ktest: [1-9][0-9]* passed, 0 failed' \
		"UFS write throughput completes with per-write and final flushes"
	expect_in "ufs-write" "$LOGDIR/ufs-write-lun-smp1.log" \
		'SCSI self test done: [1-9][0-9]* passed, 0 failed' \
		"SCSI rescan and boot-LUN policy tests pass"
	expect_in "ufs-write" "$LOGDIR/ufs-write-lun-smp1.log" \
		'Qualcomm UFS protocol self test: [1-9][0-9]* passed, 0 failed' \
		"UFS boot-LUN and RPMB separation checks pass"
	expect_in "ufs-write" "$LOGDIR/ufs-write-lun-smp1.log" \
		'block transaction close self test: [1-9][0-9]* passed, 0 failed' \
		"transaction close waits for a live nested writer"
	expect_in "ufs-write" "$LOGDIR/ufs-write-lun-smp1.log" \
		'SCSI rescan partition self test: [1-9][0-9]* passed, 0 failed' \
		"rescan preserves bounded partition lengths"
fi
run_case "security-core" 1 no \
	"loglevel=6 driver_selftest=security-core security_test=yes security_blob_test=yes kernel_only_test" none
expect_in "security-core" "$LOGDIR/security-core.log" \
	'security core: blob and denial propagation passed' "security hook denial reaches the caller"
run_case "mac-services" 1 no \
	"loglevel=6 driver_selftest=mac-services kernel_only_test" none
expect_in "mac-services" "$LOGDIR/mac-services.log" \
	'MAC service policy passed' "boot policy separates service domains and objects"
run_case "mac-services-live" 2 yes \
	"loglevel=6 sec.mode=enforcing driver_selftest=mac-service-labels poweroff_after_test ktest_only=mac-services-live" none
expect_in "mac-services-live" "$LOGDIR/mac-services-live.log" \
	'ktest: 15 passed, 0 failed, 0 skipped' "services reach readiness in their domains under enforcement"
run_case "mac-adb-shell" 1 yes \
	"loglevel=6 sec.mode=enforcing driver_selftest=adb-mac-shell kernel_only_test" none
expect_in "mac-adb-shell" "$LOGDIR/mac-adb-shell.log" \
	'ADB shell MAC context passed' "ADB shell inherits its own domain"
if [ "${MAC_ENFORCING_TEST:-0}" = 1 ];then
	run_case "security-mac-enforcing" 4 mac \
		"loglevel=6 driver_selftest=mac-enforcement mac_test=yes kernel_only_test" none
	expect_in "security-mac-enforcing" "$LOGDIR/security-mac-enforcing.log" \
		'selftest summary: 1 passed, 0 failed' "MAC enforcing objects, replacement and locking"
	for mode in 0 1;do
		expect_in "security-mac-enforcing" "$LOGDIR/security-mac-enforcing.log" \
			"avc: denied .*write.*scontext=system_u:system_r:test_denied_t:s0 tcontext=system_u:object_r:test_object_t:s0 tclass=file permissive=$mode" \
			"MAC denial in kmsg with permissive=$mode"
		for denied in file:link file:rename file:unlink dir:mounton filesystem:mount;do
			expect_in "security-mac-enforcing" "$LOGDIR/security-mac-enforcing.log" \
				"avc: denied \{ ${denied#*:} \} .*scontext=system_u:system_r:test_vfs_source_t:s0 .*tclass=${denied%:*} permissive=$mode" \
				"MAC records a denied $denied with permissive=$mode"
		done
	done
	expect_in "security-mac-enforcing" "$LOGDIR/security-mac-enforcing.log" \
		'MAC test: a denial flood cannot rotate an earlier audit record out of the ring PASS' \
		"MAC denial flood keeps an earlier audit record"
	expect_in "security-mac-enforcing" "$LOGDIR/security-mac-enforcing.log" \
		'avc: denied \{ unlink \} .*scontext=system_u:system_r:test_device_reader_t:s0 .*tclass=file permissive=0' \
		"a denial right before powering off is written out"
	expect_in "security-mac-enforcing" "$LOGDIR/security-mac-enforcing.log" \
		'audit: 7 more records were rate limited' \
		"and so is how many more there were"
fi
run_case "security-user" 1 yes \
	"loglevel=6 security_test=yes poweroff_after_test ktest_only=security-hooks,security-abi,access-devnode,audit-security" none
expect_in "security-user" "$LOGDIR/security-user.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' "security veto reaches userspace"
run_case "security-capability" 4 yes \
	"loglevel=6 poweroff_after_test ktest_only=security-p0,security-p0-ptrace,security-p0-net,creds,role" none
expect_in "security-capability" "$LOGDIR/security-capability.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' "capability and credential regressions"
run_case "role-exec" 1 yes \
	"loglevel=6 driver_selftest=role-exec kernel_only_test"
expect_in "role-exec" "$LOGDIR/role-exec.log" \
	'role exec self test: [1-9][0-9]* passed, 0 failed' \
	"service roles are cleared when exec changes their authorized IDs"
run_case "procfs" 4 yes "loglevel=6 poweroff_after_test ktest_only=procfs"
expect_in "procfs" "$LOGDIR/procfs.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' "Linux procfs format and access checks"
if group_selected security;then
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		AUDIT_TEST_OUTPUT="$LOGDIR/audit-persistence" \
		python3 "$TOPDIR/utils/test-audit-persistence.py" >"$LOGDIR/audit-persistence.log" 2>&1;then
		say "  ok   security-persistence: audit survives rotation and reboot"
	else
		echo "FAIL security-persistence"
		tail -30 "$LOGDIR/audit-persistence.log"
		FAILURES=$((FAILURES+1))
	fi
fi

run_case "qcom-scm-dload-default-smp1" 1 yes \
	"loglevel=7 driver_selftest=qcom-scm-dload,qcom-scm,qcom-scm-boot kernel_only_test"
expect_in "qcom-scm-dload-default-smp1" "$LOGDIR/qcom-scm-dload-default-smp1.log" \
	'Qualcomm SCM download mode self test: [1-9][0-9]* passed, 0 failed' \
	"SCM download mode default policy fixture executes"
if [ "${CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY:-n}" = y ];then
	expect_in "qcom-scm-dload-default-smp1" "$LOGDIR/qcom-scm-dload-default-smp1.log" \
		'qcom-scm dload probe fixture source=0 requested=1 mode=0' \
		"SCM off-only policy clears the rejected default probe"
else
	expect_in "qcom-scm-dload-default-smp1" "$LOGDIR/qcom-scm-dload-default-smp1.log" \
		'qcom-scm dload probe fixture source=0 requested=1 mode=1' \
		"SCM default policy reaches a verified full-mode probe"
fi
run_case "qcom-scm-dload-off-smp1" 1 yes \
	"loglevel=7 qcom_scm.download_mode=0 driver_selftest=qcom-scm-dload,qcom-scm,qcom-scm-boot kernel_only_test"
expect_in "qcom-scm-dload-off-smp1" "$LOGDIR/qcom-scm-dload-off-smp1.log" \
	'Qualcomm SCM download mode self test: [1-9][0-9]* passed, 0 failed' \
	"SCM download mode explicit off fixture executes"
expect_in "qcom-scm-dload-off-smp1" "$LOGDIR/qcom-scm-dload-off-smp1.log" \
	'qcom-scm dload probe fixture source=1 requested=0 mode=0' \
	"SCM explicit off policy reaches a verified off probe"
run_case "gunyah-wdt-early-smp1" 1 yes \
	"loglevel=7 driver_selftest=gunyah-wdt-early kernel_only_test"
expect_in "gunyah-wdt-early-smp1" "$LOGDIR/gunyah-wdt-early-smp1.log" \
	'Gunyah watchdog and SCM early hooks self test: [1-9][0-9]* passed, 0 failed' \
	"Gunyah watchdog early arm and SCM early reboot hook execute without failures"

if group_explicit virt-clients;then
	run_case "virt-clients-alone-smp1" 1 yes \
		"loglevel=6 driver_selftest=virt-device-bus,virt-run-page,virt-uart kernel_only_test poweroff_after_test"
	expect_in "virt-clients-alone-smp1" "$LOGDIR/virt-clients-alone-smp1.log" \
		'virt device bus self test done: [1-9][0-9]* passed, 0 failed' \
		"virt device-bus client test passes alone"
	expect_in "virt-clients-alone-smp1" "$LOGDIR/virt-clients-alone-smp1.log" \
		'virt run page self test done: [1-9][0-9]* passed, 0 failed' \
		"virt run-page client test passes alone"
	expect_in "virt-clients-alone-smp1" "$LOGDIR/virt-clients-alone-smp1.log" \
		'virt UART self test done: [1-9][0-9]* passed, 0 failed' \
		"virt UART client test passes alone"
	run_case "virt-clients-after-bus-smp1" 1 yes \
		"loglevel=6 driver_selftest=virt-bus,virt-device-bus,virt-run-page,virt-uart kernel_only_test poweroff_after_test"
	expect_in "virt-clients-after-bus-smp1" "$LOGDIR/virt-clients-after-bus-smp1.log" \
		'virt bus self test done: [1-9][0-9]* passed, 0 failed, 0 skipped' \
		"virt-bus passes before the three VM clients"
	expect_in "virt-clients-after-bus-smp1" "$LOGDIR/virt-clients-after-bus-smp1.log" \
		'virt device bus self test done: [1-9][0-9]* passed, 0 failed' \
		"virt device-bus client passes after virt-bus"
	expect_in "virt-clients-after-bus-smp1" "$LOGDIR/virt-clients-after-bus-smp1.log" \
		'virt run page self test done: [1-9][0-9]* passed, 0 failed' \
		"virt run-page client passes after virt-bus"
	expect_in "virt-clients-after-bus-smp1" "$LOGDIR/virt-clients-after-bus-smp1.log" \
		'virt UART self test done: [1-9][0-9]* passed, 0 failed' \
		"virt UART client passes after virt-bus"
fi

if group_explicit ktz8866;then
	run_case "ktz8866-smp1" 1 yes \
		"loglevel=6 driver_selftest=ktz8866-cleanup kernel_only_test poweroff_after_test"
	expect_in "ktz8866-smp1" "$LOGDIR/ktz8866-smp1.log" \
		'KTZ8866 cleanup self test done: [1-9][0-9]* passed, 0 failed' \
		"KTZ8866 cleanup restores the published target after a stop failure"
fi

run_case "efi-net" 4 no "loglevel=6 driver_selftest=efi-net,efi-net-regression,efi-net-ip6-config kernel_only_test" net
expect_in "efi-net" "$LOGDIR/efi-net.log" \
	'EFI network self test done: [1-9][0-9]* passed, 0 failed' \
	"EFI network protocols execute in the full suite"
expect_in "efi-net" "$LOGDIR/efi-net.log" \
	'EFI network regression self test done: [1-9][0-9]* passed, 0 failed' \
	"EFI network allocation and lifetime regressions execute"
expect_in "efi-net" "$LOGDIR/efi-net.log" \
	'EFI network probe passed' "native EFI network traffic succeeds"
expect_in "efi-net" "$LOGDIR/efi-net.log" \
	'EFI IPv6 configuration probe passed' "native EFI IPv6 configuration succeeds"
expect_in "efi-net" "$LOGDIR/efi-net.log" \
	'EFI IPv6 configuration self test done: [1-9][0-9]* passed, 0 failed' \
	"EFI IPv6 configuration uses scoped native state"
expect_in "efi-net" "$LOGDIR/efi-net.log" \
	'started 3/3 secondary cpus' "EFI network boot brings all four CPUs online"

run_case "efi-net-bootstrap" 1 no "loglevel=6 driver_selftest=network kernel_only_test"
expect_in "efi-net-bootstrap" "$LOGDIR/efi-net-bootstrap.log" \
	'selftest summary: [1-9][0-9]* passed, 0 failed' \
	"IPv4 bootstrap routing and socket regressions pass"

for cpus in 1 4;do
	run_case "efi-wifi-smp$cpus" "$cpus" no \
		"loglevel=6 driver_selftest=efi-wifi kernel_only_test"
	expect_in "efi-wifi-smp$cpus" "$LOGDIR/efi-wifi-smp$cpus.log" \
		'EFI WiFi self test done: [1-9][0-9]* passed, 0 failed' \
		"EFI WiFi multi-Runtime provider selftest passes at smp$cpus"
done
run_case "storage-mgmt" 2 yes \
	"loglevel=6 driver_selftest=storage-mgmt,storage-discard storage_discard_test=1 storage_virtio=vdd1 storage_ufs=sda1 storage_ro=vdc kernel_only_test" storage-mgmt
expect_in "storage-mgmt" "$LOGDIR/storage-mgmt.log" \
	'storage management core self test done: [1-9][0-9]* passed, 0 failed' \
	"block discard, alignment, claims and secure erase requests execute"
expect_in "storage-mgmt" "$LOGDIR/storage-mgmt.log" \
	'storage discard self test done: [1-9][0-9]* passed, 0 failed' \
	"virtio-blk and UFS discard obey their advertised limits"
run_case "storage-mgmt-cli" 2 yes \
	"loglevel=6 poweroff_after_test ktest_only=storage-mgmt-cli" storage-mgmt
expect_in "storage-mgmt-cli" "$LOGDIR/storage-mgmt-cli.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"storage commands enforce root, ranges, manifests and protected names"

# NV needs the emulated max CPU and EL2 even when the other guests use KVM.
run_case "efi-nv-smp1" 1 yes \
	"loglevel=6 driver_selftest=arm64-stage1-nv,efi-nv,efi-translation-lease,efi-vm virt_test_engine=nvhe kernel_only_test"
expect_in "efi-nv-smp1" "$LOGDIR/efi-nv-smp1.log" \
	'EFI VM self test done: [1-9][0-9]* passed, 0 failed' "EFI VM handoff preserves the nVHE host"
expect_in "efi-nv-smp1" "$LOGDIR/efi-nv-smp1.log" \
	'ARM64 Stage1 NV registers self test done: [1-9][0-9]* passed, 0 failed' \
	"native NV translation controls execute"
expect_in "efi-nv-smp1" "$LOGDIR/efi-nv-smp1.log" \
	'EFI native EL2 self test done: [1-9][0-9]* passed, 0 failed' \
	"native EFI NV banks and isolation execute on one CPU"
expect_in "efi-nv-smp1" "$LOGDIR/efi-nv-smp1.log" \
	'EFI translation lease self test done: [1-9][0-9]* passed, 0 failed' \
	"translation publishers and readers complete after native NV execution"
expect_in "efi-nv-smp1" "$LOGDIR/efi-nv-smp1.log" \
	'kernel-only tests finished, powering off' \
	"NV and translation lease tests reach orderly shutdown"

run_case "efi-el1-vhe-smp4" 4 yes \
	"loglevel=6 driver_selftest=efi-el1,efi-identity,efi-device-window,efi-translation-lease,efi-vm kernel_only_test"
expect_in "efi-el1-vhe-smp4" "$LOGDIR/efi-el1-vhe-smp4.log" \
	'EFI device window self test done: [1-9][0-9]* passed, 0 failed' "native firmware maps several device windows"
expect_in "efi-el1-vhe-smp4" "$LOGDIR/efi-el1-vhe-smp4.log" \
	'EFI VM self test done: [1-9][0-9]* passed, 0 failed' "EFI VM handoff preserves the VHE host"
expect_in "efi-el1-vhe-smp4" "$LOGDIR/efi-el1-vhe-smp4.log" \
	'VHE host uses EL2 with E2H/TGE' "EFI EL1 executes under a VHE host"
expect_in "efi-el1-vhe-smp4" "$LOGDIR/efi-el1-vhe-smp4.log" \
	'EFI_EL1_BRIDGE_PASS' "EL1 service bridging executes"
expect_in "efi-el1-vhe-smp4" "$LOGDIR/efi-el1-vhe-smp4.log" \
	'EFI EL1 self test done: [1-9][0-9]* passed, 0 failed' \
	"EL1 images and isolation finish on four CPUs"
expect_in "efi-el1-vhe-smp4" "$LOGDIR/efi-el1-vhe-smp4.log" \
	'EFI identity table self test done: [1-9][0-9]* passed, 0 failed' \
	"identity tables complete after VHE EL1 execution"
expect_in "efi-el1-vhe-smp4" "$LOGDIR/efi-el1-vhe-smp4.log" \
	'EFI translation lease self test done: [1-9][0-9]* passed, 0 failed' \
	"translation leases complete after VHE EL1 execution"
expect_in "efi-el1-vhe-smp4" "$LOGDIR/efi-el1-vhe-smp4.log" \
	'kernel-only tests finished, powering off' "VHE EL1 tests reach orderly shutdown"

for cpus in 1 4;do
	queue_case "nomap-smp$cpus" "$cpus" yes \
		"loglevel=6 nomap_fixture driver_selftest=fdt-reserved kernel_only_test"
done
# A kexec handover from a fragmented system (utils/kexec-unusable-fixture.py).
queue_case "fmreclaim-smp1" 1 yes "loglevel=6 driver_selftest=fmreclaim kernel_only_test"
queue_case "kexec-unusable-smp1" 1 yes "loglevel=6 acpi=on mm_selftest mm_handover_only kernel_only_test"
queue_case "kexec-unusable-fmreclaim" 1 yes "loglevel=6 fmreclaim=1 driver_selftest=fmreclaim kernel_only_test"
queue_case "kexec-unusable-dense" 4 yes \
	"loglevel=6 driver_selftest=thermal-status-fixture esysmgr_test tombstone_test_allow_tmpfs smbios_dtb=/smbios-test.dtb" esysmgr
queue_case "kexec-unusable-single" 4 yes "loglevel=6 esysmgr_test tombstone_test_allow_tmpfs smbios_dtb=/smbios-test.dtb"
queue_case "stack-pages-smp4" 4 yes "loglevel=6 stack_pages_test mm_selftest sched_selftest driver_selftest=exception-cost kernel_only_test"
flush_cases
run_stack_overflow_case
run_nomap_failure_case
run_alloc_ranges_failure_case
run_klog_persist_cases
run_klog_detach_case
for cpus in 1 4;do
	expect_in "nomap-smp$cpus" "$LOGDIR/nomap-smp$cpus.log" \
		'reserved memory self test done: [1-9][0-9]* passed, 0 failed' \
		"reserved memory respects no-map and retains ordinary cacheable RAM"
done
expect_in "kexec-unusable-smp1" "$LOGDIR/kexec-unusable-smp1.log" \
	'boot page table pool: [0-9]* bytes for [0-9]* bytes of RAM in [0-9]* pieces' \
	"a fragmented handover's page tables come in pieces"
expect_in "fmreclaim-smp1" "$LOGDIR/fmreclaim-smp1.log" \
	'fmreclaim probe: [1-9][0-9]* passed, 0 failed' \
	"the production fmreclaim handoff fixtures pass"
expect_in "kexec-unusable-fmreclaim" "$LOGDIR/kexec-unusable-fmreclaim.log" \
	'fmreclaim probe: [1-9][0-9]* passed, 0 failed' \
	"the small holes of a fragmented handover are tried and kept"
expect_in "fmreclaim-smp1" "$LOGDIR/fmreclaim-smp1.log" \
	'kernel-only tests finished, powering off' "fmreclaim tests reach orderly shutdown"
expect_in "kexec-unusable-smp1" "$LOGDIR/kexec-unusable-smp1.log" \
	'page metadata: [0-9]* bytes in [0-9]* pieces' \
	"a fragmented handover's page array comes in pieces"
expect_in "kexec-unusable-smp1" "$LOGDIR/kexec-unusable-smp1.log" \
	'unusable bitmap in force: [1-9][0-9]* marked pages in the RAM banks and [1-9][0-9]* in other entries, 0 mapped, 0 managed' \
	"no marked page is mapped or allocated, reserved nodes included"
expect_in "kexec-unusable-smp1" "$LOGDIR/kexec-unusable-smp1.log" \
	'kexec handover self test done: [1-9][0-9]* passed, 0 failed' \
	"the handover's memory checks pass after a fragmented handover"
for mode in dense single;do
	expect_in "kexec-unusable-$mode" "$LOGDIR/kexec-unusable-$mode.log" \
		'page metadata: [0-9]* bytes in [0-9]* pieces, mapped side by side' \
		"the page array is made of single pages where no run holds a part of it"
	expect_in "kexec-unusable-$mode" "$LOGDIR/kexec-unusable-$mode.log" \
		'started 3/3 secondary cpus' "every CPU starts there"
	expect_in "kexec-unusable-$mode" "$LOGDIR/kexec-unusable-$mode.log" \
		'ktest esysmgr: [1-9][0-9]* passed, 0 failed' \
		"the service manager boots and passes its checks there"
done
expect_in "stack-pages-smp4" "$LOGDIR/stack-pages-smp4.log" \
	'memory management self test done: [1-9][0-9]* passed, 0 failed' \
	"the memory tests pass with every stack of single pages"
expect_in "stack-pages-smp4" "$LOGDIR/stack-pages-smp4.log" \
	'kernel-only tests finished, powering off' "the scheduler tests do too, and the system shuts down"
run_kexec_unusable_panic_case marker 'No such file or directory' \
	"a handover without its bitmap refuses the old system's memory"
run_kexec_unusable_panic_case badcrc 'checksum mismatch' \
	"a handover whose bitmap fails its checksum refuses the old system's memory"

if [ "$QEMU_ACCEL" = kvm ]&&of_case_selected;then
	OF_TESTS="driver_selftest=of-api-conformance,fdt-scan-bench,of-policy,of-unflattened,of-sync,of-boot,fdt,driver-remove kernel_only_test"
	OF_BOOT="driver_selftest=of-policy,of-unflattened,of-boot,fdt,driver-remove kernel_only_test"
	group_runs_case of-api-smp1&&
		queue_case "of-api-smp1" 1 yes "loglevel=7 $OF_TESTS"
	group_runs_case of-api-smp4&&
		queue_case "of-api-smp4" 4 yes "loglevel=7 $OF_TESTS"
	group_runs_case of-api-unflattened-smp1&&
		queue_case "of-api-unflattened-smp1" 1 yes "loglevel=7 of.backend=unflattened $OF_TESTS"
	group_runs_case of-api-unflattened-smp4&&
		queue_case "of-api-unflattened-smp4" 4 yes "loglevel=7 of.backend=unflattened $OF_TESTS"
	flush_cases
	for profile in of-api-smp1 of-api-smp4 of-api-unflattened-smp1 of-api-unflattened-smp4;do
		group_runs_case "$profile"||continue
		expect_in "$profile" "$LOGDIR/$profile.log" \
			'of API conformance: [1-9][0-9]* passed, 0 failed' \
			"all three OF backends match the generated fixtures"
		expect_in "$profile" "$LOGDIR/$profile.log" \
			'blob budget=PASS scaling=PASS' \
			"OF blob construction and queries meet their budgets"
		expect_in "$profile" "$LOGDIR/$profile.log" \
			'index budget=PASS scaling=PASS' \
			"OF index construction and queries meet their budgets"
		expect_in "$profile" "$LOGDIR/$profile.log" \
			'unflattened budget=PASS scaling=PASS' \
			"OF unflattened construction and queries meet their budgets"
	done
	for cpus in 1 4;do
			queue_case "of-api-blob-smp$cpus" "$cpus" yes "loglevel=7 of.backend=blob $OF_BOOT"
			queue_case "of-api-fallback-smp$cpus" "$cpus" yes "loglevel=7 of.index_fail $OF_BOOT"
			queue_case "of-api-high-auto-smp$cpus" "$cpus" yes "loglevel=7 $OF_BOOT"
			queue_case "of-api-high-index-smp$cpus" "$cpus" yes "loglevel=7 of.backend=index $OF_BOOT"
			queue_case "of-api-high-fallback-smp$cpus" "$cpus" yes "loglevel=7 of.unflattened_fail $OF_BOOT"
			queue_case "of-api-high-blob-smp$cpus" "$cpus" yes "loglevel=7 of.unflattened_fail of.index_fail $OF_BOOT"
	done
	flush_cases
	for cpus in 1 4;do
		for mode in auto unflattened blob fallback high-auto high-index high-fallback high-blob;do
			profile="of-api-$mode-smp$cpus"
			[ "$mode" != auto ]||profile="of-api-smp$cpus"
			group_runs_case "$profile"||continue
			expect_in "$profile" "$LOGDIR/$profile.log" \
				'OF boot inventory: [1-9][0-9]* devices, 0 failed' \
				"OF device lookups match the boot registry"
			case "$mode" in
				auto|high-index|high-fallback)backend=index;;
				unflattened|high-auto)backend=unflattened;;
				*)backend=blob;;
			esac
			expect_in "$profile" "$LOGDIR/$profile.log" "of-tree: $backend:" \
				"OF boot selects the expected backend"
			case "$mode" in
				high-fallback|high-blob)
					expect_in "$profile" "$LOGDIR/$profile.log" \
						'unflattened creation failed: .*; using index backend' \
						"unflattened allocation failure falls back to index";;
			esac
			case "$mode" in
				fallback|high-blob)
					expect_in "$profile" "$LOGDIR/$profile.log" \
						'index creation failed: .*; using blob backend' \
						"index allocation failure falls back to blob";;
			esac
			sed -n 's/^.*boot device: //p' "$LOGDIR/$profile.log"|LC_ALL=C sort|
				uniq -c|sed 's/^ *[0-9][0-9]* //' >"$LOGDIR/$profile.devices"
		done
		for mode in unflattened blob fallback high-auto high-index high-fallback high-blob;do
			profile="of-api-$mode-smp$cpus"
			group_runs_case "$profile"||continue
			TESTS=$((TESTS+1))
			if [ -s "$LOGDIR/$profile.devices" ]&&diff -u \
				"$LOGDIR/of-api-smp$cpus.devices" "$LOGDIR/$profile.devices";then
				say "  ok   OF $mode boots the same SMP$cpus devices"
			else
				echo "FAIL: OF $mode SMP$cpus device inventory differs"
				FAILURES=$((FAILURES+1))
			fi
		done
	done
fi

for cpus in 1 4;do
	run_case "arm64-register-smp$cpus" "$cpus" yes \
		"loglevel=6 driver_selftest=arm64-register-hardening kernel_only_test"
	expect_in "arm64-register-smp$cpus" "$LOGDIR/arm64-register-smp$cpus.log" \
		'ARM64 register hardening self test done: [1-9][0-9]* passed, 0 failed' \
		"EL1 register policy holds on every online CPU"
	if [ "$cpus" -gt 1 ];then
		expect_in "arm64-register-smp$cpus" "$LOGDIR/arm64-register-smp$cpus.log" \
			'started 3/3 secondary cpus' \
			"register policy boot brings every expected CPU online"
	else
		expect_in "arm64-register-smp$cpus" "$LOGDIR/arm64-register-smp$cpus.log" \
			'selftest summary: 1 passed, 0 failed' \
			"register policy boot runs its selftest on the only CPU"
	fi
done

run_case "arm64-mitigation-smp1" 1 yes \
	"loglevel=6 driver_selftest=arm64-mitigation kernel_only_test"
expect_in "arm64-mitigation-smp1" "$LOGDIR/arm64-mitigation-smp1.log" \
	'ARM64 mitigation self test done: [1-9][0-9]* passed, 0 failed' \
	"per-CPU mitigation state boots on a non-SB CPU"
expect_in "arm64-mitigation-smp1" "$LOGDIR/arm64-mitigation-smp1.log" \
	'ARM64 mitigation CPUs: 1/1 online, no-SB loops=[1-9]' \
	"the non-SB BHB loop runs on the only CPU"

run_case "arm64-mitigation-smp4" 4 yes \
	"loglevel=6 driver_selftest=arm64-mitigation kernel_only_test"
expect_in "arm64-mitigation-smp4" "$LOGDIR/arm64-mitigation-smp4.log" \
	'ARM64 mitigation self test done: [1-9][0-9]* passed, 0 failed' \
	"per-CPU mitigation state boots on SMP"
expect_in "arm64-mitigation-smp4" "$LOGDIR/arm64-mitigation-smp4.log" \
	'ARM64 mitigation CPUs: 4/4 online, no-SB loops=[1-9]' \
	"every secondary publishes its own mitigation state"

run_case "arm64-mitigation-a72" 1 yes \
	"loglevel=6 driver_selftest=arm64-mitigation kernel_only_test"
expect_in "arm64-mitigation-a72" "$LOGDIR/arm64-mitigation-a72.log" \
	'ARM64 mitigation self test done: [1-9][0-9]* passed, 0 failed' \
	"per-CPU mitigation state boots with an SB-less A72"
expect_in "arm64-mitigation-a72" "$LOGDIR/arm64-mitigation-a72.log" \
	'ARM64 mitigation CPUs: 1/1 online, no-SB loops=1' \
	"the A72 BHB loop uses the non-SB path"

run_case "arm64-mitigation-a710" 1 yes \
	"loglevel=6 driver_selftest=arm64-mitigation kernel_only_test"
expect_in "arm64-mitigation-a710" "$LOGDIR/arm64-mitigation-a710.log" \
	'ARM64 mitigation self test done: [1-9][0-9]* passed, 0 failed' \
	"per-CPU mitigation state boots with an SB-capable A710"
expect_in "arm64-mitigation-a710" "$LOGDIR/arm64-mitigation-a710.log" \
	'ARM64 mitigation SB BHB loop exercised on CPU [0-9][0-9]*' \
	"the A710 BHB loop uses the SB path"

run_case "arm64-mitigation-max" 1 yes \
	"loglevel=6 driver_selftest=arm64-mitigation kernel_only_test"
expect_in "arm64-mitigation-max" "$LOGDIR/arm64-mitigation-max.log" \
	'ARM64 mitigation self test done: [1-9][0-9]* passed, 0 failed' \
	"per-CPU mitigation state boots with every modeled feature"

run_case "arm64-register-no-pmu" 4 yes \
	"loglevel=6 driver_selftest=arm64-register-hardening kernel_only_test"
expect_in "arm64-register-no-pmu" "$LOGDIR/arm64-register-no-pmu.log" \
	'ARM64 register hardening self test done: [1-9][0-9]* passed, 0 failed' \
	"EL1 register policy boots without an architected PMU"
expect_in "arm64-register-no-pmu" "$LOGDIR/arm64-register-no-pmu.log" \
	'started 3/3 secondary cpus' "PMU absence preserves secondary startup"

run_case "arm64-pan" 4 yes "loglevel=6 driver_selftest=arm64-pan kernel_only_test"
expect_in "arm64-pan" "$LOGDIR/arm64-pan.log" \
	'ARM64 PAN self test done: [1-9][0-9]* passed, 0 failed' \
	"PAN feature policy and every-CPU handoff pass"

run_case "arm64-pan-feat0" 4 yes "loglevel=6 driver_selftest=arm64-pan kernel_only_test"
expect_in "arm64-pan-feat0" "$LOGDIR/arm64-pan-feat0.log" \
	'ARM64 PAN self test done: [1-9][0-9]* passed, 0 failed' \
	"FEAT_PAN=0 boot, user access and secondary startup remain compatible"

run_case "gunyah-smp4" 4 yes "loglevel=6 driver_selftest=gunyah-rpc,gunyah-backend kernel_only_test"
expect_in "gunyah-rpc-smp4" "$LOGDIR/gunyah-smp4.log" \
	'Gunyah RM RPC self test done: [1-9][0-9]* passed, 0 failed' \
	"Gunyah RM parsing and transaction ownership pass"
expect_in "gunyah-backend-smp4" "$LOGDIR/gunyah-smp4.log" \
	'Gunyah backend self test done: [1-9][0-9]* passed, 0 failed' \
	"Gunyah lifecycle and ownership fault injection pass"

run_case "gunyah-vmm-model" 1 yes "loglevel=6 driver_selftest=gunyah-backend gunyah_vmm_model rdinit=/bin/virt-vmm poweroff_after_test"
expect_in "gunyah-vmm-model" "$LOGDIR/gunyah-vmm-model.log" \
	'VIRT_VMM_DONE: .*doorbell notifications 1' \
	"the unified VMM handles MMIO and Doorbell actions through the ipcbus object model"

run_case "gunyah-kvm-isolation" 1 yes "loglevel=6 driver_selftest=gunyah-backend gunyah_vmm_model rdinit=/bin/kvm-test poweroff_after_test"
expect_in "gunyah-kvm-isolation" "$LOGDIR/gunyah-kvm-isolation.log" \
	'KVM_UAPI_TEST_DONE: [1-9][0-9]* passed, 0 failed' \
	"the Linux KVM frontend retains native semantics with a Gunyah provider present"

# Run the memory-heavy gate after the dedicated guest-memory cases reserve and
# release their backing, before later cases fragment the remaining allocator.
run_case "all-smp4"  4 yes "loglevel=7 driver_selftest=irq $KERNEL"
expect_in "all-smp4" "$LOGDIR/all-smp4.log" \
	'started 3/3 secondary cpus' "SMP4 kernel tests bring all four CPUs online"

run_case "cgroup-smp4" 4 yes "loglevel=6 poweroff_after_test ktest_only=cgroup"
expect_in "cgroup-smp4" "$LOGDIR/cgroup-smp4.log" \
	'started 3/3 secondary cpus' "the cgroup race guest brings up four CPUs"
expect_in "cgroup-smp4" "$LOGDIR/cgroup-smp4.log" \
	'ktest: finished cgroup' "memory cgroup assertions run with multiple CPUs"
expect_in "cgroup-smp4" "$LOGDIR/cgroup-smp4.log" \
	'ktest: [0-9]+ passed, 0 failed' "SMP4 memory cgroup assertions pass"

run_case "cgroup-writes" 4 yes "loglevel=6 poweroff_after_test ktest_only=cgroup-writes"
expect_in "cgroup-writes" "$LOGDIR/cgroup-writes.log" \
	'started 3/3 secondary cpus' "the guest that writes control files brings up four CPUs"
expect_in "cgroup-writes" "$LOGDIR/cgroup-writes.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"several processes write cgroup control files at once"

run_case "fscrypt" 1 yes "loglevel=6 driver_selftest=fscrypt-software,ext4-fscrypt,f2fs-namespace kernel_only_test"
expect_in "fscrypt" "$LOGDIR/fscrypt.log" \
	'fscrypt software self test: [1-9][0-9]* passed, 0 failed' \
	"the software fscrypt v2 ciphertext matches Linux vectors"
expect_in "fscrypt" "$LOGDIR/fscrypt.log" \
	'ext4 fscrypt self test: [1-9][0-9]* passed, 0 failed' \
	"encrypted ext4 names and data survive writes and remount"
expect_in "fscrypt" "$LOGDIR/fscrypt.log" \
	'F2FS namespace self test: [1-9][0-9]* passed, 0 failed' \
	"encrypted F2FS names, symlinks, and no-key lookups pass"

if [ "${ARCH:-arm64}" = riscv64 ]&&
	(group_runs_case riscv-task-irq-smp1||group_runs_case riscv-task-irq-smp4);then
	for cpus in 1 4;do
		if group_runs_case "riscv-task-irq-smp$cpus";then
			run_case "riscv-task-irq-smp$cpus" "$cpus" yes \
				"loglevel=6 driver_selftest=riscv-task-irq kernel_only_test"
			expect_in "riscv-task-irq-smp$cpus" \
				"$LOGDIR/riscv-task-irq-smp$cpus.log" \
				'selftest summary: [1-9][0-9]* passed, 0 failed' \
				"task context restores the supervisor interrupt state on SMP$cpus"
		fi
	done
fi

if [ "${ARCH:-arm64}" = arm64 ]&&
	(group_runs_case smccc-smp1||group_runs_case smccc-smp4);then
	for cpus in 1 4;do
		if group_runs_case "smccc-smp$cpus";then
			run_case "smccc-smp$cpus" "$cpus" yes \
				"loglevel=6 driver_selftest=smccc kernel_only_test"
			expect_in "smccc-smp$cpus" "$LOGDIR/smccc-smp$cpus.log" \
				'selftest summary: [1-9][0-9]* passed, 0 failed' \
				"the SMCCC SOC ID query uses the available conduit on SMP$cpus"
		fi
	done
fi

if [ "${ARCH:-arm64}" = arm64 ]&&group_runs_case arm64-reloc;then
	run_case "arm64-reloc" 1 yes "loglevel=6 driver_selftest=arm64-reloc kernel_only_test"
	expect_in "arm64-reloc" "$LOGDIR/arm64-reloc.log" \
		'relocator self test done: [1-9][0-9]* passed, 0 failed' \
		"the early relocator resolves undefined weak references and refuses unknown types"
fi

if [ "${ARCH:-arm64}" = arm64 ]&&
	(group_runs_case irq-action-race-smp1||group_runs_case irq-action-race-smp4);then
	for cpus in 1 4;do
		if group_runs_case "irq-action-race-smp$cpus";then
			run_case "irq-action-race-smp$cpus" "$cpus" yes \
				"loglevel=6 driver_selftest=irq-action-race kernel_only_test"
			if [ "$cpus" = 1 ];then
				expect_in "irq-action-race-smp1" \
					"$LOGDIR/irq-action-race-smp1.log" \
					'selftest summary: 0 passed, 0 failed[[:space:]]*$' \
					"the uniprocessor guest reports no cross-CPU race failure"
				expect_in "irq-action-race-smp1" \
					"$LOGDIR/irq-action-race-smp1.log" \
					'selftests skipped: 1[[:space:]]*$' \
					"the uniprocessor guest skips exactly one cross-CPU probe"
				expect_in "irq-action-race-smp1" \
					"$LOGDIR/irq-action-race-smp1.log" \
					'SKIP: IRQ action reader/reaper ordering: Operation not supported[[:space:]]*$' \
					"the unavailable cross-CPU race is reported as a skip"
			else
				expect_in "irq-action-race-smp4" \
					"$LOGDIR/irq-action-race-smp4.log" \
					'selftest summary: [1-9][0-9]* passed, 0 failed' \
					"the action list grace-period ordering holds with four CPUs"
			fi
		fi
	done
fi

for cpus in 1 4;do
	run_case "dvfs-smp$cpus" "$cpus" yes "loglevel=6 driver_selftest=dvfs,scmi-cpufreq kernel_only_test cpufreq.default_governor=performance"
	expect_in "dvfs-smp$cpus" "$LOGDIR/dvfs-smp$cpus.log" \
		'DVFS self test done: [1-9][0-9]* passed, 0 failed' \
		"DVFS governors, cooling maps and IPCBUS properties pass"
	expect_in "dvfs-smp$cpus" "$LOGDIR/dvfs-smp$cpus.log" \
		'SCMI cpufreq self test done: [1-9][0-9]* passed, 0 failed' \
		"SCMI CPU domains support both DT bindings and firmware level formats"
done

# Exercise the 2D virtio-gpu control queue, resource backing, scanout and
# initial damage upload without requiring a host windowing backend.
run_case "virtio-gpu" 1 yes "loglevel=6 kernel_only_test" gpu
expect_in "virtio-gpu" "$LOGDIR/virtio-gpu.log" \
	'VirtIO GPU scanout 0: 1024x768 BGRA8888' \
	'a 2D scanout was registered with the display framework'
expect_in "virtio-gpu" "$LOGDIR/virtio-gpu.log" \
	'registered /dev/fb0 \(1024x768, 32 bpp\)' \
	'the scanout received a Linux framebuffer device'

# RAMFB is described by the write-only etc/ramfb fw_cfg file rather than DT.
# This covers dynamic discovery, the packed big-endian config and scanout.
run_case "ramfb" 1 yes "loglevel=6 kernel_only_test" ramfb
expect_in "ramfb" "$LOGDIR/ramfb.log" \
	'QEMU RAM framebuffer 800x600 XRGB8888 at 0x' \
	'the fw_cfg RAM framebuffer was configured'
expect_in "ramfb" "$LOGDIR/ramfb.log" \
	'registered /dev/fb0 \(800x600, 32 bpp\)' \
	'the RAM framebuffer received a Linux framebuffer device'

# Exercise native audio, VirtIO sound, audiod and Linux ALSA clients.
run_case "audio" 1 yes "loglevel=6 driver_selftest=mtaudio,virtio-snd,audio-alsa \
	poweroff_after_test ktest_only=audio" audio
expect_in "audio" "$LOGDIR/audio.log" \
	'mtaudio self test: [1-9][0-9]* passed, 0 failed' \
	'the loopback card and its drift clock pass'
expect_in "audio" "$LOGDIR/audio.log" \
	'virtio-snd self test: [1-9][0-9]* passed, 0 failed' \
	'the VirtIO PCM stream advances its hardware clock'
expect_in "audio" "$LOGDIR/audio.log" \
	'audio-alsa self test: [1-9][0-9]* passed, 0 failed' \
	'the ALSA compatibility ring and parameter checks pass'
expect_in "audio" "$LOGDIR/audio.log" \
	'audiod self test: [1-9][0-9]* passed, 0 failed' \
	'audiod mixing, policy, reclaim and ALSA pass'

run_case "audio-media-session" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=media-session"
expect_in "audio-media-session" "$LOGDIR/audio-media-session.log" \
	'media session self test: [1-9][0-9]* passed, 0 failed' \
	'media session focus, evdev keys, ownership and disconnect cleanup pass'

run_case "backlight" 1 yes "loglevel=6 driver_selftest=ipcbus-backlight kernel_only_test"
expect_in "backlight" "$LOGDIR/backlight.log" \
	'IPCBUS backlight self test done: [1-9][0-9]* passed, 0 failed' \
	'panel routes and registration identities are distinct'

run_case "video-memory" 1 yes \
	"loglevel=6 bootlogo=0 driver_selftest=video,pixel-format kernel_only_test"
expect_in "video-memory" "$LOGDIR/video-memory.log" \
	'video self test done: [1-9][0-9]* passed, 0 failed' \
	'MMIO and Normal-NC framebuffer pixel paths pass'
expect_in "video-memory" "$LOGDIR/video-memory.log" \
	'pixel format self test done: [1-9][0-9]* passed, 0 failed' \
	'DRM formats and media layouts validate'

if group_selected window-safe-area;then
	run_case "window-safe-area-smp4" 4 yes \
		"loglevel=6 bootlogo=0 driver_selftest=video kernel_only_test"
	expect_in "window-safe-area-smp4" "$LOGDIR/window-safe-area-smp4.log" \
		'video self test done: [1-9][0-9]* passed, 0 failed' \
		'window safe-area Caps races execute on four CPUs'
fi

run_case "bootlogo-handoff" 1 yes \
	"loglevel=6 bootlogo=1 bootlogo_handoff_test" gpu
expect_in "bootlogo-handoff" "$LOGDIR/bootlogo-handoff.log" \
	'BOOTLOGO_HANDOFF_OK' \
	'the desktop handoff test reaches an orderly shell exit'
expect_in "bootlogo-handoff" "$LOGDIR/bootlogo-handoff.log" \
	'bootlogo handoff complete: all layers released' \
	'bootlogo-owned layers drain before the desktop handoff completes'

run_case "uas" 2 yes \
	"loglevel=6 driver_selftest=usb,usb-storage,usb-composition,uas-qemu kernel_only_test" uas
expect_in "uas" "$LOGDIR/uas.log" \
	'USB UAS QEMU lifecycle: [1-9][0-9]* passed, 0 failed' \
	'USB UAS QEMU lifecycle tests complete'

run_case "adb-close-drain" 1 yes \
	"loglevel=6 driver_selftest=adb-close-drain kernel_only_test"
expect_in "adb-close-drain" "$LOGDIR/adb-close-drain.log" \
	'ADB close drain self test: passed' \
	"ADB drains queued WRTE data before replying to CLSE"
for uas_fault in cancel error malformed reset status-timeout wrap hotremove-io hotremove-tmf;do
	UAS_FAULT="$uas_fault" run_case "uas-$uas_fault" 2 yes \
		"loglevel=6 driver_selftest=usb,usb-storage,usb-composition,uas-qemu kernel_only_test" uas
	expect_in "uas-$uas_fault" "$LOGDIR/uas-$uas_fault.log" \
		'USB UAS QEMU lifecycle: [1-9][0-9]* passed, 0 failed' \
		"USB UAS QEMU $uas_fault lifecycle completes"
done

run_case "gesture-seat-ownership" 1 yes \
	"loglevel=7 driver_selftest=gesture-seat-ownership kernel_only_test"
expect_in "gesture-seat-ownership" "$LOGDIR/gesture-seat-ownership.log" \
	'selftest summary: [1-9][0-9]* passed, 0 failed' \
	'gesture candidate ownership preserves touch delivery and cancellation order'

run_case "gesture2" 1 yes \
	"loglevel=6 rdinit=/bin/window-manager-selftest poweroff_after_test"
expect_in "gesture2" "$LOGDIR/gesture2.log" \
	'window-manager selftest: all checks passed' \
	'full-screen navigation gestures pass positive and negative cases'

run_case "fd-flags" 2 yes "loglevel=6 driver_selftest=fd-flags-race kernel_only_test"
expect_in "fd-flags" "$LOGDIR/fd-flags.log" \
	'descriptor flags race: 16 checks, 0 failures' \
	'close and dup2 cannot race descriptor flags lookup'

run_case "geni-spi-dma" 1 yes "loglevel=6 driver_selftest=geni-spi-dma,kexec kernel_only_test"
expect_in "geni-spi-dma" "$LOGDIR/geni-spi-dma.log" \
	'GENI SPI DMA self test done: [1-9][0-9]* passed, 0 failed' \
	"GENI SPI DMA mappings stay covered until handoff or removal"
expect_in "geni-spi-dma" "$LOGDIR/geni-spi-dma.log" \
	'kexec core self test done: [1-9][0-9]* passed, 0 failed' \
	"the device handoff transaction selftest passes"

run_case "remoteproc-reference" 1 no "loglevel=6 driver_selftest=remoteproc-reference kernel_only_test"
expect_in "remoteproc-reference" "$LOGDIR/remoteproc-reference.log" \
	'Remoteproc reference self test: [1-9][0-9]* passed, 0 failed' \
	"remoteproc references and handoff selftest pass"

run_case "previous-masters" 4 no "loglevel=6 driver_selftest=previous-masters,qcom-pas-previous kernel_only_test"
expect_in "previous-masters" "$LOGDIR/previous-masters.log" \
	'previous masters probe: [1-9][0-9]* passed, 0 failed' \
	"bus masters a previous system left running are found on every CPU"
expect_in "previous-masters" "$LOGDIR/previous-masters.log" \
	'Qualcomm PAS previous-system stop: [1-9][0-9]* passed, 0 failed' \
	"a remote processor tells whether it may still run the old image"

run_case "battmgr-handoff" 1 yes "loglevel=6 driver_selftest=qcom-battmgr-handoff qcom_battmgr_handoff_test kernel_only_test"
expect_in "battmgr-handoff" "$LOGDIR/battmgr-handoff.log" \
	'qcom-battmgr handoff self test done: [1-9][0-9]* passed, 0 failed' \
	"the idle battery-manager worker freezes for a machine handoff"

run_case "dwc3-handoff" 1 yes "loglevel=6 driver_selftest=dwc3-host-handoff dwc3_host_handoff_test kernel_only_test"
expect_in "dwc3-handoff" "$LOGDIR/dwc3-handoff.log" \
	'dwc3 host handoff self test done: [1-9][0-9]* passed, 0 failed' \
	"the idle DWC3 Type-C role worker freezes for a machine handoff"

if group_selected qcom-dsi;then
	run_case "qcom-dsi" 1 yes \
		"loglevel=6 driver_selftest=qcom-dsi-splash,qcom-dsi-handoff,qcom-display-dt kernel_only_test"
	expect_in "qcom-dsi" "$LOGDIR/qcom-dsi.log" \
		'Qualcomm DSI splash self test: [1-9][0-9]* passed, 0 failed' \
		"DSI firmware scanout selection accepts both framebuffer descriptions"
	expect_in "qcom-dsi" "$LOGDIR/qcom-dsi.log" \
		'Qualcomm DSI handoff self test: [1-9][0-9]* passed, 0 failed' \
		"DSI controller and PHY adoption keep running video state"
	expect_in "qcom-dsi" "$LOGDIR/qcom-dsi.log" \
		'=== Qualcomm display DT self test: [1-9][0-9]* passed, 0 failed ===' \
		"downstream display DT resources remain supported"
fi

if group_selected qcom-bam;then
	run_case "qcom-bam" 1 yes \
		"loglevel=6 driver_selftest=qcom-bam kernel_only_test"
	expect_in "qcom-bam" "$LOGDIR/qcom-bam.log" \
		'=== Qualcomm BAM self test: [1-9][0-9]* passed, 0 failed ===' \
		"BAM termination waits until callbacks no longer use transfer contexts"
fi

if group_selected qcom-serial-dt;then
	run_case "qcom-serial-dt" 1 driver \
		"loglevel=6 driver_selftest=qcom-serial-dt qcom_serial_dt_fixture=/fixtures/PLATFORMS kernel_only_test"
	expect_in "qcom-serial-dt" "$LOGDIR/qcom-serial-dt.log" \
		'Qualcomm serial DT check: [1-9][0-9]* parsed, 0 drivers missing, 0 errors' \
		"the serial DT fixture set passes resource validation"
fi

if group_runs_case qcom-dpu-large-smp1;then
	run_case "qcom-dpu-large-smp1" 1 yes \
		"loglevel=6 bootlogo=0 driver_selftest=qcom-dpu-large kernel_only_test"
	expect_in "qcom-dpu-large-smp1" "$LOGDIR/qcom-dpu-large-smp1.log" \
		'DPU large scanout self test: [1-9][0-9]* passed, 0 failed, result 0' \
		"large DPU scanout runs with its required memory budget"
fi
if group_runs_case qcom-dpu-animation-smp1;then
	run_case "qcom-dpu-animation-smp1" 1 yes \
		"loglevel=6 driver_selftest=qcom-dpu-animation kernel_only_test"
	expect_in "qcom-dpu-animation-smp1" "$LOGDIR/qcom-dpu-animation-smp1.log" \
		'DPU animated scanout self test: [1-9][0-9]* passed, 0 failed, result 0' \
		"DPU animation runs with its required memory budget"
fi

run_case "video-logqr" 1 yes "loglevel=6 driver_selftest=logqr,logqr-display kernel_only_test"
expect_in "video-logqr" "$LOGDIR/video-logqr.log" \
	'logqr self test done: [1-9][0-9]* passed, 0 failed' \
	'log QR frames and fountain recovery pass'
expect_in "video-logqr" "$LOGDIR/video-logqr.log" \
	'logqr display self test done: [1-9][0-9]* passed, 0 failed' \
	'log QR selects and paints the correct output'

run_case "bufferqueue" 1 yes "loglevel=6 driver_selftest=video kernel_only_test"
expect_in "bufferqueue" "$LOGDIR/bufferqueue.log" \
	'video self test done: [1-9][0-9]* passed, 0 failed' \
	'the window buffer queue selftest is selected by its focused group'

run_case "panic-before-timer" 1 yes "loglevel=6 driver_selftest=panic-reboot kernel_only_test"
expect_in "panic-before-timer" "$LOGDIR/panic-before-timer.log" \
	'panic self-test: all [1-9][0-9]* checks passed' \
	'the panic delay and reset fallbacks work before timers exist'
if group_selected "early-panic";then
	run_early_panic_case
fi
if group_selected "panic-busy";then
	run_panic_busy_case
fi
if group_selected "reboot-no-action";then
	run_reboot_no_action_case
fi
if group_selected charger-mode;then
	run_charger_mode_case
	run_case "charger-mode-policy" 1 yes \
		"loglevel=6 driver_selftest=charger-mode,cmdline kernel_only_test"
	expect_in "charger-mode-policy" "$LOGDIR/charger-mode-policy.log" \
		'charger policy selftest passed' "charger supply and exit policy passes"
	expect_in "charger-mode-policy" "$LOGDIR/charger-mode-policy.log" \
		'selftest summary: 2 passed, 0 failed' "charger state and DT command line tests pass"
fi

# Build an exponential 32-process tree, dirty private pages in every process,
# then require clean mapped-area teardown and reap every descendant.
run_case "fork-stress" 4 yes "loglevel=6 fork_stress_test"
expect_count "fork-stress" "$LOGDIR/fork-stress.log" 0 \
	'Unexpected kernel behavior' \
	"process exits release mapped areas without kernel warnings"

# Keep the load-sensitive Ktools help matrix in its own test boot.
PRODUCT_PROGRAMS="loglevel=6 poweroff_after_test ktest_only="
PRODUCT_PROGRAMS="${PRODUCT_PROGRAMS}ktools,ktools-sysfs,ktools-errors,"
PRODUCT_PROGRAMS="${PRODUCT_PROGRAMS}ktools-perm,ktools-brightness,ktools-ipcbus,"
PRODUCT_PROGRAMS="${PRODUCT_PROGRAMS}ktools-blkid,toolbox-copy,toolbox-system,"
PRODUCT_PROGRAMS="${PRODUCT_PROGRAMS}toolbox-help,toolbox-grep,toolbox-id,toolbox-rm,toolbox-mv"
if [ "${CONFIG_FUSE_FS:-n}" = y ];then PRODUCT_PROGRAMS="${PRODUCT_PROGRAMS},toolbox-race,file-manager-race";fi
if group_selected product;then
	run_case "product-programs" 1 yes "$PRODUCT_PROGRAMS"
	expect_in "product-programs" "$LOGDIR/product-programs.log" \
		'ktest: [1-9][0-9]* passed, 0 failed' \
		"product command links, copying and multicall dispatch work through kifs"
fi

run_case "multiuser-catalog" 2 yes "loglevel=6 poweroff_after_test ktest_only=user-catalog,user-store"
expect_in "multiuser-catalog" "$LOGDIR/multiuser-catalog.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' "managed user catalog checks pass"
expect_in "multiuser-catalog" "$LOGDIR/multiuser-catalog.log" \
	'pass: both actual users retain their own marker' "managed account data isolation ran"
expect_in "multiuser-catalog" "$LOGDIR/multiuser-catalog.log" \
	'pass: quiet work state survives reopen without changing parent' \
	"work profile state changes were exercised"

run_case "toolbox-limits" 2 yes "loglevel=6 poweroff_after_test ktest_only=toolbox-limits"
expect_in "toolbox-limits" "$LOGDIR/toolbox-limits.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"process tools handle a large table and shutdown keeps its own state"
run_case "bugreport" 2 yes "loglevel=6 poweroff_after_test ktest_only=toolbox-bugreport"
expect_in "bugreport" "$LOGDIR/bugreport.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"bugreport archives diagnostics and rejects unprivileged callers"

if group_selected fileio;then
	register_case "fileio-initramfs"
	TESTS=$((TESTS+1))
	if bash "$TOPDIR/utils/test-test-initramfs-trusted-confd.sh" "$BUILD_DIR/test-initramfs.cpio";then
		say "  ok   fileio-initramfs: trusted confd keeps its KIFS executable alias"
	else
		echo "FAIL fileio-initramfs: test archive shadows the trusted confd executable"
		FAILURES=$((FAILURES+1))
	fi
fi
SECCOMP_ARGS="loglevel=6 poweroff_after_test ktest_only=seccomp"
if [ "${ARCH:-arm64}" = arm64 ];then
	SECCOMP_ARGS="$SECCOMP_ARGS driver_selftest=seccomp-binding"
fi
run_case "security-seccomp" 2 yes "$SECCOMP_ARGS"
expect_in "security-seccomp" "$LOGDIR/security-seccomp.log" \
	'ktest: 10 passed, 0 failed' \
	'seccomp filter loading, errno and inheritance checks'
if [ "${ARCH:-arm64}" = arm64 ];then
	expect_in "security-seccomp" "$LOGDIR/security-seccomp.log" \
		'seccomp binding self test done: 20 passed, 0 failed' \
		'seccomp classifies binding traps before filtering and dispatch'
	expect_in "security-seccomp" "$LOGDIR/security-seccomp.log" \
		'fast syscall IRQ handoff: wake=[0-9]+ms within [0-9]+ ms tick' \
		'fast syscall handoff consumes an IRQ wake before user return'
fi

run_case "dropbox" 2 yes \
	"loglevel=6 poweroff_after_test tombstone_test_allow_tmpfs tombstone_ready_delay_ms=2000 ktest_only=toolbox-dropbox" dropbox
expect_in "dropbox" "$LOGDIR/dropbox.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"dropbox retains bounded reports and enforces root access"
run_case "toolbox" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=applet:toolbox-rw-consent" fat
expect_in "toolbox" "$LOGDIR/toolbox.log" \
	'toolbox rw consent: -o rw and -w writes persisted' \
	"toolbox -o rw and -w pass write consent to the FAT gate"
run_case "toolbox-bind" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=applet:toolbox-bind"
expect_in "toolbox-bind" "$LOGDIR/toolbox-bind.log" \
	'toolbox bind: all checks passed' \
	"toolbox binds a directory alone, with what is below it, and read-only"
if group_explicit fsbench;then
	run_case "fsbench" 1 yes \
		"loglevel=6 rdinit=/usr/bin/fsbench-init fsbench_fs=fat fsbench_drive=/dev/vda3 fsbench_mount=/mnt fsbench_metadata_files=8 poweroff_after_test" fat
	expect_in "fsbench" "$LOGDIR/fsbench.log" \
		'auxiliaryos-fsbench-v1' "fsbench mounts FAT writable and completes its benchmark"
	run_case "fsbench-erofs" 1 yes \
		"loglevel=6 rdinit=/usr/bin/fsbench-init fsbench_fs=erofs fsbench_drive=/dev/vda fsbench_mount=/mnt poweroff_after_test" erofs
	expect_in "fsbench-erofs" "$LOGDIR/fsbench-erofs.log" \
		'auxiliaryos-fsbench-v1' "fsbench mounts EROFS with read-only flags and no options"
	expect_in "fsbench-erofs" "$LOGDIR/fsbench-erofs.log" \
		'"filesystem":"erofs"' "fsbench returns an EROFS JSON result"
fi

for battstats_cpus in 1 4;do
	run_case "battstats-smp${battstats_cpus}" "$battstats_cpus" yes \
		"loglevel=6 poweroff_after_test driver_selftest=battstats-sources ktest_only=battstats"
	expect_in "battstats-smp${battstats_cpus}" "$LOGDIR/battstats-smp${battstats_cpus}.log" \
		'ktest: [1-9][0-9]* passed, 0 failed' \
		"battery estimates and App CPU accounting on SMP${battstats_cpus}"
done

run_case "fileio" 2 yes "loglevel=6 poweroff_after_test ktest_only=file-io,transfer"
run_case "vfs-parity" 2 yes "loglevel=6 poweroff_after_test ktest_only=vfs-parity"
expect_in "vfs-parity" "$LOGDIR/vfs-parity.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' "Linux VFS semantics"
run_case "vfs-symlink" 1 yes "loglevel=6 poweroff_after_test ktest_only=vfs-symlink"
expect_in "vfs-symlink" "$LOGDIR/vfs-symlink.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' "long symlink and readlink semantics"
expect_in "fileio" "$LOGDIR/fileio.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"positional reads and writes follow each file description's type"

run_case "writev" 1 yes "loglevel=6 poweroff_after_test ktest_only=writev"
expect_in "writev" "$LOGDIR/writev.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"writev keeps message boundaries for sockets and /dev/fuse"

REVIEW_SCHED_GROUPS="${REVIEW_SCHED_GROUPS:-review-sched-cap-v2,review-sched-exec-pid,review-sched-exec-race,review-sched-exec-signal,review-sched-killns,review-sched-killpg,review-sched-killpg-ns}"
run_case "review-sched" 4 yes \
	"loglevel=6 poweroff_after_test ktest_only=$REVIEW_SCHED_GROUPS"
expect_in "review-sched" "$LOGDIR/review-sched.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"capability ABI regressions pass"

REVIEW_SCHED_KERNEL_TESTS="${REVIEW_SCHED_KERNEL_TESTS:-task-ref-irq,futex-shared-rekey}"
run_case "review-sched-kernel" 4 no \
	"loglevel=6 driver_selftest=$REVIEW_SCHED_KERNEL_TESTS poweroff_after_test kernel_only_test"
expect_in "review-sched-kernel" "$LOGDIR/review-sched-kernel.log" \
	'selftest summary: 2 passed, 0 failed' \
	"task reference and shared futex rekey checks pass"

run_case "task-ref-warn" 4 no \
	"loglevel=6 driver_selftest=task-ref-warn poweroff_after_test kernel_only_test"
expect_in "task-ref-warn" "$LOGDIR/task-ref-warn.log" \
	'selftest summary: 1 passed, 0 failed' \
	"invalid task reference releases are refused and warn once"
expect_count "task-ref-warn" "$LOGDIR/task-ref-warn.log" 3 \
	'task reference error' \
	"the task reference selftest emits exactly its three expected warnings"

run_case "readv" 1 yes "loglevel=6 poweroff_after_test ktest_only=readv"
expect_in "readv" "$LOGDIR/readv.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"readv keeps datagram and seqpacket message boundaries"

run_case "pipe-atomic" 1 yes "loglevel=6 poweroff_after_test ktest_only=pipe-atomic"
expect_in "pipe-atomic" "$LOGDIR/pipe-atomic.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"a PIPE_BUF write is not split into non-atomic chunks"

run_case "ipcbus" 2 yes "loglevel=6 poweroff_after_test ktest_only=ipcbus"
expect_in "ipcbus" "$LOGDIR/ipcbus.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"ipcbus syscalls release objects only after copy-out succeeds"
if group_selected ipcbus-device;then
	run_case "ipcbus-device" 1 yes "loglevel=6 driver_selftest=ipcbus-device,ipcbus-default kernel_only_test"
	expect_in "ipcbus-device" "$LOGDIR/ipcbus-device.log" \
		'IPCBUS device identity self test done: [1-9][0-9]* passed, 0 failed' \
		"block range holders and second writable handles pass"
	expect_in "ipcbus-device" "$LOGDIR/ipcbus-device.log" \
		'ipcbus default self test: [1-9][0-9]* passed, 0 failed' \
		"root and SYS_ADMIN IPCBUS publication checks pass"
fi
run_case "evdev-readonly" 1 yes \
	"loglevel=6 driver_selftest=evdev kernel_only_test"
expect_in "evdev-readonly" "$LOGDIR/evdev-readonly.log" \
	'=== evdev self test done: [1-9][0-9]* passed, 0 failed ===' \
	"evdev denies mutation of real keyboard devices"
run_case "ipcbus-kernel" 2 yes \
	"loglevel=6 driver_selftest=ipcbus-review,pinned-protection kernel_only_test poweroff_after_test"
expect_in "ipcbus-kernel" "$LOGDIR/ipcbus-kernel.log" \
	'IPCBUS review self test done: [1-9][0-9]* passed, 0 failed' \
	"focused kernel IPCBUS review regressions pass"
expect_in "ipcbus-kernel" "$LOGDIR/ipcbus-kernel.log" \
	'IPCBUS lock order SMP self-test: 32 iterations' \
	"PATH_BIND and about sends complete across the lock-order interleaving"

run_case "ipcbus-driver" 2 yes \
	"loglevel=6 driver_selftest=ipcbus kernel_only_test poweroff_after_test"
expect_in "ipcbus-driver" "$LOGDIR/ipcbus-driver.log" \
	'ipcbus self test done: [1-9][0-9]* passed, 0 failed' \
	"IPCBUS publication watchers enforce read permissions"

run_case "ipcbus-path-lease" 2 yes \
	"loglevel=6 driver_selftest=path-lease kernel_only_test poweroff_after_test"
expect_in "ipcbus-path-lease" "$LOGDIR/ipcbus-path-lease.log" \
	'path reservation self test: 118 passed, 0 failed' \
	"lease-first fixtures adopt their owner bus before publication"

run_case "ipcbus-pending-property" 2 yes \
	"loglevel=6 driver_selftest=ipcbus-pending-property kernel_only_test poweroff_after_test"
expect_in "ipcbus-pending-property" "$LOGDIR/ipcbus-pending-property.log" \
	'pending property self test: 12 passed, 0 failed' \
	"pending publications are refused and release their references"

expect_in "ipcbus-kernel" "$LOGDIR/ipcbus-kernel.log" \
	'Pinned protection self test done: [1-9][0-9]* passed, 0 failed' \
	"credential mapping revocation rejects notifier failures safely"
expect_in "ipcbus-kernel" "$LOGDIR/ipcbus-kernel.log" \
	'selftest summary: [1-9][0-9]* passed, 0 failed' \
	"focused kernel IPCBUS and pinned protection self tests pass"
run_case "security-devtmpfs-snapshot" 2 yes "loglevel=6 driver_selftest=devtmpfs-snapshot kernel_only_test"
expect_in "security-devtmpfs-snapshot" "$LOGDIR/security-devtmpfs-snapshot.log" \
	'devtmpfs snapshot self test: PASS' \
	"a devtmpfs initialization snapshot keeps removed entries alive"

run_case "security-device-acl" 2 yes "loglevel=6 driver_selftest=device-acl-fixture poweroff_after_test ktest_only=access-device-acl"
expect_in "security-device-acl" "$LOGDIR/security-device-acl.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"device and ipcbus access follow grants and revocations"

run_case "security-device-policy" 2 yes "loglevel=6 driver_selftest=device-acl-fixture poweroff_after_test ktest_only=access-device-policy"
run_case "security-device-policy-batch" 2 yes "loglevel=6 driver_selftest=devfs-batch-policy kernel_only_test"
expect_in "security-device-policy-batch" "$LOGDIR/security-device-policy-batch.log" \
	'devtmpfs batch policy: mode 0400, expected 0400' \
	"replacement nodes use current device policy"
expect_in "security-device-policy-batch" "$LOGDIR/security-device-policy-batch.log" \
	'devtmpfs batch policy: mode 0440, expected 0440' \
	"a policy load after publication reaches replacement nodes"
expect_in "security-device-policy" "$LOGDIR/security-device-policy.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"device policy changes apply to existing nodes and retain labels"


run_case "security" 2 yes "loglevel=6 poweroff_after_test ktest_only=security"
case "${ARCH:-arm64}" in
	riscv64|riscv32)security_skipped=6;;
	*)security_skipped=0;;
esac
expect_in "security" "$LOGDIR/security.log" \
	"ktest: [1-9][0-9]* passed, 0 failed, ${security_skipped} skipped" \
	"privileged calls, capabilities, POSIX ACLs and IPCBUS ACLs allow and deny"

run_case "ktools-sensor-native" 1 yes \
	"loglevel=6 driver_selftest=sensor-tool-fixture poweroff_after_test ktest_only=ktools-sensor-native"
expect_in "ktools-sensor-native" "$LOGDIR/ktools-sensor-native.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"native sensor tools report fixed point and raw channel values"

run_case "sensor-credential-drop" 1 yes \
	"loglevel=6 driver_selftest=sensor-tool-fixture poweroff_after_test ktest_only=sensor-credential-drop"
expect_in "sensor-credential-drop" "$LOGDIR/sensor-credential-drop.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"sensor subscriptions stop after credentials change"
run_case "fs-review" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=fd,linux_devices,namespace,dir-position"
expect_in "fs-review" "$LOGDIR/fs-review.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"filesystem review userspace groups run explicitly"
run_case "hardlink" 4 yes "loglevel=6 poweroff_after_test ktest_only=hardlink"
expect_in "hardlink" "$LOGDIR/hardlink.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"tmpfs hard links follow Linux, also when several CPUs change them"
run_case "prot-none" 1 yes "loglevel=6 poweroff_after_test ktest_only=prot-none"
expect_in "prot-none" "$LOGDIR/prot-none.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"pages taken away with PROT_NONE are refused, kept and not lost"
run_case "prot-none-smp4" 4 yes "loglevel=6 poweroff_after_test ktest_only=prot-none"
expect_in "prot-none-smp4" "$LOGDIR/prot-none-smp4.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"pages taken away with PROT_NONE are kept with several CPUs too"

run_case "mbsnrtowcs" 1 yes "loglevel=6 poweroff_after_test ktest_only=mbsnrtowcs"
expect_in "mbsnrtowcs" "$LOGDIR/mbsnrtowcs.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"mbsnrtowcs resumes truncated UTF-8 with its internal state"

run_case "wide-offset" 1 yes "loglevel=6 poweroff_after_test ktest_only=wide-offset"
expect_in "wide-offset" "$LOGDIR/wide-offset.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"32-bit lseek and ftruncate preserve wide offsets"

run_case "mremap" 1 yes "loglevel=6 poweroff_after_test ktest_only=mremap"
expect_in "mremap" "$LOGDIR/mremap.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"mremap rejects unsupported fixed and dontunmap flags"
run_case "sched-yield" 1 yes "loglevel=6 poweroff_after_test ktest_only=sched-yield"
expect_in "sched-yield" "$LOGDIR/sched-yield.log" \
	'ktest: 2 passed, 0 failed' \
	"sched_yield succeeds from userspace and preserves errno"
run_case "rwfs" 1 yes "loglevel=6 driver_selftest=ipcbus-loop,fat-gate,f2fs-gate,ext4-gate kernel_only_test"
expect_in "rwfs" "$LOGDIR/rwfs.log" \
	'IPCBUS loop object self test done: [1-9][0-9]* passed, 0 failed' \
	"private loop copies isolate writable RAM media from their source files"
expect_in "rwfs" "$LOGDIR/rwfs.log" \
	'FAT write gate self test: passed' \
	"FAT write gate covers fallback, forced rejection and poisoning"
expect_in "rwfs" "$LOGDIR/rwfs.log" \
	'F2FS write gate self test: passed' \
	"F2FS write gate covers fallback, forced rejection and poisoning"
expect_in "rwfs" "$LOGDIR/rwfs.log" \
	'ext4 write gate self test: passed' \
	"ext4 write gate covers fallback, forced rejection and poisoning"
expect_in "rwfs" "$LOGDIR/rwfs.log" \
	'selftest summary: 4 passed, 0 failed' \
	"all rwfs gate selftests pass"
run_case "rwfs-gates" 1 yes "loglevel=6 driver_selftest=fat-gate,f2fs-gate,ext4-gate kernel_only_test"
expect_in "rwfs-gates" "$LOGDIR/rwfs-gates.log" \
	'FAT write gate self test: passed' \
	"FAT write gate admission and close checks pass"
expect_in "rwfs-gates" "$LOGDIR/rwfs-gates.log" \
	'F2FS write gate self test: passed' \
	"F2FS checkpoint gate checks pass"
expect_in "rwfs-gates" "$LOGDIR/rwfs-gates.log" \
	'ext4 write gate self test: passed' \
	"ext4 write gate admission and close checks pass"
expect_in "rwfs-gates" "$LOGDIR/rwfs-gates.log" \
	'selftest summary: 3 passed, 0 failed' \
	"all per-filesystem write gate selftests pass"
run_case "loop" 1 yes "loglevel=6 driver_selftest=ipcbus-loop kernel_only_test"
expect_in "loop" "$LOGDIR/loop.log" \
	'IPCBUS loop object self test done: [1-9][0-9]* passed, 0 failed' \
	"loop lifetime and private guard selftests pass"
run_case "f2fs" 1 yes "loglevel=6 driver_selftest=f2fs-gate kernel_only_test"
expect_in "f2fs" "$LOGDIR/f2fs.log" \
	'F2FS write gate self test: passed' "F2FS write gate admission and close checks pass"
run_case "efi-block" 1 yes "loglevel=6 driver_selftest=efi-block kernel_only_test"
expect_in "efi-block" "$LOGDIR/efi-block.log" \
	'EFI block self test done: [1-9][0-9]* passed, 0 failed' \
	"EFI read-write admission falls back to read-only when refused"

run_case "standby" 2 yes "loglevel=6 poweroff_after_test ktest_only=standby"
expect_in "standby" "$LOGDIR/standby.log" \
	'standby selftest: [1-9][0-9]* passed, 0 failed' \
	"screen standby defers background commands until a window, wake or exemption"
run_case "private-file-access" 2 yes "loglevel=6 driver_selftest=private-file-access kernel_only_test"
if group_selected userdata-key;then
	run_case "userdata-key" 1 yes \
		"loglevel=6 driver_selftest=userdata-key,qcom-keymint-decrypt kernel_only_test poweroff_after_test"
	expect_in "userdata-key" "$LOGDIR/userdata-key.log" \
		'userdata key source self test: [1-9][0-9]* passed, 0 failed' \
		"the userdata KeyMint and ICE key source selftest passes"
	expect_in "userdata-key" "$LOGDIR/userdata-key.log" \
		'Qualcomm KeyMint decrypt self test: [1-9][0-9]* passed, 0 failed' \
		"the existing-container KeyMint decrypt chain passes"
	# Each wire vector gets its own boot and the actual conversion allowance.
	for vector in {1..31};do
		queue_case "userdata-key-vector-$vector" 1 yes \
			"loglevel=6 driver_selftest=qcom-keymint-decrypt keymint_test_vector=$vector kernel_only_test poweroff_after_test"
	done
	flush_cases
	for vector in {1..31};do
		expect_in "userdata-key-vector-$vector" "$LOGDIR/userdata-key-vector-$vector.log" \
			"KeyMint vector $vector/31: [1-9][0-9]* passed, 0 failed" \
			"conversion vector $vector uses one fresh boot"
	done
fi
run_case "arm64-mmu-boundary" 1 yes "loglevel=6 driver_selftest=arm64-mmu-boundary kernel_only_test"
expect_in "arm64-mmu-boundary" "$LOGDIR/arm64-mmu-boundary.log" \
	'ARM64 MMU boundary self test done: 18 passed, 0 failed' \
	"ARM64 MMU mappings cover every page across L0, L1 and L2 boundaries"
run_case "arm64-mmu-bbm" 4 yes "loglevel=6 driver_selftest=arm64-mmu-bbm,arm64-mmu-live,arm64-mmu-failure kernel_only_test"
expect_in "arm64-mmu-bbm" "$LOGDIR/arm64-mmu-bbm.log" \
	'ARM64 MMU BBM self test done: 8 passed, 0 failed' \
	"valid descriptor replacements use break-before-make"
expect_in "arm64-mmu-bbm" "$LOGDIR/arm64-mmu-bbm.log" \
	'ARM64 MMU failure self test done: 173 passed, 0 failed' \
	"mapping failures preserve all original descriptors and inventory"
expect_in "arm64-mmu-bbm" "$LOGDIR/arm64-mmu-bbm.log" \
	'ARM64 MMU live self test done: 18 passed, 0 failed' \
	"SMP loads, instruction fetches and atomics survive widened BBM windows"
REVIEW_B1_TESTS="review-b1-context,review-b1-trap,review-b1-crash-frame"
REVIEW_B1_TESTS="$REVIEW_B1_TESTS,review-b1-mmio,review-b1-workqueue"
REVIEW_B1_TESTS="$REVIEW_B1_TESTS,review-b1-exec,review-b1-reap"
REVIEW_B1_TESTS="$REVIEW_B1_TESTS,review-b1-lock,panic-reboot"
REVIEW_B1_ARGS="loglevel=6 driver_selftest=$REVIEW_B1_TESTS kernel_only_test"
TASK_MISC_DEFAULT="review-misc-task-mm,review-misc-exec-unshare"
TASK_MISC_DEFAULT="$TASK_MISC_DEFAULT,review-misc-exec-files,review-misc-exec-sighand"
TASK_MISC_DEFAULT="$TASK_MISC_DEFAULT,review-misc-futex-timeout"
TASK_MISC_DEFAULT="$TASK_MISC_DEFAULT,review-misc-setgroups-atomic"
TASK_MISC_KNOWN="review-misc-task-mm review-misc-exec-unshare"
TASK_MISC_KNOWN="$TASK_MISC_KNOWN review-misc-exec-files"
TASK_MISC_KNOWN="$TASK_MISC_KNOWN review-misc-exec-sighand"
TASK_MISC_KNOWN="$TASK_MISC_KNOWN review-misc-futex-timeout"
TASK_MISC_KNOWN="$TASK_MISC_KNOWN review-misc-setgroups-atomic"
if [ "${ARCH:-arm64}" = arm64 ];then
	TASK_MISC_DEFAULT="$TASK_MISC_DEFAULT,review-misc-clock-nanosleep"
	TASK_MISC_KNOWN="$TASK_MISC_KNOWN review-misc-clock-nanosleep"
fi
if [ "${TASK_MISC_TESTS+x}" = x ];then
	task_misc_value=$TASK_MISC_TESTS
else
	task_misc_value=$TASK_MISC_DEFAULT
fi
TASK_MISC_TESTS=$task_misc_value
if group_selected task-misc;then
	task_misc_valid=true
	case "$TASK_MISC_TESTS" in
		''|,*|*,|*,,*|*[!A-Za-z0-9._,-]*)task_misc_valid=false;;
	esac
	IFS=',' read -r -a task_misc_selectors <<< "$TASK_MISC_TESTS"
	for selector in "${task_misc_selectors[@]}";do
		if [ -z "$selector" ];then
			task_misc_valid=false
			break
		fi
		case " $TASK_MISC_KNOWN " in
			*" $selector "*) ;;
			*)task_misc_valid=false;break;;
		esac
	done
	if $task_misc_valid;then
		run_case "task-misc" 4 yes "loglevel=6 driver_selftest=$TASK_MISC_TESTS kernel_only_test"
		expect_in "task-misc" "$LOGDIR/task-misc.log" \
			'selftest summary: [1-9][0-9]* passed, 0 failed' \
			"task-misc selftest summary passes"
	else
		echo "FAIL task-misc: invalid selector list: $TASK_MISC_TESTS"
		TESTS=$((TESTS+1))
		FAILURES=$((FAILURES+1))
	fi
fi
if group_selected vfs-perm;then
	run_case "vfs-perm" 1 yes "loglevel=6 driver_selftest=vfs-perm kernel_only_test"
	expect_in "vfs-perm" "$LOGDIR/vfs-perm.log" \
		'vfs permission self test done: [1-9][0-9]* passed, 0 failed' \
		"read-only non-ACL xattr changes preserve mount writer counts"
fi
case ",${RUN_TEST_GROUPS:-all}," in
	*,all,*) ;;
	*)
		run_case "review-b1-smp1" 1 no "$REVIEW_B1_ARGS"
		run_case "review-b1-smp4" 4 no "$REVIEW_B1_ARGS"
	;;
esac
expect_in "private-file-access" "$LOGDIR/private-file-access.log" \
	'private file access self test done: [1-9][0-9]* passed, 0 failed' \
	"kernel user access paths read private file contents"

if group_selected workingset;then
	run_case "workingset" 1 yes "loglevel=6 mm_selftest kernel_only_test"
	expect_in "workingset" "$LOGDIR/workingset.log" \
		'memory management self test done: [1-9][0-9]* passed, 0 failed' \
		"page cache shadow refault accounting and promotion pass"
fi

run_case "busctl-scale" 1 yes "loglevel=6 rdinit=/bin/busctl-scale-selftest poweroff_after_test"
expect_in "busctl-scale" "$LOGDIR/busctl-scale.log" \
	'busctl scale self test done: [1-9][0-9]* passed, 0 failed' \
	"paged listings stream large namespaces and deep paths"

run_case "trace" 2 yes "loglevel=6 driver_selftest=trace-capture-limit rdinit=/bin/trace-selftest poweroff_after_test"
expect_in "trace" "$LOGDIR/trace.log" \
	'trace capture limit self test done: 3 passed, 0 failed' \
	"trace capture IDs stop at INT64_MAX without changing the snapshot"
expect_in "trace" "$LOGDIR/trace.log" \
	'trace self test done: [1-9][0-9]* passed, 0 failed' \
	"system trace records and exports scheduler events and user markers together"
run_case "vmctl" 1 yes "loglevel=6 rdinit=/bin/vmctl-selftest poweroff_after_test"
expect_in "vmctl" "$LOGDIR/vmctl.log" \
	'vmctl self test: [1-9][0-9]* passed, 0 failed' \
	"vmctl uses ipcbus for VM lifecycle and rejects malformed commands"

run_case "toolbox-partial" 1 yes "loglevel=6 rdinit=/bin/ktests poweroff_after_test ktest_only=toolbox-selftest"
expect_in "toolbox-partial" "$LOGDIR/toolbox-partial.log" \
	'toolbox selftest: all checks passed' \
	"toolbox writes retain partial progress without replaying committed bytes"

run_case "compress-user" 1 yes "loglevel=6 rdinit=/bin/compress-test poweroff_after_test"
expect_in "compress-user" "$LOGDIR/compress-user.log" \
	'compress: [1-9][0-9]* checks, 0 failures' \
	"gzip, zlib and raw deflate encode/decode through the shared API"
run_case "crypto-user" 1 yes "loglevel=6 rdinit=/bin/crypto-test poweroff_after_test"
expect_in "crypto-user" "$LOGDIR/crypto-user.log" \
	'af_alg: [1-9][0-9]* checks, 0 failures' \
	"userspace AF_ALG regressions run in the full suite"
run_case "backup" 1 yes "loglevel=6 rdinit=/bin/backup-selftest poweroff_after_test"
expect_in "backup" "$LOGDIR/backup.log" \
	'backup: [1-9][0-9]* checks, 0 failures' \
	"backup archive vectors and malformed inputs pass through the shared codec"
run_case "image-user" 1 yes "loglevel=6 rdinit=/bin/image-selftest poweroff_after_test"
expect_in "image-user" "$LOGDIR/image-user.log" \
	'image selftest: [1-9][0-9]* passed, 0 failed' \
	"malformed image inputs are rejected by the shared image decoder"
if group_selected alarmd||group_selected all;then
	run_case "alarmd" 1 yes "loglevel=6 rdinit=/bin/alarmd-selftest poweroff_after_test"
	expect_in "alarmd" "$LOGDIR/alarmd.log" \
		'alarmd selftest: [1-9][0-9]* passed, 0 failed' \
		"alarm scheduling and RTC forwarding pass"
	if ! "$TOPDIR/utils/ext-test-image.sh" create "$LOGDIR/alarmd-state.img" \
		>"$LOGDIR/alarmd-image.log" 2>&1;then
		echo "FAIL: create alarmd state disk"
		tail -30 "$LOGDIR/alarmd-image.log"
		exit 1
	fi
	run_case "alarmd-store" 1 yes \
		"loglevel=6 rdinit=/bin/alarmd-selftest alarmd-store poweroff_after_test" alarmd
	expect_in "alarmd-store" "$LOGDIR/alarmd-store.log" \
		'alarmd reboot write passed' "commit a live alarm on the state disk"
	run_case "alarmd-recover" 1 yes \
		"loglevel=6 rdinit=/bin/alarmd-selftest alarmd-recover poweroff_after_test" alarmd
	expect_in "alarmd-recover" "$LOGDIR/alarmd-recover.log" \
		'alarmd reboot recovery passed' "restore the alarm and RTC on a second boot"
fi
run_case "camera" 2 yes "loglevel=6 driver_selftest=mtcam kernel_only_test"
expect_in "camera" "$LOGDIR/camera.log" \
	'camera self test: [1-9][0-9]* passed, 0 failed' "camera v1 graph and request ring pass"

if group_runs_case android-images-fixtures;then
	if ! sh "$ANDROID_FIXTURE_TOOL" prepare "$ANDROID_FIXTURE_DISK" "$ANDROID_FIXTURE_ROOT" \
		>"$LOGDIR/android-fixture-prepare.log" 2>&1;then
		echo "FAIL: prepare Android image fixtures"
		cat "$LOGDIR/android-fixture-prepare.log"
		exit 1
	fi
fi
run_case "android-images-fixtures" 1 yes \
	"loglevel=6 rdinit=/bin/android-images-fixtures-test poweroff_after_test" android-fixtures
expect_in "android-images-fixtures" "$LOGDIR/android-images-fixtures.log" \
	'fastbootd wire and logical partition checks passed' "fastbootd edits only the selected metadata slot"
expect_in "android-images-fixtures" "$LOGDIR/android-images-fixtures.log" \
	'Android image fixtures: all checks passed' "AOSP boot, super and AVB fixtures work in the guest"
if group_runs_case android-images-fixtures;then
	TESTS=$((TESTS+1))
	if ! sh "$ANDROID_FIXTURE_TOOL" check "$ANDROID_FIXTURE_DISK" "$ANDROID_FIXTURE_ROOT" \
		>"$LOGDIR/android-fixture-check.log" 2>&1;then
		echo "FAIL android-images-fixtures: lpdump or avbtool rejected the guest result"
		tail -30 "$LOGDIR/android-fixture-check.log"
		FAILURES=$((FAILURES+1))
	else
		say '  ok   android-images-fixtures: lpdump and avbtool confirm the guest changes'
	fi
fi
run_case "android-images-abootimg" 1 yes \
	"loglevel=6 rdinit=/bin/abootimg-selftest poweroff_after_test"
expect_in "android-images-abootimg" "$LOGDIR/android-images-abootimg.log" \
	'abootimg selftest: all checks passed' "boot image layout and repack checks pass"
run_case "android-images-selftest" 1 yes \
	"loglevel=6 androidboot.slot_suffix=_a rdinit=/bin/android-images-selftest poweroff_after_test"
expect_in "android-images-selftest" "$LOGDIR/android-images-selftest.log" \
	'android-images rollback selftest: [1-9][0-9]* passed, 0 failed' \
	"unavailable rollback storage rejects activation"
run_case "media-gst" 1 yes "loglevel=6 rdinit=/bin/auxmedia-gst-selftest poweroff_after_test"
expect_in "media-gst" "$LOGDIR/media-gst.log" \
	'auxmedia-gst selftest: [1-9][0-9]* passed, 0 failed' \
	"native media source and sink adapters complete a codec round trip"
run_case "auxfs-provider" 1 yes "loglevel=6 rdinit=/bin/auxfs-provider-selftest poweroff_after_test"
expect_in "auxfs-provider" "$LOGDIR/auxfs-provider.log" \
	'auxfs provider: 20 regression groups passed' \
	"auxfs provider enforces chunk, framing, EOF and request lifetime rules"
if group_runs_case auxinstall;then
	auxinstall_root="$LOGDIR/auxinstall-root"
	mkdir -p "$auxinstall_root/usr/bin"
	cp "$BUILD_DIR/user/auxinstall-selftest.stripped.elf" \
		"$auxinstall_root/usr/bin/auxinstall-selftest"
	cp "$TOPDIR/user/libauxinstall/tests/chunks.aead" \
		"$auxinstall_root/auxinstall-chunks.aead"
	cp "$BUILD_DIR/test-initramfs.cpio" "$AUXINSTALL_INITRAMFS"
	(
		cd "$auxinstall_root"&&find . -mindepth 1|sort|
			cpio --create --quiet --format=newc
	) >>"$AUXINSTALL_INITRAMFS"
fi
auxinstall_service_stage=0
for selftest in $AUXINSTALL_SELFTESTS;do
	group_runs_case "auxinstall-$selftest"&&auxinstall_service_stage=1
done
if [ "$auxinstall_service_stage" = 1 ];then
	auxinstall_service_root="$LOGDIR/auxinstall-service-root"
	mkdir -p "$auxinstall_service_root/usr/bin"
	for selftest in $AUXINSTALL_SELFTESTS;do
		cp "$BUILD_DIR/user/auxinstall-$selftest-selftest.stripped.elf" \
			"$auxinstall_service_root/usr/bin/auxinstall-$selftest-selftest"
	done
	cp "$BUILD_DIR/test-initramfs.cpio" "$AUXINSTALL_SERVICE_INITRAMFS"
	(
		cd "$auxinstall_service_root"&&find . -mindepth 1|sort|
			cpio --create --quiet --format=newc
	) >>"$AUXINSTALL_SERVICE_INITRAMFS"
fi
run_case "auxinstall" 1 auxinstall "loglevel=6 rdinit=/bin/auxinstall-selftest poweroff_after_test"
expect_in "auxinstall" "$LOGDIR/auxinstall.log" \
	'auxinstall: [1-9][0-9]* checks, 0 failures' \
	"installer verifies signed records and authenticated file encodings"
run_case "auxfs-floor" 1 yes "loglevel=6 rdinit=/bin/auxfs-floor-selftest poweroff_after_test"
expect_in "auxfs-floor" "$LOGDIR/auxfs-floor.log" \
	'auxfs floor: [1-9][0-9]* checks, 0 failures' \
	"auxfs rejects missing, damaged and overlong floor records"
for selftest in $AUXINSTALL_SELFTESTS;do
	run_case "auxinstall-$selftest" 1 auxinstall-service \
		"loglevel=6 rdinit=/bin/auxinstall-$selftest-selftest poweroff_after_test"
	case "$selftest" in
		journal)description="the version floor recovers safely and never resets after loss";;
		trust)description="manifest trust keys must be root-owned and not writable";;
		mount)description="the FUSE mount broker serves only root peers";;
		sessions)description="an idle flood from the shell user leaves sessions for root";;
		relay)description="the mount relay ends when its client hangs up or its helper exits";;
		wasm)description="installer modules stay inside the memory and host-call limits";;
	esac
	expect_in "auxinstall-$selftest" "$LOGDIR/auxinstall-$selftest.log" \
		"auxinstall $selftest: [1-9][0-9]* checks, 0 failures" "$description"
done
run_case "auxslot" 1 yes "loglevel=6 rdinit=/bin/auxslot-selftest poweroff_after_test"
expect_in "auxslot" "$LOGDIR/auxslot.log" \
	'auxslot: [1-9][0-9]* checks, 0 failures' \
	"slot attributes, manifest binding, journal recovery and rollback pass"
run_case "compress-kernel" 1 yes "loglevel=6 driver_selftest=compress kernel_only_test"
run_case "zram" 1 yes "loglevel=6 driver_selftest=zram kernel_only_test"
run_case "klib-crc32c" 1 yes "loglevel=6 driver_selftest=crc32c kernel_only_test"
run_case "klib-lzo" 1 yes "loglevel=6 driver_selftest=lzo kernel_only_test"
run_case "klib-xxhash" 1 yes "loglevel=6 driver_selftest=xxhash kernel_only_test"
expect_in "klib-crc32c" "$LOGDIR/klib-crc32c.log" \
	'crc32c self test done: [1-9][0-9]* passed, 0 failed' \
	"CRC32C generic and arm64 CE paths match Linux vectors"
expect_in "klib-lzo" "$LOGDIR/klib-lzo.log" \
	'lzo self test done: [1-9][0-9]* passed, 0 failed' \
	"LZO1X compress, decompress and corrupted-input bounds pass"
expect_in "klib-xxhash" "$LOGDIR/klib-xxhash.log" \
	'xxhash self test done: [1-9][0-9]* passed, 0 failed' \
	"xxHash32/64 vectors and streaming pass"
expect_in "compress-kernel" "$LOGDIR/compress-kernel.log" \
	'compress self test: [1-9][0-9]* passed, 0 failed' \
	"kernel gzip, zlib and raw deflate decoders enforce limits and checksums"
expect_in "zram" "$LOGDIR/zram.log" \
	'zram self test: [1-9][0-9]* passed, 0 failed' \
	"compressed RAM block storage enforces limits and statistics"
concat_size=$(stat -c %s "$BUILD_DIR/test-initramfs-concat.cpio")
run_case "compress-initramfs" 1 concat \
	"loglevel=6 driver_selftest=initramfs kernel_only_test initrd_expected_size=$concat_size"
expect_in "compress-initramfs" "$LOGDIR/compress-initramfs.log" \
	"initramfs: verified expected initrd payload size: $concat_size bytes" \
	"the initramfs loader uses the nonzero expected size from the command line"
expect_in "compress-initramfs" "$LOGDIR/compress-initramfs.log" \
	'initramfs: segment at [0-9]+: lz4-legacy,' \
	"the initramfs walker detects a legacy lz4 segment"
expect_in "compress-initramfs" "$LOGDIR/compress-initramfs.log" \
	'initramfs: segment at [0-9]+: zstd,' \
	"the initramfs walker detects a zstd segment"
expect_in "compress-initramfs" "$LOGDIR/compress-initramfs.log" \
	'initramfs-test: initramfs self test: mixed segments and damage handling passed' \
	"concatenated and corrupt initramfs segments pass the selftest"

if [ "${CONFIG_AUXINSTALL_ENFORCING:-}" != y ];then
	run_case "adb-reboot" 1 yes \
		"loglevel=6 driver_selftest=adb-reboot adb_reboot_test kernel_only_test"
	expect_in "adb-reboot" "$LOGDIR/adb-reboot.log" \
			'ADB reboot self test done: 4 passed, 0 failed' \
		"a reboot request is not lost with its ADB session"
fi

run_case "adb-usb" 2 yes \
	"loglevel=6 driver_selftest=usb kernel_only_test"
expect_in "adb-usb" "$LOGDIR/adb-usb.log" \
	'USB self test done: [1-9][0-9]* passed, 0 failed' \
	"ADB reverse listener rules and protocol limits pass"

if group_selected adb;then
	TESTS=$((TESTS+1))
	ADB_RC=0
	if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/test-adb-service-creds.py" >"$LOGDIR/adb-service-creds.log" 2>&1;then
		ADB_RC=0
	else
		ADB_RC=$?
	fi
	if [ "$ADB_RC" = 0 ];then
		say "  ok   ADB shell credentials match the root baseline (auth-on; auth-off skipped on TCP)"
	elif [ "$ADB_RC" = 77 ];then
		TESTS=$((TESTS-1))
		say "  skip ADB shell credentials: TCP transport is unavailable; USB gadget is required"
	else
		echo "FAIL adb service credentials"
		cat "$LOGDIR/adb-service-creds.log"
		FAILURES=$((FAILURES+1))
	fi
fi

for name in auxinstall-wire auxinstall-e2e;do
	register_case "$name"
	group_selected "$name"||continue
	record_group_case "$name"
	case "$name" in
		auxinstall-wire) options=(--wire);;
		auxinstall-e2e)
			bundle="${AUXINSTALL_E2E_BUNDLE:-}"
			options=()
			if [ -n "$bundle" ];then
				options=(--bundle "$bundle")
			elif [ "${RUN_TEST_GROUPS:-all}" = all ]&&
				{ [ ! -f "$TOPDIR/include/auxinstall/host-api.h" ]||
				  [ ! -f "$TOPDIR/user/libauxinstall/tests/vectors.json" ]; };then
				echo "  skip auxinstall-e2e: installer fixture dependencies unavailable"
				continue
			fi
			;;
	esac
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU QEMU="$QEMU" QEMU_MACHINE="$QEMU_MACHINE" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/auxinstall-e2e.py" --build "$BUILD_DIR" \
		--output "$LOGDIR/$name" "${options[@]}" >"$LOGDIR/$name.log" 2>&1;then
		say "  ok   $name"
	else
		echo "FAIL $name"
		tail -30 "$LOGDIR/$name.log"
		FAILURES=$((FAILURES+1))
	fi
done

register_case "adb-tcp"
if [ "${ARCH:-arm64}" = arm64 ]&&{ group_selected adb||group_selected adb-tcp; };then
	if ! command -v "${ADB:-adb}" >/dev/null 2>&1&&
		[ "${RUN_TEST_GROUPS:-all}" = all ];then
		say "  skip adb-tcp: host adb is missing"
	else
		TESTS=$((TESTS+1))
		if env -u QEMU_CPU QEMU="$QEMU" QEMU_MACHINE="$QEMU_MACHINE" \
			QEMU_ACCEL="$QEMU_ACCEL" GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
			python3 "$TOPDIR/utils/test-adbd-tcp.py" \
			--build "$BUILD_DIR" --output "$LOGDIR/adb-tcp" \
			>"$LOGDIR/adb-tcp.log" 2>&1;then
			say "  ok   adb-tcp: shell_v2, exec and 1 MiB sync round trip"
		else
			echo "FAIL adb-tcp"
			tail -30 "$LOGDIR/adb-tcp.log"
			FAILURES=$((FAILURES+1))
		fi
	fi
	if [ "${CONFIG_AUXINSTALL_ENFORCING:-}" != y ];then
		TESTS=$((TESTS+1))
		if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" \
			QEMU_ACCEL="$QEMU_ACCEL" GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
			python3 "$TOPDIR/utils/test-adb-forward.py" \
			--build "$BUILD_DIR" --skip-sshd >"$LOGDIR/adb-forward.log" 2>&1;then
			say "  ok   adb-forward: local and reverse streams pass"
		else
			echo "FAIL adb-forward"
			tail -30 "$LOGDIR/adb-forward.log"
			FAILURES=$((FAILURES+1))
		fi
	fi
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" python3 "$TOPDIR/utils/test-adb-shell-user.py" \
		--build "$BUILD_DIR" \
		$([ "${CONFIG_AUXINSTALL_ENFORCING:-}" = y ]&&printf %s --enforcing) \
		>"$LOGDIR/adb-shell-user.log" 2>&1;then
		say "  ok   adb-shell-user: accounts and service policy pass"
	else
		echo "FAIL adb-shell-user"
		tail -30 "$LOGDIR/adb-shell-user.log"
		FAILURES=$((FAILURES+1))
	fi
fi

if [ "${CONFIG_USB_GADGET:-n}" = y ]&&[ "${CONFIG_USB_DWC3:-n}" = y ];then
	run_case "usb-accessory" 2 yes "loglevel=6 driver_selftest=usb-accessory kernel_only_test"
	expect_in "usb-accessory" "$LOGDIR/usb-accessory.log" \
		'USB accessory self test done: [1-9][0-9]* passed, 0 failed' \
		"AOA negotiation, re-enumeration and bulk I/O handle invalid and stale requests"
else
	say "  skip usb-accessory: USB gadget or DWC3 is not enabled"
fi

if [ "${CONFIG_FUSE_FS:-n}" = y ];then
	run_case "fuse-dcache" 4 yes "loglevel=6 poweroff_after_test kernel_only_test driver_selftest=fuse-dcache"
	expect_in "fuse-dcache" "$LOGDIR/fuse-dcache.log" \
		'selftest summary: [1-9][0-9]* passed, 0 failed' \
		"FUSE entry cache and invalidation selftest passes"
	run_case "fuse" 2 yes "loglevel=6 poweroff_after_test driver_selftest=fuse ktest_only=fuse"
	expect_in "fuse" "$LOGDIR/fuse.log" \
		'(fuse self test done:|ktest:)[[:space:]]*[1-9][0-9]* passed, 0 failed' \
		"FUSE protocol validation and kernel abort tests pass"
	expect_in "fuse" "$LOGDIR/fuse.log" \
		'libfuse API tests: [1-9][0-9]* passed, 0 failed' \
		"FUSE daemon mounts, POSIX operations, busy unmount and pending I/O abort work"
	run_case "fuse-mount-lock" 4 yes "loglevel=6 poweroff_after_test ktest_only=mount-lock"
	expect_in "fuse-mount-lock" "$LOGDIR/fuse-mount-lock.log" \
		'ktest:[[:space:]]*[1-9][0-9]* passed, 0 failed' \
		"a rename waiting for a FUSE server keeps only its own paths waiting"
else
	say "  skip fuse: CONFIG_FUSE_FS is not enabled"
fi

if group_selected dcache;then
	run_case "dcache" 1 yes "loglevel=6 poweroff_after_test kernel_only_test driver_selftest=dcache"
	expect_in "dcache" "$LOGDIR/dcache.log" \
		'dcache-test: dcache self test done: [1-9][0-9]* passed, 0 failed' \
		"positive, negative, and namespace mutation cache checks pass"
fi

if group_selected tmpfs;then
	run_case "tmpfs" 1 yes "loglevel=6 poweroff_after_test kernel_only_test driver_selftest=tmpfs-lifetime,tmpfs-offset,tmpfs-link"
	expect_in "tmpfs" "$LOGDIR/tmpfs.log" \
		'tmpfs lifetime self test done: [1-9][0-9]* lookups, [1-9][0-9]* mounts, 0 failures' \
		"concurrent tmpfs inode references are safe"
	expect_in "tmpfs" "$LOGDIR/tmpfs.log" \
		'tmpfs offset self test done: [1-9][0-9]* passed, 0 failed' \
		"tmpfs directory positions survive a wrap and a missing index"
	expect_in "tmpfs" "$LOGDIR/tmpfs.log" \
		'tmpfs link self test done: [1-9][0-9]* passed, 0 failed' \
		"tmpfs hard links keep one node, its space and its count"
fi

if group_selected zipfs;then
	run_case "zipfs" 1 yes "loglevel=6 poweroff_after_test kernel_only_test fs_selftest"
	expect_in "zipfs" "$LOGDIR/zipfs.log" \
		'filesystem self test done: [1-9][0-9]* passed, 0 failed' \
		"filesystem regressions including long zipfs symlinks pass"
fi

if [ "${CONFIG_USB_GADGET:-n}" = y ]&&[ "${CONFIG_SELFTEST:-n}" = y ];then
	run_case "usb-media-gadget" 2 yes "loglevel=6 driver_selftest=usb-still-image kernel_only_test"
	expect_in "usb-media-gadget" "$LOGDIR/usb-media-gadget.log" \
		'USB still image selftest: [1-9][0-9]* passed, 0 failed' "USB still image function and transport checks pass"
	run_case "usb-media-service" 1 yes "loglevel=6 rdinit=/bin/mtpd-selftest poweroff_after_test"
	expect_in "usb-media-service" "$LOGDIR/usb-media-service.log" \
		'MTP/PTP selftest: [1-9][0-9]* passed, 0 failed' "MTP/PTP responder and export checks pass"
fi
run_case "kconf" 1 yes "loglevel=6 driver_selftest=kconf kernel_only_test"
expect_in "kconf" "$LOGDIR/kconf.log" \
	'kconf self test done: [1-9][0-9]* passed, 0 failed' \
	"configuration calls and watches handle service lifetime and bounded waits"

run_case "esysmgr" 1 yes \
	"loglevel=6 driver_selftest=thermal-status-fixture esysmgr_test tombstone_test_allow_tmpfs smbios_dtb=/smbios-test.dtb" esysmgr
expect_in "esysmgr" "$LOGDIR/esysmgr.log" \
	'ktest esysmgr: [1-9][0-9]* passed, 0 failed' \
	"service manager and boot gate regressions pass"
expect_in "esysmgr" "$LOGDIR/esysmgr.log" \
	'VM_HOST_IMAGE_PASS' \
	"the arm64 Image header declares the platform page size"
expect_in "esysmgr" "$LOGDIR/esysmgr.log" \
	'vm-host self test: [0-9]+ passed, 0 failed' \
	"the vm-host layout self test passes"
run_case "netdevice" 1 yes "loglevel=7 driver_selftest=network kernel_only_test"
run_case "netdevice-ipv6-idle" 1 yes \
	"loglevel=7 driver_selftest=ipv6-idle,net-bus-expiry,task-view-idle kernel_only_test"
expect_in "netdevice-ipv6-idle" "$LOGDIR/netdevice-ipv6-idle.log" \
	'IPv6 idle maintenance self test passed' "IPv6 idle and lifetime checks pass"
expect_in "netdevice-ipv6-idle" "$LOGDIR/netdevice-ipv6-idle.log" \
	'Network IPCBUS expiry self test passed' "finite and infinite network resource expiry passes"
expect_in "netdevice-ipv6-idle" "$LOGDIR/netdevice-ipv6-idle.log" \
	'Task view idle self test passed' "task views skip refresh and serve late subscribers"
expect_in "netdevice" "$LOGDIR/netdevice.log" \
	'selftest summary: [1-9][0-9]* passed, 0 failed' \
	"the network interface and socket core selftest passes"

run_case "nettools-masquerade" 2 yes "loglevel=6 driver_selftest=ipv4-masquerade kernel_only_test"
expect_in "nettools-masquerade" "$LOGDIR/nettools-masquerade.log" \
	'masquerade self test: 0 failures' \
	"IPv4 masquerade forwards matching TCP and UDP flows"

run_case "nettools-smp2" 2 yes "loglevel=7 driver_selftest=network,ipv6 rdinit=/bin/nettools-selftest poweroff_after_test"
expect_in "nettools-smp2" "$LOGDIR/nettools-smp2.log" \
	'IPv6 self test passed' "IPv6 route advertisement policy passes"
expect_in "nettools-smp2" "$LOGDIR/nettools-smp2.log" \
	'network framework self test passed' "kernel default route failover passes"
expect_in "nettools-smp2" "$LOGDIR/nettools-smp2.log" \
	'nettools self test done: [1-9][0-9]* suites passed, 0 failed' \
	"DHCP, netd, applet and telnetd checks pass"

if group_selected early-userspace;then
	record_group_check early-userspace
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" python3 "$TOPDIR/utils/test-early-userspace.py" \
		>"$LOGDIR/early-userspace.log" 2>&1;then
		say "  ok   bare and resource boots reach core and a working shell"
	else
		echo "FAIL early-userspace"
		cat "$LOGDIR/early-userspace.log"
		FAILURES=$((FAILURES+1))
	fi
fi

run_case "nettools" 1 yes "loglevel=6 rdinit=/bin/nettools-selftest poweroff_after_test"
expect_in "nettools" "$LOGDIR/nettools.log" \
	'nettools self test done: [0-9]+ suites passed, 0 failed' \
	"DHCP, DNS, Wi-Fi and secret-store suites pass"
run_case "nettools-netd-wifi" 1 yes "loglevel=6 rdinit=/bin/netd-wifi-selftest poweroff_after_test"
expect_in "nettools-netd-wifi" "$LOGDIR/nettools-netd-wifi.log" \
	'netd wifi selftest: [1-9][0-9]* checks, 0 failures' \
	"netd keeps, describes and drops radios as the kernel lists them"
run_case "nettools-netctl" 1 yes "loglevel=6 rdinit=/bin/netctl-wifi-selftest poweroff_after_test"
expect_in "nettools-netctl" "$LOGDIR/nettools-netctl.log" \
	'netctl wifi selftest: [1-9][0-9]* checks, 0 failures' \
	"netctl reads the config revision from the snapshot root"
run_case "nettools-iw" 1 yes "loglevel=6 rdinit=/bin/iw-selftest poweroff_after_test"
expect_in "nettools-iw" "$LOGDIR/nettools-iw.log" \
	'iw selftest: [1-9][0-9]* checks, 0 failures' \
	"iw scan settles a scan that ended before its cookie"
run_case "vmmgrd" 2 yes "loglevel=6 rdinit=/bin/vmmgrd-selftest poweroff_after_test"
expect_in "vmmgrd" "$LOGDIR/vmmgrd.log" \
	'vmmgrd service: [1-9][0-9]* passed, 0 failed' \
	"VM management ownership and creation gates pass"
if group_selected vmmgr-runtime;then
	record_group_check vmmgr-runtime
	TESTS=$((TESTS+1))
	RUNTIME_RUN_ROOT="${VMMGR_RUNTIME_RUN_ROOT:-$BUILD_DIR}"
	RUNTIME_LOG="$LOGDIR/vmmgr-runtime-oom.log"
	RUNTIME_RUN="$RUNTIME_RUN_ROOT/vmrt-oom"
	if env -u QEMU_CPU -u AUX_SLOTS O="$BUILD_DIR" \
		VMMGR_RUN_DIR="$RUNTIME_RUN" VMMGR_RUNTIME_CASE=oom \
		VMMGR_TEST_DEADLINE_SECONDS=300 \
		bash "$TOPDIR/utils/run-vmmgrd-tests.sh" >"$RUNTIME_LOG" 2>&1;then
		say "  ok   vmmgr-runtime-oom: production run-page ENOMEM path"
	else
		echo "FAIL vmmgr-runtime-oom: production run-page ENOMEM path"
		FAILURES=$((FAILURES+1))
	fi
	for OVERLAP_CASE in overlap-waitpid overlap-failed; do
		TESTS=$((TESTS+1))
		RUNTIME_LOG="$LOGDIR/vmmgr-runtime-$OVERLAP_CASE.log"
		RUNTIME_RUN="$RUNTIME_RUN_ROOT/vmrt-${OVERLAP_CASE#overlap-}"
		if env -u QEMU_CPU -u AUX_SLOTS O="$BUILD_DIR" \
			VMMGR_RUN_DIR="$RUNTIME_RUN" VMMGR_RUNTIME_CASE="$OVERLAP_CASE" \
			VMMGR_TEST_DEADLINE_SECONDS=300 \
			bash "$TOPDIR/utils/run-vmmgrd-tests.sh" >"$RUNTIME_LOG" 2>&1;then
			say "  ok   vmmgr-runtime-$OVERLAP_CASE: guest-exit and Stop converge"
		else
			echo "FAIL vmmgr-runtime-$OVERLAP_CASE: guest-exit and Stop converge"
			FAILURES=$((FAILURES+1))
		fi
	done
fi

run_case "jobsched" 1 yes "loglevel=6 rdinit=/bin/jobsched-selftest poweroff_after_test"
expect_in "jobsched" "$LOGDIR/jobsched.log" \
	'jobsched selftest: [1-9][0-9]* passed, 0 failed' \
	"policy, ticket lifetime, and bounded quota accounting pass"
run_case "confd" 1 yes "loglevel=6 rdinit=/bin/confd-selftest poweroff_after_test"
run_case "confmgr" 1 yes "loglevel=6 ktest_only=confmgr poweroff_after_test"
expect_in "confmgr" "$LOGDIR/confmgr.log" \
	'confmgr selftest: all checks passed' \
	"configuration model saves path and directory-fd files completely"
run_case "savedstate" 1 yes "loglevel=6 rdinit=/bin/confd-selftest poweroff_after_test"
run_case "storage" 1 yes "loglevel=6 rdinit=/bin/storaged-selftest poweroff_after_test"
expect_in "storage" "$LOGDIR/storage.log" \
	'storaged selftest: all checks passed' \
	"the storage policy, the formatter and the service on the bus pass"
run_case "usb" 1 yes "loglevel=6 rdinit=/bin/storaged-usb-test poweroff_after_test" usb
expect_in "usb" "$LOGDIR/usb.log" \
	'storaged usb test: all checks passed' \
	"a removable USB disk is formatted, mounted without suid or device files, and read and written"
run_case "httpd" 2 yes "loglevel=6 rdinit=/bin/httpd-selftest poweroff_after_test"
expect_in "httpd" "$LOGDIR/httpd.log" \
	'httpd selftest: [1-9][0-9]* passed, 0 failed' \
	"HTTP/1.1 static, script, limit, auth, IPv6 and live reload checks pass"
run_case "pkgd" 1 yes "loglevel=6 package_test portal_test=1 usb_gadget_functions=adb" gpu
expect_in "pkgd" "$LOGDIR/pkgd.log" \
	'pkgd selftest: [1-9][0-9]* checks, 0 failures' \
	"package authentication, launches and recovery pass"
expect_in "pkgd" "$LOGDIR/pkgd.log" \
	'pkgd service selftest: [1-9][0-9]* checks, 0 failures' \
	"package transactions and recovery pass"
expect_in "pkgd" "$LOGDIR/pkgd.log" 'PACKAGE_TEST_OK' \
	"the end-to-end package boot completes"
# Only process 1 may start the service whose launches take the session's identity.
run_case "pkgd-principal" 1 yes \
	"loglevel=6 bootlogo=0 rdinit=/bin/pkgd-selftest poweroff_after_test"
expect_in "pkgd-principal" "$LOGDIR/pkgd-principal.log" \
	'pkgd selftest: [1-9][0-9]* checks, 0 failures' \
	"a session package gets the session's user, group and declared capabilities"
expect_count "pkgd-principal" "$LOGDIR/pkgd-principal.log" 0 \
	"SKIP: only process 1" \
	"the session principal is checked in a service of its own"
run_case "sh" 1 yes "loglevel=6 kv_pages_test driver_selftest=exec-arguments rdinit=/bin/sh-selftest poweroff_after_test"
run_case "script" 2 yes "loglevel=6 driver_selftest=execmem rdinit=/bin/script-selftest poweroff_after_test"
run_case "dlopen" 2 yes "loglevel=6 rdinit=/bin/dlopen-selftest poweroff_after_test"
run_case "libc-string" 1 yes "loglevel=6 rdinit=/bin/libc-string-selftest poweroff_after_test"
expect_in "libc-string" "$LOGDIR/libc-string.log" \
	'libc string self test: 0 failed' \
	"strings, searches and multibyte conversions behave as C says"
expect_in "sh" "$LOGDIR/sh.log" \
	'sh selftest: [1-9][0-9]* passed, 0 failed' \
	"break, continue and arithmetic expansion match POSIX behaviour"
expect_in "sh" "$LOGDIR/sh.log" \
	'many arguments: 5 checks, 0 failures' \
	"a program takes many arguments without pages side by side"
expect_in "script" "$LOGDIR/script.log" \
	'script selftest: [1-9][0-9]* passed, 0 failed' \
	"all script engines use the common system API backend"
expect_in "confd" "$LOGDIR/confd.log" \
	'confd selftest: [1-9][0-9]* passed, 0 failed' \
	'configuration types, permissions, watches and recovery pass'
expect_in "savedstate" "$LOGDIR/savedstate.log" \
	'confd savedstate: [1-9][0-9]* checks, 0 failures' \
	'checkpoint payloads commit atomically and restore through the state broker'
expect_in "dlopen" "$LOGDIR/dlopen.log" \
	'dlopen selftest: [1-9][0-9]* passed, 0 failed' \
	"runtime dynamic loading, TLS rejection and thread safety pass"

run_case "gui-lvgl" 1 yes "loglevel=6 rdinit=/bin/gui-lvgl-selftest poweroff_after_test"
run_case "gui-lvgl-volume" 1 yes \
	"loglevel=6 rdinit=/bin/gui-lvgl-selftest gui_lvgl_volume_only poweroff_after_test"
expect_in "gui-lvgl-volume" "$LOGDIR/gui-lvgl-volume.log" \
	'gui-lvgl-volume-selftest passed' \
	"ordinary LVGL windows ignore volume keys unless the menu opts in"
run_case "gui-app-bar" 1 yes "loglevel=6 rdinit=/bin/gui-app-bar-selftest poweroff_after_test"
run_case "ff-stopped-draw" 1 yes "loglevel=6 bootlogo=0 rdinit=/usr/bin/activity-lifecycle-selftest poweroff_after_test" gpu
expect_in "ff-stopped-draw" "$LOGDIR/ff-stopped-draw.log" \
	'activity lifecycle: [1-9][0-9]* checks, 0 failures' \
	'activity lifecycle and background rendering'
run_case "ff-idle-wakeups" 1 yes "loglevel=6 bootlogo=0 rdinit=/usr/bin/activity-lifecycle-selftest poweroff_after_test" gpu
expect_in "ff-idle-wakeups" "$LOGDIR/ff-idle-wakeups.log" \
	'demand frame fake clock: stale token and invalidation recovery' \
	'activity frame demand uses a deterministic clock and recovers after invalidation'
run_case "activity-compat" 1 yes "loglevel=6 bootlogo=0 rdinit=/usr/bin/activity-compat-selftest poweroff_after_test" gpu
expect_in "activity-compat" "$LOGDIR/activity-compat.log" \
	'activity compatibility: [1-9][0-9]* checks, 0 failures' \
	'window activity lifecycle rejects stale drawing buffers'
expect_in "gui-lvgl" "$LOGDIR/gui-lvgl.log" \
	'gui-lvgl-selftest passed' \
	'LVGL window input and accessibility checks pass'
expect_in "gui-app-bar" "$LOGDIR/gui-app-bar.log" \
	'gui-app-bar-selftest: passed' \
	'handheld app bars use overflow while desktop decorations remain visible'
run_case "gui-window-client" 1 yes \
	"loglevel=6 rdinit=/bin/gui-window-client-selftest poweroff_after_test"
expect_in "gui-window-client" "$LOGDIR/gui-window-client.log" \
	'gui-window-client-selftest passed' \
	'window event overflow and frame demand recovery checks pass'
run_case "gui-css" 1 yes "loglevel=6 rdinit=/bin/gui-css-selftest poweroff_after_test"
expect_in "gui-css" "$LOGDIR/gui-css.log" \
	'gui-css-selftest: [1-9][0-9]* passed, 0 failed' \
	'CSS cascade, theme layers and rendering checks pass'
run_case "gui-app-host" 1 yes \
	"loglevel=6 bootlogo=0 rdinit=/usr/bin/gui-app-host-selftest poweroff_after_test" gpu
expect_in "gui-app-host" "$LOGDIR/gui-app-host.log" \
	'gui-app-host selftest: Back gesture completes through the host' \
	'the production apphost completes a handled Back gesture'
expect_in "gui-app-host" "$LOGDIR/gui-app-host.log" \
	"gui-app-host selftest: a refused Show tells the manager's error" \
	'the production apphost tells why its window was not shown'
run_case "apphost" 1 yes \
	"loglevel=6 bootlogo=0 rdinit=/usr/bin/apphost-selftest poweroff_after_test" gpu
expect_in "apphost" "$LOGDIR/apphost.log" \
	'apphost-selftest: [1-9][0-9]* passed, 0 failed' \
	'script packages get arguments, close answers, timers, watches and overlays'
run_case "apphost-packages" 1 yes \
	"loglevel=6 bootlogo=0 rdinit=/usr/bin/app-selftest poweroff_after_test" gpu
expect_in "apphost-packages" "$LOGDIR/apphost-packages.log" \
	'app-selftest: [1-9][0-9]* packages passed, 0 failed' \
	'the script tests of the system packages pass in their own engine'

run_case "anr-ui-progress" 1 yes \
	"loglevel=6 rdinit=/bin/gui-anr-ui-selftest poweroff_after_test" gpu
expect_in "anr-ui-progress" "$LOGDIR/anr-ui-progress.log" \
	'gui-anr-ui-selftest passed' \
	'real window input and UI checkpoint progress pass'
expect_in "anr-ui-progress" "$LOGDIR/anr-ui-progress.log" \
	'anr-ui-progress: production probe checkpoint passed' \
	'the production window path retains and acknowledges one UI probe'

run_case "gui-window-client" 1 yes \
	"loglevel=6 rdinit=/bin/gui-window-client-selftest poweroff_after_test"
expect_in "gui-window-client" "$LOGDIR/gui-window-client.log" \
	'gui-window-client-selftest passed' \
	'window client validates UTF-8 titles and window IPC state'
run_case "ff-eink-static" 1 yes \
	"loglevel=6 rdinit=/bin/ff-eink poweroff_after_test"
expect_in "ff-eink-static" "$LOGDIR/ff-eink-static.log" \
	'ff-eink: all checks passed' \
	'E-ink policy keeps updates slow, bounded, and animation-free'

run_case "gui-image-animation" 1 yes \
	"loglevel=6 rdinit=/bin/gui-image-animation-selftest poweroff_after_test"
expect_in "gui-image-animation" "$LOGDIR/gui-image-animation.log" \
	'gui-image-animation-selftest: 0 failure' \
	'image animation pause and resume checks run'
run_case "gui-watch-ambient" 1 yes "loglevel=6 rdinit=/bin/gui-watch-ambient-selftest poweroff_after_test"
expect_in "gui-watch-ambient" "$LOGDIR/gui-watch-ambient.log" \
	'gui watch ambient selftest: all checks passed' \
	'ambient scene scheduling, black background and burn-in bounds pass'

run_case "gui-window-configuration" 1 yes \
	"loglevel=6 rdinit=/bin/gui-window-configuration-selftest poweroff_after_test"
expect_in "gui-window-configuration" "$LOGDIR/gui-window-configuration.log" \
	'window configuration selftest: all checks passed' \
	'window configuration property and change channel expose app layout state'
run_case "gui-lvgl-eink" 1 yes \
	"loglevel=6 rdinit=/bin/gui-lvgl-selftest gui_lvgl_eink_only poweroff_after_test"
expect_in "gui-lvgl-eink" "$LOGDIR/gui-lvgl-eink.log" \
	'gui-lvgl-eink-selftest passed' \
	'LVGL E-ink cookie and provider generation checks pass independently'

run_case "ff-eink-static" 1 yes \
	"loglevel=6 rdinit=/bin/ff-eink poweroff_after_test"
expect_in "ff-eink-static" "$LOGDIR/ff-eink-static.log" \
	'ff-eink: all checks passed' \
	'E-ink policy keeps updates slow, bounded, and animation-free'

run_case "gui-window-client" 1 yes \
	"loglevel=6 rdinit=/bin/gui-window-client-selftest poweroff_after_test"
expect_in "gui-window-client" "$LOGDIR/gui-window-client.log" \
	'watch Caps discriminated clip: passed' \
	'Caps publishes a discriminated clip and GUI retains it'
run_case "gui-cutout" 1 yes \
	"loglevel=6 rdinit=/bin/gui-cutout-selftest poweroff_after_test"
expect_in "gui-cutout" "$LOGDIR/gui-cutout.log" \
	'cutout selftest: all checks passed' \
	'safe areas cover no cutout, four rotations, rounded corners and invalid geometry'
run_case "gui-cutout-window" 1 yes \
	"loglevel=6 rdinit=/bin/window-manager-selftest poweroff_after_test"
expect_in "gui-cutout-window" "$LOGDIR/gui-cutout-window.log" \
	'window-manager selftest: all checks passed' \
	'window-manager geometry and interaction checks pass'
run_case "watch-ambient-shell" 1 yes \
	"loglevel=6 bootlogo=0 watch_ambient_panel_fixture rdinit=/usr/bin/watch-ambient-shell-selftest poweroff_after_test" gpu
expect_in "watch-ambient-shell" "$LOGDIR/watch-ambient-shell.log" \
	'watch ambient shell selftest passed' \
	'the shell locks before ambient and keeps late windows behind the lock'
run_case "desktop-shell-backoff" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-shell-backoff-selftest poweroff_after_test"
expect_in "desktop-shell-backoff" "$LOGDIR/desktop-shell-backoff.log" \
	'desktop-shell backoff selftest: all checks passed' \
	'a call to an absent service backs off and resets on its return'

run_case "desktop-shell" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-shell-selftest poweroff_after_test"
expect_in "desktop-shell" "$LOGDIR/desktop-shell.log" \
	'desktop-shell selftest: all checks passed' \
	'IME status retry scheduling and shell controller checks pass'

run_case "terminal" 1 yes \
	"loglevel=6 rdinit=/bin/terminal-selftest poweroff_after_test"
expect_in "terminal" "$LOGDIR/terminal.log" \
	'Terminal selftest: all checks passed' \
	'terminal window launch policy and PTY lifecycle checks pass'
expect_in "gui-window-client" "$LOGDIR/gui-window-client.log" \
	'gui-window-client-selftest passed' \
	'window-client E-ink presentation and output lifecycle checks pass'

run_case "desktop-shell-taskbar" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-shell-taskbar-selftest poweroff_after_test"
expect_in "desktop-shell-taskbar" "$LOGDIR/desktop-shell-taskbar.log" \
	'taskbar selftest: all checks passed' \
	'pinned applications, running windows, activation and minimization model pass'
run_case "gui-rotation" 1 yes \
	"loglevel=6 rdinit=/bin/gui-rotation-selftest poweroff_after_test"
expect_in "gui-rotation" "$LOGDIR/gui-rotation.log" \
	'rotation selftest: all checks passed' \
	'rotation lock gate keeps the shown orientation while locked'
run_case "ff-tablet-policy" 1 yes \
	"loglevel=6 rdinit=/bin/gui-form-factor-selftest poweroff_after_test"
expect_in "ff-tablet-policy" "$LOGDIR/ff-tablet-policy.log" \
	'form-factor selftest: all checks passed' \
	'display and input capabilities select a shared Phone or Tablet policy'

run_case "ff-tablet-stylus" 1 yes \
	"loglevel=6 rdinit=/bin/gui-stylus-selftest poweroff_after_test"
expect_in "ff-tablet-stylus" "$LOGDIR/ff-tablet-stylus.log" \
	'ff-tablet-stylus: all checks passed' \
	'applications receive pressure, tilt and eraser state apart from touch'

run_case "desktop-shell-network" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-shell-network-selftest poweroff_after_test"
expect_in "desktop-shell-network" "$LOGDIR/desktop-shell-network.log" \
	'desktop-shell network selftest: all checks passed' \
	'the status bar shows wifi only for an authorized radio'

run_case "desktop-shell-wallpaper" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-shell-wallpaper-selftest poweroff_after_test"
expect_in "desktop-shell-wallpaper" "$LOGDIR/desktop-shell-wallpaper.log" \
	'desktop-shell-wallpaper-selftest: all checks passed' \
	'live wallpaper follows its renderer, the power source and the display power'

run_case "desktop-shell-principal" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-shell-app-principal-selftest poweroff_after_test"
expect_in "desktop-shell-principal" "$LOGDIR/desktop-shell-principal.log" \
	'desktop-shell app principal selftest: all checks passed' \
	'only system entries grant a declared capability, kept alone across exec'

run_case "desktop-shell-input" 1 yes \
	"loglevel=6 desktop_shell_input_test poweroff_after_test" gpu
expect_in "desktop-shell-input" "$LOGDIR/desktop-shell-input.log" \
	'DESKTOP_SHELL_INPUT_OK gate=1 first-result=1 dock=1 page=1' \
	'production mobile launcher input reaches selection, paging and activation'

desktop_app_e2e_initrd=yes
desktop_app_e2e_args="loglevel=6 desktop_app_e2e=1 poweroff_after_test"
if [ "${MAC_ENFORCING_TEST:-0}" = 1 ];then
	desktop_app_e2e_args="$desktop_app_e2e_args sec.mode=enforcing"
fi
# A packaged application opens its window before it works.
run_case "desktop-app-e2e" 1 "$desktop_app_e2e_initrd" \
	"$desktop_app_e2e_args" gpu
expect_in "desktop-app-e2e" "$LOGDIR/desktop-app-e2e.log" \
	'desktop-shell app principal selftest: all checks passed' \
	'shipped apps launch through the shell principal and exercise their privileged operation'

run_case "esysmgr-config" 1 yes \
	"loglevel=6 rdinit=/bin/esysmgr-config-selftest poweroff_after_test"
expect_in "esysmgr-config" "$LOGDIR/esysmgr-config.log" \
	'esysmgr config selftest: [1-9][0-9]* checks, 0 failures' \
	'volatile secrets move into /data, retry after a failure and survive a confd restart'
register_case "desktop-rotation"
if group_runs_case "desktop-rotation";then
	TESTS=$((TESTS+1))
	CASE_LOGS+=("desktop-rotation:$LOGDIR/desktop-rotation.log")
	record_group_case "desktop-rotation"
	EXECUTED_CASES+=("desktop-rotation")
	if env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/test-desktop-rotation.py" --build "$BUILD_DIR" \
		--output "$LOGDIR/desktop-rotation" \
		>"$LOGDIR/desktop-rotation.log" 2>&1;then
		say "  ok   desktop-rotation: rotation settings update Caps and restore the desktop"
	else
		echo "FAIL desktop-rotation: rotation settings did not update Caps or restore the desktop"
		tail -30 "$LOGDIR/desktop-rotation.log"
		FAILURES=$((FAILURES+1))
	fi
fi
register_case "desktop-lock"
if group_runs_case "desktop-lock";then
	TESTS=$((TESTS+1))
	CASE_LOGS+=("desktop-lock:$LOGDIR/desktop-lock.log")
	record_group_case "desktop-lock"
	EXECUTED_CASES+=("desktop-lock")
	if env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/test-desktop-lock.py" --build "$BUILD_DIR" \
		--output "$LOGDIR/desktop-lock" \
		>"$LOGDIR/desktop-lock.log" 2>&1;then
		say "  ok   desktop-lock: the lock screen holds focus and input, and unlocking returns them"
	else
		echo "FAIL desktop-lock: an application got past the lock screen, or the desktop did not lock"
		tail -30 "$LOGDIR/desktop-lock.log"
		FAILURES=$((FAILURES+1))
	fi
fi
run_case "emulated-input" 1 yes \
	"loglevel=6 emulated_input_test" input
expect_in "emulated-input" "$LOGDIR/emulated-input.log" \
	'emulated-input selftest: [1-9][0-9]* passed, 0 failed' \
	"keyboard events are injected through IPCBUS and non-root callers are refused"

run_case "gui-freetype" 1 yes \
	"loglevel=6 rdinit=/bin/gui-freetype-selftest poweroff_after_test"
expect_in "gui-freetype" "$LOGDIR/gui-freetype.log" \
	'gui-freetype-selftest passed' \
	'FreeType faces survive a live multi-display dpi rebuild'

run_case "activity-widgets-portal" 1 yes "loglevel=6 rdinit=/bin/portal-selftest poweroff_after_test"
expect_in "activity-widgets-portal" "$LOGDIR/activity-widgets-portal.log" \
	'portal selftest: [1-9][0-9]* checks, 0 failures' 'embedded portal requests pass'
run_case "activity-widgets-portal-operator" 1 yes "loglevel=6 portal_test=1 rdinit=/bin/portal-selftest poweroff_after_test"
expect_in "activity-widgets-portal-operator" "$LOGDIR/activity-widgets-portal-operator.log" \
	'portal selftest: [1-9][0-9]* checks, 0 failures' 'portal operator requests pass'
run_case "activity-widgets-core" 1 yes "loglevel=6 rdinit=/bin/widget-activity-selftest poweroff_after_test"
expect_in "activity-widgets-core" "$LOGDIR/activity-widgets-core.log" \
	'widget activities: [1-9][0-9]* checks, 0 failures' 'activity requests, private results and teardown pass'
run_case "activity-widgets-gui" 1 yes "loglevel=6 rdinit=/bin/widget-desktop-selftest poweroff_after_test" gpu
expect_in "activity-widgets-gui" "$LOGDIR/activity-widgets-gui.log" \
	'widget desktop: [1-9][0-9]* checks, 0 failures' 'standalone activities render and receive WM input'
run_case "activity-widgets-activation" 1 yes "loglevel=6 ktest_only=applet:widget-activation-selftest poweroff_after_test"
expect_in "activity-widgets-activation" "$LOGDIR/activity-widgets-activation.log" \
	'widget activation: [1-9][0-9]* checks, 0 failures' 'unprivileged Start activates each installed unit'
run_case "gui-resource-qualifier" 1 yes \
	"loglevel=6 rdinit=/bin/gui-resource-qualifier-selftest poweroff_after_test"
expect_in "gui-resource-qualifier" "$LOGDIR/gui-resource-qualifier.log" \
	'gui resource qualifier selftest: [1-9][0-9]* checks, all passed' \
	'locale, width, appearance and resource catalog selection pass'
run_case "ff-tablet-split" 1 yes \
	"loglevel=6 rdinit=/bin/ff-tablet-split poweroff_after_test"
expect_in "ff-tablet-split" "$LOGDIR/ff-tablet-split.log" \
	'ff-tablet-split: all checks passed' \
	'split placement resizes both applications and narrow panes stay compact'

run_case "ff-tablet-float" 1 yes \
	"loglevel=6 rdinit=/bin/ff-tablet-float poweroff_after_test"
expect_in "ff-tablet-float" "$LOGDIR/ff-tablet-float.log" \
	'ff-tablet-float: all checks passed' \
	'tablet floating windows move, resize, minimize and restore'

run_case "ff-tv" 1 yes \
	"loglevel=6 rdinit=/bin/ff-tv poweroff_after_test"
expect_in "ff-tv" "$LOGDIR/ff-tv.log" \
	'ff-tv: all checks passed' \
	'a television runs one unframed task inside its visible area'

run_case "ff-fold-session" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-session-selftest poweroff_after_test"
expect_in "ff-fold-session" "$LOGDIR/ff-fold-session.log" \
	'desktop-session selftest: all checks passed' \
	'the session binds the hinge to the selected output only'

run_case "calculator" 1 yes "loglevel=6 rdinit=/bin/calculator-selftest poweroff_after_test"
expect_in "calculator" "$LOGDIR/calculator.log" \
	'calculator selftest: 0 failures' \
	'calculator XML, CSS and script host checks pass'

run_case "text-editor" 1 yes \
	"loglevel=6 rdinit=/bin/text-editor-selftest poweroff_after_test" text-editor
expect_in "text-editor" "$LOGDIR/text-editor.log" \
	'Text editor selftest: all checks passed' \
	'text editor menus, prompts and saving to a full disk pass'

run_case "gui-accessibility" 1 yes \
	"loglevel=6 rdinit=/bin/gui-accessibility-selftest poweroff_after_test"
expect_in "gui-accessibility" "$LOGDIR/gui-accessibility.log" \
	'GUI accessibility selftest: all checks passed' \
	'semantic navigation honors links, scopes, RTL and focus restoration'

run_case "gui-motion-timeline" 1 yes \
	"loglevel=6 rdinit=/bin/gui-motion-timeline poweroff_after_test"
expect_in "gui-motion-timeline" "$LOGDIR/gui-motion-timeline.log" \
	'gui-motion-timeline passed' \
	'animation follows granted time and committed presentation state'

run_case "desktop-motion-panel" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-motion-panel poweroff_after_test"
expect_in "desktop-motion-panel" "$LOGDIR/desktop-motion-panel.log" \
	'desktop-motion-panel passed' \
	'Shell panel motion follows input, cancellation and reduced-motion policy'

run_case "ff-focus-buttons" 1 yes \
	"loglevel=6 rdinit=/bin/ff-focus-buttons poweroff_after_test"
expect_in "ff-focus-buttons" "$LOGDIR/ff-focus-buttons.log" \
	'ff-focus-buttons: [1-9][0-9]* passed, 0 failed' \
	'keyboard, D-pad and button focus reach every sample action'

run_case "ff-lifetime-close" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=applet:ff-lifetime-close"
expect_in "ff-lifetime-close" "$LOGDIR/ff-lifetime-close.log" \
	'ff-lifetime-close: [1-9][0-9]* checks, 0 failures' \
	'one cleanup fires and bound client resources are released'

run_case "ipcbus-death" 1 yes \
	"loglevel=6 rdinit=/bin/ipcbus-death-selftest poweroff_after_test"
expect_in "ipcbus-death" "$LOGDIR/ipcbus-death.log" \
	'ipcbus death: [1-9][0-9]* passed, 0 failed' \
	'unknown owner lookups preserve lifetime links and recover safely'

run_case "ff-handheld" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-shell-handheld-selftest poweroff_after_test"
expect_in "ff-handheld" "$LOGDIR/ff-handheld.log" \
	'desktop-shell-handheld: [1-9][0-9]* passed, 0 failed' \
	'handheld fullscreen input and bounded pause/suspend state pass'

run_case "ff-handheld-smoke" 1 yes \
	"loglevel=6 desktop_smoke_test poweroff_after_test" gpu
expect_in "ff-handheld-smoke" "$LOGDIR/ff-handheld-smoke.log" \
	'DESKTOP_SMOKE_OK' \
	'desktop smoke completes successfully'
expect_in "ff-handheld-smoke" "$LOGDIR/ff-handheld-smoke.log" \
	'DESKTOP_SMOKE_SUPERVISOR_OK' \
	'the desktop supervisor starts a shell and reports the desktop as shown'
expect_in "ff-handheld-smoke" "$LOGDIR/ff-handheld-smoke.log" \
	'DESKTOP_SMOKE_UNAUTHORIZED_WM_REJECTED' \
	'the window manager rejects calls from outside the shell service'
expect_in "ff-handheld-smoke" "$LOGDIR/ff-handheld-smoke.log" \
	'HANDHELD_EXERCISE_OK app=1 input=1 fullscreen=1 pause=1 paused=1 resume=1 lifecycle=1 ack=1' \
	'desktop smoke executes the real handheld app, fullscreen, input and lifecycle path'
expect_in "ff-handheld-smoke" "$LOGDIR/ff-handheld-smoke.log" \
	'bootlogo handoff complete: all layers released' \
	'bootlogo-to-desktop handoff leaves no bootlogo-owned layers'
run_case "ff-task-back" 1 yes \
	"loglevel=6 rdinit=/bin/ff-task-back poweroff_after_test"
expect_in "ff-task-back" "$LOGDIR/ff-task-back.log" \
	'ff-task-back: all checks passed' \
	'desktop task launch modes, return tokens and Back precedence pass'

run_case "ff-service-idle-race" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=applet:ff-service-idle-race"
expect_in "ff-service-idle-race" "$LOGDIR/ff-service-idle-race.log" \
	'ff-service-idle-race: [1-9][0-9]* checks, 0 failures' \
	'leases keep a service alive until its idle timeout'

run_case "desktop-startup" 1 yes \
	"loglevel=6 desktop_startup_test poweroff_after_test" gpu-input
expect_in "desktop-startup" "$LOGDIR/desktop-startup.log" \
	'DESKTOP_STARTUP_HELD' \
	'the keyboard service asked for before any desktop waits for the window manager'
expect_in "desktop-startup" "$LOGDIR/desktop-startup.log" \
	'DESKTOP_STARTUP_READY' \
	'the window manager publishes that it holds its output'
expect_in "desktop-startup" "$LOGDIR/desktop-startup.log" \
	'DESKTOP_STARTUP_OK' \
	'the window manager and the keyboard service both stay up once the service has its window'
expect_count "desktop-startup" "$LOGDIR/desktop-startup.log" 0 \
	'window-manager: open failed' \
	'the window manager does not give up opening its output'

TESTS=$((TESTS+1))
if ! group_selected desktop-startup;then
	TESTS=$((TESTS-1))
elif env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
	GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
	python3 "$TOPDIR/utils/test-desktop-shell-shown.py" --build "$BUILD_DIR" \
	--output "$LOGDIR/desktop-shell-shown" >"$LOGDIR/desktop-shell-shown.log" 2>&1;then
	say "  ok   desktop-shell-shown: the desktop shell covers the output as the shell window"
else
	echo "FAIL desktop-shell-shown: the desktop shell is not on screen or gets no keys"
	tail -30 "$LOGDIR/desktop-shell-shown.log"
	FAILURES=$((FAILURES+1))
fi

run_case "gui-shell-prefs" 1 yes \
	"loglevel=6 rdinit=/bin/gui-shell-prefs-selftest poweroff_after_test"
expect_in "gui-shell-prefs" "$LOGDIR/gui-shell-prefs.log" \
	'shell prefs selftest: all checks passed' \
	'Watch shape and input preferences round-trip and reject invalid values'

run_case "ff-car-shell" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-shell-selftest poweroff_after_test"
expect_in "ff-car-shell" "$LOGDIR/ff-car-shell.log" \
	'desktop-shell selftest: all checks passed' \
	'Car shell layout keeps large touch controls and accepts invalid geometry safely'

run_case "ff-display-policy" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-session-selftest poweroff_after_test"
expect_in "ff-display-policy" "$LOGDIR/ff-display-policy.log" \
	'desktop-session selftest: all checks passed' \
	'per-display services receive their own shell policies'

run_case "gui-gfx2d" 2 yes "loglevel=6 rdinit=/bin/gui-gfx2d-selftest poweroff_after_test"
expect_in "gui-gfx2d" "$LOGDIR/gui-gfx2d.log" \
	'gui-gfx2d-selftest: [1-9][0-9]* passed, 0 failed' \
	'LVGL gfx2d ABI, atlas and execution counters pass'

run_case "gui-xml" 1 yes "loglevel=6 rdinit=/bin/gui-xml-selftest poweroff_after_test"
expect_in "gui-xml" "$LOGDIR/gui-xml.log" \
	'gui-xml-selftest: [1-9][0-9]* passed, 0 failed' \
	'XML subjects, display bindings and restricted script UI pass'

run_case "portal" 1 yes "loglevel=6 portal_test=1 rdinit=/bin/portal-selftest poweroff_after_test"
expect_in "portal" "$LOGDIR/portal.log" \
	'portal selftest: [1-9][0-9]* checks, 0 failures' \
	'portal chooser and task-scoped URI grant checks pass'

run_case "notification" 1 yes "loglevel=6 rdinit=/bin/notification-selftest poweroff_after_test"
expect_in "notification" "$LOGDIR/notification.log" \
	'notification selftest: all checks passed' \
	'notification client and public Submit method checks pass'

run_case "settings" 1 yes "loglevel=6 rdinit=/bin/settings-selftest poweroff_after_test" gpu
expect_in "settings" "$LOGDIR/settings.log" \
	'settings selftest: all checks passed' \
	'settings pages, service updates and accessibility checks pass'
run_case "calendar" 1 yes "loglevel=6 rdinit=/bin/calendar-selftest poweroff_after_test"
expect_in "calendar" "$LOGDIR/calendar.log" \
	'calendar selftest: all checks passed' \
	'calendar date and month UI checks pass'
run_case "system-monitor" 1 yes \
	"loglevel=6 rdinit=/bin/system-monitor-selftest poweroff_after_test" gpu
expect_in "system-monitor" "$LOGDIR/system-monitor.log" \
	'system-monitor selftest: all tests passed' \
	'System Monitor process sampling and window controls pass'
run_case "gui-shell-prefs" 1 yes \
	"loglevel=6 rdinit=/bin/gui-shell-prefs-selftest poweroff_after_test"
expect_in "gui-shell-prefs" "$LOGDIR/gui-shell-prefs.log" \
	'shell prefs selftest: all checks passed' \
	'shell preference parsing and persistence checks pass'

if group_selected wallpaper;then
	TESTS=$((TESTS+1))
	if grep -q '^    role: service' "$TOPDIR/user/esysmgr/units/wallpaperd.yaml"&&
		grep -q '^  bus-own: \[/desktop/wallpaper\]' "$TOPDIR/user/esysmgr/units/wallpaperd.yaml";then
		say "  ok   wallpaperd publication has a service role and reserved path"
	else
		echo "FAIL: wallpaperd publication reservation"
		FAILURES=$((FAILURES+1))
	fi
fi
run_case "wallpaperd" 1 yes "loglevel=6 rdinit=/bin/wallpaperd-selftest poweroff_after_test"
expect_in "wallpaperd" "$LOGDIR/wallpaperd.log" \
	'wallpaperd selftest: all checks passed' \
	'wallpaper service state, CAS, events and durable restart pass'
run_case "wallpaper-shell" 1 yes "loglevel=6 rdinit=/bin/desktop-shell-wallpaper-selftest poweroff_after_test"
expect_in "wallpaper-shell" "$LOGDIR/wallpaper-shell.log" \
	'desktop-shell-wallpaper-selftest: all checks passed' \
	'wallpaper renderer geometry and dark preset checks run'

TESTS=$((TESTS+1))
if ! group_selected nettools;then
	TESTS=$((TESTS-1))
elif env -u QEMU_CPU QEMU="$QEMU" QEMU_MACHINE="$QEMU_MACHINE" QEMU_ACCEL="$QEMU_ACCEL" \
	GUEST_QEMU_CPU="$GUEST_QEMU_CPU" python3 "$TOPDIR/utils/test-netctl-renew.py" \
	--build "$BUILD_DIR" --output "$LOGDIR/netctl-renew" \
	>"$LOGDIR/netctl-renew.log" 2>&1;then
	say "  ok   netctl-renew: five fresh leases and held-reply timeout"
else
	echo "FAIL netctl-renew: DHCP renewal completion"
	tail -30 "$LOGDIR/netctl-renew.log"
	FAILURES=$((FAILURES+1))
fi

TESTS=$((TESTS+1))
if ! group_selected nettools;then
	TESTS=$((TESTS-1))
elif env -u QEMU_CPU QEMU="$QEMU" QEMU_MACHINE="$QEMU_MACHINE" QEMU_ACCEL="$QEMU_ACCEL" \
	GUEST_QEMU_CPU="$GUEST_QEMU_CPU" python3 "$TOPDIR/utils/test-netd-carrier.py" \
	--build "$BUILD_DIR" --output "$LOGDIR/netd-carrier" \
	>"$LOGDIR/netd-carrier.log" 2>&1;then
	say "  ok   netd-carrier: carrier transitions reach the netd State property"
else
	echo "FAIL netd-carrier: carrier transitions did not reach netd"
	tail -30 "$LOGDIR/netd-carrier.log"
	FAILURES=$((FAILURES+1))
fi


if group_selected nettools;then
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU QEMU="$QEMU" QEMU_MACHINE="$QEMU_MACHINE" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" python3 "$TOPDIR/utils/test-netctl-renew.py" \
		--tether --build "$BUILD_DIR" --output "$LOGDIR/netctl-tether" \
		>"$LOGDIR/netctl-tether.log" 2>&1;then
		say "  ok   netctl-tether: DHCP lease and IPv4 masquerade through two interfaces"
	else
		echo "FAIL netctl-tether: DHCP and forwarding"
		tail -30 "$LOGDIR/netctl-tether.log"
		FAILURES=$((FAILURES+1))
	fi
fi
run_case "bluetooth-backend" 1 yes \
	"loglevel=6 rdinit=/bin/bluetoothd-backend-selftest poweroff_after_test"
expect_in "bluetooth-backend" "$LOGDIR/bluetooth-backend.log" \
	'bluetoothd backend status self test done: 6 passed, 0 failed' \
	'backend status failures keep their real errors instead of going pending'

TESTS=$((TESTS+1))
if ! group_selected bluetooth;then
	TESTS=$((TESTS-1))
elif env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
	GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
	python3 "$TOPDIR/utils/test-bluetooth-desktop.py" --build "$BUILD_DIR" \
	--output "$LOGDIR/bluetooth-desktop" \
	>"$LOGDIR/bluetooth-desktop.log" 2>&1;then
	say "  ok   bluetooth-desktop: power, pairing, secret restore and passkey drafts"
else
	echo "FAIL bluetooth-desktop: power, pairing or secret restore smoke"
	tail -30 "$LOGDIR/bluetooth-desktop.log"
	FAILURES=$((FAILURES+1))
fi

TESTS=$((TESTS+1))
if ! group_selected desktop-radio;then
	TESTS=$((TESTS-1))
else
	record_group_check "desktop-radio"
	register_case "desktop-radio"
	if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		python3 "$TOPDIR/utils/test-desktop-shell-radio.py" --build "$BUILD_DIR" \
		--output "$LOGDIR/desktop-shell-radio" \
		>"$LOGDIR/desktop-shell-radio.log" 2>&1;then
		say "  ok   desktop-shell-radio: no-net, virtio-net and Bluetooth fixtures"
	else
		echo "FAIL desktop-shell-radio: radio tiles and service-backed toggles"
		tail -30 "$LOGDIR/desktop-shell-radio.log"
		FAILURES=$((FAILURES+1))
	fi
fi

run_case "regedit" 1 yes "loglevel=6 rdinit=/bin/regedit-selftest poweroff_after_test"
expect_in "regedit" "$LOGDIR/regedit.log" \
	'regedit selftest: [1-9][0-9]* passed, 0 failed' \
	'registry values, exchange files and untouched hives pass'

run_case "qcom-qmp-ufs" 1 no \
	"loglevel=6 driver_selftest=qcom-qmp-ufs kernel_only_test"
expect_in "qcom-qmp-ufs" "$LOGDIR/qcom-qmp-ufs.log" \
	'=== Qualcomm QMP UFS self test: [1-9][0-9]* passed, 0 failed ===' \
	'the QMP UFS PHY selftest passes'

run_case "bcdedit" 1 yes "loglevel=6 rdinit=/bin/bcdedit-selftest poweroff_after_test"
expect_in "bcdedit" "$LOGDIR/bcdedit.log" \
	'bcdedit selftest: [1-9][0-9]* passed, 0 failed' \
	'BCD objects, elements, devices and command operations pass'

run_case "libinstall" 1 yes "loglevel=6 rdinit=/bin/libinstall-selftest poweroff_after_test"
expect_in "libinstall" "$LOGDIR/libinstall.log" \
	'libinstall selftest: [1-9][0-9]* passed, 0 failed' \
	'stream measurements and protected-partition policy pass'
run_case "install-signing" 1 yes \
	"loglevel=6 rdinit=/bin/install-signing-selftest poweroff_after_test"
expect_in "install-signing" "$LOGDIR/install-signing.log" \
	'install signing selftest: ok: legacy P-256 envelope is rejected' \
	'the guest rejects the retired signing envelope'
expect_in "install-signing" "$LOGDIR/install-signing.log" \
	'install signing selftest: ok: AUXINSTALL1 vector verifies through trust.d' \
	'the guest accepts the shared AUXINSTALL1 vector'
expect_in "install-signing" "$LOGDIR/install-signing.log" \
	'install signing selftest: [1-9][0-9]* passed, 0 failed' \
	'signed manifests and partition metadata are checked'
run_case "libinstall-writer" 1 yes \
	"loglevel=6 rdinit=/bin/libinstall-writer-selftest poweroff_after_test"
expect_in "libinstall-writer" "$LOGDIR/libinstall-writer.log" \
	'writer selftest: [1-9][0-9]* passed, 0 failed' \
	"image writer enforces target ranges and restores bytes after write errors"

run_case "partmgr-live" 1 yes "loglevel=6 rdinit=/bin/partmgr-selftest poweroff_after_test" partmgr
expect_in "partmgr-live" "$LOGDIR/partmgr-live.log" \
	'partmgr selftest: [1-9][0-9]* passed, 0 failed' "live MBR transactions and protected GPT policy"
run_case "partmgr-flock" 1 yes "loglevel=6 poweroff_after_test ktest_only=file-lock"
expect_in "partmgr-flock" "$LOGDIR/partmgr-flock.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' "shared file-lock implementation passes its tests"
run_case "partmgr-rescan" 1 yes "loglevel=6 driver_selftest=block-rescan kernel_only_test"
expect_in "partmgr-rescan" "$LOGDIR/partmgr-rescan.log" \
	'block rescan self test: [1-9][0-9]* passed, 0 failed' "rescan and mount exclusion"
run_case "partmgr-ioctl" 1 yes "loglevel=6 driver_selftest=block-ioctl kernel_only_test"
expect_in "partmgr-ioctl" "$LOGDIR/partmgr-ioctl.log" \
	'block ioctl self test: [1-9][0-9]* passed, 0 failed' "whole-disk and partition block geometry ioctls"
run_case "partmgr-shrink" 1 yes "loglevel=6 rdinit=/bin/gpt-shrink-selftest poweroff_after_test" gptshrink
expect_in "partmgr-shrink" "$LOGDIR/partmgr-shrink.log" \
	'gpt-shrink live selftest: [1-9][0-9]* passed, 0 failed' "live block geometry and userdata GPT shrink"

run_case "block-stat" 2 yes \
	"loglevel=6 driver_selftest=block-stat kernel_only_test"
expect_in "block-stat" "$LOGDIR/block-stat.log" \
	'block stat self test done: [1-9][0-9]* passed, 0 failed' \
	"per-CPU block counters and Linux stat views pass at SMP2"
run_case "mmc-sd" 1 yes "loglevel=6 driver_selftest=mmc-sd kernel_only_test"
expect_in "mmc-sd" "$LOGDIR/mmc-sd.log" \
	'=== mmc SD self test done: [1-9][0-9]* passed, 0 failed ===' \
	"native SD command and request lifecycle checks pass"
run_case "mmc-emmc" 1 yes "loglevel=6 driver_selftest=mmc-emmc kernel_only_test"
expect_in "mmc-emmc" "$LOGDIR/mmc-emmc.log" \
	'=== eMMC self test done: [1-9][0-9]* passed, 0 failed ===' \
	"eMMC command and identification checks pass"
if group_selected dm-fake-hwkm;then
	record_group_check dm-fake-hwkm
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/tests/dm-fake-hwkm.py" --build "$BUILD_DIR" \
		--work "$LOGDIR/dm-fake-hwkm" >"$LOGDIR/dm-fake-hwkm.log" 2>&1;then
		say "  ok   dm-fake-hwkm: wrapped default-key virtio data path passes"
	else
		echo "FAIL dm-fake-hwkm: wrapped default-key virtio data path"
		tail -30 "$LOGDIR/dm-fake-hwkm.log"
		FAILURES=$((FAILURES+1))
	fi
fi

if group_selected file-lock-kernel;then
	run_case "file-lock-kernel" 1 yes \
		"loglevel=6 driver_selftest=file-lock kernel_only_test"
	expect_in "file-lock-kernel" "$LOGDIR/file-lock-kernel.log" \
		'file lock self test: [1-9][0-9]* passed, 0 failed' \
		"file locks release when the last descriptor closes"
fi
if group_selected filemap-selftest;then
	run_case "filemap-selftest" 1 yes "loglevel=6 fs_selftest kernel_only_test"
	expect_in "filemap-selftest" "$LOGDIR/filemap-selftest.log" \
		'filemap self test done: [1-9][0-9]* passed, 0 failed' \
		"file mapping selftest passes"
fi
if group_selected i2c-selftest;then
	run_case "i2c-selftest" 1 yes \
		"loglevel=6 driver_selftest=i2c kernel_only_test"
	expect_in "i2c-selftest" "$LOGDIR/i2c-selftest.log" \
		'I2C_PCA954X PASS' "I2C mux teardown rollback assertions pass"
fi
if group_selected i2c-musts;then
	run_case "i2c-musts" 1 yes \
		"loglevel=6 driver_selftest=ipcbus-i2c,qcom-qup-i2c,mv64xxx-i2c,iio-remove kernel_only_test"
	expect_in "i2c-musts" "$LOGDIR/i2c-musts.log" \
		'selftest summary: 4 passed, 0 failed' "I2C and IIO boundaries hold"
fi
if group_selected kreview-mm-selftest;then
	run_case "kreview-mm-selftest" 1 yes \
		"loglevel=6 driver_selftest=kreview-mm kernel_only_test"
	expect_in "kreview-mm-selftest" "$LOGDIR/kreview-mm-selftest.log" \
		'=== kreview mm regression self test done: [1-9][0-9]* passed, 0 failed ===' \
		"clone and truncate memory regressions pass"
fi
if group_selected sched-joiner;then
	run_case "sched-joiner" 4 yes \
		"loglevel=7 sched_selftest kernel_only_test"
	expect_in "sched-joiner" "$LOGDIR/sched-joiner.log" \
		'task orphan join selftest passed' "SMP joiners wake after their child exits"
	expect_in "sched-joiner" "$LOGDIR/sched-joiner.log" \
		'task remote join wakeup selftest passed' \
		"a remote CPU wakes the task joining its zombie child"
fi
run_case "vdisk" 1 yes "loglevel=6 driver_selftest=vdisk kernel_only_test"
expect_in "vdisk" "$LOGDIR/vdisk.log" \
	'vdisk self test: [1-9][0-9]* passed, 0 failed' \
	"the virtual disk framework and qcow2 backend pass"

run_case "bootctrl-manual" 1 yes "loglevel=6 androidboot.slot_suffix=_a rdinit=/bin/bootctrl-selftest poweroff_after_test" bootctrl
expect_in "bootctrl-manual" "$LOGDIR/bootctrl-manual.log" \
	'bootctrl selftest: [1-9][0-9]* passed, 0 failed' \
	'GPT transactions, rollback and slot commands pass'

run_case "bootctrl-auto" 1 yes \
	"loglevel=6 androidboot.slot=a bootctrl_selftest=auto rdinit=/bin/bootctrl-selftest" bootctrl
expect_in "bootctrl-auto" "$LOGDIR/bootctrl-auto.log" \
	'bootctrl selftest: [1-9][0-9]* passed, 0 failed' \
	'esysmgr rejects completion without activation metadata'

for case in single bad-lun bad-entry io-error stale-slot;do
	case_args="loglevel=6 androidboot.slot_suffix=_a"
	[ "$case" = stale-slot ] &&
		case_args="$case_args bootctrl_selftest=auto rdinit=/bin/bootctrl-selftest"
	run_case "bootctrl-$case" 1 yes "$case_args" bootctrl
	expect_in "bootctrl-$case" "$LOGDIR/bootctrl-$case.log" \
		'bootctrl selftest: [1-9][0-9]* passed, 0 failed' \
		'esysmgr rejects completion without activation metadata'
done
expect_in "bootctrl-stale-slot" "$LOGDIR/bootctrl-stale-slot.log" \
	'bootctrl: slot-check rollback guard: inactive \(ESTALE\)' \
	'production slot-check reaches the inactive-cmdline rollback guard'
expect_in "bootctrl-io-error" "$LOGDIR/bootctrl-io-error.log" \
	'bootctrl: warning: skipping /dev/vd[a-z]+: Input/output error' \
	'bootctrl records the disk read failure and keeps scanning'

run_case "hive-parsing" 1 yes "loglevel=6 rdinit=/bin/hive-parsing poweroff_after_test"
expect_in "hive-parsing" "$LOGDIR/hive-parsing.log" \
	'hivex parsing tests: 0 failure\(s\)' \
	'big-data and malformed hive records are handled safely'

run_case "registry-editor" 1 yes \
	"loglevel=6 rdinit=/bin/registry-editor-selftest poweroff_after_test"
expect_in "registry-editor" "$LOGDIR/registry-editor.log" \
	'registry-editor selftest: all checks passed' \
	'the registry editor tree, actions and dialogs work'

run_case "file-manager" 1 yes \
	"loglevel=6 rdinit=/bin/file-manager-selftest poweroff_after_test"
expect_in "file-manager" "$LOGDIR/file-manager.log" \
	'File manager selftest: all checks passed' \
	'the file manager model, operations and recycled list pass'

run_case "log-viewer" 1 yes \
	"loglevel=6 rdinit=/bin/log-viewer-selftest poweroff_after_test"
expect_in "log-viewer" "$LOGDIR/log-viewer.log" \
	'log-viewer selftest: all checks passed' \
	'the log viewer parser, filters, pager and recycled rows pass'

run_case "app-dialog" 1 yes \
	"loglevel=6 rdinit=/bin/app-dialog-selftest poweroff_after_test"
expect_in "app-dialog" "$LOGDIR/app-dialog.log" \
	'app-dialog selftest: all checks passed' \
	'application dialogs leave nothing behind when they go by themselves'

run_case "window-manager" 1 yes \
	"loglevel=6 rdinit=/bin/window-manager-selftest poweroff_after_test"
expect_in "window-manager" "$LOGDIR/window-manager.log" \
	'window-manager selftest: all checks passed' \
	'nested transient modal chains and geometry helpers pass'

run_case "window-ime-target" 1 yes \
		"loglevel=6 driver_selftest=window-output-hotplug rdinit=/bin/window-ime-target-selftest poweroff_after_test" gpu
expect_in "window-ime-target" "$LOGDIR/window-ime-target.log" \
	'window-ime-target: [0-9]+ passed, 0 failed' \
	'focused IME keys reject a full queue without replacing pending events'

run_case "window-caps" 1 yes \
	"loglevel=6 driver_selftest=window-lifecycle kernel_only_test"
run_case "window-caps-smp2" 2 yes \
	"loglevel=6 driver_selftest=window-lifecycle kernel_only_test"
run_case "window-caps-smp4" 4 yes \
	"loglevel=6 driver_selftest=window-lifecycle kernel_only_test"
expect_in "window-caps" "$LOGDIR/window-caps.log" \
	'Window lifecycle self test done: [1-9][0-9]* passed, 0 failed' \
	"window lifecycle summary covers the Caps memory checks"
expect_in "window-caps-smp2" "$LOGDIR/window-caps-smp2.log" \
	'Window lifecycle self test done: [1-9][0-9]* passed, 0 failed' \
	"window lifecycle checks pass on two CPUs"
expect_in "window-caps-smp4" "$LOGDIR/window-caps-smp4.log" \
	'Window lifecycle self test done: [1-9][0-9]* passed, 0 failed' \
	"window lifecycle checks pass on four CPUs"

run_case "window-seat-ime" 1 yes \
	"loglevel=6 driver_selftest=window-seat-ime kernel_only_test"
expect_in "window-seat-ime" "$LOGDIR/window-seat-ime.log" \
	'selftest summary: [1-9][0-9]* passed, 0 failed' \
	'window seat IME IPCBus role assignment checks pass'

run_case "nanosic-keyboard" 1 yes \
	"loglevel=6 driver_selftest=nanosic-keyboard kernel_only_test"
expect_in "nanosic-keyboard" "$LOGDIR/nanosic-keyboard.log" \
	'nanosic attach debounce selftest: PASS' \
	'the production vendor-report path debounces attach and detach'

run_case "window-latency" 1 yes \
	"loglevel=6 rdinit=/bin/window-latency poweroff_after_test" gpu
expect_in "window-latency" "$LOGDIR/window-latency.log" \
	'window-timer-latency: max_timer_gap_ms=' \
	'window IPCBUS methods report timer latency measurements'

for splitwin_smp in 1 4;do
	splitwin_case="splitwin-scene-smp$splitwin_smp"
	if group_runs_case "$splitwin_case";then
		record_case_log "$splitwin_case" "$LOGDIR/$splitwin_case.log"
		record_group_case "$splitwin_case"
		EXECUTED_CASES+=("$splitwin_case")
		TESTS=$((TESTS+1))
		if env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
			GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
			python3 "$TOPDIR/utils/test-splitwin-scene.py" --build "$BUILD_DIR" \
			--output "$LOGDIR/$splitwin_case" --smp "$splitwin_smp" \
			>"$LOGDIR/$splitwin_case.log" 2>&1;then
			say "  ok   $splitwin_case: live Scene and App ownership"
		else
			echo "FAIL $splitwin_case: live Scene and App ownership"
			tail -30 "$LOGDIR/$splitwin_case.log"
			FAILURES=$((FAILURES+1))
		fi
	fi
done

run_case "boot-config" 1 yes \
	"loglevel=6 rdinit=/bin/boot-config-selftest poweroff_after_test"
expect_in "boot-config" "$LOGDIR/boot-config.log" \
	'boot-config selftest: all checks passed' \
	'the boot configuration list, actions and dialogs work'

run_case "boot-linux" 1 yes \
	"loglevel=6 rdinit=/bin/boot-linux-selftest poweroff_after_test"
expect_in "boot-linux" "$LOGDIR/boot-linux.log" \
	'boot-linux selftest: all checks passed' \
	'device tree loading, validation and preparation checks pass'

run_case "dxe-load" 1 dxe \
	"loglevel=6 rdinit=/bin/uefi-dxe-load-selftest poweroff_after_test"
expect_in "dxe-load" "$LOGDIR/dxe-load.log" \
	'UEFI DXE load self test done: [1-9][0-9]* passed, 0 failed' \
	'DXE loading, unloading and error reporting pass against the live service'

if group_selected dxe-load;then
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU QEMU="$QEMU" QEMU_MACHINE="$QEMU_MACHINE" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/run-uefi-app-launch.py" --build "$BUILD_DIR" \
		--output "$LOGDIR/uefi-app-launch" >"$LOGDIR/uefi-app-launch.log" 2>&1;then
		say "  ok   uefi-app-launch: app, shell and error paths report results"
	else
		echo "FAIL uefi-app-launch: app/shell/error paths"
		tail -30 "$LOGDIR/uefi-app-launch.log"
		FAILURES=$((FAILURES+1))
	fi
fi

run_case "bootmenu" 1 yes \
	"loglevel=6 rdinit=/bin/bootmenu-selftest poweroff_after_test"
expect_in "bootmenu" "$LOGDIR/bootmenu.log" \
	'bootmenu selftest: all checks passed' \
	'boot menu item validation and codec checks pass'

run_case "desktop-session" 1 yes \
	"loglevel=6 rdinit=/bin/desktop-session-selftest poweroff_after_test"
expect_in "desktop-session" "$LOGDIR/desktop-session.log" \
	'desktop-session selftest: all checks passed' \
	'desktop-session forwards startup menu configuration'

run_case "desktopd-wm-state" 1 yes \
	"loglevel=6 rdinit=/bin/ff-launch-entry poweroff_after_test"
expect_in "desktopd-wm-state" "$LOGDIR/desktopd-wm-state.log" \
	'ff-launch-entry: [1-9][0-9]* checks, 0 failures' \
	'desktopd derives foreground launch policy from the scene'
run_case "ramdisk-create" 1 yes \
	"loglevel=6 rdinit=/bin/ramdisk-create-selftest poweroff_after_test"
expect_in "ramdisk-create" "$LOGDIR/ramdisk-create.log" \
	'ramdisk-create selftest: all checks passed' \
	'ramdisk creation, image loading and size checks pass'

# Preserve the combined behaviour log used by every existing assertion.
# profile-times.tsv retains the two guests' separate wall times.
flush_cases
if [ "$QEMU_ACCEL" = kvm ];then
	expect_in "all-kernel-smp1" "$LOGDIR/all-kernel-smp1.log" \
		'EFI VM handoff unsupported: no owned EL2 engine' "EFI VM rejects an outer KVM host without EL2"
	expect_in "all-kernel-smp1" "$LOGDIR/all-kernel-smp1.log" \
		'EFI VM self test done: [1-9][0-9]* passed, 0 failed' "unsupported VM probing preserves the KVM host"
fi
expect_in "all-kernel-smp1" "$LOGDIR/all-kernel-smp1.log" \
	'EFI FormBrowser2 self test done: [1-9][0-9]* passed, 0 failed' \
	"FormBrowser2 executes in the full suite"
expect_in "all-kernel-smp1" "$LOGDIR/all-kernel-smp1.log" \
	'inode self test done: [1-9][0-9]* passed, 0 failed' \
	'inode identity and final-reference eviction pass'
expect_in "all-kernel-smp1" "$LOGDIR/all-kernel-smp1.log" \
	'dcache-test:.*dcache self test done: [1-9][0-9]* passed, 0 failed' \
	'positive and negative path caches preserve namespace changes'
expect_in "all-kernel-smp1" "$LOGDIR/all-kernel-smp1.log" \
	'dcache race self test done: 300 mutations, [1-9][0-9]* reads, [0-9]+ reclaimed, 0 failures' \
	'lookup races safely with rename, unlink and reclaim'
expect_in "all-kernel-smp1" "$LOGDIR/all-kernel-smp1.log" \
	'node index self test done: [1-9][0-9]* passed, 0 failed' \
	'private inode indexes avoid linear lookup'
if [ "${CONFIG_FUSE_FS:-n}" = y ];then
	expect_in "all-kernel-smp1" "$LOGDIR/all-kernel-smp1.log" \
		'fuse dcache self test done: [1-9][0-9]* passed, 0 failed' \
		'FUSE TTL, notifications and server lookup references pass'
fi
if group_runs_case all-smp1;then
	if [ ! -s "$LOGDIR/all-kernel-smp1.log" ];then
		echo "FAIL: missing all-kernel-smp1 producer log"
		FAILURES=$((FAILURES+1))
	else
		FULL_BEHAVIOR_LOG="$LOGDIR/all-smp1.combined.log"
		awk '/INFO: init: starting /{exit}{print}' "$LOGDIR/all-kernel-smp1.log" >"$FULL_BEHAVIOR_LOG"
		cat "$LOGDIR/all-smp1.log" >>"$FULL_BEHAVIOR_LOG"
		mv "$FULL_BEHAVIOR_LOG" "$LOGDIR/all-smp1.log"
	fi
fi

if group_selected efi-storage-passthru;then
	run_case "efi-storage-passthru" 1 no \
		"loglevel=6 driver_selftest=efi-storage-passthru kernel_only_test"
	expect_in "efi-storage-passthru" "$LOGDIR/efi-storage-passthru.log" \
		'EFI storage pass-through self test done: 1 passed, 0 failed' \
		"SCSI and NVMe raw write attempts are rejected"
	expect_in "efi-storage-passthru" "$LOGDIR/efi-storage-passthru.log" \
		'EFI storage pass-through probe passed' \
		"whole-disk protocols pass INQUIRY and Identify on partitioned media"
fi

if group_selected efi-configaccess;then
	run_case "efi-configaccess" 1 no \
		"loglevel=6 driver_selftest=efi-configaccess kernel_only_test"
	expect_in "efi-configaccess" "$LOGDIR/efi-configaccess.log" \
		'testing ConfigAccess request n' \
		"NameValue routing mode runs through the production ConfigAccess path"
	expect_in "efi-configaccess" "$LOGDIR/efi-configaccess.log" \
		'testing ConfigAccess request f' \
		"failed first-stage NameValue routing runs through the production path"
	expect_in "efi-configaccess" "$LOGDIR/efi-configaccess.log" \
		'EFI ConfigAccess self test done: [1-9][0-9]* passed, 0 failed' \
		"all ConfigAccess modes, including NameValue routing, pass"
fi

if group_selected efi-runtime;then
	TESTS=$((TESTS+1))
	runtime_log="$LOGDIR/efi-runtime-vectors.log"
	: >"$runtime_log"
	runtime_ok=1
	for runtime_mode in before after recursive thunk reset nested mismatch badreset overlap;do
		if ! env -u QEMU_CPU O="$BUILD_DIR" SKIP_BUILD=1 QEMU="$QEMU" \
			QEMU_ACCEL="${QEMU_ACCEL:-kvm}" KEXEC_RUNTIME_FAULT="$runtime_mode" \
			bash "$TOPDIR/utils/run-kexec-physical-tests.sh" >>"$runtime_log" 2>&1;then
			runtime_ok=0
		fi
		grep -aq "KEXEC_RUNTIME_FAULT_PASS: mode=$runtime_mode " "$runtime_log"||runtime_ok=0
	done
	# The hypervisor level has no hardware here; run it under TCG.
	runtime_el2_log="$LOGDIR/efi-runtime-el2.log"
	: >"$runtime_el2_log"
	for runtime_mode in before recursive reset badreset overlap;do
		runtime_el2_case_log="$LOGDIR/efi-runtime-el2-$runtime_mode.log"
		if ! env -u QEMU_CPU O="$BUILD_DIR" SKIP_BUILD=1 QEMU="$QEMU" \
			QEMU_ACCEL=tcg KEXEC_TARGET_LEVEL=el2 \
			KEXEC_RUNTIME_FAULT="$runtime_mode" \
			bash "$TOPDIR/utils/run-kexec-physical-tests.sh" \
			>"$runtime_el2_case_log" 2>&1;then
			runtime_ok=0
		fi
		grep -aq "KEXEC_RUNTIME_FAULT_PASS: mode=$runtime_mode " \
			"$runtime_el2_case_log"||runtime_ok=0
		cat "$runtime_el2_case_log" >>"$runtime_el2_log"
	done
	for runtime_reset in 0 1;do
		if ! env -u QEMU_CPU O="$BUILD_DIR" SKIP_BUILD=1 QEMU="$QEMU" \
			QEMU_ACCEL="${QEMU_ACCEL:-kvm}" EFI_RUNTIME_VECTOR_ONLY=1 \
			EFI_RUNTIME_RESET="$runtime_reset" \
			bash "$TOPDIR/utils/run-efi-mmu-handoff-tests.sh" >>"$runtime_log" 2>&1;then
			runtime_ok=0
		fi
	done
	if [ "$runtime_ok" = 1 ]&&grep -aq 'PASS: production EBS switch installed retained vectors and recorded a post-EBS fault' "$runtime_log"&&
		grep -aq 'PASS: production EBS retained-vector reset path' "$runtime_log";then
		say "  ok   efi-runtime: retained vectors, nested faults, EL2 recursive/reset"
	else
		echo "FAIL efi-runtime: retained vector production and fault probes"
		tail -80 "$runtime_log"
		FAILURES=$((FAILURES+1))
	fi
	record_group_check efi-runtime
	register_case "efi-runtime"
fi

# Without an initrd, which is a different root filesystem entirely. One and
# four CPUs cover both the uniprocessor and SMP scheduler paths; a two-CPU run
# adds no distinct state and used to force an extra parallel batch.
queue_case "bare-smp1" 1 no  "loglevel=6 $KERNEL"
queue_case "bare-smp4" 4 no  "loglevel=6 $KERNEL"

# the memtester, over real memory. Kept small: under emulation the patterns
# cost a few seconds a megabyte, and a fault in the emulator's memory is not
# what is being looked for here anyway.
queue_case "memtest"   1 yes "loglevel=7 memtest=512K kernel_only_test"
# and at the default size used when memtest has no argument
queue_case "memtestdbg" 1 yes "loglevel=7 memtest kernel_only_test"
flush_cases

expect_in "bare-smp4" "$LOGDIR/bare-smp4.log" \
	'iov_iter self test done: [1-9][0-9]* passed, 0 failed' \
	'buffer iterators cover user faults and page boundaries'
expect_in "bare-smp4" "$LOGDIR/bare-smp4.log" \
	'cache sync self test done: [1-9][0-9]* passed, 0 failed \(rwsem loops=20\)' \
	'cache synchronization completes twenty SMP reader and writer rounds'
expect_in "bare-smp4" "$LOGDIR/bare-smp4.log" \
	'xarray self test done: [1-9][0-9]* passed, 0 failed' \
	'sparse page indices survive concurrent lookup and removal'
expect_in "bare-smp4" "$LOGDIR/bare-smp4.log" \
	'filemap self test done: [1-9][0-9]* passed, 0 failed' \
	'buffered reads, faults and truncate share indexed folios'
run_fat_crash_case
run_fat_crash_matrix_case

ext_verify_disk(){
	TESTS=$((TESTS+1))
	if cmp -s "$1" "$EXT_PRISTINE";then
		echo "FAIL ext: no case wrote the ext disk; not verified"
		FAILURES=$((FAILURES+1))
	elif "$TOPDIR/utils/ext-test-image.sh" verify "$1" >"$2" 2>&1;then
		say "  ok   ext2/ext3/ext4 images pass e2fsck after guest writes"
	else
		echo "FAIL ext: e2fsck found an inconsistent guest filesystem"
		tail -30 "$2"
		FAILURES=$((FAILURES+1))
	fi
}
if group_selected ext;then
	ext_verify_disk "${EXT_VERIFY_DISK:-$EXT_DISK}" "$LOGDIR/ext-fsck.log"
	# other cases write the shared disk, apart from the focused case's copy
	if [ -n "$EXT_VERIFY_DISK" ]&&! cmp -s "$EXT_DISK" "$EXT_PRISTINE";then
		ext_verify_disk "$EXT_DISK" "$LOGDIR/ext-fsck-shared.log"
	fi
fi
if group_selected ext||group_selected ext4-disk;then
	record_group_check ext4-disk
	if [ "${ARCH:-arm64}" != arm64 ];then
		say "  skip ext4-disk: it boots an arm64 guest"
	else
		TESTS=$((TESTS+1))
		if env -u QEMU_CPU python3 "$TOPDIR/utils/tests/ext4-disk.py" \
			--kernel "$BUILD_DIR/kernel.kern" --output "$LOGDIR/ext4-disk" \
			--qemu "$QEMU" --accel "$QEMU_ACCEL" --cpu "$GUEST_QEMU_CPU" \
			>"$LOGDIR/ext4-disk.log" 2>&1;then
			say "  ok   ext4-disk: volumes of mkfs.ext4 stay sound at their limits"
		else
			echo "FAIL ext4-disk"
			tail -30 "$LOGDIR/ext4-disk.log"
			FAILURES=$((FAILURES+1))
		fi
	fi
fi

if group_selected all||group_selected all-smp1;then
	fat_check_host_image "$LOGDIR/all-smp1.fat.img" "$LOGDIR/fat-fsck.log"
fi

TESTS=$((TESTS+1))
if ! group_selected rofs;then
	TESTS=$((TESTS-1))
elif "$TOPDIR/utils/rofs-test-image.sh" verify "$ROFS_DISK" \
	>"$LOGDIR/rofs-fsck.log" 2>&1;then
	say "  ok   read-only filesystem images are unchanged and pass fsck"
else
	echo "FAIL rofs: a guest mounted image changed or is inconsistent"
	tail -30 "$LOGDIR/rofs-fsck.log"
	FAILURES=$((FAILURES+1))
fi

TESTS=$((TESTS+1))
if ! group_selected rofs&&
	! group_runs_case all-smp1&&
	! group_runs_case all-kernel-smp1;then
	TESTS=$((TESTS-1))
elif sha256sum -c "$LOGDIR/rofs-source.sha256.before" \
	>"$LOGDIR/rofs-source.sha256.after" 2>&1;then
	say "  ok   rofs source image SHA-256 is unchanged"
else
	echo "FAIL rofs: source image changed during the guest test"
	cat "$LOGDIR/rofs-source.sha256.after"
	FAILURES=$((FAILURES+1))
fi

# and the whole thing again through the firmware, which enters the very same
# image at its PE entry point instead of the linux one
run_uefi_case "uefi" "loglevel=6 $KERNEL"
run_uefi_case "uefi-smp4" "loglevel=7 driver_selftest=arm64-secondary kernel_only_test" 4
run_uefi_case "uefi-fdt-loader" "loglevel=6 driver_selftest=uefi-fdt-loader kernel_only_test"

# ---------------------------------------------------------------- behaviour
say ""
say "checking behaviour..."

expect_in "initrd" "$LOGDIR/all-smp1.log" \
	'initrd at 0x[0-9a-f]+ size' \
	"the initrd is found through the device tree"
expect_in "initrd" "$LOGDIR/all-smp1.log" \
	'initramfs: unpacked [1-9][0-9]* entries into the root filesystem' \
	"the cpio archive is unpacked"
expect_in "initrd" "$LOGDIR/all-smp1.log" \
	'mounted rootfs \(tmpfs\) on /' \
	"the unpacked archive becomes the root filesystem"
expect_in "bare-smp1" "$LOGDIR/bare-smp1.log" \
	'mounted kifs \(kifs\) on /kifs' \
	"the built in programs are mounted without an archive"
expect_in "user" "$LOGDIR/plain.log" \
	'ktest: userspace is running' \
	"the userspace test program reaches EL0"
expect_in "user" "$LOGDIR/plain.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"every userspace test passes"
expect_in "socket" "$LOGDIR/plain.log" \
	'pass: AF_INET selects TCP for a default stream socket' \
	"AF_INET selects the default TCP transport for stream sockets"
expect_in "socket" "$LOGDIR/plain.log" \
	'pass: SCM_RIGHTS preserves the open file description' \
	"Unix sockets transfer file descriptions and ancillary data"
expect_in "user" "$LOGDIR/plain.log" \
	'pass: fork returns a pid to the parent' \
	"fork creates a second process"
expect_in "fork-stress" "$LOGDIR/fork-stress.log" \
	'fork stress: 32 processes, 16384 KiB private memory passed' \
	"the bounded process and COW pressure test passes"
expect_count "init" "$LOGDIR/plain.log" 0 \
	'^init: expected pid 1' \
	"userspace init owns PID 1"
expect_in "user" "$LOGDIR/all-smp1.log" \
	'userspace init exited with 0' \
	"the userspace init exits successfully"
expect_count "user" "$LOGDIR/all-smp1.log" 0 \
	'^  (pass|FAIL): MAC services:' \
	"the enforcing service probe only runs in its dedicated guest"
expect_in "user" "$LOGDIR/plain.log" \
	'pass: mprotect the middle page read only' \
	"mprotect changes one page without disturbing its neighbours"
expect_in "user" "$LOGDIR/plain.log" \
	'pass: user memory holds every walking bit pattern' \
	"demand paged user memory passes the pattern run"
expect_in "user" "$LOGDIR/plain.log" \
	'pass: new toolbox applets match BusyBox-compatible output' \
	"the extended toolbox compatibility matrix runs"
expect_in "sched" "$LOGDIR/all-smp4.log" \
	'self test done: [1-9][0-9]* passed, 0 failed' \
	"every suite passes on four cpus"
expect_in "sched" "$LOGDIR/all-smp4.log" \
	'scheduler self test done: [1-9][0-9]* passed, 0 failed' \
	"the scheduler handoff completes on four cpus"
# all-smp1.log holds two boots by now; each console replays what it missed once
expect_count "logger" "$LOGDIR/all-smp1.log" 2 \
	'INFO: pl011@9000000: ARM PrimeCell PL01[01] UART at ' \
	"a late console replays what was logged before it exactly once"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'all clock self-tests passed' \
	"the clock framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'EFI network regression self test done: [1-9][0-9]* passed, 0 failed' \
	"default driver selection executes EFI network regressions"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'regulator self test done: [1-9][0-9]* passed, 0 failed' \
	"the regulator framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'gpio/pinctrl self test done: [1-9][0-9]* passed, 0 failed' \
	"the GPIO and pinctrl selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'ipcbus self test done: [1-9][0-9]* passed, 0 failed' \
	"the IPCBUS message bus selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'perm self test done: [1-9][0-9]* passed, 0 failed' \
	"the Unix permission and access control list selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'input self test passed' \
	"the input framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'selftest summary: [1-9][0-9]* passed, 0 failed' \
	"the network interface and socket core selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'USB self test passed' \
	"the USB subsystem selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'selftest: I2C self test passed' \
	"the I2C framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'AT24 self test done: 14 passed, 0 failed' \
	"the AT24 EEPROM selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'SPI self test passed' \
	"the SPI framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'selftest: MTD self test passed' \
	"the MTD framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'W25Q self test done: 22 passed, 0 failed' \
	"the W25Q SPI NOR selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'PCI self-test: all checks passed' \
	"the PCI framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'block self test: [1-9][0-9]* passed, 0 failed' \
	"the block framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'block rescan self test: [1-9][0-9]* passed, 0 failed' \
	"the block partition rescan selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'userdata key source self test: [1-9][0-9]* passed, 0 failed' \
	"the userdata KeyMint and ICE key source selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'SCSI self test passed' \
	"the SCSI subsystem selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'AHCI self test passed' \
	"the AHCI driver selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'VirtIO self-test: all checks passed' \
	"the VirtIO framework selftest passes"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'VirtIO auxiliary self test done: 55 passed, 0 failed' \
	"the VirtIO auxiliary driver selftest passes"
if group_selected all||group_selected all-smp1;then
	expect_in "fat" "$LOGDIR/all-smp1.log" \
		'FAT self test: [1-9][0-9]* passed, 0 failed' \
		"the FAT12/FAT16/FAT32 image regression passes"
	expect_in "fat" "$LOGDIR/all-smp1.log" \
		'FAT integration: [1-9][0-9]* passed, 0 failed' \
		"host-created FAT images round-trip through AuxiliaryOS"
fi
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'PMU self test passed' \
	"the PMU selftest passes"
expect_in "mm" "$LOGDIR/all-smp1.log" \
	'memory management self test done: [1-9][0-9]* passed, 0 failed' \
	"the memory management selftest builds and exercises its frame map"
expect_in "drivers" "$LOGDIR/all-smp1.log" \
	'selftest: Hinge fold posture provider passed' \
	"the hinge fold provider selftest passes"
expect_in "mm" "$LOGDIR/all-smp1.log" \
	'page metadata covers pfn 0x[[:xdigit:]]+ - 0x[[:xdigit:]]+ \([0-9]+ bytes, saved [[:xdigit:]]+ bytes, [0-9]+ zones\)' \
	"the page allocator builds its frame map"
expect_in "exec" "$LOGDIR/plain.log" \
	'pass: exec preserves a blocked pending signal and its info' \
	"exec replaces a process while preserving required process state"
expect_in "exec" "$LOGDIR/plain.log" \
	'pass: env isolation, option boundaries and execution match host behavior' \
	"the shell executes external ELF tools with the requested environment"

expect_in "irq-smp1" "$LOGDIR/all-smp1.log" \
	'interrupt controller: gic-v[23]' \
	"the interrupt controller is found and probed"
expect_in "irq-smp1" "$LOGDIR/all-smp1.log" \
	'clockevent: arch_sys_timer irq [0-9]+ at [0-9]+ Hz' \
	"the generic timer is the active clockevent"
expect_in "irq-smp4" "$LOGDIR/all-smp4.log" \
	'irq-selftest: irq 27/hw [0-9]+ arch_sys_timer: [1-9][0-9]* interrupts \(enabled\)' \
	"timer interrupts actually arrive"
expect_in "irq-smp4" "$LOGDIR/all-smp4.log" \
	'[0-9]+ interrupts serviced, 0 spurious' \
	"no interrupt goes unclaimed on four cpus"
expect_in "irq-smp1" "$LOGDIR/plain.log" \
	'pass: the cpu comes back from a task that never yields' \
	"a user task that never yields is preempted"

expect_in "fd" "$LOGDIR/plain.log" \
	'pass: the contents survived the round trip' \
	"a file opens, writes, seeks and reads back through descriptors"
expect_in "fd" "$LOGDIR/plain.log" \
	'pass: two opens have independent positions' \
	"two opens of one path are two open file descriptions"
expect_in "fd" "$LOGDIR/plain.log" \
	'pass: dup shares the position' \
	"dup shares one description between two descriptors"
expect_in "fd" "$LOGDIR/plain.log" \
	'pass: parent and child share one file position' \
	"fork shares descriptions with the child"
expect_in "fd" "$LOGDIR/plain.log" \
	'pass: the file we made is in the listing' \
	"getdents64 lists a directory"
expect_in "signal" "$LOGDIR/plain.log" \
	'pass: the handler ran with the right signal' \
	"a signal handler runs and returns through the trampoline"
expect_in "signal" "$LOGDIR/plain.log" \
	'pass: every callee saved register survived the handler' \
	"the signal frame preserves the interrupted register state"
expect_in "signal" "$LOGDIR/plain.log" \
	'pass: unblocking delivers what was waiting' \
	"a blocked signal stays pending until it is unblocked"
expect_in "signal" "$LOGDIR/plain.log" \
	'pass: a wild store raised a catchable SIGSEGV' \
	"a user fault becomes a catchable signal instead of killing the task"
expect_in "signal" "$LOGDIR/plain.log" \
	'pass: si_addr is the address that faulted' \
	"the siginfo of a fault carries the faulting address"
expect_in "signal" "$LOGDIR/plain.log" \
	'pass: a signal interrupts a sleep' \
	"a signal interrupts a sleeping process with EINTR"
expect_in "signal" "$LOGDIR/plain.log" \
	'pass: a signal reaches a process spinning in user mode' \
	"a signal reaches a process that never enters the kernel"

expect_in "pipe" "$LOGDIR/plain.log" \
	'pass: the bytes came through unchanged' \
	"a pipe carries bytes between its two ends"
expect_in "pipe" "$LOGDIR/plain.log" \
	'pass: a blocked reader is woken by a write' \
	"a blocking pipe read really blocks and is woken"
expect_in "pipe" "$LOGDIR/plain.log" \
	'pass: a signal interrupts a blocked pipe read' \
	"a signal interrupts a blocked pipe read"
expect_in "pipe" "$LOGDIR/plain.log" \
	'pass: the read end sees end of file' \
	"closing the write end gives the reader end of file"

expect_in "mmap" "$LOGDIR/plain.log" \
	'pass: the first page holds the file.s contents' \
	"a file maps into memory and faults its pages in"
expect_in "mmap" "$LOGDIR/plain.log" \
	'pass: the write did not reach the file' \
	"a private file mapping is copy on write against the file"
expect_in "mmap" "$LOGDIR/plain.log" \
	'pass: the mapping outlives the descriptor' \
	"a mapping holds its own reference on the file"

expect_in "memtest" "$LOGDIR/memtest.log" \
	'kernel memory test done: [1-9][0-9]* passed, 0 failed, 0 bad words' \
	"the memtester finds no bad memory"
expect_in "memtest" "$LOGDIR/memtest.log" \
	'testing 524288 bytes' \
	"the memtester tests the size it was asked for"
expect_in "memtestdbg" "$LOGDIR/memtestdbg.log" \
	'testing 262144 bytes' \
	"a bare memtest uses the default size"
# every pattern has to actually run, not be skipped into a vacuous pass
for pattern in "stuck address" "walking ones" "walking zeroes" \
	"bit spread" "bit flip" "checkerboard" "narrow stores";do
		expect_in "memtestdbg" "$LOGDIR/memtestdbg.log" \
		"memtest: $pattern: ok" \
		"the $pattern pattern runs"
done
if group_runs_case all-smp1;then
	# The detection check is counted here; its own message is a debug record.
	expect_in "memtestdbg" "$LOGDIR/debug.log" \
		'memory management self test done: [1-9][0-9]* passed, 0 failed' \
		"the memtester's own fault detection is verified"
fi

if [ -f "$LOGDIR/uefi.log" ];then
	expect_in "uefi" "$LOGDIR/uefi.log" \
		'Booting kernel via UEFI Loader' \
		"the firmware enters the image at its PE entry point"
	expect_in "uefi" "$LOGDIR/uefi.log" \
		'loaded .*initramfs.cpio' \
		"the loader reads the initramfs off the boot volume"
	expect_in "uefi" "$LOGDIR/uefi.log" \
		'UEFI runtime services: 0x[0-9a-f]+' \
		"the kernel maps the firmware runtime services"
	expect_in "uefi" "$LOGDIR/uefi.log" \
		'kernel-only tests finished, powering off' \
		"firmware boot completes the kernel regression fast path"
fi

if [ -f "$LOGDIR/uefi-smp4.log" ];then
	expect_in "uefi-smp4" "$LOGDIR/uefi-smp4.log" \
		'secondary handoff isolated=1 published=1 online=4' \
		"firmware starts all CPUs through an isolated published handoff"
fi
if [ -f "$LOGDIR/uefi-fdt-loader.log" ];then
	expect_in "uefi-fdt-loader" "$LOGDIR/uefi-fdt-loader.log" \
		'UEFI FDT loader self test done: [1-9][0-9]* passed, 0 failed' \
		"the UEFI loader rejects invalid and overlong explicit device tree paths"
fi

if group_selected poweroff;then
	record_group_check poweroff
fi

if group_explicit desktop-idle;then
	record_group_check desktop-idle
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/test-desktop-idle.py" --build "$BUILD_DIR" \
		--mode desktop --mode mobile --mode handheld \
		--task desktop-shell --task netd \
		--exercise-recovery \
		--output "$LOGDIR/desktop-idle" >"$LOGDIR/desktop-idle.log" 2>&1;then
		say "  ok   desktop-idle: no process or kernel worker accumulated CPU ticks"
	else
		echo "FAIL desktop-idle: desktop did not stay idle"
		tail -30 "$LOGDIR/desktop-idle.log"
		FAILURES=$((FAILURES+1))
	fi
fi
if group_explicit desktop-app-scope;then
	record_group_check desktop-app-scope
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/test-desktop-app-scope.py" --build "$BUILD_DIR" \
		--output "$LOGDIR/desktop-app-scope" >"$LOGDIR/desktop-app-scope.log" 2>&1;then
		say "  ok   desktop-app-scope: repeated app scopes are released"
	else
		reason="app scope lifecycle assertion failed"
		if grep -aq 'TimeoutError: waiting for command completion' \
			"$LOGDIR/desktop-app-scope.log";then
			reason="guest busmgr command completion marker was not observed"
		elif grep -aq 'TimeoutError: waiting for app session scope' \
			"$LOGDIR/desktop-app-scope.log";then
			reason="app scope was not removed before the wait deadline"
		fi
		echo "FAIL desktop-app-scope: $reason"
		tail -30 "$LOGDIR/desktop-app-scope.log"
		FAILURES=$((FAILURES+1))
	fi
fi
TESTS=$((TESTS+1))
if ! group_selected poweroff;then
	TESTS=$((TESTS-1))
elif env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
	GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
	python3 "$TOPDIR/utils/test-poweroff-desktop.py" --build "$BUILD_DIR" \
	--output "$LOGDIR/poweroff-desktop" \
	>"$LOGDIR/poweroff-desktop.log" 2>&1;then
	say "  ok   poweroff-desktop: a live desktop finishes shutdown"
else
	echo "FAIL poweroff-desktop: shutdown failed or stopped making progress"
	FAILURES=$((FAILURES+1))
fi

TESTS=$((TESTS+1))
if ! group_selected net-sandbox;then
	TESTS=$((TESTS-1))
	:
else
	record_group_check net-sandbox
	if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		bash "$TOPDIR/utils/run-net-sandbox-tests.sh" >"$LOGDIR/net-sandbox.log" 2>&1;then
		say "  ok   net-sandbox: a package reaches only what its grant and the policy allow"
	else
		echo "FAIL net-sandbox: the network sandbox of a package"
		tail -40 "$LOGDIR/net-sandbox.log"
		FAILURES=$((FAILURES+1))
	fi
fi

run_case "bootmgrd-startup" 1 yes "loglevel=6 rdinit=/bin/bootmgrd-startup-test poweroff_after_test"
expect_count "bootmgrd-startup" "$LOGDIR/bootmgrd-startup.log" 2 \
	'bootmgrd startup: passed' "both startup trials keep privileged backends private"
run_case "bootmgrd-selftest" 1 yes \
	"loglevel=6 rdinit=/bin/bootmgrd-selftest poweroff_after_test"
expect_in "bootmgrd-selftest" "$LOGDIR/bootmgrd-selftest.log" \
	'bootmgrd selftest: all checks passed' "runtime validation and EFI permissions pass"
expect_in "bootmgrd-selftest" "$LOGDIR/bootmgrd-selftest.log" \
	'bootmgrd selftest: initial DMA handoff unmap' "DMA engines default to unmapped streams"
run_case "bootmgrd-dma-identity" 1 yes \
	"loglevel=6 rdinit=/bin/bootmgrd-selftest poweroff_after_test dma_handoff.engine_identity=1"
expect_in "bootmgrd-dma-identity" "$LOGDIR/bootmgrd-dma-identity.log" \
	'bootmgrd selftest: initial DMA handoff identity' "the command line selects identity DMA handoff"
expect_in "bootmgrd-dma-identity" "$LOGDIR/bootmgrd-dma-identity.log" \
	'bootmgrd selftest: all checks passed' "DMA handoff validation and permissions pass"
run_case "bootmgrd-writer" 1 yes \
	"loglevel=6 rdinit=/bin/bootmgrd-efi-error-test poweroff_after_test"
expect_in "bootmgrd-writer" "$LOGDIR/bootmgrd-writer.log" \
	'EFI writer error: passed' "EFI serialization failure releases the writer"
run_uefi_bootmgr_case "bootmgrd-shutdown" \
	"loglevel=6 poweroff_after_test ktest_only=applet:bootmgrd-shutdown-test" 1 "Requesting EFI Shutdown reset"
expect_in "bootmgrd-shutdown" "$LOGDIR/bootmgrd-shutdown.log" \
	'Powering off' "EFI ResetSystem Shutdown powers off the platform"
run_uefi_bootmgr_case "bootmgrd-warm" \
	"loglevel=6 poweroff_after_test ktest_only=applet:bootmgrd-warm-test" 1 "Requesting EFI Warm reset"
expect_in "bootmgrd-warm" "$LOGDIR/bootmgrd-warm.log" \
	'Requesting EFI Warm reset' "the Warm fixture runs"
expect_in "bootmgrd-warm" "$LOGDIR/bootmgrd-warm.log" \
	'Rebooting' "EFI ResetSystem Warm reboots the platform"
run_uefi_bootmgr_case "bootmgrd-cold" \
	"loglevel=6 poweroff_after_test ktest_only=applet:bootmgrd-cold-test" 1 "Requesting EFI Cold reset"
expect_in "bootmgrd-cold" "$LOGDIR/bootmgrd-cold.log" \
	'Requesting EFI Cold reset' "the Cold fixture runs"
expect_in "bootmgrd-cold" "$LOGDIR/bootmgrd-cold.log" \
	'Rebooting' "EFI ResetSystem Cold reboots the platform"
run_uefi_bootmgr_case "bootmgrd-ovmf-mock" \
	"loglevel=6 rdinit=/bin/bootmgrd-selftest poweroff_after_test"
run_uefi_bootmgr_case "bootmgrd-ovmf-firmware" \
	"loglevel=6 poweroff_after_test ktest_only=applet:bootmgrd-firmware-test" 1 \
	"firmware variables acceptance: passed"
run_case "bootmgrd-no-runtime" 1 yes \
	"loglevel=6 poweroff_after_test ktest_only=applet:bootmgrd-firmware-test"
expect_in "bootmgrd-no-runtime" "$LOGDIR/bootmgrd-no-runtime.log" \
	'firmware variables: unsupported runtime passed' "absent runtime returns unsupported to the service"
expect_in "bootmgrd-no-runtime" "$LOGDIR/bootmgrd-no-runtime.log" \
	'firmware variables: no-runtime EFI boot passed' "EFI items use the default runtime without native variables"

run_case "tombstone" 1 yes \
	"loglevel=6 rdinit=/bin/tombstone-test poweroff_after_test tombstone_test_allow_tmpfs tombstone_reentry_test tombstone_test_limit=16 tombstone_test_rate_limit=32"
expect_in "tombstone" "$LOGDIR/tombstone.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"a fatal user fault leaves an owner-readable tombstone"
run_case "tombstone-rate" 1 yes \
	"loglevel=6 rdinit=/bin/tombstone-rate-test poweroff_after_test tombstone_test_allow_tmpfs" tombstone
expect_in "tombstone-rate" "$LOGDIR/tombstone-rate.log" \
	'ktest: [1-9][0-9]* passed, 0 failed' \
	"the shipped eight-per-minute tombstone rate limits real crashes"

if group_selected sshd;then
	record_group_check sshd
	for mode in service standalone;do
		TESTS=$((TESTS+1))
		if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
			GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
			"${SSH_TEST_PYTHON:-python3}" \
			"$TOPDIR/user/sshd/tests/openssh.py" "--$mode" >"$LOGDIR/sshd-$mode.log" 2>&1;then
			say "  ok   sshd-$mode: session signals, ownership and cleanup pass"
		else
			echo "FAIL sshd-$mode"
			tail -30 "$LOGDIR/sshd-$mode.log"
			FAILURES=$((FAILURES+1))
		fi
	done
fi

if group_selected maxcpus;then
	record_group_check maxcpus
	TESTS=$((TESTS+1))
	if env -u QEMU_CPU O="$BUILD_DIR" QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
		GUEST_QEMU_CPU="$GUEST_QEMU_CPU" \
		python3 "$TOPDIR/utils/test-maxcpus.py" >"$LOGDIR/maxcpus.log" 2>&1;then
		say "  ok   maxcpus: initial bring-up respects zero, one and multiple CPU limits"
	else
		echo "FAIL maxcpus: initial CPU bring-up limit"
		FAILURES=$((FAILURES+1))
	fi
fi

if group_selected f2fs-recovery;then
	record_group_check f2fs-recovery
	missing_tool=$(f2fs_recovery_skip_reason || true)
	if [ -n "$missing_tool" ];then
		say "  skip f2fs-recovery: missing $missing_tool"
	else
		TESTS=$((TESTS+1))
		if env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
			CC="${CC:-aarch64-linux-gnu-gcc}" \
			python3 "$TOPDIR/utils/tests/f2fs-recovery.py" \
			"$BUILD_DIR" "$LOGDIR/f2fs-recovery" \
			>"$LOGDIR/f2fs-recovery.log" 2>&1;then
			say "  ok   f2fs-recovery: roll-forward and orphan recovery"
		else
			echo "FAIL f2fs-recovery"
			tail -30 "$LOGDIR/f2fs-recovery.log"
			FAILURES=$((FAILURES+1))
		fi
		TESTS=$((TESTS+1))
		if env -u QEMU_CPU QEMU="$QEMU" QEMU_ACCEL="$QEMU_ACCEL" \
			CC="${CC:-aarch64-linux-gnu-gcc}" \
			python3 "$TOPDIR/utils/tests/f2fs-namespace.py" \
			"$BUILD_DIR" "$LOGDIR/f2fs-namespace" \
			>"$LOGDIR/f2fs-namespace-mkfs.log" 2>&1;then
			say "  ok   f2fs-recovery: directory growth keeps every name"
		else
			echo "FAIL f2fs-namespace"
			tail -30 "$LOGDIR/f2fs-namespace-mkfs.log"
			FAILURES=$((FAILURES+1))
		fi
	fi
fi

run_case "file-reclaim" 2 no "loglevel=6 driver_selftest=file-reclaim kernel_only_test"
expect_in "file-reclaim" "$LOGDIR/file-reclaim.log" \
	'file reclaim self test done: [1-9][0-9]* passed, 0 failed' \
	"file cache survives memory pressure without OOM"
run_case "file-reclaim-numa" 2 no "loglevel=6 driver_selftest=file-reclaim-numa kernel_only_test"
expect_in "file-reclaim-numa" "$LOGDIR/file-reclaim-numa.log" \
	'file reclaim NUMA self test done: 1 passed, 0 failed' \
	"background file reclaim stays on the pressured node"

# ---------------------------------------------------------------- summary
for selection in "${GROUP_SELECTIONS[@]}";do
	found=0
	for pair in "${GROUP_CASES[@]}";do
		group=${pair%%:*}
		[ "$group" = "$selection" ]&&{ found=1;break; }
	done
	[ "$found" = 1 ]&&continue
	for name in "${EXECUTED_CASES[@]}";do
		case "$name" in
			"$selection"|"$selection"-*)found=1;break;;
		esac
		[ "$selection" = all ]&&{ found=1;break; }
	done
	[ "$found" = 1 ]||{
		echo "FAIL: requested group '$selection' selected no cases"
		FAILURES=$((FAILURES+1))
	}
done
for pair in "${CASE_LOGS[@]}";do
	name=${pair%%:*}
	log=${pair#*:}
	if ! prepend_case_header "$log";then
		echo "FAIL $name: cannot prepend HEAD/TREE to case log"
		FAILURES=$((FAILURES+1))
		continue
	fi
	if [ ! -s "$log" ];then
		echo "FAIL $name: selected case produced no log $log"
		FAILURES=$((FAILURES+1))
	fi
done
say ""
if [ "$FAILURES" = 0 ];then
	echo "PASS: $TESTS checks, 0 failures"
	exit 0
fi
echo "FAIL: $TESTS checks, $FAILURES failures"
exit 1
