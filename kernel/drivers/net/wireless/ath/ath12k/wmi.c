/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include"wmi.h"
#include"dp.h"

static uint32_t get32(const void*data){
	uint32_t value;
	memcpy(&value,data,4);
	return le32toh(value);
}

static void copy32(void*to,const void*from,size_t length){
	for(size_t i=0;i<length;i+=4){
		uint32_t value=get32(from+i);
		memcpy(to+i,&value,4);
	}
}

int ath12k_wmi_tlvs(const void*data,size_t length,ath12k_wmi_tlv_fn visit,void*context){
	const uint8_t*ptr=data;
	int r;
	if((!data&&length)||!visit)return EINVAL;
	while(length){
		uint32_t header;
		unsigned bytes,tag;
		if(length<4)return EBADMSG;
		header=get32(ptr),bytes=header&0xffff,tag=header>>16;
		ptr+=4,length-=4;
		if(bytes>length)return EBADMSG;
		if((r=visit(tag,ptr,bytes,context)))return r;
		ptr+=bytes,length-=bytes;
	}
	return 0;
}

bool ath12k_wmi_service_supported(const struct ath12k_wmi_caps*caps,unsigned service){
	return caps&&service<ARRAY_SIZE(caps->services)*32&&
		(caps->services[service/32]&BIT(service%32));
}

bool ath12k_wmi_capabilities_ready(const struct ath12k_wmi_caps*caps){
	return caps&&caps->service_seen&&caps->extended&&
		(!ath12k_wmi_service_supported(caps,220)||caps->extended2);
}

struct parse{
	struct ath12k_wmi_caps*caps;
	unsigned event,arrays,expected_modes;
	bool fixed,bitmap,soc_modes,soc_phys;
};

static int mode_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct ath12k_wmi_caps*caps=context;
	struct ath12k_wmi_mode*mode;
	if(tag!=ATH12K_WMI_TAG_MODE||length<sizeof(*mode))return EBADMSG;
	if(caps->num_modes>=ARRAY_SIZE(caps->modes))return E2BIG;
	mode=&caps->modes[caps->num_modes];
	copy32(mode,data,sizeof(*mode));
	if(mode->phys&~7U)return ENOTSUP;
	for(unsigned i=0;i<caps->num_modes;i++)if(caps->modes[i].id==mode->id)return EBADMSG;
	caps->num_modes++;
	return 0;
}

static int mac_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct ath12k_wmi_caps*caps=context;
	struct ath12k_wmi_mac_phy*mac;
	if(tag!=ATH12K_WMI_TAG_MAC_PHY||length<sizeof(*mac))return EBADMSG;
	if(caps->num_mac>=ARRAY_SIZE(caps->mac))return E2BIG;
	mac=&caps->mac[caps->num_mac];
	copy32(mac,data,sizeof(*mac));
	if(mac->phy>=ATH12K_WMI_MAX_PHYS||
		!mac->bands||(mac->bands&~3U))return ENOTSUP;
	for(unsigned i=0;i<caps->num_mac;i++)
		if(caps->mac[i].mode==mac->mode&&caps->mac[i].phy==mac->phy)return EBADMSG;
	caps->num_mac++;
	return 0;
}

static int reg_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct ath12k_wmi_caps*caps=context;
	struct ath12k_wmi_reg_phy*reg;
	if(tag!=ATH12K_WMI_TAG_REG_PHY||length<sizeof(*reg))return EBADMSG;
	if(caps->num_reg>=ARRAY_SIZE(caps->reg))return E2BIG;
	reg=&caps->reg[caps->num_reg];
	copy32(reg,data,sizeof(*reg));
	if(reg->phy>=ATH12K_WMI_MAX_PHYS||reg->low2g>reg->high2g||reg->low5g>reg->high5g)
		return EBADMSG;
	for(unsigned i=0;i<caps->num_reg;i++)if(caps->reg[i].phy==reg->phy)return EBADMSG;
	caps->num_reg++;
	return 0;
}

