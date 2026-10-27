/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include"wmi-control.h"

static uint32_t get32(const void*data){
	uint32_t value;
	memcpy(&value,data,4);
	return le32toh(value);
}

static int append(struct ath12k_wmi_command*c,unsigned tag,const void*data,size_t length){
	uint32_t header;
	if(tag>65535||length>65535||(!data&&length))return EINVAL;
	if(c->length>sizeof(c->data)-4||length>sizeof(c->data)-4-c->length)return EMSGSIZE;
	header=htole32((tag<<16)|length);
	memcpy(c->data+c->length,&header,4);
	if(length)memcpy(c->data+c->length+4,data,length);
	c->length+=length+4;
	return 0;
}

int ath12k_wmi_command(struct ath12k_wmi_command*c,unsigned id,
	unsigned tag,const uint32_t*words,size_t count){
	uint32_t value;
	int r;
	if(!c)return EINVAL;
	c->length=0;
	if(!id||id>0xffffff||(!words&&count))return EINVAL;
	if(count>(sizeof(c->data)-8)/4)return EMSGSIZE;
	value=htole32(id);
	memcpy(c->data,&value,4),c->length=4;
	if((r=append(c,tag,words,count*4))){c->length=0;return r;}
	for(size_t i=0;i<count;i++){
		value=htole32(words[i]);
		memcpy(c->data+8+i*4,&value,4);
	}
	return 0;
}

int ath12k_wmi_vdev_create(struct ath12k_wmi_command*c,unsigned vdev,
	unsigned pdev,unsigned chains,const uint8_t address[6]){
	uint32_t fields[]={vdev,2,0,0,0,2,pdev,1,0,0,255},streams[8];
	int r;
	if(!c||!address||vdev>255||pdev>3||!chains||chains>8||
		(address[0]&1)||!memcmp(address,(uint8_t[6]){0},6))return EINVAL;
	if((r=ath12k_wmi_command(c,ATH12K_WMI_VDEV_CREATE,
		ATH12K_WMI_TAG_VDEV_CREATE,fields,ARRAY_SIZE(fields))))return r;
	memcpy(c->data+20,address,6);
	for(unsigned i=0;i<2;i++){
		streams[i*4]=htole32((ATH12K_WMI_TAG_STREAMS<<16)|12);
		streams[i*4+1]=htole32(i);
		streams[i*4+2]=streams[i*4+3]=htole32(chains);
	}
	return append(c,ATH12K_WMI_ARRAY_STRUCT,streams,sizeof(streams));
}

static int channel_words(const struct ath12k_wmi_channel*c,uint32_t words[7]){
	unsigned f;
	if(!c||c->power>30)return EINVAL;
	f=c->frequency;
	if(!((f>=2412&&f<=2472&&!((f-2412)%5))||f==2484||
		(f>=5180&&f<=5885&&!(f%5))))return EINVAL;
	words[0]=(ATH12K_WMI_TAG_CHANNEL<<16)|24;
	words[1]=words[2]=f,words[3]=0;
	words[4]=(f<2500?1:0)|(c->passive?BIT(7):0);
	words[5]=(c->power<<8)|(c->power<<16),words[6]=c->power<<8;
	for(unsigned i=0;i<7;i++)words[i]=htole32(words[i]);
	return 0;
}

int ath12k_wmi_vdev_start(struct ath12k_wmi_command*c,unsigned vdev,
	const struct ath12k_wmi_channel*channel,unsigned chains,bool restart){
	uint32_t fields[28]={vdev,0,100,1},words[7];
	int r;
	if(!c||vdev>255||!chains||chains>8)return EINVAL;
	if((r=channel_words(channel,words)))return r;
	fields[18]=fields[19]=chains;
	fields[24]=1;
	if((r=ath12k_wmi_command(c,restart?ATH12K_WMI_VDEV_RESTART:ATH12K_WMI_VDEV_START,
		ATH12K_WMI_TAG_VDEV_START,fields,ARRAY_SIZE(fields))))return r;
	if(sizeof(words)>sizeof(c->data)-c->length)return EMSGSIZE;
	memcpy(c->data+c->length,words,sizeof(words)),c->length+=sizeof(words);
	return append(c,ATH12K_WMI_ARRAY_STRUCT,NULL,0);
}

int ath12k_wmi_scan_channels(struct ath12k_wmi_command*c,unsigned pdev,
	const struct ath12k_wmi_channel*channels,unsigned count){
	uint32_t fields[]={count,0,pdev},words[7*64];
	int r;
	if(!c||!channels||!count||count>64||pdev>3)return EINVAL;
	for(unsigned i=0;i<count;i++)if((r=channel_words(&channels[i],words+i*7)))return r;
	if((r=ath12k_wmi_command(c,ATH12K_WMI_SCAN_CHANNELS,
		ATH12K_WMI_TAG_SCAN_CHANNELS,fields,ARRAY_SIZE(fields))))return r;
	return append(c,ATH12K_WMI_ARRAY_STRUCT,words,count*28);
}

