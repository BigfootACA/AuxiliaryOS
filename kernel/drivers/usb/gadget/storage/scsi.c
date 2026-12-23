/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include"storage.h"

void storage_scsi_error(storage_command*cmd,uint32_t sense){
	cmd->status=2;
	memzero(cmd->sense,sizeof(cmd->sense));
	cmd->sense[0]=0x70;
	cmd->sense[2]=(uint8_t)(sense>>16);
	cmd->sense[7]=10;
	cmd->sense[12]=(uint8_t)(sense>>8);
	cmd->sense[13]=(uint8_t)sense;
	if(cmd->lun)cmd->lun->sense=sense;
}

static void scsi_response(storage_command*cmd,size_t size,size_t allocation){
	cmd->direction=STORAGE_IN;
	cmd->length=MIN(size,allocation);
}

static void scsi_inquiry(storage_command*cmd,const uint8_t*cdb){
	storage_lun*lun=cmd->lun;
	uint8_t*p=cmd->data;
	if(cdb[1]&~1U){storage_scsi_error(cmd,0x052400);return;}
	if(cdb[1]&1U){
		p[1]=cdb[2];
		if(!cdb[2]){p[3]=1;p[4]=0;scsi_response(cmd,5,cdb[4]);}
		else storage_scsi_error(cmd,0x052400);
		return;
	}
	if(cdb[2]){storage_scsi_error(cmd,0x052400);return;}
	p[0]=lun?0:0x7f;
	p[1]=lun&&lun->removable?0x80:0;
	p[2]=6;
	p[3]=2;
	p[4]=31;
	memcpy(p+8,"AUXOS   USB Storage     0001",28);
	scsi_response(cmd,36,cdb[4]);
}

static void scsi_mode(storage_command*cmd,const uint8_t*cdb,bool ten){
	unsigned header=ten?8:4;
	unsigned page=cdb[2]&0x3fU;
	unsigned control=cdb[2]>>6;
	unsigned size=header;
	uint8_t*p=cmd->data;
	if((cdb[1]&~8U)||cdb[3]||(page!=8U&&page!=0x3fU)||control==3U){
		storage_scsi_error(cmd,control==3U?0x053900:0x052400);
		return;
	}
	p[ten?3:2]=cmd->lun->read_only?0x80:0;
	p[header]=8;
	p[header+1]=18;
	size+=20;
	if(ten)storage_put_be(p,size-2,2);
	else p[0]=size-1;
	scsi_response(cmd,size,ten?storage_be(cdb+7,2):cdb[4]);
}

