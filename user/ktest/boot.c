/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A test boot: the kernel asks for a test on its command line, esysmgr
 * starts the ktest group in place of its own services, and the ktest-run
 * unit runs "ktest --boot", which runs that test here. KTEST_MODE names it
 * (--test, --network-test, ...) and KTEST_ARG holds what came with it;
 * ktest's exit status is the test's, and esysmgr ends with it.
 */

#include<tests/wait.h>
#include<errno.h>
#include<fcntl.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<net/if.h>
#include<sys/wait.h>
#include<ipcbus.h>

extern char**environ;

static int child_status(int status){
	if(WIFEXITED(status))return WEXITSTATUS(status);
	if(WIFSIGNALED(status))return 128+WTERMSIG(status);
	return 1;
}

static int run(const char*path,char*const argv[]){
	int status;
	pid_t pid,child=fork();
	if(child<0){
		printf("ktest boot: fork: %s\n",strerror(errno));
		return 1;
	}
	if(child==0){
		execve(path,argv,environ);
		printf("ktest boot: exec %s: %s\n",path,strerror(errno));
		exit(127);
	}
	do pid=waitpid(child,&status,0);while(pid<0&&errno==EINTR);
	if(pid<0){
		printf("ktest boot: waitpid: %s\n",strerror(errno));
		return 1;
	}
	return child_status(status);
}

static int write_text(const char*path,const char*text){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);
	size_t length=strlen(text),done=0;
	if(fd<0)return -1;
	while(done<length){
		ssize_t written=write(fd,text+done,length-done);
		if(written<0){
			if(errno==EINTR)continue;
			close(fd);
			return -1;
		}
		done+=(size_t)written;
	}
	return close(fd);
}

static const char ntp_service_script[]=
	"#!/bin/sh\n"
	"esysctl stop netd >/dev/null 2>&1 || true\n"
	"sleep 1\n"
	"busctl serve /system/network State "
		"'{\"online4\":true,\"online6\":false}' "
		">/tmp/network-fake.log 2>&1 &\n"
	"fake=$!\n"
	"sleep 1\n"
	"esysctl stop ntpd >/dev/null 2>&1 || true\n"
	"printf '7 MD5 auxiliary-ntp\\n' >/tmp/ntp.keys || exit 32\n"
	"ntpd -n -l -w -k /tmp/ntp.keys >/tmp/ntp-server.log 2>&1 &\n"
	"server=$!\n"
	"sleep 1\n"
	"ntpd -q -w -k /tmp/ntp.keys -p keyno:7:127.0.0.1 "
		">/tmp/ntp-client.log 2>&1; rc=$?\n"
	"[ $rc -eq 0 ] || { cat /tmp/ntp-client.log; exit 33; }\n"
	"grep -F 'reply from 127.0.0.1' /tmp/ntp-client.log >/dev/null || exit 34\n"
	"echo 'network NTP authentication test passed'\n"
	"ntpd --service -k /tmp/ntp.keys -p keyno:7:127.0.0.1 "
		">/tmp/ntp-service.log 2>&1 &\n"
	"service=$!\n"
	"i=0; status=1\n"
	"while [ $i -lt 50 ]; do\n"
	"  if busctl --json get /system/time State 2>/dev/null | "
		"grep -F '\"state\":\"unverified\"' >/dev/null; then\n"
	"    status=0; break\n"
	"  fi\n"
	"  sleep 0.1; i=$((i+1))\n"
	"done\n"
	"busctl --json get /system/time State 2>/dev/null | "
		"grep -F '\"synchronized\":false' >/dev/null || status=2\n"
	"busctl --json get /system/time State 2>/dev/null | "
		"grep -F '\"verified\":false' >/dev/null || status=2\n"
	"[ $status -eq 0 ] || { cat /tmp/ntp-service.log; "
		"busctl --json get /system/time State; "
		"busctl --json get /system/network State; "
		"cat /tmp/network-fake.log; }\n"
	"kill $service $server $fake >/dev/null 2>&1 || true\n"
	"wait $service 2>/dev/null; wait $server 2>/dev/null; wait $fake 2>/dev/null\n"
	"[ $status -eq 0 ] || exit 41\n"
	"echo 'network NTP service test passed'\n";

static void on_network(int bus,int sub,const ipcbus_message*msg,void*ud){
	(void)bus;(void)sub;(void)msg;(void)ud;
}

// Network fixtures start after the manager reports usable IPv4 connectivity.
static void wait_network(void){
	ipcbus_result res={0};
	int bus=ipcbus_create(),sub=-1;
	bool online=false;
	if(bus<0)return;
	sub=ipcbus_subscribe(bus,"/system/network","Events",on_network,NULL);
	if(sub<0)goto out;
	for(;;){
		res=(ipcbus_result){0};
		if(ipcbus_read_property(bus,"/system/network","State",&res)>=0){
			ipcbus_view_bool(ipcbus_view_get(res.value,"online4"),&online);
			ipcbus_result_release(bus,&res);
		}
		if(online)break;
		if(ipcbus_poll(bus,100)<0&&errno!=EINTR)break;
	}
out:
	if(sub>=0)ipcbus_close(sub);
	ipcbus_destroy(bus);
}

