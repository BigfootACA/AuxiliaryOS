#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only

set -u

TOPDIR="$(cd "$(dirname "$0")/../../../.." && pwd)"
FIXTURES="$TOPDIR/kernel/tests/drivers/qcom-storage/fixtures"
ALL_SOCS="msm8916 sdm660 msm8998 sdm845 sm8150 sm8250 sm8350 sm8450"
ALL_SOCS="$ALL_SOCS sm8550 sm8650 sm8750 sm8850 sm8950 sm8975"
ALL_SOCS="$ALL_SOCS sc8180x sc8280xp sc8380xp sc8480xp qcs6490 qcs6690"
POSTED_COMMITS="87f52ce022d04198695a44d061ba2cec3b984260"
POSTED_COMMITS="$POSTED_COMMITS 18a4ac4158ea2886b0558eec5c29877146e100bd"
POSTED_COMMITS="$POSTED_COMMITS 7bdfabfc4a53e6157adefdc6f90b3f18228d8a93"
POSTED_COMMITS="$POSTED_COMMITS a6461f0b9b4285112425bb3070998398bf04ee08"
POSTED_COMMITS="$POSTED_COMMITS 9848d9df725e604a3901566eb3bf4e9cf4b93821"
POSTED_COMMITS="$POSTED_COMMITS 591cc634e981b26b8ae734628da1d76eb0433eb6"

usage(){
	echo "usage: $0 dt --linux DIR --out DIR [--soc LIST]" >&2
	echo "          [--posted-dir DIR] [--posted-repo DIR]" >&2
	echo "       $0 qemu --build DIR --dt-dir DIR [--out DIR]" >&2
	echo "          [--timeout SECONDS] [--selectors LIST]" >&2
	exit 2
}

soc_include(){
	case "$1" in
		sm8850)echo kaanapali;;
		sm8950)echo maili;;
		sm8975)echo hawi;;
		sc8380xp)echo hamoa;;
		sc8480xp)echo glymur;;
		qcs6490)echo kodiak;;
		qcs6690)echo milos;;
		*)echo "$1";;
	esac
}

soc_posted(){
	case "$1" in
		sm8950|sm8975)return 0;;
		*)return 1;;
	esac
}

extract_posted(){
	local repo="$1" out="$2" commit patch root rel files file want
	mkdir -p "$out"||return 1
	root="$(git -C "$out" rev-parse --show-toplevel 2>/dev/null||true)"
	if [ -n "$root" ];then
		rel="$(realpath --relative-to="$root" "$out")"||return 1
	fi
	for commit in $POSTED_COMMITS;do
		case "$commit" in
			87f52ce022d04198695a44d061ba2cec3b984260)
				files="arch/arm64/boot/dts/qcom/maili.dtsi";;
			18a4ac4158ea2886b0558eec5c29877146e100bd)
				files="arch/arm64/boot/dts/qcom/hawi.dtsi";;
			7bdfabfc4a53e6157adefdc6f90b3f18228d8a93)
				files="arch/arm64/boot/dts/qcom/maili-ipcc.h";;
			a6461f0b9b4285112425bb3070998398bf04ee08)
				files="arch/arm64/boot/dts/qcom/hawi-ipcc.h";;
			9848d9df725e604a3901566eb3bf4e9cf4b93821)
				files="include/dt-bindings/clock/qcom,hawi-gpucc.h";;
			591cc634e981b26b8ae734628da1d76eb0433eb6)
				files="include/dt-bindings/clock/qcom,hawi-camcc.h";;
			*)echo "no posted file map for $commit" >&2;return 1;;
		esac
		patch="$out/$commit.patch"
		if ! git -C "$repo" show "$commit:m"|
			sed -n '/^diff --git /,$p' >"$patch";then
			echo "cannot read posted commit $commit from $repo" >&2
			return 1
		fi
		want=0
		for file in $files;do
			[ -f "$out/$file" ]||want=1
		done
		if [ "$want" = 1 ];then
			if [ -n "$root" ];then
				git -C "$root" apply --directory="$rel" \
					--include='*arch/arm64/boot/dts/qcom/*' \
					--include='*include/dt-bindings/clock/qcom,hawi-*' \
					-p1 "$patch"||return 1
			elif ! (cd "$out" && git apply \
				--include='*arch/arm64/boot/dts/qcom/*' \
				--include='*include/dt-bindings/clock/qcom,hawi-*' \
				-p1 "$patch");then
				echo "cannot apply posted commit $commit" >&2
				return 1
			fi
		fi
		for file in $files;do
			[ -f "$out/$file" ]||{
				echo "posted commit $commit did not create $file" >&2
				return 1
			}
		done
	done
	{
		echo "posted source directory: $repo"
		for commit in $POSTED_COMMITS;do
			printf '%s %s\n' "$commit" \
				"$(git -C "$repo" show -s --format=%s "$commit")"
		done
	} >"$out/PROVENANCE"||return 1
}