static int service_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct parse*p=context;
	struct ath12k_wmi_caps*caps=p->caps;
	if(tag==ATH12K_WMI_TAG_SERVICE){
		if(p->fixed||length<sizeof(caps->service))return EBADMSG;
		copy32(&caps->service,data,sizeof(caps->service));
		if(!caps->service.rf_chains||caps->service.rf_chains>8)return ENOTSUP;
		if(caps->service.mem_requests)return ENOTSUP;
		p->fixed=true;
	}else if(tag==ATH12K_WMI_ARRAY_U32&&!p->bitmap){
		if(length<128)return EBADMSG;
		for(unsigned i=0;i<128;i++){
			unsigned word=i/32,bit=i%32;
			if(get32(data+(i/4)*4)&BIT(i%4))caps->services[word]|=BIT(bit);
			else caps->services[word]&=~BIT(bit);
		}
		p->bitmap=true;
	}
	return 0;
}

static int extended_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct parse*p=context;
	struct ath12k_wmi_caps*caps=p->caps;
	if(tag==ATH12K_WMI_TAG_SERVICE_EXT){
		if(p->fixed||length<sizeof(struct ath12k_wmi_ext))return EBADMSG;
		p->fixed=true;
	}else if(tag==ATH12K_WMI_TAG_SOC_MODES){
		if(p->soc_modes||length<8)return EBADMSG;
		if(!get32(data)||get32(data)>ATH12K_WMI_MAX_MODES)return ENOTSUP;
		p->expected_modes=get32(data);
		p->soc_modes=true;
	}else if(tag==ATH12K_WMI_TAG_SOC_PHYS){
		if(p->soc_phys||length<4)return EBADMSG;
		caps->num_phys=get32(data);
		if(!caps->num_phys||caps->num_phys>ATH12K_WMI_MAX_PHYS)return ENOTSUP;
		p->soc_phys=true;
	}else if(tag==ATH12K_WMI_ARRAY_STRUCT){
		switch(p->arrays++){
			case 0:return ath12k_wmi_tlvs(data,length,mode_tlv,caps);
			case 1:return ath12k_wmi_tlvs(data,length,mac_tlv,caps);
			case 2:return ath12k_wmi_tlvs(data,length,reg_tlv,caps);
			default:break;
		}
	}
	return 0;
}

static int extended2_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct parse*p=context;
	if(tag==ATH12K_WMI_TAG_SERVICE_EXT2){
		if(p->fixed||length<sizeof(struct ath12k_wmi_ext2))return EBADMSG;
		p->caps->reg_db=get32(data),p->caps->target_flags=get32(data+28);
		p->fixed=true;
	}
	return 0;
}

static int available_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct parse*p=context;
	unsigned offset;
	if(tag==ATH12K_WMI_ARRAY_U32){
		if(p->bitmap||length<16||(length%4))return EBADMSG;
		if(length>sizeof(p->caps->services)-256/8)return E2BIG;
		for(unsigned i=0;i<length/4;i++)p->caps->services[256/32+i]|=get32(data+i*4);
		p->bitmap=true;
		return 0;
	}
	if(tag!=ATH12K_WMI_TAG_SERVICE_AVAILABLE)return 0;
	if(p->fixed||length<20)return EBADMSG;
	offset=get32(data);
	if((offset%32)||offset>512-128)return ENOTSUP;
	for(unsigned i=0;i<4;i++)p->caps->services[offset/32+i]|=get32(data+4+i*4);
	p->fixed=true;
	return 0;
}

static int ready_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct parse*p=context;
	if(tag==ATH12K_WMI_TAG_READY){
		uint8_t address[6];
		if(p->fixed||length<60)return EBADMSG;
		if(get32(data+32))return EREMOTEIO;
		memcpy(address,data+24,6);
		if(address[0]&1||!memcmp(address,(uint8_t[6]){0},6))return EBADMSG;
		memcpy(p->caps->address,address,6);
		p->fixed=true;
	}
	return 0;
}