static char*const network_argv[]={
	"/bin/sh","-c",
	"/bin/ktest --network || exit 9; "
	"for cmd in arp arping ftpget ftpput ifconfig ip iw nc netcat netstat "
		"nslookup ntpd ping pscan route telnet telnetd tftp wget whois; do "
		"$cmd --help >/tmp/network-help 2>&1 || exit 35; "
		"grep -F 'Usage:' /tmp/network-help >/dev/null || exit 36; done; "
	"/bin/sh /tmp/ntp-service-test.sh || exit 41; "
	"ip link set dev eth0 up || exit 10; "
	"ip address add 10.0.2.15/24 dev eth0 2>/dev/null || "
		"ip a show dev eth0 | grep -F 'inet 10.0.2.15/24 ' >/dev/null || "
		"exit 11; "
	"ip a show dev eth0 || exit 30; "
	"ip l show dev eth0 || exit 31; "
	"ip route show >/dev/null || exit 12; "
	"ip route list dev eth0 >/dev/null || exit 13; "
	"ip route show default >/dev/null || exit 14; "
	"ip route get to 10.0.2.2 >/dev/null || exit 15; "
	"ip route add 198.51.100.0/24 via 10.0.2.2 metric 77 || exit 16; "
	"ip route show 198.51.100.0/24 >/dev/null || exit 17; "
	"ip route del 198.51.100.0/24 via 10.0.2.2 metric 77 || exit 18; "
	"ip -6 address add fd00::15/64 dev eth0 2>/dev/null || "
		"ip -6 address show dev eth0 | grep -F 'inet6 fd00::15/64' "
		">/dev/null || exit 60; "
	"ip -6 address show dev eth0 | grep -F 'inet6 fd00::15/64' "
		">/dev/null || exit 61; "
		"arping -c 4 -w 10 -I eth0 10.0.2.2 || exit 19; "
		"ping -c 4 -W 3 -I eth0 10.0.2.2 || exit 20; "
		"/bin/ktest --network-external || exit 21; "
		"wget -q -O /tmp/network-host-epoch "
			"http://10.0.2.2:19092/host-epoch || exit 62; "
		"read host_epoch </tmp/network-host-epoch || exit 63; "
		"guest_epoch=$(date -u +%s) || exit 64; "
		"delta=$((guest_epoch-host_epoch)); "
		"echo \"network guest clock: $guest_epoch\"; "
		"[ \"$delta\" -ge -600 ]&&[ \"$delta\" -le 600 ]|| exit 65; "
		"wget -q --spider https://10.0.2.2:19093/payload "
			">/dev/null 2>&1 && exit 22; "
		"wget -q -O /tmp/network-ca.pem "
			"http://10.0.2.2:19092/ca.pem || exit 23; "
		"wget -q --ca-certificate /tmp/network-ca.pem "
			"-O /tmp/network-https.out "
			"http://10.0.2.2:19092/redirect || exit 24; "
		"grep -Fx 'AuxiliaryOS HTTPS regression payload' "
			"/tmp/network-https.out >/dev/null || exit 25; "
		"wget -q --ca-certificate /tmp/network-ca.pem --spider "
			"https://10.0.2.2:19093/payload || exit 26; "
		"echo 'network HTTPS test passed'; "
		"iperf3 -c 10.0.2.2 -p 19094 -t 1 -P 2 -C reno "
			"--connect-timeout 3000 --json >/tmp/iperf-tcp.json || exit 27; "
		"iperf3 -c 10.0.2.2 -p 19094 -t 1 -P 2 -R "
			"--connect-timeout 3000 --json >/tmp/iperf-reverse.json || exit 28; "
		"iperf3 -c 10.0.2.2 -p 19094 -u -b 2M -l 1200 -t 1 "
			"--connect-timeout 3000 --json >/tmp/iperf-udp.json || exit 29; "
		"echo 'network iperf3 test passed'; "
		"wget -q -O /tmp/iperf-public.pem "
			"http://10.0.2.2:19092/iperf-public.pem || exit 37; "
		"export IPERF3_PASSWORD=auxiliary-network-test; "
		"iperf3 -c 10.0.2.2 -p 19095 -t 1 "
			"--connect-timeout 3000 --username auxiliary "
			"--rsa-public-key-path /tmp/iperf-public.pem "
			"--json >/tmp/iperf-auth.json || exit 38; "
		"unset IPERF3_PASSWORD; "
		"grep -F '\"error\"' /tmp/iperf-auth.json >/dev/null && exit 39; "
		"echo 'network iperf3 authentication test passed'; "
		"echo 'network command test passed'",
	"network-test",NULL,
};

