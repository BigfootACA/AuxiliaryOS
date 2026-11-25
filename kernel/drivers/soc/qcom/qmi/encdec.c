/* SPDX-License-Identifier: GPL-2.0-only */

#include<errno.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/soc/qcom/qmi.h>

#define QMI_MAX_DEPTH 8U

static uint16_t qmi_get_u16(const uint8_t*p){
	return (uint16_t)p[0]|((uint16_t)p[1]<<8);
}

static void qmi_put_u16(uint8_t*p,uint16_t value){
	p[0]=value;
	p[1]=value>>8;
}

static const qmi_elem_info*qmi_group_end(const qmi_elem_info*ei){
	uint8_t type=ei->tlv_type;
	do ei++;while(ei->data_type!=QMI_EOTI&&ei->tlv_type==type);
	return ei;
}

static unsigned qmi_elem_size(qmi_elem_type type){
	switch(type){
		case QMI_UNSIGNED_1_BYTE:return 1;
		case QMI_UNSIGNED_2_BYTE:case QMI_SIGNED_2_BYTE_ENUM:return 2;
		case QMI_UNSIGNED_4_BYTE:case QMI_SIGNED_4_BYTE_ENUM:return 4;
		case QMI_UNSIGNED_8_BYTE:return 8;
		default:return 0;
	}
}

static void qmi_basic_elem(uint8_t*wire,void*object,unsigned size,bool encode){
	uint16_t v16;
	uint32_t v32;
	uint64_t v64;
	void*src=encode?object:wire;
	void*dst=encode?wire:object;
	switch(size){
		case 1:memcpy(dst,src,1);break;
		case 2:memcpy(&v16,src,2);v16=htole16(v16);memcpy(dst,&v16,2);break;
		case 4:memcpy(&v32,src,4);v32=htole32(v32);memcpy(dst,&v32,4);break;
		case 8:memcpy(&v64,src,8);v64=htole64(v64);memcpy(dst,&v64,8);break;
	}
}

static int qmi_xfer(
	const qmi_elem_info*ei,const qmi_elem_info*end,void*object,
	uint8_t*wire,size_t capacity,size_t*used,unsigned depth,bool encode
){
	size_t pos=0;
	uint32_t count=0;
	bool have_count=false;
	int r;
	if(depth>QMI_MAX_DEPTH)return ELOOP;
	for(;ei!=end&&ei->data_type!=QMI_EOTI;ei++){
		uint8_t*field=(uint8_t*)object+ei->offset;
		size_t n,size;
		if(ei->data_type==QMI_DATA_LEN){
			size = ei->elem_size;
			if (size != 1 && size != 2)
				return EINVAL;
			if(have_count||ei+1==end||ei[1].data_type==QMI_EOTI||
				ei[1].array_type!=VAR_LEN_ARRAY)return EINVAL;
			if(size>capacity-pos)return EMSGSIZE;
			if(encode){
				memcpy(&count,field,sizeof(count));
				if (count > (size == 1 ? UINT8_MAX : UINT16_MAX) ||
					count > ei[1].elem_len)
					return EINVAL;
				wire[pos]=count;
				if (size > 1)
					wire[pos + 1] = count >> 8;
			}else{
				count = size == 1 ? wire[pos] : qmi_get_u16(wire + pos);
				memcpy(field,&count,sizeof(count));
			}
			pos+=size;
			have_count=true;
			continue;
		}
		if(ei->array_type==VAR_LEN_ARRAY){
			if(!have_count||count>ei->elem_len)return EINVAL;
			n=count;
		}else{
			if(have_count)return EINVAL;
			if(ei->array_type!=NO_ARRAY&&ei->array_type!=STATIC_ARRAY)return EINVAL;
			n=ei->array_type==STATIC_ARRAY?ei->elem_len:1;
		}
		have_count=false;
		if(ei->data_type==QMI_STRUCT){
			if(!ei->ei_array||!ei->elem_size)return EINVAL;
			for(size_t i=0;i<n;i++){
				size_t done;
				r=qmi_xfer(ei->ei_array,NULL,field+i*ei->elem_size,
					wire+pos,capacity-pos,&done,depth+1,encode);
				if(r)return r;
				pos+=done;
			}
		}else if(ei->data_type==QMI_STRING){
			if (ei->array_type != NO_ARRAY ||
				(ei->elem_size != 1 && ei->elem_size != 2) ||
				!ei->elem_len)
				return EINVAL;
			size = ei->elem_size == 2 ? 2 : depth ?
			((ei->elem_len <= UINT8_MAX) ? 1 : 2) : 0;
			if(size>capacity-pos)return EMSGSIZE;
			if(encode){
				n=strnlen((char*)field,ei->elem_len);
				if(n>=ei->elem_len||n>UINT16_MAX)return EINVAL;
				if(n>capacity-pos-size)return EMSGSIZE;
				if(size)wire[pos]=n;
				if(size==2)wire[pos+1]=n>>8;
				memcpy(wire+pos+size,field,n);
			}else{
				n=size?(size==1?wire[pos]:qmi_get_u16(wire+pos)):capacity-pos;
				if(n>=ei->elem_len)return EOVERFLOW;
				if(n>capacity-pos-size)return EMSGSIZE;
				memcpy(field,wire+pos+size,n);
				field[n]=0;
			}
			pos+=size+n;
		}else{
			size=qmi_elem_size(ei->data_type);
			if(!size||size!=ei->elem_size)return EINVAL;
			if(n>(capacity-pos)/size)return EMSGSIZE;
			for(size_t i=0;i<n;i++)qmi_basic_elem(wire+pos+i*size,field+i*size,size,encode);
			pos+=n*size;
		}
	}
	if(have_count)return EINVAL;
	*used=pos;
	return 0;
}

