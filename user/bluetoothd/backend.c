/* SPDX-License-Identifier: GPL-2.0-only */
#include"bluetoothd.h"
#include<conf.h>
#include<errno.h>

int bluetoothd_backend_status(int client,int*error){
	if(conf_secret_status(client,error)<0){
		int saved=errno?:EIO;
		*error=saved;
		return -1;
	}
	return 0;
}

bool bluetoothd_backend_pending(int error){
	return error==ENOKEY;
}