static char*const network_stress_argv[]={
	"/bin/sh","-c",
	"ip link set dev eth0 up || exit 40; "
	"ip address add 10.0.2.15/24 dev eth0 2>/dev/null || "
		"ip a show dev eth0 | grep -F 'inet 10.0.2.15/24 ' >/dev/null || "
		"exit 41; "
	"echo 'network iperf3 single-stream start'; "
	"iperf3 -c 10.0.2.2 -p 19094 -t 10 -P 1 "
		"--connect-timeout 10000 || exit 42; "
	"echo 'network iperf3 single-stream passed'; "
	"echo 'network iperf3 multi-stream start'; "
	"iperf3 -c 10.0.2.2 -p 19094 -t 15 -P 16 "
		"--connect-timeout 10000 || exit 43; "
	"iperf3 -c 10.0.2.2 -p 19094 -t 15 -P 16 -R "
		"--connect-timeout 10000 || exit 44; "
	"iperf3 -c 10.0.2.2 -p 19094 -t 10 -P 8 --bidir "
		"--connect-timeout 10000 || exit 45; "
	"echo 'network iperf3 multi-stream passed'; "
	"echo 'network iperf3 mass-512 start'; "
	"rm -f /tmp/iperf-m0.rc /tmp/iperf-m1.rc /tmp/iperf-m2.rc /tmp/iperf-m3.rc; "
	"sh -c 'iperf3 -c 10.0.2.2 -p 19096 -t 12 -P 128 "
		"--connect-timeout 30000; echo $? >/tmp/iperf-m0.rc' & "
	"sh -c 'iperf3 -c 10.0.2.2 -p 19097 -t 12 -P 128 "
		"--connect-timeout 30000; echo $? >/tmp/iperf-m1.rc' & "
	"sh -c 'iperf3 -c 10.0.2.2 -p 19098 -t 12 -P 128 "
		"--connect-timeout 30000; echo $? >/tmp/iperf-m2.rc' & "
	"sh -c 'iperf3 -c 10.0.2.2 -p 19099 -t 12 -P 128 "
		"--connect-timeout 30000; echo $? >/tmp/iperf-m3.rc' & "
	"wait; "
	"grep -qx 0 /tmp/iperf-m0.rc || exit 46; "
	"grep -qx 0 /tmp/iperf-m1.rc || exit 46; "
	"grep -qx 0 /tmp/iperf-m2.rc || exit 46; "
	"grep -qx 0 /tmp/iperf-m3.rc || exit 46; "
	"sleep 2; "
	"iperf3 -c 10.0.2.2 -p 19096 -t 8 -P 128 -R "
		"--connect-timeout 30000 || exit 47; "
	"iperf3 -c 10.0.2.2 -p 19097 -t 8 -P 128 -R "
		"--connect-timeout 30000 || exit 47; "
	"iperf3 -c 10.0.2.2 -p 19098 -t 8 -P 128 -R "
		"--connect-timeout 30000 || exit 47; "
	"iperf3 -c 10.0.2.2 -p 19099 -t 8 -P 128 -R "
		"--connect-timeout 30000 || exit 47; "
	"echo 'network iperf3 mass-512 passed'; "
	"echo 'network tcp-mass-stress start'; "
	"tcp-mass-stress || exit 49; "
	"echo 'network tcp-mass-stress passed'; "
	"iperf3 -c 10.0.2.2 -p 19094 -u -b 10M -P 8 -l 1200 -t 10 "
		"--connect-timeout 10000 || exit 48; "
	"echo 'network iperf3 stress test passed'",
	"network-stress-test",NULL,
};

static char*const network_peer_server_argv[]={
	"/bin/sh","-c",
	"ip link set dev eth0 up || exit 50; "
	"ip address add 10.99.0.1/24 dev eth0 2>/dev/null || "
		"ip a show dev eth0 | grep -F 'inet 10.99.0.1/24 ' >/dev/null || "
		"exit 51; "
	"iperf3 -s -p 5201 --forceflush >/tmp/iperf-s5201.log 2>&1 & "
	"iperf3 -s -p 5202 --forceflush >/tmp/iperf-s5202.log 2>&1 & "
	"iperf3 -s -p 5203 --forceflush >/tmp/iperf-s5203.log 2>&1 & "
	"iperf3 -s -p 5204 --forceflush >/tmp/iperf-s5204.log 2>&1 & "
	"sleep 1; "
	"echo 'network peer server ready'; "
	"while true; do sleep 3600; done",
	"network-peer-server",NULL,
};

static char*const network_peer_client_argv[]={
	"/bin/sh","-c",
	"ip link set dev eth0 up || exit 52; "
	"ip address add 10.99.0.2/24 dev eth0 2>/dev/null || "
		"ip a show dev eth0 | grep -F 'inet 10.99.0.2/24 ' >/dev/null || "
		"exit 53; "
	"ready=0; "
	"for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 "
		"21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 "
		"41 42 43 44 45 46 47 48 49 50 51 52 53 54 55 56 57 58 59 60; do "
		"ping -c 1 -W 1 -I eth0 10.99.0.1 >/dev/null 2>&1 && ready=1 && break; "
		"sleep 1; "
	"done; "
	"[ \"$ready\" = 1 ] || exit 54; "
	"echo 'network peer link ready'; "
	"echo 'network peer iperf3 single-stream start'; "
	"iperf3 -c 10.99.0.1 -p 5201 -t 8 -P 1 "
		"--connect-timeout 15000 || exit 55; "
	"echo 'network peer iperf3 single-stream passed'; "
	"echo 'network peer iperf3 multi-stream start'; "
	"iperf3 -c 10.99.0.1 -p 5201 -t 10 -P 16 "
		"--connect-timeout 15000 || exit 56; "
	"iperf3 -c 10.99.0.1 -p 5201 -t 10 -P 16 -R "
		"--connect-timeout 15000 || exit 57; "
	"iperf3 -c 10.99.0.1 -p 5201 -t 8 -P 8 --bidir "
		"--connect-timeout 15000 || exit 58; "
	"echo 'network peer iperf3 multi-stream passed'; "
	"echo 'network peer iperf3 mass-512 start'; "
	"rm -f /tmp/iperf-m0.rc /tmp/iperf-m1.rc /tmp/iperf-m2.rc /tmp/iperf-m3.rc; "
	"sh -c 'iperf3 -c 10.99.0.1 -p 5201 -t 10 -P 128 "
		"--connect-timeout 30000; echo $? >/tmp/iperf-m0.rc' & "
	"sh -c 'iperf3 -c 10.99.0.1 -p 5202 -t 10 -P 128 "
		"--connect-timeout 30000; echo $? >/tmp/iperf-m1.rc' & "
	"sh -c 'iperf3 -c 10.99.0.1 -p 5203 -t 10 -P 128 "
		"--connect-timeout 30000; echo $? >/tmp/iperf-m2.rc' & "
	"sh -c 'iperf3 -c 10.99.0.1 -p 5204 -t 10 -P 128 "
		"--connect-timeout 30000; echo $? >/tmp/iperf-m3.rc' & "
	"wait; "
	"grep -qx 0 /tmp/iperf-m0.rc || exit 59; "
	"grep -qx 0 /tmp/iperf-m1.rc || exit 59; "
	"grep -qx 0 /tmp/iperf-m2.rc || exit 59; "
	"grep -qx 0 /tmp/iperf-m3.rc || exit 59; "
	"echo 'network peer iperf3 mass-512 passed'; "
	"iperf3 -c 10.99.0.1 -p 5201 -u -b 10M -P 8 -l 1200 -t 8 "
		"--connect-timeout 15000 || exit 60; "
	"echo 'network peer client stress passed'",
	"network-peer-client",NULL,
};

