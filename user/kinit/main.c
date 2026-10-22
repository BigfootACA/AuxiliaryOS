/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Minimal userspace init. It starts either the system shell or the dedicated
 * test program and remains responsible for reaping that child.
 */

#include"supervisor.h"
#include<errno.h>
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

static pid_t spawn(const char*path,char*const argv[]){
	pid_t child=fork();
	if(child<0)return -1;
	if(child==0){
		execve(path,argv,environ);
		printf("init: exec %s: %s\n",path,strerror(errno));
		exit(127);
	}
	return child;
}

// wait for child, reaping the orphans handed to init on the way
static int wait_child(pid_t child){
	int status;
	pid_t pid;
	do pid=waitpid(-1,&status,0);while((pid<0&&errno==EINTR)||(pid>0&&pid!=child));
	if(pid<0){
		printf("init: waitpid: %s\n",strerror(errno));
		return 1;
	}
	return child_status(status);
}

// a lease came: what the tests wait for to begin
static volatile bool leased;

static void on_dhcp(int bus,int sub,const ipcbus_message*msg,void*ud){
	const char*state=ipcbus_view_string(ipcbus_view_get(msg->value,"state"),NULL);
	(void)bus;(void)sub;(void)ud;
	if(msg->type==IPCBUS_MSG_EVENT&&state&&!strcmp(state,"bound"))leased=true;
}

/*
 * DHCP on every interface, which the kernel runs only where asked, and a
 * few seconds for a lease, as the tests this runs need an address and
 * were written for one there from boot.
 */
static void start_dhcp(void){
	struct if_nameindex*names=if_nameindex();
	ipcbus_result res={0};
	struct timespec start,now;
	int bus=ipcbus_create(),asked=0;
	if(bus<0||!names){
		if(bus>=0)ipcbus_destroy(bus);
		if(names)if_freenameindex(names);
		return;
	}
	// heard before it is asked, so a lease that comes at once is not missed
	(void)ipcbus_subscribe(bus,"/kernel/network","DhcpChanged",on_dhcp,NULL);
	for(struct if_nameindex*n=names;n->if_index;n++){
		ipcbus_value*args;
		if(!strcmp(n->if_name,"lo"))continue;
		args=ipcbus_value_map();
		ipcbus_value_set(args,"interface",ipcbus_value_string(n->if_name));
		res=(ipcbus_result){0};
		if(!ipcbus_call_method(bus,"/kernel/network","DhcpStart",args,&res)){
			asked++;
			ipcbus_result_release(bus,&res);
		}
		ipcbus_value_free(args);
	}
	if_freenameindex(names);
	clock_gettime(CLOCK_MONOTONIC,&start);
	for(now=start;asked&&!leased&&(now.tv_sec-start.tv_sec)*1000+(now.tv_nsec-start.tv_nsec)/1000000<5000;
		clock_gettime(CLOCK_MONOTONIC,&now))(void)ipcbus_poll(bus,100);
	ipcbus_destroy(bus);
}

static int run(const char*path,char*const argv[]){
	pid_t child=spawn(path,argv);
	if(child<0){
		printf("init: fork: %s\n",strerror(errno));
		return 1;
	}
	return wait_child(child);
}

/* Whether the kernel has an output for windows: what it lists at /kernel/window. */
static bool desktop_available(void){
	ipcbus_result res={0};
	bool available=false;
	int bus=ipcbus_create();
	if(bus<0)return false;
	if(!ipcbus_call_method(bus,"/kernel/window","Outputs",NULL,&res)){
		available=res.status>=0&&ipcbus_view_count(res.value)>0;
		ipcbus_result_release(bus,&res);
	}
	ipcbus_destroy(bus);
	return available;
}

static pid_t supervisor_spawn(
	void*opaque,const char*path,char*const argv[]
){
	(void)opaque;
	return spawn(path,argv);
}

