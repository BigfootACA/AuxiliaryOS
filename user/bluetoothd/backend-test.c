/* SPDX-License-Identifier: GPL-2.0-only */
#include"bluetoothd.h"
#include<conf.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned passed,failed;
static void check(bool ok,const char*text){
	if(ok)passed++;
	else{failed++;printf("FAIL: %s\n",text);}
}

static int status_result;
static int status_error;

int conf_secret_status(int bus,int*error){
	(void)bus;
	if(status_result<0){errno=status_error;return -1;}
	*error=status_error;return 0;
}

int main(void){
	int error=0;
	status_result=0;status_error=ENOKEY;
	check(bluetoothd_backend_status(0,&error)==0&&
		bluetoothd_backend_pending(error)&&error==ENOKEY,
		"explicitly locked backend is pending");
	status_result=0;status_error=0;
	check(bluetoothd_backend_status(0,&error)==0&&
		!bluetoothd_backend_pending(error)&&error==0,
		"open backend is not pending");
	status_result=-1;status_error=EACCES;error=0;
	check(bluetoothd_backend_status(0,&error)<0&&
		!bluetoothd_backend_pending(error)&&error==EACCES,
		"request failure keeps its real error");
	status_result=-1;status_error=EIO;error=0;
	check(bluetoothd_backend_status(0,&error)<0&&
		!bluetoothd_backend_pending(error)&&error==EIO,
		"ipcbus call failure keeps its real error");
	status_result=-1;status_error=EPROTO;error=0;
	check(bluetoothd_backend_status(0,&error)<0&&
		!bluetoothd_backend_pending(error)&&error==EPROTO,
		"negative or malformed reply keeps its real error");
	status_result=0;status_error=ENOENT;error=0;
	check(bluetoothd_backend_status(0,&error)==0&&
		!bluetoothd_backend_pending(error)&&error==ENOENT,
		"provisioning failure is not a pending backend");
	printf("bluetoothd backend status self test done: %u passed, %u failed\n",
		passed,failed);
	return failed?1:0;
}