static char*const desktop_smoke_argv[]={
	"/bin/sh","-c",
	"echo 'desktop smoke begin'; "
	"busctl call /kernel/window Outputs && ls -l /dev/fb0 2>&1 || exit 70; "
	"echo 'desktop smoke window0 ready'; "
	"/bin/window-manager --display 0 --mode desktop --once || exit 74; "
	"echo 'desktop smoke window-manager once passed'; "
	"/bin/window-manager --display 0 --mode mobile --nav gestures --once || exit 76; "
	"echo 'desktop smoke window-manager mobile once passed'; "
	"esysctl start desktop-smoke-assistive || { echo DESKTOP_SMOKE_ASSISTIVE_START_FAILED; "
		"esysctl status desktop-smoke-assistive; exit 73; }; "
	"assistive_ok=1; "
	"for i in $(seq 1 100); do "
		"status=$(esysctl status desktop-smoke-assistive 2>/dev/null) || exit 73; "
		"echo \"$status\" | grep -F 'status: stopped (success)' >/dev/null && { assistive_ok=0; break; }; "
		"echo \"$status\" | grep -F 'status: stopped (failed)' >/dev/null && break; "
		"sleep 0.1; "
	"done; "
	"[ \"$assistive_ok\" = 0 ] || exit 73; "
	"echo 'desktop smoke assistive once passed'; "
	"esysctl start desktop-session || { echo DESKTOP_SMOKE_SESSION_START_FAILED; "
		"esysctl status desktop-session; exit 87; }; "
	"busctl --timeout 15000 wait /desktop/session Continue || exit 87; "
	"busctl call /desktop/session Continue || exit 87; "
	"supervised=0; "
	"for i in $(seq 1 80); do "
		"if busctl --json get /desktop/session DesktopShown 2>/dev/null | grep -F '\"value\":1' >/dev/null; then supervised=1; break; fi; "
		"sleep 0.2; "
	"done; "
	"[ \"$supervised\" = 1 ] || { echo DESKTOP_SMOKE_SUPERVISOR_SHELL_MISSING; exit 87; }; "
	"esysctl stop desktop-session || exit 87; "
	"for i in $(seq 1 50); do "
		"busctl --timeout 100 get /desktop/wm/0 Scene >/dev/null 2>&1 || break; sleep 0.2; "
	"done; "
	"busctl --timeout 100 get /desktop/wm/0 Scene >/dev/null 2>&1 && exit 87; "
	"echo DESKTOP_SMOKE_SUPERVISOR_OK; "
	"run_shell_smoke(){ esysctl start \"$1\" || return 1; sleep 2; }; "
	"run_shell_smoke handheld-shell-smoke-desktop || exit 71; "
	"run_shell_smoke handheld-shell-smoke-mobile || exit 75; "
	"run_shell_smoke handheld-shell-smoke-mobile || exit 77; "
	"esysctl stop handheld-shell-smoke-wm || exit 85; "
	"for i in $(seq 1 150); do pidof window-manager >/dev/null 2>&1 || break; sleep 0.2; done; "
	"pidof window-manager >/dev/null 2>&1 && exit 85; "
	"esysctl start handheld-shell-smoke-handheld || exit 85; "
	"handheld_seen=0; "
	"for i in $(seq 1 150); do if pidof desktop-session >/dev/null 2>&1; then handheld_seen=1; break; fi; sleep 0.2; done; "
	"[ \"$handheld_seen\" = 1 ] || exit 85; "
	"for i in $(seq 1 300); do pidof desktop-session >/dev/null 2>&1 || break; sleep 0.2; done; "
	"pidof desktop-session >/dev/null 2>&1 && exit 85; "
	"esysctl start handheld-shell-smoke-wm || exit 85; "
	"busctl --timeout 30000 wait /desktop/wm/0 Screenshot || exit 85; "
	"/bin/calculator >/dev/null 2>&1 & p=$!; "
	"/bin/ktests desktop-smoke-authorization \"$p\" || { "
		"kill $p 2>/dev/null; wait $p 2>/dev/null; exit 86; }; "
	"kill $p; wait $p; "
	"esysctl stop handheld-shell-smoke-wm >/dev/null 2>&1 || true; "
	"/bin/settings --display 0 --once || exit 78; "
	"echo 'desktop smoke settings once passed'; "
	"/bin/text-editor --display 0 --once || exit 79; "
	"echo 'desktop smoke text-editor once passed'; "
	"/bin/calculator --display 0 --once || exit 72; "
	"echo 'desktop smoke calculator once passed'; "
	"/bin/abootimg --display 0 --once || exit 80; "
	"echo 'desktop smoke abootimg once passed'; "
	"/bin/acpi --display 0 --once || exit 81; "
	"echo 'desktop smoke acpi once passed'; "
	"/bin/boot-linux --display 0 --once || exit 82; "
	"echo 'desktop smoke boot-linux once passed'; "
	"/bin/clipboard --display 0 --once || exit 83; "
	"echo 'desktop smoke clipboard once passed'; "
	"/bin/pointer-test --display 0 --once || exit 84; "
	"echo 'desktop smoke pointer-test once passed'; "
	"/bin/uefi-dxe-load --display 0 --once || exit 90; "
	"echo 'desktop smoke uefi-dxe-load once passed'; "
	"logger -t desktop-smoke 'system log viewer test' || exit 79; "
	"sleep 0.1; logctl -t desktop-smoke | grep -F 'system log viewer test' >/dev/null || exit 79; "
	"log-viewer --once || exit 79; "
	"echo 'desktop smoke log-viewer once passed'; "
	"echo DESKTOP_SMOKE_OK",
	"desktop-smoke",NULL,
};

