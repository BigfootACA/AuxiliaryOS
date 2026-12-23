/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "machine"
#include"table-private.h"
#include<stdbool.h>
#include<stdint.h>
#include<libfdt.h>
#include<kernel/core/board-name.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/firmware/machine.h>
#include<kernel/firmware/smbios-dt.h>

extern const uint8_t machine_embedded_data[];
extern const uint64_t machine_embedded_size;

const char*firmware_board_name(char*buff,size_t len){
	static bool warned=false;
	size_t length=0;
	int r=cmdline_get_board(buff,len,&length);
	if(!r)return buff;
	if(r==ENOENT||__atomic_exchange_n(&warned,true,__ATOMIC_ACQ_REL))return NULL;
	if(r==E2BIG)log_warn("board= ignored: %s (%zu bytes)",board_name_reason(r),length);
	else log_warn("board= ignored: %s",board_name_reason(r));
	return NULL;
}
