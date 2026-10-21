/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "../battery.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned failures;

static void check(bool condition,const char *message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int write_attribute(const char *root,const char *supply,const char *name,const char *value){
	char path[256];
	int fd;
	ssize_t length=(ssize_t)strlen(value);
	snprintf(path,sizeof(path),"%s/%s",root,supply);
	if(mkdir(path,0755)<0&&errno!=EEXIST)return -1;
	snprintf(path,sizeof(path),"%s/%s/%s",root,supply,name);
	if((fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644))<0)return -1;
	if(write(fd,value,(size_t)length)!=length){
		(void)close(fd);
		return -1;
	}
	return close(fd);
}

int main(void){
	char root[64];
	desktop_shell_battery battery;
	int r=0;
	/* The libc has no mkdtemp; the process id keeps concurrent runs apart. */
	snprintf(root,sizeof(root),"/tmp/battery-selftest-%ld",(long)getpid());
	if(mkdir(root,0755)<0){
		printf("battery selftest: setup failed: %s\n",strerror(errno));
		return 1;
	}
	check(desktop_shell_battery_read(root,&battery)==0&&!battery.present,
		"no supply reads as no battery");
	/* Two packs of different size: the larger one weighs more. */
	r|=write_attribute(root,"pack-a","type","Battery\n");
	r|=write_attribute(root,"pack-a","status","Discharging\n");
	r|=write_attribute(root,"pack-a","charge_now","3000000\n");
	r|=write_attribute(root,"pack-a","charge_full","4000000\n");
	r|=write_attribute(root,"pack-b","type","Battery\n");
	r|=write_attribute(root,"pack-b","status","Discharging\n");
	r|=write_attribute(root,"pack-b","charge_now","1000000\n");
	r|=write_attribute(root,"pack-b","charge_full","1000000\n");
	r|=write_attribute(root,"mains","type","Mains\n");
	r|=write_attribute(root,"mains","capacity","5\n");
	check(r==0,"fixture written");
	check(desktop_shell_battery_read(root,&battery)==0&&battery.present&&
		battery.percent==80&&!battery.charging,
		"charge-reporting packs combine by charge and other supplies are ignored");
	r=write_attribute(root,"pack-b","status","Charging\n");
	check(r==0&&desktop_shell_battery_read(root,&battery)==0&&battery.charging,
		"one charging pack marks the batteries charging");
	r=write_attribute(root,"pack-c","type","Battery\n");
	r|=write_attribute(root,"pack-c","capacity","20\n");
	check(r==0&&desktop_shell_battery_read(root,&battery)==0&&battery.percent==50,
		"a pack reporting only a level averages with the charge total");
	check(desktop_shell_battery_read("/nonexistent-power-supply",&battery)<0,
		"a missing root fails");
	if(failures){
		printf("battery selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("battery selftest: all checks passed\n");
	return 0;
}