static char*const bootlogo_handoff_argv[]={
	"/bin/sh","-c",
	"echo 'bootlogo handoff begin'; "
	"/bin/window-manager --display 0 --mode desktop >/tmp/bootlogo-wm.log 2>&1 & "
	"wm_pid=$!; sleep 1; "
	"/bin/desktop-shell --display 0 --mode desktop --once || exit 71; "
	"kill $wm_pid >/dev/null 2>&1; wait $wm_pid >/dev/null 2>&1; "
	"echo BOOTLOGO_HANDOFF_OK",
	"bootlogo-handoff",NULL,
};

static char*const desktop_shell_input_argv[]={
	"/bin/sh","-c",
		"dump_desktop_session(){ echo DESKTOP_SHELL_INPUT_START_FAILED; "
			"esysctl status desktop-session; "
			"logctl -l 7 -u desktop-session 2>/dev/null || true; }; "
		"esysctl stop desktop-session >/dev/null 2>&1 || true; "
		"marker=/run/desktop-session-shell-input; rm -f \"$marker\"; "
		"touch \"$marker\" || exit 1; "
		"esysctl start desktop-session || { dump_desktop_session; rm -f \"$marker\"; exit 1; }; "
		"for i in $(seq 1 100); do "
			"logctl -l 7 -u desktop-session 2>/dev/null | "
				"grep -F 'DESKTOP_SHELL_INPUT_OK' >/dev/null && { rm -f \"$marker\"; exit 0; }; "
			"status=$(esysctl status desktop-session 2>/dev/null) || { dump_desktop_session; rm -f \"$marker\"; exit 1; }; "
		"echo \"$status\" | grep -F 'status: stopped (success)' >/dev/null && { "
			"logctl -l 7 -u desktop-session 2>/dev/null | "
				"grep -F 'DESKTOP_SHELL_INPUT_OK' >/dev/null; result=$?; "
			"rm -f \"$marker\"; exit $result; "
		"}; "
		"echo \"$status\" | grep -F 'status: stopped (failed)' >/dev/null && { "
			"logctl -l 7 -u desktop-session 2>/dev/null | "
				"grep -F 'DESKTOP_SHELL_INPUT_OK' >/dev/null && { rm -f \"$marker\"; exit 0; }; "
			"rm -f \"$marker\"; exit 1; "
		"}; "
			"sleep 0.1; "
		"done; dump_desktop_session; rm -f \"$marker\"; exit 1",
	NULL,
};

static char*const desktop_pressure_argv[]={
	"/bin/sh","-c",
	"echo 'desktop pressure begin'; "
	"/bin/window-manager --display 0 --mode desktop >/dev/console 2>&1 & "
	"wm_pid=$!; sleep 1; "
	"/bin/desktop-shell --display 0 --mode desktop >/dev/console 2>&1 & "
	"shell_pid=$!; sleep 1; "
	"for round in 1 2 3 4 5 6 7 8; do "
		"echo desktop pressure round $round; "
		"/bin/settings --display 0 --once >/dev/console 2>&1 & p1=$!; "
		"/bin/settings --display 0 --once >/dev/console 2>&1 & p2=$!; "
		"/bin/settings --display 0 --once >/dev/console 2>&1 & p3=$!; "
		"/bin/settings --display 0 --once >/dev/console 2>&1 & p4=$!; "
		"/bin/settings --display 0 --once >/dev/console 2>&1 & p5=$!; "
		"/bin/settings --display 0 --once >/dev/console 2>&1 & p6=$!; "
		"/bin/settings --display 0 --once >/dev/console 2>&1 & p7=$!; "
		"/bin/settings --display 0 --once >/dev/console 2>&1 & p8=$!; "
		"for pid in $p1 $p2 $p3 $p4 $p5 $p6 $p7 $p8; do "
			"wait $pid; status=$?; "
			"if [ $status -ne 0 ]; then "
				"echo desktop pressure settings pid $pid exited $status; "
				"exit 81; "
			"fi; "
		"done; "
	"done; "
	"/bin/kill -0 $wm_pid >/dev/null 2>&1 || exit 82; "
	"/bin/kill -0 $shell_pid >/dev/null 2>&1 || exit 83; "
	"kill $shell_pid $wm_pid >/dev/null 2>&1; "
	"wait $shell_pid >/dev/null 2>&1; wait $wm_pid >/dev/null 2>&1; "
	"echo DESKTOP_PRESSURE_OK",
	"desktop-pressure",NULL,
};

