#!/bin/bash
set -euo pipefail
winreg_root="$(cd "$(dirname "$0")/../../.." && pwd)"
winreg_host_dir="$winreg_root/build-codex/winreg-host"
mkdir -p "$winreg_host_dir"
export TMPDIR="$winreg_host_dir"
if [ -d "$winreg_root/build-codex/ref/yarp/hives_for_tests" ];then
	export WINREG_LOG_SAMPLES="$winreg_root/build-codex/ref/yarp/hives_for_tests"
fi
cd "$winreg_root"
flags=(-D_GNU_SOURCE -Ilibs/hivex/include -Iuser/libbcdedit
	-include user/gui/tests/winreg-host.h
	"-DTEST_DIRECTORY=\"$winreg_host_dir\"" "-DTEST_BINDIR=\"$winreg_host_dir\"")
support=(user/gui/tests/winreg-host.c)
bcd=(user/libbcdedit/*.c)
hivex_sources=(libs/hivex/lib/*.c libs/hivex/gnulib/lib/*.c libs/hivex/compat/iconv.c)
hivex_flags=(-Ilibs/hivex -Ilibs/hivex/lib -Ilibs/hivex/gnulib/lib -Ilibs/hivex/compat
	-include libs/hivex/config.h)
gcc "${flags[@]}" "${hivex_flags[@]}" user/regedit/main.c user/regedit/core.c \
	"${support[@]}" "${hivex_sources[@]}" -o "$winreg_host_dir/regedit"
gcc "${flags[@]}" user/bcdedit/main.c "${bcd[@]}" "${support[@]}" -lhivex -o "$winreg_host_dir/bcdedit"
gcc "${flags[@]}" "${hivex_flags[@]}" user/regedit/tests/selftest.c user/regedit/core.c \
	user/gui/tests/hive-fixture.c "${hivex_sources[@]}" -o "$winreg_host_dir/regedit-selftest"
gcc "${flags[@]}" user/bcdedit/tests/selftest.c user/libbcdedit/tests/selftest.c \
	"${bcd[@]}" "${support[@]}" -lhivex -o "$winreg_host_dir/bcdedit-selftest"
gcc "${flags[@]}" -Ilibs/hivex -Ilibs/hivex/lib -Ilibs/hivex/gnulib/lib \
	-Ilibs/hivex/compat -include libs/hivex/config.h \
	user/regedit/tests/hive-parsing.c user/gui/tests/hive-fixture.c libs/hivex/lib/*.c \
	libs/hivex/gnulib/lib/*.c libs/hivex/compat/iconv.c -o "$winreg_host_dir/hive-parsing"
gcc "${flags[@]}" -Dmain=winreg_cli_main -c user/regedit/main.c -o "$winreg_host_dir/regedit-main.o"
gcc "${flags[@]}" "${hivex_flags[@]}" user/regedit/tests/faults.c user/regedit/core.c user/gui/tests/hive-fixture.c \
	"$winreg_host_dir/regedit-main.o" "${bcd[@]}" "${support[@]}" "${hivex_sources[@]}" -Wl,--wrap=fwrite,--wrap=hivex_node_name,--wrap=hivex_value_key,--wrap=malloc \
	-Wl,--wrap=hivex_node_values,--wrap=hivex_node_children,--wrap=hivex_node_set_value,--wrap=hivex_node_delete_child,--wrap=calloc \
	-Wl,--wrap=fsync,--wrap=rename,--wrap=hivex_commit \
	-o "$winreg_host_dir/faults"
"$winreg_host_dir/regedit-selftest"
"$winreg_host_dir/bcdedit-selftest"
"$winreg_host_dir/hive-parsing"
gcc "${flags[@]}" -Ilibs/hivex -Ilibs/hivex/lib -Ilibs/hivex/gnulib/lib \
	-Ilibs/hivex/compat -include libs/hivex/config.h -fsanitize=address \
	-fno-omit-frame-pointer -g user/regedit/tests/hive-parsing.c \
	user/gui/tests/hive-fixture.c "${hivex_sources[@]}" -o "$winreg_host_dir/hive-parsing-asan"
ASAN_OPTIONS=detect_leaks=1 "$winreg_host_dir/hive-parsing-asan"
"$winreg_host_dir/faults"
gcc "${flags[@]}" "${hivex_flags[@]}" -fsanitize=address -fno-omit-frame-pointer -g \
	user/regedit/tests/faults.c user/regedit/core.c user/gui/tests/hive-fixture.c \
	"$winreg_host_dir/regedit-main.o" "${bcd[@]}" "${support[@]}" "${hivex_sources[@]}" -Wl,--wrap=fwrite,--wrap=hivex_node_name,--wrap=hivex_value_key,--wrap=malloc \
	-Wl,--wrap=hivex_node_values,--wrap=hivex_node_children,--wrap=hivex_node_set_value,--wrap=hivex_node_delete_child,--wrap=calloc \
	-Wl,--wrap=fsync,--wrap=rename,--wrap=hivex_commit \
	-o "$winreg_host_dir/faults-asan"
ASAN_OPTIONS=detect_leaks=1 "$winreg_host_dir/faults-asan"
gcc "${flags[@]}" -fsanitize=address -fno-omit-frame-pointer -g \
	-Ilibs/hivex -Ilibs/hivex/lib -Ilibs/hivex/gnulib/lib \
	-Ilibs/hivex/compat -include libs/hivex/config.h \
	user/regedit/tests/partial-write.c user/regedit/core.c user/gui/tests/hive-fixture.c \
	"${bcd[@]}" "${support[@]}" libs/hivex/lib/*.c libs/hivex/gnulib/lib/*.c \
	libs/hivex/compat/iconv.c -Wl,--wrap=realloc -o "$winreg_host_dir/partial-write"
ASAN_OPTIONS=detect_leaks=1 "$winreg_host_dir/partial-write"
winreg_minimal="$winreg_root/build-codex/ref/hivex/images/minimal"
if [ -f "$winreg_minimal" ];then
	cp "$winreg_minimal" "$winreg_host_dir/upstream.hive"
	hivexregedit --merge --prefix 'HKEY_LOCAL_MACHINE\SOFTWARE' "$winreg_host_dir/upstream.hive" user/regedit/tests/exchange.reg
	"$winreg_host_dir/regedit" --prefix 'HKEY_LOCAL_MACHINE\SOFTWARE' "$winreg_host_dir/upstream.hive" export "$winreg_host_dir/ours.reg"
	iconv -f UTF-16 -t UTF-8 "$winreg_host_dir/ours.reg" > "$winreg_host_dir/ours-utf8.reg"
	cp "$winreg_minimal" "$winreg_host_dir/restored.hive"
	hivexregedit --merge --prefix 'HKEY_LOCAL_MACHINE\SOFTWARE' "$winreg_host_dir/restored.hive" "$winreg_host_dir/ours-utf8.reg"
	hivexregedit --export --prefix 'HKEY_LOCAL_MACHINE\SOFTWARE' "$winreg_host_dir/upstream.hive" '\' > "$winreg_host_dir/expected.reg"
	hivexregedit --export --prefix 'HKEY_LOCAL_MACHINE\SOFTWARE' "$winreg_host_dir/restored.hive" '\' > "$winreg_host_dir/actual.reg"
	diff -u "$winreg_host_dir/expected.reg" "$winreg_host_dir/actual.reg"
	cp "$winreg_minimal" "$winreg_host_dir/imported.hive"
	"$winreg_host_dir/regedit" --prefix 'HKEY_LOCAL_MACHINE\SOFTWARE' "$winreg_host_dir/imported.hive" import "$winreg_host_dir/expected.reg"
	hivexregedit --export --prefix 'HKEY_LOCAL_MACHINE\SOFTWARE' "$winreg_host_dir/imported.hive" '\' > "$winreg_host_dir/actual.reg"
	diff -u "$winreg_host_dir/expected.reg" "$winreg_host_dir/actual.reg"
	printf '%s\n' 'upstream hivex exchange: both directions passed'
	if [ -n "${WINREG_SYSTEM_SAMPLE:-}" ];then
		sha256sum "$WINREG_SYSTEM_SAMPLE" > "$winreg_host_dir/system-before.sha256"
		hivexregedit --export --prefix 'HKEY_LOCAL_MACHINE\SYSTEM' "$WINREG_SYSTEM_SAMPLE" '\Select' > "$winreg_host_dir/system-select.reg"
		cp "$winreg_minimal" "$winreg_host_dir/system-imported.hive"
		"$winreg_host_dir/regedit" --prefix 'HKEY_LOCAL_MACHINE\SYSTEM' "$winreg_host_dir/system-imported.hive" import "$winreg_host_dir/system-select.reg"
		hivexregedit --export --prefix 'HKEY_LOCAL_MACHINE\SYSTEM' "$winreg_host_dir/system-imported.hive" '\Select' > "$winreg_host_dir/system-actual.reg"
		diff -u "$winreg_host_dir/system-select.reg" "$winreg_host_dir/system-actual.reg"
		cp "$WINREG_SYSTEM_SAMPLE" "$winreg_host_dir/system-copy.hive"
		"$winreg_host_dir/regedit" "$winreg_host_dir/system-copy.hive" list > "$winreg_host_dir/system-list.txt"
		cmp "$WINREG_SYSTEM_SAMPLE" "$winreg_host_dir/system-copy.hive"
		sha256sum --check "$winreg_host_dir/system-before.sha256"
		printf '%s\n' 'real SYSTEM: Select exchange and untouched-copy checks passed'
	fi
fi
if [ -n "${WINREG_BCD_SAMPLE:-}" ];then
	gcc "${flags[@]}" user/bcdedit/tests/compat.c "${bcd[@]}" "${support[@]}" -lhivex -o "$winreg_host_dir/compat"
	"$winreg_host_dir/compat" "$WINREG_BCD_SAMPLE"
fi