static pid_t supervisor_wait(
	void*opaque,pid_t pid,int*status,int options
){
	(void)opaque;
	return waitpid(pid,status,options);
}

static int supervisor_now(void*opaque,uint64_t*value){
	struct timespec time;
	(void)opaque;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return -1;
	if(time.tv_sec<0||(uint64_t)time.tv_sec>UINT64_MAX/1000){
		errno=EOVERFLOW;
		return -1;
	}
	*value=(uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
	return 0;
}

static const kinit_supervisor_ops supervisor_ops={
	.spawn=supervisor_spawn,
	.wait=supervisor_wait,
	.now_ms=supervisor_now,
};

static void report_supervisor_event(const kinit_supervisor_event*event){
	if(event->flags&KINIT_EVENT_GETTY_EXITED)
		printf("init: getty exited with %d, restarting\n",event->getty_status);
	if(event->flags&KINIT_EVENT_DESKTOP_EXITED)
		printf("init: desktop-session exited with %d, restarting\n",event->desktop_status);
	if(event->flags&KINIT_EVENT_GETTY_START_FAILED)
		printf("init: start getty: %s\n",strerror(event->getty_error));
	if(event->flags&KINIT_EVENT_DESKTOP_START_FAILED)
		printf("init: start desktop-session: %s\n",strerror(event->desktop_error));
	if(event->flags&KINIT_EVENT_WAIT_FAILED)
		printf("init: waitpid: %s\n",strerror(event->wait_error));
}

static void supervise_default(
	char*const getty_argv[],char*const desktop_argv[]
){
	kinit_supervisor supervisor;
	kinit_supervisor_event event;
	if(kinit_supervisor_init(
		&supervisor,&supervisor_ops,NULL,getty_argv,desktop_argv
	)<0){
		printf("init: supervisor: %s\n",strerror(errno));
		return;
	}
	for(;;){
		if(kinit_supervisor_step(
			&supervisor,desktop_available(),&event
		)<0)printf("init: supervisor: %s\n",strerror(errno));
		else report_supervisor_event(&event);
		sleep(1);
	}
}

int main(int argc,char**argv){
	char*const test_argv[]={"/bin/ktest",NULL};
	char*const stress_argv[]={"/bin/ktest","--fork-stress",NULL};
	char*const ipcbus_bench_argv[]={"/bin/ipcbus-bench",NULL};
	char*const network_argv[]={
		"/bin/sh","-c",
		"/bin/ktest --network || exit 9; "
		"for cmd in arp arping ftpget ftpput ifconfig ip nc netcat netstat "
			"nslookup ntpd ping pscan route telnet telnetd tftp wget whois; do "
			"$cmd --help >/tmp/network-help 2>&1 || exit 35; "
			"grep -F 'Usage:' /tmp/network-help >/dev/null || exit 36; done; "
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
			"arping -c 4 -w 10 -I eth0 10.0.2.2 || exit 19; "
			"ping -c 4 -W 3 -I eth0 10.0.2.2 || exit 20; "
			"/bin/ktest --network-external || exit 21; "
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
			"printf '7 MD5 auxiliary-ntp\\n' >/tmp/ntp.keys || exit 32; "
			"ntpd -n -l -w -k /tmp/ntp.keys >/tmp/ntp-server.log 2>&1 & "
			"ntp_pid=$!; sleep 1; "
			"ntpd -q -w -k /tmp/ntp.keys -p keyno:7:127.0.0.1 "
				">/tmp/ntp-client.log 2>&1; ntp_status=$?; "
			"kill $ntp_pid >/dev/null 2>&1; wait $ntp_pid >/dev/null 2>&1; "
			"[ $ntp_status -eq 0 ] || exit 33; "
			"grep -F 'reply from 127.0.0.1' /tmp/ntp-client.log "
				">/dev/null || exit 34; "
			"echo 'network NTP authentication test passed'; "
			"echo 'network command test passed'",
		"network-test",NULL,
	};
	char*const network_stress_argv[]={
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
	char*const network_peer_server_argv[]={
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
	char*const network_peer_client_argv[]={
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
	char*const getty_argv[]={"/sbin/getty","115200","console","linux",NULL};
	char*const desktop_argv[]={"/bin/desktop-session","--bootmenu",NULL};
	char*const desktop_smoke_argv[]={
		"/bin/sh","-c",
		"echo 'desktop smoke begin'; "
		"busctl call /kernel/window Outputs && ls -l /dev/fb0 2>&1 || exit 70; "
		"echo 'desktop smoke window0 ready'; "
		"/bin/window-manager --display 0 --mode desktop --once || exit 74; "
		"echo 'desktop smoke window-manager once passed'; "
		"/bin/window-manager --display 0 --mode mobile --nav gestures --once || exit 76; "
		"echo 'desktop smoke window-manager mobile once passed'; "
		"/bin/desktop-shell --display 0 --mode desktop --once || exit 71; "
		"echo 'desktop smoke shell once passed'; "
		"/bin/desktop-shell --display 0 --mode mobile --once || exit 75; "
		"echo 'desktop smoke shell mobile once passed'; "
		"/bin/desktop-shell --display 0 --mode mobile --nav gestures --theme light --once || exit 77; "
		"echo 'desktop smoke shell mobile gestures once passed'; "
		"/bin/settings --display 0 --once || exit 78; "
		"echo 'desktop smoke settings once passed'; "
		"/bin/text-editor --display 0 --once || exit 79; "
		"echo 'desktop smoke text-editor once passed'; "
		"/bin/calculator --display 0 --once || exit 72; "
		"echo 'desktop smoke calculator once passed'; "
		"/bin/assistive --display 0 --once || exit 73; "
		"echo 'desktop smoke assistive once passed'; "
		"echo DESKTOP_SMOKE_OK",
		"desktop-smoke",NULL,
	};
	char*const desktop_pressure_argv[]={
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
	pid_t self=getpid();
	if(self!=1){
		printf("init: expected pid 1, got %d\n",(int)self);
		return 125;
	}
	start_dhcp();
	if(argc>1&&!strcmp(argv[1],"--test")){
		// some groups alone, when the kernel was told which
		char*const only_argv[]={"/bin/ktest","--only",argc>2?argv[2]:NULL,NULL};
		return run("/bin/ktest",argc>2&&argv[2]?only_argv:test_argv);
	}
	if(argc>1&&!strcmp(argv[1],"--fork-stress"))
		return run("/bin/ktest",stress_argv);
	if(argc>1&&!strcmp(argv[1],"--ipcbus-bench"))
		return run("/bin/ipcbus-bench",ipcbus_bench_argv);
	if(argc>1&&!strcmp(argv[1],"--ipcbus-stress")){
		// how many seconds, when the kernel was told
		char*const ipcbus_stress_argv[]={"/bin/ipcbus-stress",argc>2?argv[2]:NULL,NULL};
		return run("/bin/ipcbus-stress",ipcbus_stress_argv);
	}
	if(argc>1&&!strcmp(argv[1],"--network-test"))
		return run("/bin/sh",network_argv);
	if(argc>1&&!strcmp(argv[1],"--network-stress-test"))
		return run("/bin/sh",network_stress_argv);
	if(argc>1&&!strcmp(argv[1],"--network-peer-server"))
		return run("/bin/sh",network_peer_server_argv);
	if(argc>1&&!strcmp(argv[1],"--network-peer-client"))
		return run("/bin/sh",network_peer_client_argv);
	if(argc>1&&!strcmp(argv[1],"--desktop-smoke"))
		return run("/bin/sh",desktop_smoke_argv);
	if(argc>1&&!strcmp(argv[1],"--desktop-pressure"))
		return run("/bin/sh",desktop_pressure_argv);
	supervise_default(getty_argv,desktop_argv);
	return 0;
}
