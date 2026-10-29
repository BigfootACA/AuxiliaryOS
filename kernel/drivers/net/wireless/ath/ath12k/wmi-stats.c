/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<endian.h>
#include"wmi-stats.h"

static uint32_t word(const void*data,unsigned index){
	uint32_t value;
	memcpy(&value,data+index*4,4);
	return le32toh(value);
}

int ath12k_wmi_stats_request(struct ath12k_wmi_command*c,unsigned pdev){
	uint32_t words[]={12,0,0,0,pdev};
	if(pdev>3)return EINVAL;
	return ath12k_wmi_command(c,0x16001,143,words,ARRAY_SIZE(words));
}

struct stats_parse{const void*fixed,*body;size_t fixed_length,body_length;};

static int stats_tlv(unsigned tag,const void*data,size_t length,void*context){
	struct stats_parse*p=context;
	if(tag==70){
		if(p->fixed||length<44)return EBADMSG;
		p->fixed=data,p->fixed_length=length;
	}else if(tag==ATH12K_WMI_ARRAY_BYTES){
		if(p->body)return EBADMSG;
		p->body=data,p->body_length=length;
	}
	return 0;
}

int ath12k_wmi_stats_event(const void*data,size_t length,struct ath12k_wmi_stats*out){
	struct stats_parse p={0};
	int r;
	if(!data||!out||length<4)return EINVAL;
	if((word(data,0)&0xffffff)!=0x1d004)return ENOENT;
	if((r=ath12k_wmi_tlvs(data+4,length-4,stats_tlv,&p)))return r;
	if(!p.fixed||!p.body)return EBADMSG;
	unsigned id=word(p.fixed,0),pdev=word(p.fixed,7);
	unsigned np=word(p.fixed,1),nv=word(p.fixed,2),nb=word(p.fixed,8);
	if(pdev>3||np>3||nv>4||nb>16)return E2BIG;
	if((id&~12U)||word(p.fixed,3)||word(p.fixed,4)||word(p.fixed,5)||
		word(p.fixed,6)||word(p.fixed,9)||word(p.fixed,10))return ENOTSUP;
	size_t needed=nv*164+nb*12+np*176;
	if(needed>p.body_length)return EBADMSG;
	for(unsigned i=0;i<nv;i++){
		if(word(p.body+i*164,0)>=4)return EBADMSG;
		for(unsigned j=0;j<i;j++)if(word(p.body+i*164,0)==word(p.body+j*164,0))return EBADMSG;
	}
	*out=(struct ath12k_wmi_stats){.id=id,.pdev=pdev,.num_pdev=np,.num_vdev=nv,.trailing_bytes=p.body_length-needed};
	for(unsigned i=0;i<nv;i++)for(unsigned j=0;j<41;j++)out->vdev_words[i][j]=word(p.body+i*164,j);
	for(unsigned i=0;i<np;i++)for(unsigned j=0;j<44;j++)out->pdev_words[i][j]=word(p.body+nv*164+nb*12+i*176,j);
	return 0;
}
