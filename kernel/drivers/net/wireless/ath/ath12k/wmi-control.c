/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include<kernel/net/mac80211.h>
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

int ath12k_wmi_vdev_encap(struct ath12k_wmi_command*c,unsigned vdev,bool receive,unsigned encap){
	uint32_t words[]={vdev,receive?0x5b:0x30,encap};
	if(vdev>255||encap>2)return EINVAL;
	return ath12k_wmi_command(c,ATH12K_WMI_VDEV_PARAM,ATH12K_WMI_TAG_VDEV_PARAM,words,3);
}

int ath12k_wmi_install_key(struct ath12k_wmi_command*c,unsigned vdev,
	const uint8_t address[6],unsigned index,bool pairwise,unsigned cipher,
	const void*key,size_t length,uint64_t pn){
	uint32_t words[25]={0};
	int r;
	if(!c)return EINVAL;
	c->length=0;
	if(!address||vdev>255||index>7||(pairwise&&index)||
		(length!=0&&length!=16&&length!=32)||(!key&&length)||pn>>48||
		(cipher!=0&&cipher!=2&&cipher!=4&&cipher!=7)||(length&&!cipher))return EINVAL;
	/* TKIP: a 16 byte key with Tx and Rx Michael keys, group only. */
	if((cipher==2)!=(length==32)||(cipher==2&&pairwise))
		return EINVAL;
	words[0]=vdev,words[3]=index,words[4]=!pairwise,words[5]=cipher;
	words[6]=pn,words[7]=pn>>32,words[20]=length;
	if(cipher==2){
		words[21]=8;
		words[22]=8;
	}
	if((r=ath12k_wmi_command(c,ATH12K_WMI_VDEV_KEY,ATH12K_WMI_TAG_VDEV_KEY,words,ARRAY_SIZE(words))))return r;
	memcpy(c->data+12,address,6);
	return append(c,ATH12K_WMI_ARRAY_BYTES,key,length);
}

static int peer_parameter(struct ath12k_wmi_command*c,unsigned vdev,
	const uint8_t address[6],unsigned parameter,unsigned value){
	uint32_t words[]={vdev,0,0,parameter,value};
	if(!c)return EINVAL;
	c->length=0;
	if(!address||vdev>255||(address[0]&1))return EINVAL;
	int r=ath12k_wmi_command(c,ATH12K_WMI_PEER_PARAM,ATH12K_WMI_TAG_PEER_PARAM,words,ARRAY_SIZE(words));
	if(!r)memcpy(c->data+12,address,6);
	return r;
}

int ath12k_wmi_peer_authorize(struct ath12k_wmi_command*c,unsigned vdev,
	const uint8_t address[6],bool authorized){
	return peer_parameter(c,vdev,address,3,authorized);
}

int ath12k_wmi_peer_routing(struct ath12k_wmi_command*c,unsigned vdev,const uint8_t address[6]){
	return peer_parameter(c,vdev,address,19,3);
}

int ath12k_wmi_peer_reorder(struct ath12k_wmi_command*c,unsigned vdev,
	const uint8_t address[6],unsigned tid,uint64_t queue){
	uint32_t words[]={vdev,0,0,tid,queue,queue>>32,tid,1,1};
	if(!c)return EINVAL;
	c->length=0;
	if(!address||vdev>255||(address[0]&1)||tid>16||!queue||(queue&127)||queue>>40)return EINVAL;
	int r=ath12k_wmi_command(c,ATH12K_WMI_PEER_REORDER,ATH12K_WMI_TAG_REORDER,words,ARRAY_SIZE(words));
	if(!r)memcpy(c->data+12,address,6);
	return r;
}

int ath12k_wmi_set_country(struct ath12k_wmi_command*c,unsigned pdev,const uint8_t alpha2[2]){
	uint32_t words[2];
	if(!c)return EINVAL;
	c->length=0;
	if(pdev>3||!alpha2||!((alpha2[0]=='0'&&alpha2[1]=='0')||
		(alpha2[0]>='A'&&alpha2[0]<='Z'&&alpha2[1]>='A'&&alpha2[1]<='Z')))return EINVAL;
	words[0]=pdev,words[1]=alpha2[0]|((uint32_t)alpha2[1]<<8);
	return ath12k_wmi_command(c,ATH12K_WMI_SET_COUNTRY,ATH12K_WMI_TAG_SET_COUNTRY,words,2);
}

