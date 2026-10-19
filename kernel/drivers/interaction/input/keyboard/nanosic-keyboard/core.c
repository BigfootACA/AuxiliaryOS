/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Nanosic 803 detachable keyboard MCU.  Protocol and firmware layout are
 * adapted from Linux hid-nanosic.  This kernel has no HID core, so the four
 * fixed HID report formats are decoded directly into normal input devices.
 */

#include"nanosic.h"

/* Linux hid-input keyboard-page translation, including the eight modifiers. */
const uint8_t nanosic_keyboard_map[256]={
	0,0,0,0,30,48,46,32,18,33,34,35,23,36,37,38,
	50,49,24,25,16,19,31,20,22,47,17,45,21,44,2,3,
	4,5,6,7,8,9,10,11,28,1,14,15,57,12,13,26,
	27,43,43,39,40,41,51,52,53,58,59,60,61,62,63,64,
	65,66,67,68,87,88,99,70,119,110,102,104,111,107,109,106,
	105,108,103,69,98,55,74,78,96,79,80,81,75,76,77,71,
	72,73,82,83,86,127,116,117,183,184,185,186,187,188,189,190,
	191,192,193,194,134,138,130,132,128,129,131,137,133,135,136,113,
	115,114,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,121,KEY_UNKNOWN,89,93,124,92,94,95,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	122,123,90,91,85,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,111,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,179,180,
	KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	111,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
	KEY_LEFTCTRL,KEY_LEFTSHIFT,KEY_LEFTALT,KEY_LEFTMETA,
	KEY_RIGHTCTRL,KEY_RIGHTSHIFT,KEY_RIGHTALT,KEY_RIGHTMETA,
	KEY_PLAYPAUSE,166,165,163,161,KEY_VOLUMEUP,KEY_VOLUMEDOWN,KEY_MUTE,
	150,158,159,128,136,177,178,176,142,152,173,140,
	KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,KEY_UNKNOWN,
};

/* Known HID consumer usages. Unknown but valid usages are reported as
 * KEY_UNKNOWN together with MSC_SCAN, matching Linux HID behaviour. */
