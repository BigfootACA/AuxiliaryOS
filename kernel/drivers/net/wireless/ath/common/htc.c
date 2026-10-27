/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<errno.h>
#include<stdbool.h>
#include<string.h>
#include"htc.h"

static unsigned get16(const uint8_t*p){return p[0]|p[1]<<8;}
static void put16(uint8_t*p,unsigned v){p[0]=v,p[1]=v>>8;}

int ath_htc_header(void*data,size_t size,unsigned endpoint,size_t payload,unsigned flags,unsigned sequence){
	uint8_t*p=data;
	if(!data||size<ATH_HTC_HEADER_SIZE||endpoint>=ATH_HTC_ENDPOINTS||payload>65535||flags>255||sequence>255)
		return EINVAL;
	memset(p,0,ATH_HTC_HEADER_SIZE);
	p[0]=endpoint,p[1]=flags,p[5]=sequence;
	put16(p+2,payload);
	return 0;
}

int ath_htc_decode(const void*data,size_t size,struct ath_htc_frame*frame){
	const uint8_t*p=data,*record;
	struct ath_htc_frame parsed={0};
	size_t payload,trailer;
	if(!frame)return EINVAL;
	*frame=(struct ath_htc_frame){0};
	if(!data||size<ATH_HTC_HEADER_SIZE)return EMSGSIZE;
	payload=get16(p+2),trailer=(p[1]&2)?p[4]:0;
	if(p[0]>=ATH_HTC_ENDPOINTS||payload>size-ATH_HTC_HEADER_SIZE||trailer>payload)return EBADMSG;
	if((p[1]&2)&&trailer<4)return EBADMSG;
	parsed.endpoint=p[0],parsed.flags=p[1],parsed.data=p+ATH_HTC_HEADER_SIZE;
	parsed.size=payload-trailer,parsed.consumed=ATH_HTC_HEADER_SIZE+payload;
	record=parsed.data+parsed.size;
	while(trailer){
		if(trailer<4||record[1]>trailer-4)return EBADMSG;
		unsigned id=record[0],len=record[1];
		record+=4,trailer-=4;
		if(id==1){
			if(len%4)return EBADMSG;
			for(unsigned i=0;i<len;i+=4){
				if(record[i]>=ATH_HTC_ENDPOINTS)return EBADMSG;
				parsed.credits[record[i]]+=record[i+1];
			}
		}
		record+=len,trailer-=len;
	}
	*frame=parsed;
	return 0;
}

int ath_htc_ready_parse(const void*data,size_t size,struct ath_htc_ready*ready){
	const uint8_t*p=data;
	if(!data||!ready)return EINVAL;
	*ready=(struct ath_htc_ready){0};
	if(size<8||get16(p)!=1)return EBADMSG;
	struct ath_htc_ready parsed={.credits=get16(p+2),.credit_size=get16(p+4),.endpoints=p[6]};
	if(!parsed.credits||!parsed.credit_size||parsed.endpoints<2||parsed.endpoints>ATH_HTC_ENDPOINTS)return EBADMSG;
	if(size>8){
		if(size<12)return EBADMSG;
		parsed.version=p[8],parsed.bundle=p[9];
		if(parsed.version>1||parsed.bundle>32)return ENOTSUP;
	}
	*ready=parsed;
	return 0;
}

int ath_htc_connect(void*data,size_t size,unsigned service,unsigned flags){
	uint8_t*p=data;
	if(!data||size<8||!service||service>65535||flags>65535)return EINVAL;
	memset(p,0,8);
	put16(p,2),put16(p+2,service),put16(p+4,flags);
	return 0;
}

int ath_htc_service_parse(const void*data,size_t size,struct ath_htc_service*service){
	const uint8_t*p=data;
	if(!data||!service)return EINVAL;
	*service=(struct ath_htc_service){0};
	if(size<8||get16(p)!=3)return EBADMSG;
	struct ath_htc_service parsed={.id=get16(p+2),.status=p[4],.endpoint=p[5],.max_size=get16(p+6)};
	if(!parsed.id)return EBADMSG;
	if(parsed.status)return EREMOTEIO;
	if(!parsed.endpoint||parsed.endpoint>=ATH_HTC_ENDPOINTS||!parsed.max_size)return EBADMSG;
	*service=parsed;
	return 0;
}
