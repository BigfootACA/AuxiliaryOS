/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<errno.h>
#include<string.h>
#include"tlv.h"

int ath_tlv_next(struct ath_tlv_iter*i,struct ath_tlv*t){
	if(!i||!t)return EINVAL;
	*t=(struct ath_tlv){0};
	if(!i->size)return ENOENT;
	if(!i->data||i->size<4)return EBADMSG;
	size_t len=i->data[0]|i->data[1]<<8;
	if(len>i->size-4)return EBADMSG;
	*t=(struct ath_tlv){.tag=i->data[2]|i->data[3]<<8,.data=i->data+4,.size=len};
	i->data+=4+len,i->size-=4+len;
	return 0;
}

int ath_tlv_put(void*data,size_t capacity,size_t*used,unsigned tag,const void*value,size_t size){
	uint8_t*p=data;
	if(!data||!used||tag>65535||size>65535||(size&3)||(!value&&size))return EINVAL;
	if(*used>capacity||capacity-*used<4||size>capacity-*used-4)return EMSGSIZE;
	p+=*used;
	p[0]=size,p[1]=size>>8,p[2]=tag,p[3]=tag>>8;
	if(size)memcpy(p+4,value,size);
	*used+=4+size;
	return 0;
}