void storage_scsi_begin_reserved(storage_command*cmd,unsigned id,const uint8_t*cdb,size_t length,storage_lun**reservation){
	storage_lun*lun;
	uint64_t lba,blocks;
	unsigned needed;
	unsigned action=0;
	int r=0;
	memzero(cmd,sizeof(*cmd));
	mutex_lock_uninterruptible(&storage_lock);
	lun=id<STORAGE_LUNS&&storage_luns[id].used&&!storage_luns[id].loading&&
		!storage_luns[id].removing?&storage_luns[id]:NULL;
	cmd->lun=lun;
	if(lun){
		if(reservation&&*reservation==lun)*reservation=NULL;
		else lun->users++;
	}
	if(!cdb||!length){storage_scsi_error(cmd,0x052400);goto out;}
	needed=cdb[0]>=0x80U?16U:cdb[0]>=0x20U?10U:6U;
	if(cdb[0]==0xa0)needed=12;
	if(length<needed){storage_scsi_error(cmd,0x052400);goto out;}
	if(cdb[0]==0x12){scsi_inquiry(cmd,cdb);goto out;}
	if(cdb[0]==0x03){
		if(cdb[1]||cdb[2]||cdb[3]){storage_scsi_error(cmd,0x052400);goto out;}
		storage_scsi_error(cmd,lun?lun->sense:0x052500);
		memcpy(cmd->data,cmd->sense,18);
		cmd->status=0;
		if(lun){lun->sense=0;lun->attention=false;}
		scsi_response(cmd,18,cdb[4]);
		goto out;
	}
	if(cdb[0]==0xa0){
		unsigned count=0;
		if(cdb[2]){storage_scsi_error(cmd,0x052400);goto out;}
		for(unsigned i=0;i<STORAGE_LUNS;i++)if(storage_luns[i].used){
			cmd->data[9+8*count]=(uint8_t)i;
			count++;
		}
		storage_put_be(cmd->data,count*8U,4);
		scsi_response(cmd,8+count*8U,storage_be(cdb+6,4));
		goto out;
	}
	if(!lun){storage_scsi_error(cmd,0x052500);goto out;}
	if(lun->attention){lun->attention=false;storage_scsi_error(cmd,lun->sense?:0x062800);goto out;}
	if(lun->ejected&&cdb[0]!=0x1b&&cdb[0]!=0x1e){
		storage_scsi_error(cmd,0x023a00);goto out;
	}
	switch(cdb[0]){
		case 0x00:break;
		case 0x25:
			if(cdb[8]&~1U||(!(cdb[8]&1U)&&storage_be(cdb+2,4))){
				storage_scsi_error(cmd,0x052400);break;
			}
			blocks=lun->bytes/lun->block_size;
			storage_put_be(cmd->data,MIN(blocks-1,UINT32_MAX),4);
			storage_put_be(cmd->data+4,lun->block_size,4);
			scsi_response(cmd,8,8);
			break;
		case 0x9e:
			if(cdb[1]!=0x10||cdb[14]||storage_be(cdb+2,8)){
				storage_scsi_error(cmd,0x052400);break;
			}
			storage_put_be(cmd->data,lun->bytes/lun->block_size-1,8);
			storage_put_be(cmd->data+8,lun->block_size,4);
			scsi_response(cmd,32,storage_be(cdb+10,4));
			break;
		case 0x1a:case 0x5a:scsi_mode(cmd,cdb,cdb[0]==0x5a);break;
		case 0x28:case 0x2a:case 0x88:case 0x8a:
			cmd->direction=(cdb[0]==0x28||cdb[0]==0x88)?STORAGE_IN:STORAGE_OUT;
			cmd->io=true;
			cmd->fua=cdb[1]&8U;
			lba=storage_be(cdb+2,needed==16?8:4);
			blocks=storage_be(cdb+(needed==16?10:7),needed==16?4:2);
			cmd->length=blocks*lun->block_size;
			if(cdb[1]&~0x18U){storage_scsi_error(cmd,0x052400);break;}
			if(lba>lun->bytes/lun->block_size||blocks>lun->bytes/lun->block_size-lba){
				storage_scsi_error(cmd,0x052100);break;
			}
			cmd->offset=lba*lun->block_size;
			if(cmd->direction==STORAGE_OUT&&lun->read_only)storage_scsi_error(cmd,0x072700);
			break;
		case 0x1e:
			if(cdb[4]&~1U)storage_scsi_error(cmd,0x052400);
			else lun->prevent=cdb[4]&1U;
			break;
		case 0x1b:
			if(cdb[1]&~1U||cdb[4]&~3U){storage_scsi_error(cmd,0x052400);break;}
			if(cdb[4]&1U)action=1;
			else if(cdb[4]&2U)action=2;
			else if(!lun->ejected)action=3;
			break;
		case 0x35:case 0x91:
			if(cdb[1])storage_scsi_error(cmd,0x052400);
			else action=4;
			break;
		default:storage_scsi_error(cmd,0x052000);break;
	}
out:
	mutex_unlock(&storage_lock);
	if(action){
		if(action==1)r=storage_lun_load(lun);
		else if(action==2)r=storage_lun_eject(lun,1);
		else r=storage_lun_sync(lun);
		if(r)storage_scsi_error(cmd,action==2?(r==EBUSY?0x055302:r==EINVAL?0x052400:0x023a00):
			action==4?0x030c02:0x023a00);
	}
}

void storage_scsi_begin(storage_command*cmd,unsigned id,const uint8_t*cdb,size_t length){
	storage_scsi_begin_reserved(cmd,id,cdb,length,NULL);
}

static int scsi_transfer(storage_command*cmd,void*buffer,size_t length,bool write){
	storage_lun*lun=cmd->lun;
	uint64_t offset=cmd->offset+cmd->done;
	int r=0;
	if(cmd->status||!lun||cmd->done>cmd->length||length>cmd->length-cmd->done||
	   cmd->direction!=(write?STORAGE_OUT:STORAGE_IN))r=EINVAL;
	else if(!cmd->io){
		if(write||cmd->done+length>sizeof(cmd->data))r=EINVAL;
		else memcpy(buffer,cmd->data+cmd->done,length);
	}else if(!length||length%lun->block_size)r=EINVAL;
	else if(lun->disk)r=write?blk_write_owner(lun->disk,offset/512U,buffer,length,lun):
		blk_read(lun->disk,offset/512U,buffer,length);
	else r=write?file_pwrite(lun->backing,offset,buffer,length):
		file_pread(lun->backing,offset,buffer,length);
	if(!r){
		cmd->done+=length;
		if(write&&cmd->done==cmd->length&&storage_lun_sync(lun))r=EIO;
	}
	if(r){
		mutex_lock_uninterruptible(&storage_lock);
		storage_scsi_error(cmd,write?0x030c02:0x031100);
		mutex_unlock(&storage_lock);
	}
	return r;
}

int storage_scsi_read(storage_command*cmd,void*buffer,size_t length){
	return scsi_transfer(cmd,buffer,length,false);
}

int storage_scsi_write(storage_command*cmd,const void*buffer,size_t length){
	return scsi_transfer(cmd,(void*)buffer,length,true);
}

void storage_scsi_end(storage_command*cmd){
	mutex_lock_uninterruptible(&storage_lock);
	if(cmd->lun){cmd->lun->users--;cmd->lun=NULL;}
	mutex_unlock(&storage_lock);
}
