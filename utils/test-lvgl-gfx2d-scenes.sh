#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Run inside a disposable desktop boot; the guest shell has no -e or traps.

out=/tmp/lvgl-gpu-run
session_pid=
app_pid=
modes='gpu cpu'
soak=1
still=0
for option in $@;do
	case "$option" in
		--gpu)modes=gpu;;
		--cpu)modes=cpu;;
		--no-soak)soak=0;;
		--still)still=1;soak=0;;
		*)printf 'unknown option: %s\n' "$option" >&2;exit 2;;
	esac
done
cleanup(){
	if [ -n "$app_pid" ];then
		kill -TERM "$app_pid" || true
		wait "$app_pid" || true
		app_pid=
	fi
	if [ -n "$session_pid" ];then
		kill -TERM "$session_pid" || true
		wait "$session_pid" || true
		session_pid=
	fi
}
fail(){ cleanup;exit 1; }
run(){ "$@" || fail; }
evidence(){
	for path in $@;do
		if [ -f "$path" ];then
			printf '\nLVGL_EVIDENCE_FILE %s\n' "$path"
			run cat "$path"
		fi
	done
}
present(){
	frame_ready=0
	for ready in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20;do
		if [ "$frame_ready" = 0 ];then
			if grep -q 'lvgl-app: first present' "$1";then
				frame_ready=1
			else
				run kill -0 "$app_pid"
				run sleep 1
			fi
		fi
	done
	if [ "$frame_ready" != 1 ];then fail;fi
}
desktop(){
	if busctl --timeout 300000 wait /desktop/session Continue;then
		:
	else
		wait_result=$?
		printf 'FAIL: waiting for /desktop/session Continue publication; last busctl_status=%s\n' "$wait_result" >&2
		fail
	fi
	run busctl call /desktop/session Continue
	desktop_ready=0
	for ready in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20;do
		if [ "$desktop_ready" = 0 ];then
			run busctl --json get /desktop/session DesktopShown > "$out/$mode-desktop.json"
			if grep -q '"value":1' "$out/$mode-desktop.json";then
				desktop_ready=1
			else
				run kill -0 "$session_pid"
				run sleep 1
			fi
		fi
	done
	if [ "$desktop_ready" != 1 ];then fail;fi
}
key(){
	run busctl call /desktop/wm/0 InjectKey "{\"code\":$1,\"pressed\":true}"
	run busctl call /desktop/wm/0 InjectKey "{\"code\":$1,\"pressed\":false}"
}
scene(){
	name=$1
	shift
	"$@" > "$out/$mode-$name.log" 2>&1 &
	app_pid=$!
	present "$out/$mode-$name.log"
	run sleep 2
	run kill -0 "$app_pid"
	run busctl call /desktop/wm/0 List > "$out/$mode-$name-windows.json"
	run screenshot "$out/$mode-$name.png"
	if [ "$name" != touch ];then
		key 15
		key 28
		run sleep 1
		run screenshot "$out/$mode-$name-key.png"
	fi
	kill -TERM "$app_pid" || fail
	wait "$app_pid" || true
	app_pid=
	evidence "$out/$mode-$name.log" "$out/$mode-$name-windows.json"
}
benchmark(){
	run busctl call /kernel/window/0 Gfx2dInfo '{"profile":true}' > "$out/$mode-benchmark-start-profile.json"
	evidence "$out/$mode-benchmark-start-profile.json"
	for bench in 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15;do
		if [ "$still" = 1 ];then
			lvgl-benchmark --scene "$bench" --still > "$out/$mode-benchmark-$bench.log" 2>&1 &
		else
			lvgl-benchmark --scene "$bench" --json "$out/$mode-benchmark-$bench.json" > "$out/$mode-benchmark-$bench.log" 2>&1 &
		fi
		app_pid=$!
		present "$out/$mode-benchmark-$bench.log"
		run busctl call /desktop/wm/0 List > "$out/$mode-benchmark-$bench-windows.json"
		run screenshot "$out/$mode-benchmark-$bench.png"
		if [ "$still" = 1 ];then
			kill -TERM "$app_pid" || fail
			wait "$app_pid" || true
		else
			wait "$app_pid" || fail
		fi
		app_pid=
		run busctl call /kernel/window/0 Gfx2dInfo '{"profile":true}' > "$out/$mode-benchmark-$bench-profile.json"
		evidence "$out/$mode-benchmark-$bench.log" "$out/$mode-benchmark-$bench.json" \
			"$out/$mode-benchmark-$bench-windows.json" "$out/$mode-benchmark-$bench-profile.json"
	done
}

run mkdir -p "$out"
printf '%s\n' "$$" > "$out/runner.pid" || fail
run hostname
run cat /proc/cmdline > "$out/cmdline.txt"
run busctl call /kernel/window/0 Gfx2dInfo > "$out/engines.txt"
run esysctl stop desktop-session
session_stopped=0
for tries in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20;do
	if [ "$session_stopped" = 0 ];then
		if pidof desktop-session >/dev/null;then
			run sleep 1
		else
			session_stopped=1
		fi
	fi
done
if pidof desktop-session >/dev/null;then fail;fi
export AUX_LV_GFX2D_STATS=1 AUX_LV_GFX2D_INVENTORY=1
for mode in $modes;do
	if [ "$mode" = gpu ];then unset AUX_LV_GFX2D;else export AUX_LV_GFX2D=0;fi
	desktop-session --bootmenu > "$out/$mode-session.log" 2>&1 &
	session_pid=$!
	desktop
	run kill -0 "$session_pid"
	run screenshot "$out/$mode-shell.png"
	scene settings settings
	scene files file-manager /
	scene touch touch-test
	benchmark
	if [ "$mode" = gpu ] && [ "$soak" = 1 ];then
		run date > "$out/animation-start.txt"
		run cat /proc/uptime > "$out/animation-start-uptime.txt"
		lvgl-benchmark --repeat 9 --json "$out/gpu-animation.json" > "$out/gpu-animation.log" 2>&1 &
		app_pid=$!
		present "$out/gpu-animation.log"
		run screenshot "$out/animation-first.png"
		for sample in 1 2 3 4 5 6 7 8 9 10;do
			run sleep 60
			run kill -0 "$app_pid"
			run cat /proc/uptime > "$out/animation-$sample-uptime.txt"
			run busctl call /desktop/wm/0 List > "$out/animation-$sample-windows.json"
			run screenshot "$out/animation-$sample.png"
		done
		wait "$app_pid" || fail
		app_pid=
		run date > "$out/animation-end.txt"
		run cat /proc/uptime > "$out/animation-end-uptime.txt"
		run screenshot "$out/animation-last.png"
	fi
	kill -TERM "$session_pid" || fail
	wait "$session_pid" || true
	session_pid=
	evidence "$out/$mode-session.log" "$out/$mode-desktop.json"
done
run dmesg > "$out/dmesg.txt"
evidence "$out/cmdline.txt" "$out/engines.txt" "$out/dmesg.txt"
printf 'LVGL_SCENES_DONE\n'