const nanosic_consumer_map nanosic_consumer_keys[]={
	{0x030,KEY_POWER},{0x031,0x198},{0x032,KEY_SLEEP},{0x034,KEY_SLEEP},
	{0x035,KEY_KBDILLUMTOGGLE},{0x036,0x100},{0x040,139},{0x041,0x161},
	{0x042,103},{0x043,108},{0x044,105},{0x045,106},{0x046,KEY_ESC},
	{0x047,78},{0x048,74},{0x060,0x166},{0x061,0x172},
	{0x063,0x17b},{0x065,212},{0x069,0x18e},{0x06a,0x18f},
	{0x06b,0x191},{0x06c,0x190},{0x06d,0x177},
	{0x06f,KEY_BRIGHTNESSUP},{0x070,KEY_BRIGHTNESSDOWN},
	{0x072,0x1af},{0x073,0x250},{0x074,0x251},{0x075,244},
	{0x076,0x24b},{0x077,0x24c},{0x078,0x24d},
	{0x079,KEY_KBDILLUMUP},{0x07a,KEY_KBDILLUMDOWN},
	{0x07c,KEY_KBDILLUMTOGGLE},{0x082,241},{0x083,0x195},
	{0x084,KEY_ENTER},{0x088,0x178},{0x089,0x179},{0x08a,KEY_WWW},
	{0x08b,0x185},{0x08c,169},{0x08d,0x16a},{0x08e,0x1a0},
	{0x08f,0x1a1},{0x090,0x18c},{0x091,0x17f},{0x092,0x17b},
	{0x093,0x182},{0x094,174},{0x095,138},{0x096,0x180},
	{0x097,0x17a},{0x098,0x17d},{0x09a,0x16e},
	{0x09c,0x192},{0x09d,0x193},{0x0a0,0x17c},
	{0x0b0,KEY_PLAY},{0x0b1,119},{0x0b2,KEY_RECORD},
	{0x0b3,KEY_FASTFORWARD},{0x0b4,KEY_REWIND},{0x0b5,KEY_NEXTSONG},
	{0x0b6,KEY_PREVIOUSSONG},{0x0b7,KEY_STOPCD},{0x0b8,KEY_EJECTCD},
	{0x0b9,0x19a},{0x0bc,0x1b7},{0x0bf,0x199},
	{0x0cd,KEY_PLAYPAUSE},{0x0cf,0x246},{0x0d8,0x24a},
	{0x0d9,0x249},{0x0e2,KEY_MUTE},{0x0e5,209},
	{0x0e9,KEY_VOLUMEUP},{0x0ea,KEY_VOLUMEDOWN},{0x0f5,0x199},
	{0x181,0x240},{0x182,KEY_BOOKMARKS},{0x183,171},
	{0x184,0x1a5},{0x185,0x1a6},{0x186,0x1a7},{0x187,0x1a8},
	{0x188,0x1a9},{0x189,0x1aa},{0x18a,155},{0x18b,0x1ab},
	{0x18c,0x1ac},{0x18d,0x1ad},{0x18e,0x18d},{0x18f,0x241},
	{0x190,0x242},{0x191,219},{0x192,140},{0x193,0x183},
	{0x194,144},{0x196,KEY_WWW},{0x199,216},{0x19c,0x1b1},
	{0x19e,KEY_COFFEE},{0x19f,0x243},{0x1a2,0x244},
	{0x1a3,0x197},{0x1a4,0x19c},{0x1a6,138},{0x1a7,235},
	{0x1ab,0x1b0},{0x1ae,0x176},{0x1b1,0x245},{0x1b4,144},
	{0x1b6,0x1ba},{0x1b7,0x188},{0x1b8,0x189},{0x1bc,0x1ae},
	{0x1bd,0x166},{0x1cb,0x247},{0x1cc,0x254},{0x1cd,0x255},
	{0x1ce,0x256},{0x201,181},{0x202,134},{0x203,206},
	{0x204,174},{0x207,234},{0x208,210},{0x209,130},
	{0x21a,131},{0x21b,133},{0x21c,137},{0x21d,135},{0x21f,136},
	{0x221,KEY_SEARCH},{0x222,0x162},{0x223,KEY_HOMEPAGE},
	{0x224,KEY_BACK},{0x225,KEY_FORWARD},{0x226,128},
	{0x227,KEY_REFRESH},{0x22a,KEY_BOOKMARKS},{0x22d,0x1a2},
	{0x22e,0x1a3},{0x22f,0x1a4},{0x232,0x174},
	{0x233,KEY_SCROLLUP},{0x234,KEY_SCROLLDOWN},{0x23d,176},
	{0x25f,223},{0x269,110},{0x26a,111},{0x279,182},
	{0x289,232},{0x28b,233},{0x28c,231},{0x29d,0x248},
	{0x29f,120},{0x2a2,204},{0x2c7,0x260},{0x2c8,0x261},
	{0x2c9,0x262},{0x2ca,0x263},{0x2cb,0x264},{0x2cc,0x265},
};

const size_t nanosic_consumer_key_count=ARRAY_SIZE(nanosic_consumer_keys);

const uint8_t nanosic_report_len[NANOSIC_ID_MAX-NANOSIC_ID_MIN+1]={
	[NANOSIC_ID_MOUSE-NANOSIC_ID_MIN]=8,
	[NANOSIC_ID_KEYBOARD-NANOSIC_ID_MIN]=9,
	[NANOSIC_ID_CONSUMER-NANOSIC_ID_MIN]=5,
	[NANOSIC_ID_TOUCHPAD-NANOSIC_ID_MIN]=27,
	[NANOSIC_ID_VENDOR_SHORT-NANOSIC_ID_MIN]=16,
	[NANOSIC_ID_VENDOR_LONG-NANOSIC_ID_MIN]=32,
	[NANOSIC_ID_VENDOR_TAIL1-NANOSIC_ID_MIN]=NANOSIC_LEN_REST,
	[NANOSIC_ID_VENDOR_TAIL2-NANOSIC_ID_MIN]=NANOSIC_LEN_REST,
};