static bool qmi_type_valid(unsigned type){
	return type==QMI_REQUEST||type==QMI_RESPONSE||type==QMI_INDICATION;
}

int qmi_encode_message(
	void**out,int type,unsigned msg_id,size_t*len,unsigned txn_id,
	const qmi_elem_info*ei,const void*c_struct
){
	uint8_t*msg;
	size_t pos=sizeof(qmi_header),capacity;
	int r=0;
	if(!out)return EINVAL;
	*out=NULL;
	if(!len||*len>UINT16_MAX||!qmi_type_valid(type)||
		msg_id>UINT16_MAX||txn_id>UINT16_MAX)return EINVAL;
	capacity=*len+sizeof(qmi_header);
	if(!(msg=malloc(capacity)))return ENOMEM;
	while(ei&&ei->data_type!=QMI_EOTI){
		const qmi_elem_info*end=qmi_group_end(ei);
		uint8_t tlv=ei->tlv_type;
		size_t done;
		if(ei->data_type==QMI_OPT_FLAG){
			if(!c_struct||!*((const uint8_t*)c_struct+ei->offset)){
				ei=end;
				continue;
			}
			ei++;
		}
		if(!c_struct||ei==end){r=EINVAL;goto fail;}
		if(capacity-pos<3){r=EMSGSIZE;goto fail;}
		r=qmi_xfer(ei,end,(void*)c_struct,msg+pos+3,capacity-pos-3,&done,0,true);
		if(r)goto fail;
		msg[pos]=tlv;
		qmi_put_u16(msg+pos+1,done);
		pos+=3+done;
		ei=end;
	}
	msg[0]=type;
	qmi_put_u16(msg+1,txn_id);
	qmi_put_u16(msg+3,msg_id);
	qmi_put_u16(msg+5,pos-sizeof(qmi_header));
	*len=pos;
	*out=msg;
	return 0;
fail:
	free(msg);
	return r;
}

int qmi_decode_message(const void*buf,size_t len,const qmi_elem_info*ei,void*c_struct){
	const uint8_t*msg=buf;
	bool seen[256]={0};
	size_t pos=sizeof(qmi_header);
	if(!buf||!ei||!c_struct||len<pos)return EINVAL;
	if(!qmi_type_valid(msg[0])||len-pos!=qmi_get_u16(msg+5))return EBADMSG;
	for(const qmi_elem_info*e=ei;e->data_type!=QMI_EOTI;e=qmi_group_end(e))
		if(e->data_type==QMI_OPT_FLAG)*((uint8_t*)c_struct+e->offset)=0;
	while(pos<len){
		const qmi_elem_info*e=ei,*end;
		uint8_t type,*valid=NULL;
		size_t size,done;
		int r;
		if(len-pos<3)return EMSGSIZE;
		type=msg[pos];
		size=qmi_get_u16(msg+pos+1);
		pos+=3;
		if(size>len-pos)return EMSGSIZE;
		while(e->data_type!=QMI_EOTI&&e->tlv_type!=type)e=qmi_group_end(e);
		if(e->data_type==QMI_EOTI){
			if(type<0x10)return EBADMSG;
			pos+=size;
			continue;
		}
		if(seen[type])return EBADMSG;
		seen[type]=true;
		end=qmi_group_end(e);
		if(e->data_type==QMI_OPT_FLAG){valid=(uint8_t*)c_struct+e->offset;e++;}
		if(e==end)return EINVAL;
		r=qmi_xfer(e,end,c_struct,(uint8_t*)msg+pos,size,&done,0,false);
		if(r)return r;
		if(done!=size)return EBADMSG;
		if(valid)*valid=1;
		pos+=size;
	}
	for(const qmi_elem_info*e=ei;e->data_type!=QMI_EOTI;e=qmi_group_end(e))
		if(e->tlv_type<0x10&&e->data_type!=QMI_OPT_FLAG&&!seen[e->tlv_type])return EBADMSG;
	return 0;
}

const qmi_elem_info qmi_response_type_v01_ei[]={
	{QMI_SIGNED_2_BYTE_ENUM,1,2,NO_ARRAY,0,offsetof(qmi_response_type_v01,result),NULL},
	{QMI_SIGNED_2_BYTE_ENUM,1,2,NO_ARRAY,0,offsetof(qmi_response_type_v01,error),NULL},
	{.data_type=QMI_EOTI},
};