count_dts(){
	grep -cE "$1" "$2" 2>/dev/null||true
}

run_dt(){
	local linux="" out="" socs="$ALL_SOCS" posted_dir="" posted_repo=""
	local soc wrapper source dtb pre dep log report failures=0 host linux_commit
	while [ "$#" -gt 0 ];do
		case "$1" in
			--linux)linux="${2:-}";shift 2;;
			--out)out="${2:-}";shift 2;;
			--soc)socs="${2:-}";shift 2;;
			--posted-dir)posted_dir="${2:-}";shift 2;;
			--posted-repo)posted_repo="${2:-}";shift 2;;
			*)usage;;
		esac
	done
	[ -n "$linux" ]&&[ -n "$out" ]||usage
	[ -d "$linux/arch/arm64/boot/dts/qcom" ]||{
		echo "missing Linux device-tree source: $linux" >&2
		exit 2
	}
	mkdir -p "$out"||exit 2
	if [ -n "$posted_repo" ];then
		posted_dir="$out/posted"
		extract_posted "$posted_repo" "$posted_dir"||exit 2
	elif [ -z "$posted_dir" ];then
		posted_dir="$out/posted"
	fi
	linux_commit="$(git -C "$linux" rev-parse HEAD 2>/dev/null||echo unknown)"
	report="$out/dt-report.txt"
	: >"$report"||exit 2
	printf 'linux %s\nposted %s\n' "$linux_commit" "$posted_dir" >"$out/source-commits.txt"
	for sock in $socs;do
		case " $ALL_SOCS " in
			*" $sock "*) ;;
			*)echo "unknown SoC: $sock" >&2;exit 2;;
		esac
	done
	for soc in $socs;do
		wrapper="$FIXTURES/$soc.dts"
		pre="$out/$soc.pre.dts"
		dep="$out/$soc.d"
		dtb="$out/$soc.dtb"
		log="$out/$soc.compile.log"
		if soc_posted "$soc";then
			source="posted/$(soc_include "$soc").dtsi"
		else
			source="linux/$(soc_include "$soc").dtsi"
		fi
		if [ ! -f "$wrapper" ];then
			printf '%-10s FAIL missing wrapper %s\n' "$soc" "$wrapper"|
				tee -a "$report"
			failures=$((failures+1))
			continue
		fi
		if ! gcc -E -P -MD -MF "$dep" -x assembler-with-cpp -nostdinc \
			-undef -D__DTS__ \
			-I "$posted_dir/include" \
			-I "$posted_dir/arch/arm64/boot/dts/qcom" \
			-I "$linux/include" \
			-I "$linux/scripts/dtc/include-prefixes" \
			-I "$linux/arch/arm64/boot/dts/qcom" \
			-I "$FIXTURES" -o "$pre" "$wrapper" >"$log" 2>&1;then
			printf '%-10s FAIL preprocess\n' "$soc"|tee -a "$report"
			sed 's/^/    /' "$log"|head -8
			failures=$((failures+1))
			continue
		fi
		if ! dtc -I dts -O dtb -o "$dtb" "$pre" >>"$log" 2>&1;then
			printf '%-10s FAIL dtc\n' "$soc"|tee -a "$report"
			sed 's/^/    /' "$log"|tail -8
			failures=$((failures+1))
			continue
		fi
		: >"$out/$soc.inputs.sha256"
		sed -e ':a' -e '/\\$/N; s/\\\n/ /; ta' "$dep"|
			sed 's/^[^:]*: //'|tr ' ' '\n'|while read -r file;do
				[ -n "$file" ]&&[ -f "$file" ]||continue
				sha256sum "$file" >>"$out/$soc.inputs.sha256"
			done
		if ! dtc -I dtb -O dts -o "$out/$soc.decompiled.dts" "$dtb" \
			>"$out/$soc.decompile.log" 2>&1;then
			printf '%-10s FAIL decompile\n' "$soc"|tee -a "$report"
			failures=$((failures+1))
			continue
		fi
		dts="$out/$soc.decompiled.dts"
		host=$(count_dts '"qcom,ufshc"' "$dts")
		phy=$(count_dts 'qcom,[a-z0-9-]+-qmp-ufs-phy' "$dts")
		sdhci=$(count_dts 'qcom,[a-z0-9-]+-sdhci' "$dts")
		ice=$(count_dts '"qcom,inline-crypto-engine"' "$dts")
		disabled=$(count_dts 'status = "disabled"' "$dts")
		printf '%-10s PASS %-24s host=%s phy=%s sdhci=%s ice=%s disabled=%s\n' \
			"$soc" "$source" "$host" "$phy" "$sdhci" "$ice" "$disabled"|
			tee -a "$report"
	done
	if [ "$failures" -ne 0 ];then
		echo "device-tree compilation failed for $failures SoC(s)" >&2
		return 1
	fi
	echo "device-tree compilation passed for $socs"
}