int ath12k_wmi_event(struct ath12k_wmi_caps*caps,const void*data,size_t length){
	struct parse p={.caps=caps};
	ath12k_wmi_tlv_fn visit;
	int r;
	if(!caps||!data||length<4)return EBADMSG;
	p.event=get32(data)&0xffffff;
	switch(p.event){
		case ATH12K_WMI_SERVICE_READY:
			if(caps->service_seen)return EPROTO;
			visit=service_tlv;
			break;
		case ATH12K_WMI_SERVICE_EXT:
			if(!caps->service_seen||caps->extended)return EPROTO;
			visit=extended_tlv;
			break;
		case ATH12K_WMI_SERVICE_EXT2:
			if(!caps->extended||caps->extended2)return EPROTO;
			visit=extended2_tlv;
			break;
		case ATH12K_WMI_SERVICE_AVAILABLE:visit=available_tlv;break;
		case ATH12K_WMI_READY:
			if(!ath12k_wmi_capabilities_ready(caps)||caps->ready)return EPROTO;
			visit=ready_tlv;
			break;
		default:return 0;
	}
	if((r=ath12k_wmi_tlvs(data+4,length-4,visit,&p)))return r;
	if(!p.fixed)return EBADMSG;
	if(p.event==ATH12K_WMI_SERVICE_READY){
		if(!p.bitmap)return EBADMSG;
		caps->service_seen=true;
	}else if(p.event==ATH12K_WMI_SERVICE_EXT){
		unsigned expected_mac=0;
		if(!p.soc_modes||!p.soc_phys||p.arrays<3||caps->num_modes!=p.expected_modes||
			!caps->num_mac||caps->num_reg!=caps->num_phys)return EBADMSG;
		for(unsigned i=0;i<caps->num_modes;i++){
			unsigned phys=caps->modes[i].phys;
			if(phys>=BIT(caps->num_phys))return EBADMSG;
			while(phys)expected_mac++,phys>>=1;
		}
		if(caps->num_mac!=expected_mac)return EBADMSG;
		for(unsigned i=0;i<caps->num_mac;i++)if(caps->mac[i].phy>=caps->num_phys)return EBADMSG;
		caps->extended=true;
	}else if(p.event==ATH12K_WMI_SERVICE_EXT2)caps->extended2=true;
	else if(p.event==ATH12K_WMI_READY)caps->ready=true;
	return 0;
}

static_assert(sizeof(struct ath12k_wmi_service)==128);

int ath12k_wmi_init_command(const struct ath12k_dp_config*config,
	const struct ath12k_wmi_caps*caps,void*data,size_t capacity,size_t*length){
	struct{
		uint32_t command,header,abi[6],num_chunks;
		struct ath12k_wmi_resource resource;
		uint32_t chunks;
	}packet={.command=1,.header=(74U<<16)|28,.chunks=ATH12K_WMI_ARRAY_STRUCT<<16};
	if(!config||!caps||!data||!length)return EINVAL;
	*length=0;
	if(!ath12k_wmi_capabilities_ready(caps))return ENOTCONN;
	if(!config->wmi_init||caps->service.mem_requests)return ENOTSUP;
	if(!config->vdevs||!config->peers||!config->tids||
		!caps->service.rf_chains||caps->service.rf_chains>8)return EINVAL;
	if(capacity<sizeof(packet))return EMSGSIZE;
	config->wmi_init(config,caps,&packet.resource);
	packet.resource.header=(75U<<16)|(sizeof(packet.resource)-4);
	for(size_t i=0;i<sizeof(packet);i+=4){
		uint32_t value;
		memcpy(&value,(uint8_t*)&packet+i,4);
		value=htole32(value);
		memcpy(data+i,&value,4);
	}
	*length=sizeof(packet);
	return 0;
}

static_assert(sizeof(struct ath12k_wmi_resource)==292);