static char*const desktop_startup_argv[]={
	"/bin/sh","-c",
	"echo 'desktop startup begin'; "
	/* Asked for before any desktop exists, the keyboard service must wait for the window manager. */
	"esysctl start emulated-input || exit 91; "
	"esysctl status emulated-input | grep -q start-waiting || { echo DESKTOP_STARTUP_EARLY_WINDOW; exit 92; }; "
	"echo DESKTOP_STARTUP_HELD; "
	"esysctl start desktop-session || exit 93; "
	"busctl --timeout 60000 wait /desktop/wm/0/ready State || { echo DESKTOP_STARTUP_NO_READY; exit 94; }; "
	"wm_pid=$(pidof window-manager); "
	"echo DESKTOP_STARTUP_READY; "
	"busctl --timeout 60000 wait /system/emulated-input Gesture || { echo DESKTOP_STARTUP_NO_SERVICE; exit 95; }; "
	"echo DESKTOP_STARTUP_SERVICE; "
	/* Neither exits and starts again because the other showed a window while it was starting. */
	"sleep 6; "
	"[ \"$(pidof window-manager)\" = \"$wm_pid\" ] || { echo DESKTOP_STARTUP_WM_RESTARTED; exit 96; }; "
	"pidof emulated-input >/dev/null || { echo DESKTOP_STARTUP_SERVICE_GONE; exit 97; }; "
	"echo DESKTOP_STARTUP_OK",
	"desktop-startup",NULL,
};

static char*const package_test_argv[]={
	"/bin/sh","-c",
	"echo 'pkgd selftest start'; "
	"pkgd-selftest || exit 85; "
	"echo 'pkgd selftest passed'; "
	"esysctl start desktop-session || exit 84; "
	"{ busctl --timeout 30000 wait /desktop/session Continue || exit 84; "
	"busctl call /desktop/session Continue || exit 84; "
	"busctl --timeout 30000 wait /desktop/wm/0 AttachShell || exit 84; "
	"busctl --timeout 30000 wait /system/portal List || exit 84; }; "
	"pkgd-selftest --window-acl || exit 91; "
	"pkgd-selftest --boot; service_status=$?; "
	"/bin/sh /tests/extpkg/apphost-lifecycle.sh || exit 90; "
	"test $service_status -eq 0 || exit 86; "
	"pkg install /tests/extpkg/fixtures/hello-world.zip || exit 87; "
	"pkg list | grep -q '^hello-world' || exit 88; "
	"pkgd pkg launch hello-world hello-world.main || exit 89; "
	"echo 'hello-world package launched'; "
	"pkg install /tests/extpkg/fixtures/2048.zip || exit 90; "
	"pkg list | grep -q '^game-2048' || exit 91; "
	"pkgd pkg launch game-2048 game-2048.main || exit 92; "
	"i=0; while [ \"$i\" -lt 30 ];do "
		"logctl -l 7 -t apphost 2>/dev/null | grep -q 'activity=game-2048 event=first-present' && break; "
		"i=$((i+1)); sleep 1; "
	"done; "
	"test \"$i\" -lt 30 || { logctl -l 7 -t apphost >/dev/console 2>/dev/null || true; exit 93; }; "
	"echo 'game-2048 package launched'; "
	"esysctl stop desktop-session >/dev/null 2>&1 || true; "
	"echo 'PACKAGE_TEST_OK'",
	"package-test",NULL,
};

/*
 * The Telegram Bot package against a mock API server. The kernel command
 * line carries the port, the token and what the status has to say, as
 * PORT:TOKEN:EXPECTED, and the package has to reach the server, answer
 * with its status and stop there.
 */
static char*const telegram_bot_argv[]={
	"/bin/sh","-c",
	"echo 'telegram bot test start'; "
	"port=$(echo $KTEST_ARG | cut -d: -f1) || exit 80; "
	"token=$(echo $KTEST_ARG | cut -d: -f2) || exit 81; "
	"expected=$(echo $KTEST_ARG | cut -d: -f3) || exit 82; "
	"[ -n \"$port\" ] || exit 83; "
	"[ -n \"$token\" ] || exit 84; "
	"[ -n \"$expected\" ] || exit 85; "
	"ip link set dev eth0 up || exit 86; "
	"ip address add 10.0.2.15/24 dev eth0 2>/dev/null || "
		"ip a show dev eth0 | grep -F 'inet 10.0.2.15/24 ' >/dev/null || exit 87; "
	"ip route get to 10.0.2.2 >/dev/null || exit 88; "
	"/bin/window-manager --display 0 --mode desktop >/dev/console 2>&1 & "
	"wm_pid=$!; "
	"{ busctl --timeout 30000 wait /desktop/wm/0 Workarea || exit 89; "
	"/bin/desktop-shell --display 0 --mode desktop >/dev/console 2>&1 & "
	"shell_pid=$!; "
	"busctl --timeout 30000 wait /system/portal List || exit 89; }; "
	"pkgd-selftest --trust || exit 90; "
	"pkg install /tests/extpkg/fixtures/telegram-bot.zip || exit 91; "
	"pkg list | grep -q '^telegram-bot' || exit 92; "
	"i=0; while [ $i -lt 30 ]; do "
		"confctl --ns security/pkgd set /net-allow/10.0.2.2 1 >/dev/null 2>&1 && break; "
		"i=$((i + 1)); sleep 1; "
	"done; "
	"confctl --ns security/pkgd list /net-allow | grep -q '10.0.2.2' || exit 93; "
	"confctl --ns security/pkgd set /grants/telegram-bot/aux.permission.network true"
		" >/dev/null 2>&1 || exit 93; "
	"confctl --ns app/telegram-bot set /token $token || exit 94; "
	"confctl --ns app/telegram-bot set /server http://10.0.2.2:$port || exit 95; "
	"pkg launch telegram-bot telegram-bot.main || exit 96; "
	"i=0; status=''; "
	"while [ $i -lt 60 ]; do "
		"status=$(confctl --json --ns app/telegram-bot get /status 2>/dev/null); "
		"[ -n \"$status\" ] && break; "
		"i=$((i + 1)); sleep 1; "
	"done; "
	"echo \"TELEGRAM_STATUS: $status\"; "
	"[ -n \"$status\" ] || exit 97; "
	"echo \"$status\" | grep -q -F \"$expected\" || exit 98; "
	"kill $shell_pid $wm_pid >/dev/null 2>&1; "
	"wait $shell_pid >/dev/null 2>&1; wait $wm_pid >/dev/null 2>&1; "
	"echo 'telegram bot test passed'; "
	"echo TELEGRAM_BOT_OK",
	"telegram-bot",NULL,
};

