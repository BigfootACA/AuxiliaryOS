/* SPDX-License-Identifier: GPL-2.0-only */
#include<string.h>
#include<kernel/bluetooth/qca.h>

int qca_request_firmware(const firmware**out,const char*name,device*dev){
	if(!out||!name||!*name)return EINVAL;
	*out=NULL;
	if(name[0]=='/'||strstr(name,"://"))return request_firmware(out,name,dev);
	return request_firmware_in(out,QCA_FIRMWARE_PARTITION_DIR,name,dev);
}
