/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include"storage.h"

int storage_bot_begin(storage_bot*bot,storage_command*cmd,const void*data,size_t length){
	const uint8_t*p=data;
	uint32_t host;
	memzero(bot,sizeof(*bot));
	if(!p||length!=31U||usb_get_le32(p)!=0x43425355U||
	   p[12]&~0x80U||p[13]>=STORAGE_LUNS||!p[14]||p[14]>16U){
		bot->recovery=true;
		return EPROTO;
	}
	bot->tag=usb_get_le32(p+4);
	host=usb_get_le32(p+8);
	bot->residue=host;
	bot->direction=host?(p[12]&0x80U?STORAGE_IN:STORAGE_OUT):STORAGE_NONE;
	storage_scsi_begin(cmd,p[13],p+15,p[14]);
	bot->status=cmd->status?1:0;
	if(!cmd->length){
		if(bot->direction!=STORAGE_NONE&&!cmd->status){
			bot->status=2;
			bot->recovery=true;
		}
		bot->drain=bot->direction==STORAGE_OUT;
		return 0;
	}
	if(bot->direction!=cmd->direction||host<cmd->length){
		bot->status=2;
		bot->recovery=true;
	}
	if(!bot->status&&bot->direction==cmd->direction)bot->transfer=cmd->length;
	if(cmd->status)bot->transfer=0;
	/* Never perform partial or phase-mismatched block I/O. */
	if(bot->status==2)bot->transfer=0;
	bot->drain=bot->direction==STORAGE_OUT;
	return 0;
}

void storage_bot_status(const storage_bot*bot,void*data){
	uint8_t*p=data;
	storage_put_le32(p,0x53425355U);
	storage_put_le32(p+4,bot->tag);
	storage_put_le32(p+8,bot->residue);
	p[12]=bot->status;
}
