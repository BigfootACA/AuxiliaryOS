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

static const void*selected;
static bool selected_by_board;
static bool chosen;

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

/* Selection depends only on the boot FDT and cmdline, so a racing caller picks the same one. */
const void*machine_description(void){
	static bool warned_nomatch=false;
	if(__atomic_load_n(&chosen,__ATOMIC_ACQUIRE))
		return __atomic_load_n(&selected,__ATOMIC_ACQUIRE);
	char board[CMDLINE_VALUE_MAX];
	const char*name=firmware_board_name(board,sizeof(board));
	bool by_board=false;
	const void*dt=smbios_dt_select(machine_embedded_data,machine_embedded_size,fdt_address,name,&by_board);
	if(name&&!by_board&&!__atomic_exchange_n(&warned_nomatch,true,__ATOMIC_ACQ_REL))
		log_warn("board=%s matches no description, selecting by the device tree root",name);
	__atomic_store_n(&selected_by_board,by_board,__ATOMIC_RELEASE);
	__atomic_store_n(&selected,dt,__ATOMIC_RELEASE);
	__atomic_store_n(&chosen,true,__ATOMIC_RELEASE);
	return dt;
}

bool machine_description_by_board(void){
	(void)machine_description();
	return __atomic_load_n(&selected_by_board,__ATOMIC_ACQUIRE);
}

int machine_description_node(const char*path){
	const void*dt=machine_description();
	if(!dt)return -FDT_ERR_NOTFOUND;
	if(!path)return -FDT_ERR_BADPATH;
	return fdt_path_offset(dt,path);
}