uint16_t nanosic_get_le16(const uint8_t*p){
	return (uint16_t)p[0]|(uint16_t)((uint16_t)p[1]<<8);
}

static uint32_t nanosic_get_le32(const uint8_t*p){
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|
		((uint32_t)p[3]<<24);
}

static void nanosic_put_le16(uint8_t*p,uint16_t value){
	p[0]=(uint8_t)value,p[1]=(uint8_t)(value>>8);
}

static void nanosic_put_le32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)value,p[1]=(uint8_t)(value>>8);
	p[2]=(uint8_t)(value>>16),p[3]=(uint8_t)(value>>24);
}

static void nanosic_put_be32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)(value>>24),p[1]=(uint8_t)(value>>16);
	p[2]=(uint8_t)(value>>8),p[3]=(uint8_t)value;
}

int nanosic_read_locked(nanosic*nano,uint8_t channel,uint8_t*buf,uint16_t len){
	uint8_t selector;
	int done=0,r;
	i2c_msg messages[2];
	if(unlikely(!nano||!nano->client||!buf||!len))return EINVAL;
	selector=channel;
	messages[0]=(i2c_msg){
		.addr=nano->client->addr,
		.len=1,
		.buf=&selector,
	};
	messages[1]=(i2c_msg){
		.addr=nano->client->addr,
		.flags=I2C_M_RD,
		.len=len,
		.buf=buf,
	};
	r=i2c_transfer(nano->client->adapter,messages,ARRAY_SIZE(messages),&done);
	return r?r:(done==(int)ARRAY_SIZE(messages)?0:EIO);
}

static int nanosic_write_locked(nanosic*nano,uint8_t channel,const uint8_t*payload,uint16_t len){
	int done=0,r;
	i2c_msg message;
	if(unlikely(!nano||!nano->client||(!payload&&len)||len>NANOSIC_BOOT_FRAME_LEN))return EINVAL;
	nano->tx[0]=channel;
	if(len)memcpy(nano->tx+1,payload,len);
	message=(i2c_msg){
		.addr=nano->client->addr,
		.len=(uint16_t)(len+1),
		.buf=nano->tx,
	};
	r=i2c_transfer(nano->client->adapter,&message,1,&done);
	return r?r:(done==1?0:EIO);
}

int nanosic_send_cmd(nanosic*nano,uint8_t device_id,uint8_t command,const uint8_t*args,uint8_t nargs){
	uint8_t frame[NANOSIC_CMD_LEN]={0},sum=0;
	unsigned end;
	int r;
	if(unlikely(!nano||nargs>NANOSIC_CMD_LEN-9U||(!args&&nargs)))return EINVAL;
	frame[0]=0x32,frame[1]=0;
	frame[3]=(uint8_t)(0x30+nargs),frame[2]=(uint8_t)(0x7f-frame[3]);
	frame[4]=0x80,frame[5]=device_id,frame[6]=command,frame[7]=nargs;
	if(nargs)memcpy(frame+8,args,nargs);
	end=8U+nargs;
	for(unsigned i=5;i<end;i++)sum=(uint8_t)(sum+frame[i]);
	frame[end]=(uint8_t)(sum-1U);
	if((r=mutex_lock(&nano->io_lock))!=0)return r;
	r=nanosic_write_locked(nano,NANOSIC_CHAN_APP,frame,sizeof(frame));
	mutex_unlock(&nano->io_lock);
	return r;
}

static int nanosic_boot_write_locked(nanosic*nano,const uint8_t*payload,uint16_t len){
	int r=nanosic_write_locked(nano,NANOSIC_CHAN_BOOT,payload,len);
	task_msleep(3);
	return r;
}

