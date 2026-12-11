/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/virt/gunyah-rpc.h>
#include<errno.h>
#include<string.h>

uint16_t gh_get_le16(const void*data){
	const uint8_t*p=data;
	return (uint16_t)p[0]|((uint16_t)p[1]<<8);
}

uint32_t gh_get_le32(const void*data){
	const uint8_t*p=data;
	return (uint32_t)gh_get_le16(p)|((uint32_t)gh_get_le16(p+2)<<16);
}

uint64_t gh_get_le64(const void*data){
	const uint8_t*p=data;
	return (uint64_t)gh_get_le32(p)|((uint64_t)gh_get_le32(p+4)<<32);
}

void gh_put_le16(void*data,uint16_t value){
	uint8_t*p=data;
	p[0]=value;
	p[1]=value>>8;
}

void gh_put_le32(void*data,uint32_t value){
	uint8_t*p=data;
	gh_put_le16(p,value);
	gh_put_le16(p+2,value>>16);
}

void gh_put_le64(void*data,uint64_t value){
	uint8_t*p=data;
	gh_put_le32(p,value);
	gh_put_le32(p+4,value>>32);
}

int gh_rm_error(uint32_t error){
	switch(error){
		case 0:return 0;
		case UINT32_MAX:return ENOTSUP;
		case 1:return ENOMEM;
		case 2:return ENODEV;
		case 3:return EPERM;
		case 5:return EBUSY;
		case 4:case 6:case 7:case 8:case 9:case 10:case 11:
		case 12:case 13:case 14:case 15:case 16:case 17:return EINVAL;
		default:return EBADMSG;
	}
}

int gh_rm_encode(uint16_t sequence,uint32_t id,const void*data,size_t size,unsigned fragment,void*packet,size_t*length){
	if(!packet||!length||(size&&!data)||size>GH_RM_MAX_PAYLOAD)return EINVAL;
	unsigned count=size?(size-1)/GH_RM_FRAGMENT_SIZE:0;
	if(fragment>count)return EINVAL;
	size_t offset=(size_t)fragment*GH_RM_FRAGMENT_SIZE;
	size_t bytes=MIN(size-offset,(size_t)GH_RM_FRAGMENT_SIZE);
	uint8_t*p=packet;
	p[0]=0x21;
	p[1]=(count<<2)|(fragment?0:1);
	gh_put_le16(p+2,sequence);
	gh_put_le32(p+4,id);
	if(bytes)memcpy(p+GH_RM_HEADER_SIZE,(const uint8_t*)data+offset,bytes);
	*length=GH_RM_HEADER_SIZE+bytes;
	return 0;
}

void gh_rm_message_init(gh_rm_message*message,void*data,size_t capacity){
	*message=(gh_rm_message){.data=data,.capacity=capacity};
}

static int decode(gh_rm_message*m,const uint8_t*p,size_t length){
	if(length<GH_RM_HEADER_SIZE||length>GH_RM_PACKET_SIZE||p[0]!=0x21)return EPROTO;
	unsigned type=p[1]&3,count=p[1]>>2;
	if(count>GH_RM_MAX_CONTINUATIONS||m->complete)return EPROTO;
	size_t header=GH_RM_HEADER_SIZE;
	uint16_t sequence=gh_get_le16(p+2);
	uint32_t id=gh_get_le32(p+4);
	if(type==0){
		if(!m->active||m->received>=m->continuations||count!=m->continuations||
			sequence!=m->sequence||id!=m->id||length==header)return EPROTO;
		m->received++;
	}else{
		if(m->active||(type!=2&&type!=3))return EPROTO;
		if(type==2){
			header+=4;
			if(length<header)return EPROTO;
			m->error=gh_get_le32(p+GH_RM_HEADER_SIZE);
		}
		m->type=type;
		m->sequence=sequence;
		m->id=id;
		m->continuations=count;
		m->active=true;
	}
	size_t bytes=length-header;
	if(bytes>m->capacity-m->size)return EMSGSIZE;
	if(bytes)memcpy(m->data+m->size,p+header,bytes);
	m->size+=bytes;
	m->complete=m->received==m->continuations;
	return 0;
}

int gh_rm_decode(gh_rm_message*message,const void*packet,size_t length){
	if(!message||!packet||(!message->data&&message->capacity)||message->size>message->capacity)return EINVAL;
	int result=decode(message,packet,length);
	if(result)gh_rm_message_init(message,message->data,message->capacity);
	return result;
}

const gh_rm_accept_wire gh_rm_fixed_accept_v1={
	.id=GH_RM_MEM_ACCEPT,
	.request_size=48,
	.reply_size=12,
	.flags=0x90, /* MAP_IPA_CONTIGUOUS | DONE */
};