int ath12k_wmi_select_mode(const struct ath12k_wmi_caps*caps,unsigned*mode){
	static const unsigned priority[]={5,1,4,3,0,2};
	unsigned phys=0,found=0,selected=6;
	if(!caps||!mode)return EINVAL;
	if(!ath12k_wmi_capabilities_ready(caps))return ENOTCONN;
	if(caps->num_modes>ARRAY_SIZE(caps->modes)||caps->num_mac>ARRAY_SIZE(caps->mac))return EINVAL;
	for(unsigned i=0;i<caps->num_modes;i++){
		const struct ath12k_wmi_mode*m=&caps->modes[i];
		if(m->id>=ARRAY_SIZE(priority)||!m->phys)continue;
		if(selected==6||priority[m->id]<priority[selected])selected=m->id,phys=m->phys;
	}
	if(!phys||(phys&~7U))return ENOTSUP;
	for(unsigned i=0;i<caps->num_mac;i++){
		const struct ath12k_wmi_mac_phy*mac=&caps->mac[i];
		if(mac->mode!=selected)continue;
		if(mac->phy>=ATH12K_WMI_MAX_PHYS||!(phys&BIT(mac->phy))||
			(found&BIT(mac->phy)))return EBADMSG;
		found|=BIT(mac->phy);
	}
	if(found!=phys)return EBADMSG;
	*mode=selected;
	return 0;
}

int ath12k_wmi_select_radio(const struct ath12k_wmi_caps*caps,bool single_pdev,
	struct ath12k_wmi_radio_caps*radio){
	struct ath12k_wmi_radio_caps result={0};
	unsigned mode;
	int error;
	if(!caps||!radio)return EINVAL;
	if((error=ath12k_wmi_select_mode(caps,&mode)))return error;
	if(caps->num_reg>ARRAY_SIZE(caps->reg))return EINVAL;
	for(unsigned i=0;i<caps->num_mac;i++){
		const struct ath12k_wmi_mac_phy*mac=&caps->mac[i];
		if(mac->mode!=mode)continue;
		if(!(mac->bands&3))return EBADMSG;
		if(!result.bands){
			result.pdev=single_pdev?0:mac->pdev&65535;
			result.phy=mac->phy,result.lmac=single_pdev?0:mac->lmac;
		}
		result.bands|=mac->bands&3;
		if(mac->bands&1)result.phy2g=mac->phy;
		if(mac->bands&2)result.phy5g=mac->phy;
		if(!single_pdev)break;
	}
	if(!result.bands)return ENOTSUP;
	for(unsigned band=1;band<=2;band<<=1){
		const struct ath12k_wmi_reg_phy*reg=NULL;
		unsigned phy=band==1?result.phy2g:result.phy5g;
		if(!(result.bands&band))continue;
		for(unsigned i=0;i<caps->num_reg;i++)if(caps->reg[i].phy==phy){
			if(reg)return EBADMSG;
			reg=&caps->reg[i];
		}
		if(!reg)return EBADMSG;
		unsigned low=band==1?reg->low2g:reg->low5g;
		unsigned high=band==1?reg->high2g:reg->high5g;
		if((!low!=!high)||(low&&low>high))return EBADMSG;
		if(band==1)result.low2g=low,result.high2g=high;
		else result.low5g=low,result.high5g=high;
	}
	*radio=result;
	return 0;
}

int ath12k_wmi_dbs_command(const struct ath12k_wmi_caps*caps,
	void*data,size_t capacity,size_t*length){
	uint32_t packet[]={htole32(0x401e),htole32((515U<<16)|12),0,htole32(1),0};
	unsigned mode;
	int r;
	if(!caps||!data||!length)return EINVAL;
	*length=0;
	if(!caps->ready)return ENOTCONN;
	if((r=ath12k_wmi_select_mode(caps,&mode)))return r;
	if(capacity<sizeof(packet))return EMSGSIZE;
	memcpy(data,packet,sizeof(packet));
	*length=sizeof(packet);
	return 0;
}
