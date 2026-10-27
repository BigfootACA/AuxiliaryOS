/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<endian.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include"firmware.h"

int ath_board_filename(uint32_t board,bool elf,char*name,size_t size){
	int n;
	if(!name||!size)return EINVAL;
	if(board>UINT16_MAX)return ERANGE;
	if(board==0xff)n=snprintf(name,size,"bdwlan.%s",elf?"elf":"bin");
	else if(board<0xff)n=snprintf(name,size,"bdwlan.%c%02x",elf?'e':'b',board);
	else n=snprintf(name,size,"bdwlan%02x.%c%02x",board>>8,elf?'e':'b',board&255);
	return n<0||(size_t)n>=size?ENAMETOOLONG:0;
}

static int next_ie(const uint8_t**data,size_t*size,uint32_t*id,const uint8_t**body,size_t*len){
	uint32_t header[2];
	size_t padded;
	if(*size<sizeof(header))return EBADMSG;
	memcpy(header,*data,sizeof(header));
	*id=le32toh(header[0]),*len=le32toh(header[1]);
	*data+=sizeof(header),*size-=sizeof(header);
	if(*len>*size||*len>SIZE_MAX-3)return EBADMSG;
	padded=(*len+3)&~(size_t)3;
	if(padded>*size)return EBADMSG;
	*body=*data;
	*data+=padded,*size-=padded;
	return 0;
}

int ath_board_parse(const void*data,size_t size,const char*magic,
	const char*name,unsigned type,const uint8_t**out,size_t*length){
	const uint8_t*p=data,*body,*part,*found=NULL;
	size_t len,n,found_len=0,start;
	uint32_t id,sub;
	int r;
	if(!out||!length)return EINVAL;
	*out=NULL,*length=0;
	if(!data||!magic||!name||type>1)return EINVAL;
	start=(strlen(magic)+1+3)&~(size_t)3;
	if(size<start||memcmp(p,magic,strlen(magic)+1))return EBADMSG;
	p+=start,size-=start;
	while(size){
		if((r=next_ie(&p,&size,&id,&body,&len)))return r;
		if(id!=type)continue;
		bool match=false;
		while(len){
			if((r=next_ie(&body,&len,&sub,&part,&n)))return r;
			if(sub==0)match=n==strlen(name)&&!memcmp(part,name,n);
			else if(sub==1&&match){
				if(!n||n>256U*1024)return EBADMSG;
				if(!found)found=part,found_len=n;
				match=false;
			}
		}
	}
	if(!found)return ENOENT;
	*out=found,*length=found_len;
	return 0;
}

void ath_board_release(struct ath_board_data*bd){
	if(!bd)return;
	release_firmware(bd->fw);
	*bd=(struct ath_board_data){0};
}

int ath_board_fetch(struct ath_board_data*bd,device*dev,const char*directory,
	const char*magic,const char*name,const char*fallback,unsigned type){
	int r;
	if(!bd||!directory||!magic||!name)return EINVAL;
	*bd=(struct ath_board_data){0};
	r=request_firmware_in(&bd->fw,directory,"board-2.bin",dev);
	if(!r){
		r=ath_board_parse(bd->fw->data,bd->fw->size,magic,name,type,&bd->data,&bd->size);
		if(!r)return 0;
		ath_board_release(bd);
	}
	if(!fallback||(!firmware_missing(r)&&r!=ENOENT))return r;
	if((r=request_firmware_in(&bd->fw,directory,fallback,dev)))return r;
	if(!bd->fw->size||bd->fw->size>256U*1024){ath_board_release(bd);return EFBIG;}
	bd->data=bd->fw->data,bd->size=bd->fw->size;
	return 0;
}
