/* SPDX-License-Identifier: GPL-2.0-only */
/* FTM3/4/5 register and FIFO protocols from the downstream ST FTS drivers. */

#include"i2c-touch.h"
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>

typedef struct st_touch{
	uint16_t interrupt;
	bool ftm5;
	bool scanning;
	bool restart;
	bool fifo_seen;
	unsigned errors;
}st_touch;

static uint16_t st_le16(const uint8_t*data){return data[0]|((uint16_t)data[1]<<8);}

static bool st_ftm5_swapped_bounds(const uint8_t*info){
	static const struct{uint16_t firmware,config,project;uint8_t protocol;}quirks[]={
		{0x0054,0x0024,0x0000,0x00},
	};
	for(unsigned i=0;i<ARRAY_SIZE(quirks);i++)
		if(st_le16(info+16)==quirks[i].firmware&&st_le16(info+20)==quirks[i].config&&
			st_le16(info+22)==quirks[i].project&&info[31]==quirks[i].protocol)return true;
	return false;
}

static int st_ftm5_range(i2c_touch*ts){
	const uint8_t command[]={0xa6,0,0};
	uint8_t info[84]={0};
	int r=touch_read(ts,command,sizeof(command),info,sizeof(info));
	if(r)return r;
	if(info[0]!=0xa5||info[1]!=1||st_le16(info+10)!=0x3639)return EPROTO;
	/* FTM5 0x3639 system info places the native axis bounds at 80/82. */
	unsigned x=st_le16(info+80),y=st_le16(info+82);
	if(!x||!y||x>0xfffU||y>0xfffU)return ERANGE;
	dev_debug(ts->dev,"system-info bounds X=%u Y=%u, firmware %#x config %#x protocol %#x",
		x,y,st_le16(info+16),st_le16(info+20),info[31]);
	/* Some firmware reports sensor bounds in the opposite order to its touch events. */
	if(st_ftm5_swapped_bounds(info)){unsigned value=x;x=y;y=value;}
	ts->prop.max_x=x,ts->prop.max_y=y;
	dev_debug(ts->dev,"event coordinate bounds X=%u Y=%u",x,y);
	return 0;
}

static int st_identify(i2c_touch*ts){
	st_touch*chip=ts->chip;
	uint8_t cmd[]={0xb6,0,4},id[3]={0};
	int r=touch_read(ts,cmd,sizeof(cmd),id,3);
	if(!r&&id[1]==0x36&&id[2]==0x70)chip->interrupt=0x2c;
	else{
		cmd[2]=7;
		memzero(id,sizeof(id));
		r=touch_read(ts,cmd,sizeof(cmd),id,3);
		if(!r&&id[1]==0x39&&id[2]==0x6c)chip->interrupt=0x1c;
		else{
			const uint8_t ftm5[]={0xfa,0x20,0,0,0};
			memzero(id,sizeof(id));
			if((r=touch_read(ts,ftm5,sizeof(ftm5),id,2))!=0)return r;
			if(id[0]!=0x36||id[1]!=0x39)return ENODEV;
			chip->ftm5=true;
		}
	}
	ts->slots=10;
	dev_debug(ts->dev,"controller ID %#x",chip->ftm5?(id[0]<<8)|id[1]:(id[1]<<8)|id[2]);
	if(chip->ftm5&&(r=st_ftm5_range(ts)))dev_warn(ts->dev,"system-info geometry unavailable: %s",strerror(r));
	return 0;
}

static int st_scan(i2c_touch*ts,bool enable){
	st_touch*chip=ts->chip;
	int r;
	if(chip->ftm5){
		const uint8_t scan[]={0xa0,0,enable?1:0};
		r=touch_write(ts,scan,sizeof(scan));
		if(!r)chip->scanning=enable,chip->restart=false;
		return r;
	}
	uint8_t cmd[]={0xb6,chip->interrupt>>8,chip->interrupt&255,enable?0x41:0};
	uint8_t scan=enable?0x93:0x92;
	if(enable&&(r=touch_write(ts,&scan,1))!=0)return r;
	if((r=touch_write(ts,cmd,sizeof(cmd)))!=0)return r;
	return enable?0:touch_write(ts,&scan,1);
}

static int st_stop(i2c_touch*ts){return st_scan(ts,false);}

static int st_restore(i2c_touch*ts){
	st_touch*chip=ts->chip;
	if(!chip->restart)return 0;
	dev_debug(ts->dev,"controller reset, restoring touch scans");
	return st_scan(ts,true);
}

static int st_events(i2c_touch*ts){
	st_touch*chip=ts->chip;
	uint8_t batch[32][8],*event;
	unsigned count=64;
	int r;
	for(unsigned i=0;i<count;i++){
		if(chip->ftm5){
			if(!i){
				if((r=touch_read8(ts,0x86,batch[0],8))!=0)return r;
				count=1+(batch[0][0]?(batch[0][7]&31):0);
				/* Read the advertised snapshot; new events keep the level IRQ low. */
				if(count>1&&(r=touch_read8(ts,0x86,batch[1],8*(count-1)))!=0)return r;
			}
			event=batch[i];
		}else{
			if((r=touch_read8(ts,0x85,batch[0],8))!=0)return r;
			event=batch[0];
		}
		if(!chip->fifo_seen){
			chip->fifo_seen=true;
			dev_debug(ts->dev,"FIFO first read: %#x %#x, remaining %u",event[0],event[1],event[7]&31);
		}
		if(!event[0])return st_restore(ts);
		unsigned type=event[0],slot,x,y;
		if(chip->ftm5){
			type&=0xf3;
			if(type==3){
				memzero(ts->contacts,sizeof(ts->contacts));
				chip->restart=chip->scanning;
				continue;
			}
			if(type==0xf3){
				chip->errors++;
				if(!(chip->errors&(chip->errors-1)))
					dev_warn(ts->dev,"controller error %#x %#x, count %u",event[1],event[2],chip->errors);
				continue;
			}
			if(type!=0x13&&type!=0x23&&type!=0x33)continue;
			slot=event[1]>>4;
			x=event[2]|((event[3]&15)<<8);
			y=(event[4]<<4)|(event[3]>>4);
			touch_contact(ts,slot,type!=0x33,x,y,1);
		}else{
			if(type!=3&&type!=4&&type!=5)continue;
			slot=event[1]&15;
			x=(event[2]<<4)|(event[4]>>4);
			y=(event[3]<<4)|(event[4]&15);
			touch_contact(ts,slot,type!=4,x,y,event[5]&63);
		}
	}
	return chip->ftm5?st_restore(ts):EOVERFLOW;
}

static int st_start(i2c_touch*ts){
	st_touch*chip=ts->chip;
	int r;
	/* Consume the reset FIFO before enabling scans and the host IRQ. */
	if(chip->ftm5&&(r=st_events(ts))!=0)return r;
	r=st_scan(ts,true);
	if(!r)dev_debug(ts->dev,"touch scanning enabled");
	return r;
}

const touch_protocol touch_st_fts={
	.name="ST FTS touchscreen",.prefix="fts",.private_size=sizeof(st_touch),
	.identify=st_identify,.start=st_start,.stop=st_stop,.read=st_events,
};

static of_match st_matches[]={{"st,fts",&touch_st_fts},{NULL,NULL}};

static driver st_driver={
	.id="st-fts",.name="ST FTS I2C touchscreen",.type=DRIVER_GENERIC,
	.data_size=sizeof(i2c_touch),.probe=touch_probe,.remove=touch_remove,.of=st_matches,
};
REGISTER_DRIVER(st_driver);