int gh_rm_accept_request(const gh_rm_accept_wire*wire,uint16_t seq,uint32_t handle,uint64_t ipa,uint64_t bytes,void*packet,size_t capacity){
	if(wire!=&gh_rm_fixed_accept_v1)return ENOTSUP;
	if(!packet||!seq||handle==GH_RM_INVALID_HANDLE||!bytes||((ipa|bytes)&4095)||ipa>UINT64_MAX-bytes)return EINVAL;
	if(capacity<wire->request_size)return EMSGSIZE;
	uint8_t body[40]={0};
	gh_put_le32(body,handle);
	body[5]=2; /* SHARE, normal memory */
	body[6]=wire->flags;
	/* No label validation, ACL override or attributes. Map into the current VM. */
	gh_put_le16(body+16,1);
	gh_put_le64(body+20,ipa);
	gh_put_le64(body+28,bytes);
	size_t length;
	return gh_rm_encode(seq,wire->id,body,sizeof(body),0,packet,&length);
}

int gh_rm_accept_reply(const gh_rm_accept_wire*wire,uint16_t seq,const void*packet,size_t length,gh_rm_outcome*outcome){
	if(!outcome)return EINVAL;
	*outcome=GH_RM_INDEFINITE;
	if(wire!=&gh_rm_fixed_accept_v1)return ENOTSUP;
	if(!seq||length!=wire->reply_size)return EPROTO;
	gh_rm_message message;
	gh_rm_message_init(&message,NULL,0);
	if(gh_rm_decode(&message,packet,length)||!message.complete||message.type!=2||
		message.id!=wire->id||message.sequence!=seq)return EPROTO;
	int result=gh_rm_error(message.error);
	if(result==EBADMSG)return EPROTO;
	*outcome=result?GH_RM_REJECTED:GH_RM_ACKED;
	return result;
}

int gh_rm_notification(const gh_rm_message*m,uint16_t*vmid,unsigned*status){
	if(!m||!vmid||!status||!m->complete||m->type!=3)return EINVAL;
	if(m->id==GH_RM_VM_STATUS){
		if(m->size!=8||gh_get_le16(m->data+2))return EPROTO;
		unsigned value=m->data[4];
		if(value>GH_RM_VM_STATUS_RESET_FAILED||value==7)return EPROTO;
		*status=value;
	}else if(m->id==GH_RM_VM_EXITED){
		if(m->size<8||gh_get_le32(m->data+4)!=m->size-8)return EPROTO;
		*status=9;
	}else return ENOTSUP;
	*vmid=gh_get_le16(m->data);
	return 0;
}

int gh_rm_memory_notification(const gh_rm_message*m,gh_rm_memory_note*note){
	if(!m||!note||!m->complete||m->type!=3)return EINVAL;
	const uint8_t*p=m->data;
	if(m->id==GH_RM_MEM_ACCEPTED||m->id==GH_RM_MEM_RELEASED){
		if(m->size!=12||gh_get_le16(p+6))return EPROTO;
		*note=(gh_rm_memory_note){.id=m->id,.handle=gh_get_le32(p),.vmid=gh_get_le16(p+4),.tag=gh_get_le32(p+8)};
		return note->handle==UINT32_MAX?EPROTO:0;
	}
	if(m->id!=GH_RM_MEM_SHARED)return ENOTSUP;
	if(m->size<32||p[4]>1||p[5]>2||(p[6]&~1)||p[7]||gh_get_le16(p+10)||gh_get_le16(p+22))return EPROTO;
	size_t cursor=24;
	unsigned count=gh_get_le16(p+20);
	if(!count||count>(m->size-cursor)/4)return EPROTO;
	for(unsigned i=0;i<count;i++,cursor+=4)if(!p[cursor+2]||(p[cursor+2]&~7)||p[cursor+3])return EPROTO;
	if(m->size-cursor<4||gh_get_le16(p+cursor+2))return EPROTO;
	count=gh_get_le16(p+cursor);cursor+=4;
	if(!count||count>(m->size-cursor)/8)return EPROTO;
	for(unsigned i=0;i<count;i++,cursor+=8){
		uint64_t size=gh_get_le64(p+cursor);
		if(!size||(size&4095))return EPROTO;
	}
	if(m->size-cursor<4||gh_get_le16(p+cursor+2))return EPROTO;
	count=gh_get_le16(p+cursor);cursor+=4;
	if(count>(m->size-cursor)/4||m->size-cursor!=(size_t)count*4)return EPROTO;
	for(unsigned i=0;i<count;i++,cursor+=4)if(gh_get_le16(p+cursor)>3)return EPROTO;
	*note=(gh_rm_memory_note){.id=m->id,.handle=gh_get_le32(p),.vmid=gh_get_le16(p+8),
		.label=gh_get_le32(p+12),.tag=gh_get_le32(p+16)};
	return note->handle==UINT32_MAX?EPROTO:0;
}