/*
 * The security of the Telegram Bot package against the mock servers. The
 * kernel command line carries the ports of the three servers as
 * EDGE,TLS,TLSBAD, and the package has to reach the one the system allows
 * and to be refused by the sandbox everywhere else. The package without
 * the permission has to be refused everywhere.
 */
static char*const telegram_security_argv[]={
	"/bin/sh","-c",
	"echo 'telegram security test start'; "
	"edge=$(echo $KTEST_ARG | cut -d, -f1) || exit 80; "
	"tls=$(echo $KTEST_ARG | cut -d, -f2) || exit 81; "
	"tlsbad=$(echo $KTEST_ARG | cut -d, -f3) || exit 82; "
	"[ -n \"$edge\" ] || exit 83; "
	"[ -n \"$tls\" ] || exit 84; "
	"[ -n \"$tlsbad\" ] || exit 85; "
	"ip link set dev eth0 up || exit 86; "
	"ip address add 10.0.2.15/24 dev eth0 2>/dev/null || "
		"ip a show dev eth0 | grep -F 'inet 10.0.2.15/24 ' >/dev/null || exit 87; "
	"/bin/window-manager --display 0 --mode desktop >/dev/console 2>&1 & "
	"wm_pid=$!; "
	"{ busctl --timeout 30000 wait /desktop/wm/0 Workarea || exit 88; "
	"/bin/desktop-shell --display 0 --mode desktop >/dev/console 2>&1 & "
	"shell_pid=$!; "
	"busctl --timeout 30000 wait /system/portal List || exit 88; }; "
	"pkgd-selftest --trust || exit 89; "
	"pkg install /tests/extpkg/fixtures/telegram-bot.zip || exit 90; "
	"pkg install /tests/extpkg/fixtures/telegram-bot-noperm.zip || exit 91; "
	"pkg install /tests/extpkg/fixtures/telegram-bot-nogrant.zip || exit 91; "
	"i=0; while [ $i -lt 30 ]; do "
		"confctl --ns security/pkgd set /net-allow/10.0.2.2 1 >/dev/null 2>&1 && break; "
		"i=$((i + 1)); sleep 1; "
	"done; "
	"confctl --ns security/pkgd list /net-allow | grep -q '10.0.2.2' || exit 92; "
	"confctl --ns security/pkgd set /grants/telegram-bot/aux.permission.network true"
		" >/dev/null 2>&1 || exit 92; "
	"cat /etc/ssl/certs/ca-certificates.crt "
		"/tests/extpkg/fixtures/telegram-mock-tls.pem > /tmp/aux-trust.pem "
		"|| exit 93; "
	"rm /etc/ssl/certs/ca-certificates.crt || exit 94; "
	"cp /tmp/aux-trust.pem /etc/ssl/certs/ca-certificates.crt || exit 95; "
	"echo '10.99.0.9 private.test' > /etc/hosts || exit 96; "
	"echo '169.254.169.254 metadata.test' >> /etc/hosts || exit 96; "
	"echo '10.0.2.2 mock.test' >> /etc/hosts || exit 96; "
	"ports=\"{\\\"edge\\\":$edge,\\\"tls\\\":$tls,\\\"tlsbad\\\":$tlsbad}\"; "
	"confctl --ns app/telegram-bot set /ports \"$ports\" || exit 97; "
	"confctl --ns app/telegram-bot-noperm set /ports \"$ports\" || exit 98; "
	"confctl --ns app/telegram-bot-nogrant set /ports \"$ports\" || exit 98; "
	"pkg launch telegram-bot telegram-bot.main || exit 99; "
	"i=0; status=''; "
	"while [ $i -lt 60 ]; do "
		"status=$(confctl --json --ns app/telegram-bot get /status 2>/dev/null); "
		"[ -n \"$status\" ] && break; "
		"i=$((i + 1)); sleep 1; "
	"done; "
	/* The line is written in one piece, so a message of the kernel
	 * that arrives at the same time does not end up inside it. */
	"echo \"TELEGRAM_SECURITY: $status\n\"; "
	"[ -n \"$status\" ] || exit 100; "
	"pkg launch telegram-bot-noperm telegram-bot-noperm.main || exit 101; "
	"i=0; status=''; "
	"while [ $i -lt 60 ]; do "
		"status=$(confctl --json --ns app/telegram-bot-noperm get /status 2>/dev/null); "
		"[ -n \"$status\" ] && break; "
		"i=$((i + 1)); sleep 1; "
	"done; "
	/* The line is written in one piece, so a message of the kernel
	 * that arrives at the same time does not end up inside it. */
	"echo \"TELEGRAM_NOPERM: $status\n\"; "
	"[ -n \"$status\" ] || exit 102; "
	"pkg launch telegram-bot-nogrant telegram-bot-nogrant.main || exit 103; "
	"i=0; status=''; "
	"while [ $i -lt 60 ]; do "
		"status=$(confctl --json --ns app/telegram-bot-nogrant get /status 2>/dev/null); "
		"[ -n \"$status\" ] && break; "
		"i=$((i + 1)); sleep 1; "
	"done; "
	/* The line is written in one piece, so a message of the kernel
	 * that arrives at the same time does not end up inside it. */
	"echo \"TELEGRAM_NOGRANT: $status\n\"; "
	"[ -n \"$status\" ] || exit 104; "
	"kill $shell_pid $wm_pid >/dev/null 2>&1; "
	"wait $shell_pid >/dev/null 2>&1; wait $wm_pid >/dev/null 2>&1; "
	"echo 'telegram security test passed'; "
	"echo TELEGRAM_SECURITY_OK",
	"telegram-security",NULL,
};