static int nanosic_boot_cmd_read_locked(nanosic*nano,uint8_t opcode,uint8_t*value){
	int r=nanosic_boot_write_locked(nano,&opcode,1);
	if(r)return r;
	return nanosic_read_locked(nano,NANOSIC_CHAN_BOOT,value,1);
}

static int nanosic_boot_sync_locked(nanosic*nano){
	uint8_t status;
	return nanosic_boot_cmd_read_locked(nano,NANOSIC_BOOT_READ_STATUS,&status);
}

static uint32_t nanosic_word_sum(const uint8_t*data,uint32_t length){
	uint32_t sum=0;
	while(length>=4U){
		sum+=nanosic_get_le32(data);
		data+=4,length-=4;
	}
	return sum;
}

static int nanosic_boot_write_header_locked(nanosic*nano,const uint8_t*image){
	uint8_t frame[NANOSIC_BOOT_HDR_LEN]={0},sum=0;
	uint32_t body_size=nanosic_get_le32(image+NANOSIC_FW_HDR_IMAGE_SIZE);
	frame[0]=NANOSIC_BOOT_WRITE_HEADER;
	memcpy(frame+1,image,7);
	nanosic_put_le16(frame+8,NANOSIC_CHIP_ID);
	nanosic_put_le32(frame+10,NANOSIC_RAM_CODE_SRC);
	nanosic_put_le32(frame+14,NANOSIC_RAM_CODE_DST);
	nanosic_put_le32(frame+18,body_size);
	memcpy(frame+22,image+21,10);
	nanosic_put_le32(frame+53,nanosic_word_sum(image+NANOSIC_FW_HDR_LEN,body_size));
	for(unsigned i=1;i<NANOSIC_BOOT_HDR_LEN-1U;i++)
		sum=(uint8_t)(sum+frame[i]);
	frame[NANOSIC_BOOT_HDR_LEN-1U]=sum;
	return nanosic_boot_write_locked(nano,frame,sizeof(frame));
}

static int nanosic_boot_write_body_locked(nanosic*nano,const uint8_t*body,uint32_t size){
	uint8_t*frame=zalloc(NANOSIC_BOOT_FRAME_LEN);
	uint32_t offset=0;
	int r=0;
	if(unlikely(!frame))return ENOMEM;
	while(offset<size){
		uint32_t chunk=MIN((uint32_t)NANOSIC_BOOT_DATA_MAX,size-offset);
		memzero(frame,NANOSIC_BOOT_FRAME_LEN);
		frame[0]=NANOSIC_BOOT_WRITE_DATA;
		nanosic_put_be32(frame+1,offset);
		nanosic_put_be32(frame+5,chunk);
		memcpy(frame+NANOSIC_BOOT_DATA_OFF,body+offset,chunk);
		if((r=nanosic_boot_write_locked(nano,frame,NANOSIC_BOOT_FRAME_LEN))!=0){
			dev_err(&nano->dev,"firmware block at %u failed: %s",offset,strerror(r));
			break;
		}
		offset+=chunk;
	}
	free(frame);
	return r;
}

