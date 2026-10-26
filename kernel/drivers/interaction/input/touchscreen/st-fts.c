/* SPDX-License-Identifier: GPL-2.0-only */
/* FTM3/4/5 register and FIFO protocols from the downstream ST FTS drivers. */

#include"i2c-touch.h"
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>

typedef struct st_touch{
	uint16_t interrupt;
	bool ftm5;
}st_touch;

static uint16_t st_le16(const uint8_t*data){return data[0]|((uint16_t)data[1]<<8);}

static int st_ftm5_range(i2c_touch*ts){
	const uint8_t read[]={0xa6,0,0},request[]={0xa4,6,1};
	uint8_t data[84]={0};
	int r;
	if((r=touch_read(ts,read,sizeof(read),data,4))!=0)return r;
	if(data[0]!=0xa5)return EPROTO;
	uint16_t sequence=st_le16(data+2);
	if((r=touch_write(ts,request,sizeof(request)))!=0)return r;
	uint64_t deadline=timer_read_milliseconds()+200U;
	for(;;){
		memzero(data,sizeof(data));
		if((r=touch_read(ts,read,sizeof(read),data,sizeof(data)))!=0)return r;
		if(data[0]==0xa5&&data[1]==1&&st_le16(data+2)!=sequence){
			/* FTM5 system info stores screen dimensions at bytes 80..83. */
			unsigned x=st_le16(data+80),y=st_le16(data+82);
			if(x<2||y<2||x>4096U||y>4096U)return EPROTO;
			ts->prop.max_x=x-1,ts->prop.max_y=y-1;
			return 0;
		}
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		msleep(2);
	}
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
	dev_info(ts->dev,"controller ID %#x",chip->ftm5?(id[0]<<8)|id[1]:(id[1]<<8)|id[2]);
	if(chip->ftm5&&(r=st_ftm5_range(ts)))dev_warn(ts->dev,"system info unavailable: %s; retaining configured geometry",strerror(r));
	return 0;
}

static int st_scan(i2c_touch*ts,bool enable){
	st_touch*chip=ts->chip;
	int r;
	if(chip->ftm5){
		const uint8_t scan[]={0xa0,0,enable?1:0};
		return touch_write(ts,scan,sizeof(scan));
	}
	uint8_t cmd[]={0xb6,chip->interrupt>>8,chip->interrupt&255,enable?0x41:0};
	uint8_t scan=enable?0x93:0x92;
	if(enable&&(r=touch_write(ts,&scan,1))!=0)return r;
	if((r=touch_write(ts,cmd,sizeof(cmd)))!=0)return r;
	return enable?0:touch_write(ts,&scan,1);
}

static int st_start(i2c_touch*ts){return st_scan(ts,true);}
static int st_stop(i2c_touch*ts){return st_scan(ts,false);}

static int st_events(i2c_touch*ts){
	st_touch*chip=ts->chip;
	uint8_t event[8];
	int r;
	for(unsigned i=0;i<64;i++){
		if((r=touch_read8(ts,chip->ftm5?0x86:0x85,event,sizeof(event)))!=0)return r;
		if(!event[0])return 0;
		unsigned type=event[0],slot,x,y;
		if(chip->ftm5){
			type&=0xf3;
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
	return EOVERFLOW;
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