/* The test the boot asked for, its exit status the test's: 2 when there is no such test. */
int ktest_boot(void){
	const char*mode=getenv("KTEST_MODE"),*arg=getenv("KTEST_ARG");
	if(arg&&!arg[0])arg=NULL;
	if(!mode){
		printf("ktest boot: KTEST_MODE does not say which test\n");
		return 2;
	}
	if(!strncmp(mode,"--network-",10))wait_network();
	if(!strcmp(mode,"--test")){
		if(arg&&!strcmp(arg,"applet:pkgd-selftest-broadcast")){
			char*const broadcast_argv[]={"/bin/pkgd-selftest","--broadcast",NULL};
			return run(broadcast_argv[0],broadcast_argv);
		}
		if(arg&&!strncmp(arg,"applet:",7)){
			char path[128];
			const char*name=arg+7;
			char*const argv[]={path,NULL};
			if(!*name||strspn(name,"abcdefghijklmnopqrstuvwxyz0123456789-")!=strlen(name)||
				snprintf(path,sizeof(path),"/bin/%s",name)>=(int)sizeof(path))return 2;
			return run(path,argv);
		}
		if(arg&&!strcmp(arg,"gui-uncached")){
			char*const argv[]={"/bin/gui-gfx2d-selftest","--uncached",NULL};
			return run(argv[0],argv);
		}
		if(arg&&!strcmp(arg,"portal")){
			char*const portal_argv[]={"/bin/portal-selftest",NULL};
			return run(portal_argv[0],portal_argv);
		}
		if(arg&&!strcmp(arg,"confd")){
			char*const confd_argv[]={"/bin/confd-selftest",NULL};
			return run(confd_argv[0],confd_argv);
		}
		if(arg&&!strcmp(arg,"confmgr")){
			char*const confmgr_argv[]={"/bin/confmgr-selftest","--bus",NULL};
			return run(confmgr_argv[0],confmgr_argv);
		}
		// some groups alone, when the kernel was told which
		char*const test_argv[]={"/bin/ktest",arg?"--only":NULL,(char*)arg,NULL};
		return run("/bin/ktest",test_argv);
	}
	if(!strcmp(mode,"--fork-stress")){
		char*const stress_argv[]={"/bin/ktest","--fork-stress",NULL};
		return run("/bin/ktest",stress_argv);
	}
	if(!strcmp(mode,"--ipcbus-bench")){
		char*const bench_argv[]={"/bin/ipcbus-bench",NULL};
		return run("/bin/ipcbus-bench",bench_argv);
	}
	if(!strcmp(mode,"--ipcbus-stress")){
		// how many seconds, when the kernel was told
		char*const stress_argv[]={"/bin/ipcbus-stress",(char*)arg,NULL};
		return run("/bin/ipcbus-stress",stress_argv);
	}
	if(!strcmp(mode,"--network-test")){
		if(write_text("/tmp/ntp-service-test.sh",ntp_service_script)<0){
			printf("ktest boot: write ntp script: %s\n",strerror(errno));
			return 2;
		}
		return run("/bin/sh",network_argv);
	}
	if(!strcmp(mode,"--network-stress-test"))return run("/bin/sh",network_stress_argv);
	if(!strcmp(mode,"--network-peer-server"))return run("/bin/sh",network_peer_server_argv);
	if(!strcmp(mode,"--network-peer-client"))return run("/bin/sh",network_peer_client_argv);
	if(!strcmp(mode,"--desktop-smoke"))return run("/bin/sh",desktop_smoke_argv);
	if(!strcmp(mode,"--bootlogo-handoff"))return run("/bin/sh",bootlogo_handoff_argv);
	if(!strcmp(mode,"--desktop-shell-input"))
		return run("/bin/sh",desktop_shell_input_argv);
	if(!strcmp(mode,"--desktop-pressure"))return run("/bin/sh",desktop_pressure_argv);
	if(!strcmp(mode,"--desktop-startup"))return run("/bin/sh",desktop_startup_argv);
	if(!strcmp(mode,"--package-test"))return run("/bin/sh",package_test_argv);
	if(!strcmp(mode,"--telegram-bot-test")){
		wait_network();
		return run("/bin/sh",telegram_bot_argv);
	}
	if(!strcmp(mode,"--telegram-bot-security-test")){
		wait_network();
		return run("/bin/sh",telegram_security_argv);
	}
	printf("ktest boot: no test %s\n",mode);
	return 2;
}