static int nanosic_load_image_locked(nanosic*nano,const uint8_t*image,size_t length){
	uint32_t body_size;
	uint8_t opcode;
	int r;
	if(unlikely(length<NANOSIC_FW_HDR_LEN||length-NANOSIC_FW_HDR_LEN>UINT32_MAX))return EINVAL;
	body_size=nanosic_get_le32(image+NANOSIC_FW_HDR_IMAGE_SIZE);
	if(unlikely(!body_size||body_size!=length-NANOSIC_FW_HDR_LEN)){
		dev_err(&nano->dev,"firmware image size %u does not match payload %zu",body_size,length-NANOSIC_FW_HDR_LEN);
		return EINVAL;
	}
	/*
	 * The status byte read between steps is only flow control: the vendor
	 * never examines it, and the ROM loader may not answer it at all.
	 */
	(void)nanosic_boot_sync_locked(nano);
	if((r=nanosic_boot_write_header_locked(nano,image))!=0){
		dev_err(&nano->dev,"image header rejected: %s",strerror(r));
		return r;
	}
	(void)nanosic_boot_sync_locked(nano);
	if((r=nanosic_boot_write_body_locked(nano,image+NANOSIC_FW_HDR_LEN,body_size))!=0)return r;
	opcode=NANOSIC_BOOT_START;
	if((r=nanosic_boot_write_locked(nano,&opcode,1))!=0){
		dev_err(&nano->dev,"image start rejected: %s",strerror(r));
		return r;
	}
	/*
	 * The ROM loader takes the image after START and does not answer until
	 * it is done: a status read 3 ms later never completes, one 300 ms later
	 * returns at once. RUN sent while it is still busy is lost, and the
	 * application never starts.
	 */
	task_msleep(NANOSIC_BOOT_START_SETTLE_MS);
	(void)nanosic_boot_sync_locked(nano);
	opcode=NANOSIC_BOOT_RUN;
	if((r=nanosic_boot_write_locked(nano,&opcode,1))!=0){
		dev_err(&nano->dev,"image run rejected: %s",strerror(r));
		return r;
	}
	dev_dbg(&nano->dev,"loaded %u bytes of RAM firmware",body_size);
	return 0;
}

/* Where Android keeps the image under the same base name. */
static const char*const nanosic_fw_partition_dirs[]={
	"erofs://[block:partlabel:odm]/firmware",
	"erofs://[block:partlabel:vendor]/firmware",
};

/* A missing image defers the probe: the partition holding it may not be scanned yet. */
int nanosic_request_firmware(nanosic*nano,const firmware**fw){
	int r=request_firmware(fw,NANOSIC_FW_NAME,&nano->dev);
	for(unsigned i=0;firmware_missing(r)&&i<ARRAY_SIZE(nanosic_fw_partition_dirs);i++)
		r=request_firmware_in(fw,nanosic_fw_partition_dirs[i],NANOSIC_FW_NAME,&nano->dev);
	if(firmware_missing(r))return EPROBE_DEFER;
	if(r)dev_err(&nano->dev,"cannot load %s: %s",NANOSIC_FW_NAME,strerror(r));
	else if((*fw)->size<=NANOSIC_FW_IMAGE_OFF+NANOSIC_FW_HDR_LEN){
		dev_err(&nano->dev,"%s is too small (%zu bytes)",NANOSIC_FW_NAME,(*fw)->size);
		release_firmware(*fw);
		*fw=NULL;
		r=EINVAL;
	}
	return r;
}

int nanosic_boot_firmware(nanosic*nano,const firmware*fw){
	uint8_t opcode,id=0;
	int r;
	if((r=mutex_lock(&nano->io_lock))!=0)return r;
	/* A freshly reset MCU answers the boot id query; otherwise its ROM loader is not listening. */
	opcode=NANOSIC_BOOT_READ_ID;
	if((r=nanosic_boot_write_locked(nano,&opcode,1))!=0)
		dev_err(&nano->dev,"boot id query not accepted: %s",strerror(r));
	else if((r=nanosic_read_locked(nano,NANOSIC_CHAN_BOOT,&id,1))!=0)
		dev_err(&nano->dev,"no answer to the boot id query: %s",strerror(r));
	else if(id!=NANOSIC_BOOT_ID){
		dev_err(&nano->dev,"bad boot id 0x%02x, expected 0x%02x",id,NANOSIC_BOOT_ID);
		r=ENODEV;
	}else r=nanosic_load_image_locked(nano,fw->data+NANOSIC_FW_IMAGE_OFF,fw->size-NANOSIC_FW_IMAGE_OFF);
	mutex_unlock(&nano->io_lock);
	return r;
}
