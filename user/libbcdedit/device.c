/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"

static const bcd_element_type_entry device_elements[]={
	{0x35000001,"RamdiskImageOffset"},{0x35000002,"TftpClientPort"},
	{0x31000003,"SdiDevice"},{0x32000004,"SdiPath"},
	{0x35000005,"RamdiskImageLength"},{0x36000006,"RamdiskExportAsCd"},
	{0x36000007,"RamdiskTftpBlockSize"},{0x36000008,"RamdiskTftpWindowSize"},
	{0x36000009,"RamdiskMulticastEnabled"},{0x3600000a,"RamdiskMulticastTftpFallback"},
	{0x3600000b,"RamdiskTftpVarWindow"},{0},
};


static const bcd_element_class_desc device_class={
	.entries=device_elements,
	.objects={0x30000000,0x10300000},
};

static void __attribute__((constructor)) device_register(void){
	bcd_element_class_register(&device_class);
}