qemu_append(){
	local out="" token count
	for token in $1;do
		case "$token" in
			usb_gadget_functions=*)continue;;
		esac
		out="${out:+$out }$token"
	done
	out="${out:+$out }usb_gadget_functions=adb"
	count=$(printf '%s\n' "$out"|tr ' ' '\n'|
		grep -c '^usb_gadget_functions=adb$')
	[ "$count" = 1 ]||return 1
	printf '%s\n' "$out"
}

qemu_cmdline_ok(){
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

qemu_boot(){
	local name="$1" args="$2" positive="$3" limit="$4"
	local qemu="$5" machine="$6" accel="$7" cpu="$8"
	local kernel="$9" initrd="${10}" dtb="${11}" log="${12}"
	local boot_args
	boot_args=$(qemu_append "$args")||{
		echo "cannot assemble $name boot command line" >&2
		return 1
	}
	if ! timeout "$limit" "$qemu" -machine "$machine" -accel "$accel" \
		-cpu "$cpu" -smp 1 -display none -no-reboot -m 512 \
		-dtb "$dtb" -kernel "$kernel" -initrd "$initrd" \
		-append "$boot_args" -serial "file:$log" >/dev/null 2>&1;then
		echo "QEMU $name boot did not complete" >&2
		return 1
	fi
	if ! qemu_cmdline_ok "$log";then
		echo "QEMU $name command line is not ADB-only" >&2
		return 1
	fi
	if [ "$positive" = 1 ];then
		if ! grep -aqE \
			'qcom storage DT self test done: [1-9][0-9]* passed, 0 failed' \
			"$log"||
			grep -aq 'FAIL:' "$log"||! grep -aq 'Powering off' "$log";then
			echo "QEMU $name strict device-tree test failed" >&2
			return 1
		fi
	elif [ "$positive" = 2 ];then
		if grep -aq "FAIL:" "$log"||
			grep -aq "unknown driver self test:" "$log"||
			! grep -aq " passed" "$log"||
			! grep -aq "Powering off" "$log";then
			echo "QEMU $name selector test failed" >&2
			return 1
		fi
	else
		if ! grep -aq \
			'FAIL: strict device tree /tests/qcom-storage-missing/' \
			"$log"||
			! grep -aqE \
			'qcom storage DT self test done: [0-9]+ passed, [1-9][0-9]* failed' \
			"$log"||
			! grep -aq 'Powering off' "$log";then
			echo "QEMU $name missing-input test did not fail as expected" >&2
			return 1
		fi
	fi
}

run_qemu(){
	local build="" dt_dir="" out="" limit=300 selectors=""
	local qemu machine="virt,virtualization=off" accel cpu root initrd dtb log soc
	local kernel base_initrd positive negative
	while [ "$#" -gt 0 ];do
		case "$1" in
			--build)build="${2:-}";shift 2;;
			--dt-dir)dt_dir="${2:-}";shift 2;;
			--out)out="${2:-}";shift 2;;
			--timeout)limit="${2:-}";shift 2;;
			--selectors)selectors="${2:-}";shift 2;;
			*)usage;;
		esac
	done
	[ -n "$build" ]&&[ -n "$dt_dir" ]||usage
	case "$limit" in
		''|*[!0-9]*)echo "invalid timeout: $limit" >&2;exit 2;;
	esac
	build="$(realpath "$build")"||exit 2
	dt_dir="$(realpath "$dt_dir")"||exit 2
	out="${out:-$build/qcom-storage-qemu}"
	out="$(realpath -m "$out")"||exit 2
	kernel="$build/kernel.kern"
	base_initrd="$build/test-initramfs.cpio"
	for file in "$kernel" "$base_initrd";do
		[ -s "$file" ]||{
			echo "missing QEMU input: $file" >&2
			exit 2
		}
	done
	for soc in $ALL_SOCS;do
		[ -s "$dt_dir/$soc.dtb" ]||{
			echo "missing compiled device tree: $dt_dir/$soc.dtb" >&2
			exit 2
		}
	done
	mkdir -p "$out"||exit 2
	root="$out/initramfs.dir"
	initrd="$out/qcom-storage-initramfs.cpio"
	rm -rf "$root"||exit 2
	mkdir -p "$root/tests/qcom-storage"||exit 2
	if ! (cd "$root"&&cpio -idmu --quiet <"$base_initrd");then
		echo "cannot unpack $base_initrd" >&2
		exit 2
	fi
	for soc in $ALL_SOCS;do
		cp "$dt_dir/$soc.dtb" "$root/tests/qcom-storage/$soc.dtb"||exit 2
	done
	if ! (cd "$root"&&find . -mindepth 1|sort|
		cpio --create --quiet --format=newc) >"$initrd";then
		echo "cannot create $initrd" >&2
		exit 2
	fi
	rm -rf "$root"||exit 2
	qemu="${QEMU:-qemu-system-aarch64}"
	accel="${QEMU_ACCEL:-$("$TOPDIR/utils/qemu-accel.sh" "$qemu")}"
	if [ -n "${QEMU_CPU+x}" ];then
		cpu="$QEMU_CPU"
	elif [ "$accel" = kvm ];then
		cpu=host
	else
		cpu=cortex-a710
	fi
	dtb="$out/qemu-virt.dtb"
	rm -f "$dtb"
	"$qemu" -machine "$machine" -accel "$accel" -cpu "$cpu" -smp 1 \
		-display none -no-reboot -machine "dumpdtb=$dtb" >/dev/null 2>&1||{
		echo "cannot generate QEMU device tree" >&2
		exit 2
	}
	dtc -I dtb -O dtb -o "$dtb" "$dtb" 2>/dev/null||{
		echo "cannot normalize QEMU device tree" >&2
		exit 2
	}
	log="$out/qemu-strict.log"
	positive="loglevel=6 kernel_only_test poweroff_after_test"
	positive="$positive driver_selftest=qcom-storage-dt"
	positive="$positive qcom_storage_dt=/tests/qcom-storage"
	qemu_boot strict "$positive" 1 "$limit" "$qemu" "$machine" "$accel" \
		"$cpu" "$kernel" "$initrd" "$dtb" "$log"||exit 1
	if [ -n "$selectors" ];then
		log="$out/qemu-selectors.log"
		positive="loglevel=6 kernel_only_test poweroff_after_test"
		positive="$positive driver_selftest=$selectors"
		qemu_boot selectors "$positive" 2 "$limit" "$qemu" "$machine" \
			"$accel" "$cpu" "$kernel" "$initrd" "$dtb" "$log"||exit 1
	fi
	log="$out/qemu-missing.log"
	negative="loglevel=6 kernel_only_test poweroff_after_test"
	negative="$negative driver_selftest=qcom-storage-dt"
	negative="$negative qcom_storage_dt=/tests/qcom-storage-missing"
	qemu_boot missing "$negative" 0 "$limit" "$qemu" "$machine" "$accel" \
		"$cpu" "$kernel" "$initrd" "$dtb" "$log"||exit 1
	echo "qcom storage DT QEMU checks passed"
}

case "${1:-}" in
	dt)shift;run_dt "$@";;
	qemu)shift;run_qemu "$@";;
	*)usage;;
esac