int ath12k_wmi_peer_create(struct ath12k_wmi_command*c,unsigned vdev,const uint8_t address[6]){
	uint32_t words[]={vdev,0,0,0},mlo[]={htole32((0x3d5U<<16)|4),0};
	int r;
	if(!c||!address||vdev>255||(address[0]&1)||!memcmp(address,(uint8_t[6]){0},6))return EINVAL;
	if((r=ath12k_wmi_command(c,ATH12K_WMI_PEER_CREATE,ATH12K_WMI_TAG_PEER_CREATE,words,4)))return r;
	memcpy(c->data+12,address,6);
	return append(c,ATH12K_WMI_ARRAY_STRUCT,mlo,sizeof(mlo));
}

int ath12k_wmi_peer_assoc(struct ath12k_wmi_command*c,unsigned vdev,
	const uint8_t address[6],unsigned aid,unsigned caps,unsigned frequency,const void*ies,size_t length,bool pmf,bool qos){
	static const uint8_t supported[]={2,4,11,22,12,18,24,36,48,72,96,108};
	uint32_t words[61]={0},vht[4]={0};
	uint8_t rates[12]={0};
	unsigned count=0,flags=1;
	int r;
	if(!c||!address||vdev>255||!aid||aid>2007||(!ies&&length))return EINVAL;
	for(size_t offset=0;offset<length;){
		const uint8_t*ie=ies+offset;
		if(length-offset<2||ie[1]>length-offset-2)return EBADMSG;
		if(ie[0]==48)flags|=BIT(2);
		if(ie[0]==221&&ie[1]>=4&&!memcmp(ie+2,(uint8_t[]){0,0x50,0xf2,1},4))flags|=BIT(2)|BIT(4);
		if(ie[0]==1||ie[0]==50)for(unsigned i=0;i<ie[1];i++){
			unsigned rate=ie[2+i]&127,j;
			for(j=frequency<2500?0:4;j<ARRAY_SIZE(supported);j++)if(supported[j]==rate)break;
			if(j==ARRAY_SIZE(supported)){if(ie[2+i]&128)return ENOTSUP;continue;}
			if(frequency<2500&&rate!=2&&rate!=4&&rate!=11&&rate!=22&&
				rate!=12&&rate!=24&&rate!=48&&rate!=108){if(ie[2+i]&128)return ENOTSUP;continue;}
			for(j=0;j<count;j++)if(rates[j]==rate)break;
			if(j==count&&count<sizeof(rates))rates[count++]=rate;
		}
		offset+=2+ie[1];
	}
	if(!count)return ENOTSUP;
	if(flags&BIT(2))flags&=~BIT(0);
	if(pmf)flags|=BIT(27);
	if(qos)flags|=BIT(1);
	words[2]=vdev,words[3]=1,words[4]=aid,words[5]=flags;
	words[6]=caps,words[7]=10,words[12]=1,words[14]=frequency<2500?1:0,words[17]=count;
	if((r=ath12k_wmi_command(c,ATH12K_WMI_PEER_ASSOC,ATH12K_WMI_TAG_PEER_ASSOC,words,ARRAY_SIZE(words))))return r;
	memcpy(c->data+8,address,6);
	if((r=append(c,ATH12K_WMI_ARRAY_BYTES,rates,(count+3)&~3U)))return r;
	if((r=append(c,ATH12K_WMI_ARRAY_BYTES,NULL,0)))return r;
	if((r=append(c,ATH12K_WMI_TAG_VHT_RATES,vht,sizeof(vht))))return r;
	/* Legacy association has no HE, MLO, partner-link or EHT rates. */
	for(unsigned i=0;i<4;i++)if((r=append(c,ATH12K_WMI_ARRAY_STRUCT,NULL,0)))return r;
	return 0;
}

int ath12k_wmi_wmm(struct ath12k_wmi_command*c,unsigned vdev,const struct ieee80211_tx_queue_params*params){
	uint32_t words[30]={vdev};
	if(!c||!params||vdev>255)return EINVAL;
	for(unsigned i=0;i<IEEE80211_NUM_ACS;i++){
		unsigned queue=i<2?i+2:3-i,at=1+i*7;
		const struct ieee80211_tx_queue_params*p=&params[queue];
		if(p->aifs<2||p->aifs>15||!p->cw_min||p->cw_min>p->cw_max)return EINVAL;
		words[at]=(ATH12K_WMI_TAG_VDEV_WMM<<16)|24;
		words[at+1]=p->cw_min,words[at+2]=p->cw_max,words[at+3]=p->aifs;
		words[at+4]=p->txop,words[at+5]=p->acm;
	}
	return ath12k_wmi_command(c,ATH12K_WMI_VDEV_WMM,ATH12K_WMI_TAG_VDEV_WMM,words,ARRAY_SIZE(words));
}

