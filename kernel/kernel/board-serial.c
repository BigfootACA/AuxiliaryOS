/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Device serial number shared by the USB gadget and anything else that needs
 * to identify this board the way its bootloader does.
 */

#define TAG "board-serial"
#include<defines.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/board-serial.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>

static char board_serial_cmdline[CMDLINE_VALUE_MAX];
static char board_serial_proposed[BOARD_SERIAL_MAX];
static spinlock board_serial_lock=spinlock_initiator;

static char board_slot[16];

REGISTER_CMDLINE(androidboot_serialno){
	.key="androidboot.serialno=",
	.type=cmd_cb_str,
	.target.ptr=board_serial_cmdline,
	.val_len=sizeof(board_serial_cmdline),
};

REGISTER_CMDLINE(androidboot_slot_suffix){
	.key="androidboot.slot_suffix=",
	.type=cmd_cb_str,
	.target.ptr=board_slot,
	.val_len=sizeof(board_slot),
};

const char*board_slot_suffix(void){
	return board_slot;
}

/* adb matches serials byte for byte, so only printable, space-free ASCII is kept. */
static bool board_serial_valid(const char*serial){
	size_t length;
	if(!serial)return false;
	length=strnlen(serial,BOARD_SERIAL_MAX);
	if(!length||length>=BOARD_SERIAL_MAX)return false;
	for(size_t index=0;index<length;index++)
		if(serial[index]<0x21||serial[index]>0x7e)return false;
	return true;
}

static bool board_unit_serial_valid(const char*serial){
	size_t length;
	if(!serial)return false;
	length=strnlen(serial,BOARD_SERIAL_MAX);
	if(!length||length>=BOARD_SERIAL_MAX)return false;
	for(size_t index=0;index<length;index++)
		if(serial[index]<0x20||serial[index]>0x7e)return false;
	return true;
}

void board_serial_propose(const char*source,const char*serial){
	bool taken=false;
	if(!board_serial_valid(serial))return;
	spinlock_lock(&board_serial_lock);
	if(!board_serial_proposed[0]){
		strlcpy(board_serial_proposed,serial,sizeof(board_serial_proposed));
		taken=true;
	}
	spinlock_unlock(&board_serial_lock);
	if(taken)log_info("serial number %s from %s",serial,source?:"unknown");
}

const char*board_serial(void){
	if(board_serial_valid(board_serial_cmdline))return board_serial_cmdline;
	if(board_serial_proposed[0])return board_serial_proposed;
	return NULL;
}

static char board_soc_serial_value[BOARD_SERIAL_MAX];
static char board_unit_serial_value[BOARD_SERIAL_MAX];

static void board_identity_propose(char*slot,const char*kind,const char*source,const char*serial){
	bool taken=false;
	if(!board_serial_valid(serial))return;
	spinlock_lock(&board_serial_lock);
	if(!slot[0]){
		strlcpy(slot,serial,BOARD_SERIAL_MAX);
		taken=true;
	}
	spinlock_unlock(&board_serial_lock);
	if(taken)log_debug("%s serial %s from %s",kind,serial,source?:"unknown");
}

static const char*board_identity(const char*slot){
	const char*value;
	spinlock_lock(&board_serial_lock);
	value=slot[0]?slot:NULL;
	spinlock_unlock(&board_serial_lock);
	return value;
}

void board_soc_serial_propose(const char*source,const char*serial){
	board_identity_propose(board_soc_serial_value,"SoC",source,serial);
}

const char*board_soc_serial(void){
	return board_identity(board_soc_serial_value);
}

void board_unit_serial_propose(const char*source,const char*serial){
	bool taken=false;
	if(!board_unit_serial_valid(serial))return;
	spinlock_lock(&board_serial_lock);
	if(!board_unit_serial_value[0]){
		strlcpy(board_unit_serial_value,serial,BOARD_SERIAL_MAX);
		taken=true;
	}
	spinlock_unlock(&board_serial_lock);
	if(taken)log_debug("storage unit serial %s from %s",serial,source?:"unknown");
}

const char*board_unit_serial(void){
	return board_identity(board_unit_serial_value);
}

const char *board_serial_from_storage(void)
{
	const char *serial;

	spinlock_lock(&board_serial_lock);
	serial = board_serial_proposed[0] ? board_serial_proposed : NULL;
	spinlock_unlock(&board_serial_lock);
	return serial;
}