int ath12k_wmi_scan_start(struct ath12k_wmi_command*c,unsigned vdev,unsigned scan,
	const uint32_t*frequencies,unsigned count,const void*ssid,size_t ssid_length,bool active){
	uint32_t fields[39]={scan,0xa001,vdev,1,0x7ff,40,120,50,500,20,0,50,20000,5};
	uint32_t channels[64],name[9]={htole32(ssid_length)};
	uint8_t bssid[8]={255,255,255,255,255,255};
	int r;
	if(!c||!frequencies||!count||count>64||vdev>255||scan<0xa000||
		scan>0xafff||ssid_length>32||(!ssid&&ssid_length))return EINVAL;
	for(unsigned i=0;i<count;i++){
		uint32_t words[7];
		struct ath12k_wmi_channel channel={.frequency=frequencies[i]};
		if((r=channel_words(&channel,words)))return r;
		channels[i]=htole32(frequencies[i]);
	}
	fields[14]=0x2|0x4|0x8|0x80|(active?0:1);
	fields[16]=count,fields[17]=1,fields[18]=ssid_length?1:0,fields[20]=3;
	fields[35]=40,fields[36]=40,fields[37]=120;
	if(ssid_length)memcpy(name+1,ssid,ssid_length);
	if((r=ath12k_wmi_command(c,ATH12K_WMI_SCAN,
		ATH12K_WMI_TAG_SCAN_START,fields,ARRAY_SIZE(fields))))return r;
	if((r=append(c,ATH12K_WMI_ARRAY_U32,channels,count*4)))return r;
	if((r=append(c,19,name,ssid_length?sizeof(name):0)))return r;
	if((r=append(c,19,bssid,sizeof(bssid))))return r;
	return append(c,ATH12K_WMI_ARRAY_BYTES,NULL,0);
}

int ath12k_wmi_mgmt_send(struct ath12k_wmi_command*c,unsigned vdev,unsigned cookie,
	unsigned frequency,uint64_t dma,const void*data,size_t length){
	uint32_t fields[]={vdev,cookie,frequency,dma,dma>>32,length,MIN(length,64U),0};
	uint8_t download[64]={0};
	size_t bytes=MIN(length,sizeof(download));
	int r;
	if(!c||!data||vdev>255||!cookie||cookie>0xfffff||!dma||dma>>40)return EINVAL;
	if(length<24||length>2048)return EMSGSIZE;
	if((r=ath12k_wmi_command(c,ATH12K_WMI_MGMT_TX,
		ATH12K_WMI_TAG_MGMT_TX,fields,ARRAY_SIZE(fields))))return r;
	memcpy(download,data,bytes);
	return append(c,ATH12K_WMI_ARRAY_BYTES,download,(bytes+3)&~3U);
}

struct find{const void*data;size_t length;unsigned tag;};

static int find_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct find*f=context;
	if(tag!=f->tag)return 0;
	if(f->data)return EBADMSG;
	f->data=data,f->length=length;
	return 0;
}

int ath12k_wmi_find(const void*data,size_t length,unsigned tag,const void**value,size_t*bytes){
	struct find f={.tag=tag};
	int r;
	if(!value||!bytes)return EINVAL;
	*value=NULL,*bytes=0;
	if(!data||length<4)return EBADMSG;
	if((r=ath12k_wmi_tlvs(data+4,length-4,find_tlv,&f)))return r;
	if(!f.data)return ENOENT;
	*value=f.data,*bytes=f.length;
	return 0;
}

int ath12k_wmi_mgmt_decode(const void*data,size_t length,struct ath12k_wmi_mgmt_rx*frame){
	const void*header,*payload;
	size_t bytes,size;
	unsigned channel,frequency,n;
	int r;
	if(!frame)return EINVAL;
	*frame=(struct ath12k_wmi_mgmt_rx){0};
	if(!data||length<4||(get32(data)&0xffffff)!=0x7001)return EBADMSG;
	if((r=ath12k_wmi_find(data,length,ATH12K_WMI_TAG_MGMT_RX,&header,&bytes)))return r;
	if(bytes<68)return EBADMSG;
	if((r=ath12k_wmi_find(data,length,ATH12K_WMI_ARRAY_BYTES,&payload,&size)))return r;
	n=get32(header+16),channel=get32(header),frequency=get32(header+64);
	if(n<24||n>size||get32(header+20))return EBADMSG;
	if(frequency<5955||frequency>7115){
		if(channel>=1&&channel<=13)frequency=2407+channel*5;
		else if(channel==14)frequency=2484;
		else if(channel>=36&&channel<=177)frequency=5000+channel*5;
		else return EBADMSG;
	}
	if(get32(header+4)>127)return EBADMSG;
	if(get32(header+60)>3)return EBADMSG;
	frame->data=payload,frame->length=n,frame->frequency=frequency;
	frame->signal=(int)get32(header+4)-95,frame->pdev=get32(header+60);
	return 0;
}