int ath12k_wmi_sta_ps_mode(struct ath12k_wmi_command*c,unsigned vdev,bool enable){
	uint32_t words[]={vdev,enable};
	if(!c||vdev>255)return EINVAL;
	return ath12k_wmi_command(c,ATH12K_WMI_STA_PS_MODE,ATH12K_WMI_TAG_STA_PS_MODE,
		words,ARRAY_SIZE(words));
}

int ath12k_wmi_sta_ps_param(struct ath12k_wmi_command*c,unsigned vdev,
	unsigned param,unsigned value){
	uint32_t words[]={vdev,param,value};
	if(!c||vdev>255||param>ATH12K_WMI_STA_PS_PSPOLL_COUNT)return EINVAL;
	return ath12k_wmi_command(c,ATH12K_WMI_STA_PS_PARAM,ATH12K_WMI_TAG_STA_PS_PARAM,
		words,ARRAY_SIZE(words));
}

static int channel_words(const struct ath12k_wmi_channel*c,uint32_t words[7],bool scan){
	unsigned f,power;
	if(!c||c->power>30)return EINVAL;
	f=c->frequency;
	if(!((f>=2412&&f<=2472&&!((f-2412)%5))||f==2484||
		(f>=5180&&f<=5885&&!(f%5))))return EINVAL;
	words[0]=(ATH12K_WMI_TAG_CHANNEL<<16)|24;
	words[1]=words[2]=f,words[3]=0;
	words[4]=(f<2500?1:0)|((c->passive||c->radar)?BIT(7):0)|(c->radar?BIT(10):0)|(scan?BIT(17):0);
	power=c->power*(scan?2:1);
	words[5]=(power<<8)|(power<<16),words[6]=power<<8;
	for(unsigned i=0;i<7;i++)words[i]=htole32(words[i]);
	return 0;
}

int ath12k_wmi_vdev_start(struct ath12k_wmi_command*c,unsigned vdev,
	const struct ath12k_wmi_channel*channel,unsigned chains,bool restart){
	uint32_t fields[28]={vdev,0,100,1},words[7];
	int r;
	if(!c||vdev>255||!chains||chains>8)return EINVAL;
	if((r=channel_words(channel,words,false)))return r;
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
	uint32_t header;
	size_t offset;
	int r;
	if(!c||!channels||!count||count>64||pdev>3)return EINVAL;
	for(unsigned i=0;i<count;i++)if((r=channel_words(&channels[i],words+i*7,true)))return r;
	if((r=ath12k_wmi_command(c,ATH12K_WMI_SCAN_CHANNELS,
		ATH12K_WMI_TAG_SCAN_CHANNELS,fields,ARRAY_SIZE(fields))))return r;
	offset=c->length;
	if((r=append(c,ATH12K_WMI_ARRAY_STRUCT,words,count*28)))return r;
	/* Match the reference command's legacy array length. */
	header=htole32((ATH12K_WMI_ARRAY_STRUCT<<16)|(count*28-4));
	memcpy(c->data+offset,&header,4);
	return 0;
}

int ath12k_wmi_scan_start(struct ath12k_wmi_command*c,unsigned vdev,unsigned scan,
	const uint32_t*frequencies,unsigned count,const void*ssid,size_t ssid_length,bool active){
	uint32_t fields[39]={scan,0xa001,vdev,1,0x1f,50,150,50,500,0,0,0,20000,5};
	uint32_t channels[64],name[9]={htole32(ssid_length)};
	uint8_t bssid[8]={255,255,255,255,255,255};
	int r;
	if(!c||!frequencies||!count||count>64||vdev>255||scan<0xa000||
		scan>0xafff||ssid_length>32||(!ssid&&ssid_length))return EINVAL;
	for(unsigned i=0;i<count;i++){
		uint32_t words[7];
		struct ath12k_wmi_channel channel={.frequency=frequencies[i]};
		if((r=channel_words(&channel,words,false)))return r;
		channels[i]=htole32(frequencies[i]);
	}
	fields[14]=BIT(4)|(active?0:1);
	fields[16]=count,fields[17]=1,fields[18]=active||ssid_length?1:0;
	fields[36]=70,fields[37]=70;
	if(ssid_length)memcpy(name+1,ssid,ssid_length);
	if((r=ath12k_wmi_command(c,ATH12K_WMI_SCAN,
		ATH12K_WMI_TAG_SCAN_START,fields,ARRAY_SIZE(fields))))return r;
	if((r=append(c,ATH12K_WMI_ARRAY_U32,channels,count*4)))return r;
	if((r=append(c,19,name,fields[18]?sizeof(name):0)))return r;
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

struct find{const void*data;size_t length;unsigned tag;bool first;};

static int find_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct find*f=context;
	if(tag!=f->tag)return 0;
	if(f->data)return f->first?0:EBADMSG;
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

struct rules{struct ath12k_wmi_reg_domain*domain;unsigned count,keep;bool legacy;};

/* An empty slot is the whole rule zero: frequency, bandwidth and power, flags, and an ext rule's PSD. */
static bool reg_rule_empty(const void*data,bool legacy){
	for(unsigned offset=0;offset<(legacy?12U:16U);offset+=4)
		if(get32(data+offset))return false;
	return true;
}

static int reg_rule(unsigned tag,const void*data,size_t length,void*context){
	struct rules*p=context;
	unsigned frequency,power;
	if((tag!=608&&(p->legacy||tag!=0x3a9))||length<(p->legacy?12U:16U)||p->count>=1024)return EBADMSG;
	frequency=get32(data),power=get32(data+4);
	unsigned low=frequency&65535,high=frequency>>16,bw=power&65535;
	if(p->count>=p->keep&&reg_rule_empty(data,p->legacy)){
		p->count++;
		return 0;
	}
	if(low>=high||!bw||bw>320||bw>high-low)return EBADMSG;
	if(p->count<p->keep)p->domain->rules[p->count]=(struct ath12k_wmi_rule){
		.low=low,.high=high,.bandwidth=bw,.power=(power>>16)&255,.flags=get32(data+8)&65535,
	};
	p->count++;
	return 0;
}

int ath12k_wmi_reg_decode(const void*data,size_t length,struct ath12k_wmi_reg_domain*domain){
	const void*header;
	size_t bytes;
	struct find array={.tag=ATH12K_WMI_ARRAY_STRUCT,.first=true};
	unsigned count,total;
	bool legacy;
	int r;
	if(!domain)return EINVAL;
	*domain=(struct ath12k_wmi_reg_domain){0};
	if(!data||length<4)return EBADMSG;
	unsigned event=get32(data)&0xffffff;
	if(event!=0x3a003&&event!=0x3a001)return EBADMSG;
	legacy=event==0x3a001;
	if((r=ath12k_wmi_find(data,length,legacy?609:0x3aa,&header,&bytes)))return r;
	if(bytes<(legacy?56U:312U)||get32(header)>5||get32(header+4)>=ATH12K_WMI_MAX_PHYS)return EBADMSG;
	if(get32(header)){
		domain->status=get32(header),domain->phy=get32(header+4);
		memcpy(domain->country,header+8,2);
		return 0;
	}
	if(get32(header+48)>32||get32(header+52)>32)return E2BIG;
	count=total=get32(header+48)+get32(header+52);
	for(unsigned i=63;!legacy&&i<78;i++){
		unsigned n=get32(header+i*4);
		if(n>64)return E2BIG;
		total+=n;
	}
	if(!total)return EBADMSG;
	if((r=ath12k_wmi_tlvs(data+4,length-4,find_tlv,&array)))return r;
	if(!array.data)return ENOENT;
	struct rules p={.domain=domain,.keep=count,.legacy=legacy};
	if((r=ath12k_wmi_tlvs(array.data,array.length,reg_rule,&p)))goto fail;
	if(p.count!=total){r=EBADMSG;goto fail;}
	domain->phy=get32(header+4),domain->count=count,domain->valid=true;
	memcpy(domain->country,header+8,2);
	return 0;
fail:
	*domain=(struct ath12k_wmi_reg_domain){0};
	return r;
}
