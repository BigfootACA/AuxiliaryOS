// SPDX-License-Identifier: LGPL-3.0-or-later
#include<defines.h>
#include<aux/usb-still-image.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include"mtp.h"

enum{
	COMMAND=1,DATA=2,RESPONSE=3,
	GET_DEVICE_INFO=0x1001,OPEN_SESSION=0x1002,CLOSE_SESSION=0x1003,GET_STORAGE_IDS=0x1004,
	GET_STORAGE_INFO=0x1005,GET_NUM_OBJECTS=0x1006,GET_OBJECT_HANDLES=0x1007,GET_OBJECT_INFO=0x1008,
	GET_OBJECT=0x1009,GET_PROPS=0x9801,GET_PROP_DESC=0x9802,GET_PROP_VALUE=0x9803,
	OK=0x2001,GENERAL_ERROR=0x2002,SESSION_NOT_OPEN=0x2003,INVALID_TRANSACTION=0x2004,
	UNSUPPORTED=0x2005,INCOMPLETE_TRANSFER=0x2007,INVALID_STORAGE=0x2008,INVALID_HANDLE=0x2009,
	INVALID_FORMAT=0x200b,INVALID_PARENT=0x201a,INVALID_PARAMETER=0x201d,
	SESSION_ALREADY_OPEN=0x201e,INVALID_PROPERTY=0xa801,
};

enum{
	U16=0x0004,U32=0x0006,U64=0x0008,U128=0x000a,STRING=0xffff,
	STORAGE_ID=0xdc01,FORMAT=0xdc02,PROTECTION=0xdc03,OBJECT_SIZE=0xdc04,FILENAME=0xdc07,
	PARENT=0xdc0b,PERSISTENT_ID=0xdc41,NAME=0xdc44,
};

static const uint16_t common_ops[]={
	GET_DEVICE_INFO,OPEN_SESSION,CLOSE_SESSION,GET_STORAGE_IDS,GET_STORAGE_INFO,GET_NUM_OBJECTS,
	GET_OBJECT_HANDLES,GET_OBJECT_INFO,GET_OBJECT,
};
static const uint16_t mtp_ops[]={GET_PROPS,GET_PROP_DESC,GET_PROP_VALUE};
static const uint16_t properties[]={STORAGE_ID,FORMAT,PROTECTION,OBJECT_SIZE,FILENAME,PARENT,PERSISTENT_ID,NAME};

static uint16_t le16(const uint8_t*p){return (uint16_t)p[0]|(uint16_t)p[1]<<8;}
static uint32_t le32(const uint8_t*p){return (uint32_t)le16(p)|(uint32_t)le16(p+2)<<16;}

static void put16(uint8_t*p,uint16_t n){p[0]=n;p[1]=n>>8;}
static void put32(uint8_t*p,uint32_t n){put16(p,n);put16(p+2,n>>16);}
static void add16(uint8_t**p,uint16_t n){put16(*p,n);*p+=2;}
static void add32(uint8_t**p,uint32_t n){put32(*p,n);*p+=4;}
static void add64(uint8_t**p,uint64_t n){add32(p,n);add32(p,n>>32);}

static void string(uint8_t**p,const char*s){
	size_t n=strlen(s);
	*(*p)++=n?n+1:0;
	if(n){
		while(*s)add16(p,(uint8_t)*s++);
		add16(p,0);
	}
}

static void header(uint8_t*p,uint32_t size,uint16_t type,uint16_t code,uint32_t tx){
	put32(p,size);put16(p+4,type);put16(p+6,code);put32(p+8,tx);
}

static bool format_supported(mtp_session*s,uint32_t format){
	return format==PTP_JPEG||format==PTP_PNG||(s->mtp&&format==PTP_UNDEFINED);
}

static void device_info(mtp_session*s,uint8_t**p){
	add16(p,100);
	add32(p,s->mtp?6:0);
	add16(p,s->mtp?100:0);
	string(p,s->mtp?"microsoft.com: 1.0;":"");
	add16(p,0);
	add32(p,ARRAY_SIZE(common_ops)+(s->mtp?ARRAY_SIZE(mtp_ops):0));
	for(unsigned i=0;i<ARRAY_SIZE(common_ops);i++)add16(p,common_ops[i]);
	if(s->mtp)for(unsigned i=0;i<ARRAY_SIZE(mtp_ops);i++)add16(p,mtp_ops[i]);
	add32(p,0); /* Events */
	add32(p,0); /* Device properties */
	add32(p,0); /* Capture formats */
	add32(p,s->mtp?3:2);
	if(s->mtp)add16(p,PTP_UNDEFINED);
	add16(p,PTP_JPEG);
	add16(p,PTP_PNG);
	string(p,"AuxiliaryOS");
	string(p,s->mtp?"MTP device":"PTP device");
	string(p,"1.0");
	string(p,"");
}

static void object_info(const mtp_object*object,uint8_t**p){
	add32(p,MTP_STORAGE_ID);
	add16(p,object->format);
	add16(p,1);
	add32(p,object->size);
	memset(*p,0,40); /* No thumbnail, image dimensions, parent or association. */
	*p+=40;
	string(p,object->name);
	string(p,"");
	string(p,"");
	string(p,"");
}

static uint16_t property_type(uint32_t prop){
	switch(prop){
	case STORAGE_ID:case PARENT:return U32;
	case FORMAT:case PROTECTION:return U16;
	case OBJECT_SIZE:return U64;
	case FILENAME:case NAME:return STRING;
	case PERSISTENT_ID:return U128;
	default:return 0;
	}
}

static void property_value(uint8_t**p,uint16_t prop,const mtp_object*object){
	switch(prop){
	case STORAGE_ID:add32(p,object?MTP_STORAGE_ID:0);break;
	case FORMAT:add16(p,object?object->format:0);break;
	case PROTECTION:add16(p,object?1:0);break;
	case OBJECT_SIZE:add64(p,object?object->size:0);break;
	case FILENAME:case NAME:string(p,object?object->name:"");break;
	case PARENT:add32(p,0);break;
	case PERSISTENT_ID:add64(p,object?object->inode:0);add64(p,object?object->device:0);break;
	}
}

static int send_object(const mtp_object*object,uint32_t tx,mtp_send send,void*ctx,uint16_t*response){
	uint8_t*buf=malloc(USB_STILL_IMAGE_CHUNK);
	size_t offset=0,used=MTP_HEADER;
	int r=0;
	if(!buf){*response=GENERAL_ERROR;return 0;}
	header(buf,object->size+MTP_HEADER,DATA,GET_OBJECT,tx);
	while(true){
		while(used<USB_STILL_IMAGE_CHUNK&&offset<object->size){
			size_t n=USB_STILL_IMAGE_CHUNK-used;
			if(n>object->size-offset)n=object->size-offset;
			ssize_t got=pread(object->fd,buf+used,n,offset);
			if(got<0&&errno==EINTR)continue;
			if(got<=0){
				*response=INCOMPLETE_TRANSFER;
				if(offset+MTP_HEADER>used)r=send(ctx,NULL,0,true);
				goto out;
			}
			used+=(size_t)got;
			offset+=(size_t)got;
		}
		bool last=offset==object->size;
		r=send(ctx,buf,used,last);
		if(r||last)break;
		used=0;
	}
out:
	free(buf);
	return r;
}

static bool valid_storage(const mtp_session*s,uint32_t id){
	return s->storage&&id==MTP_STORAGE_ID;
}

static unsigned arguments(uint16_t op){
	switch(op){
	case GET_DEVICE_INFO:case CLOSE_SESSION:case GET_STORAGE_IDS:return 0;
	case OPEN_SESSION:case GET_STORAGE_INFO:case GET_OBJECT_INFO:case GET_OBJECT:case GET_PROPS:return 1;
	case GET_PROP_DESC:case GET_PROP_VALUE:return 2;
	case GET_NUM_OBJECTS:case GET_OBJECT_HANDLES:return 3;
	default:return UINT32_MAX;
	}
}

int mtp_command(mtp_session*s,const void*data,size_t size,mtp_send send,void*ctx){
	const uint8_t*in=data;
	uint8_t*buf=s->dataset,*p=buf+MTP_HEADER;
	uint32_t arg[3]={0};
	uint32_t tx,answer=0;
	uint16_t op,status=OK;
	bool answer_arg=false;
	int r;
	if(size<MTP_HEADER||size>MTP_HEADER+20||le32(in)!=size||le16(in+4)!=COMMAND||
	   (size-MTP_HEADER)%4)return 0;
	op=le16(in+6);
	tx=le32(in+8);
	unsigned argc=(size-MTP_HEADER)/4,nargs=arguments(op);
	if(op!=GET_DEVICE_INFO&&op!=OPEN_SESSION&&!s->session){status=SESSION_NOT_OPEN;goto reply;}
	if(s->session&&op!=OPEN_SESSION){
		uint32_t next=s->transaction+1;
		if(!next)next=1;
		if(tx!=next){status=INVALID_TRANSACTION;goto reply;}
		s->transaction=tx;
	}else if(tx){status=INVALID_TRANSACTION;goto reply;}
	if(nargs==UINT32_MAX||(!s->mtp&&op>=GET_PROPS)){status=UNSUPPORTED;goto reply;}
	if(argc!=nargs){status=INVALID_PARAMETER;goto reply;}
	for(unsigned i=0;i<argc;i++)arg[i]=le32(in+MTP_HEADER+i*4);

	switch(op){
	case GET_DEVICE_INFO:device_info(s,&p);break;
	case OPEN_SESSION:
		if(!arg[0])status=INVALID_PARAMETER;
		else if(s->session){status=SESSION_ALREADY_OPEN;answer=s->session;answer_arg=true;}
		else if(mtp_open(s))status=GENERAL_ERROR;
		else s->session=arg[0];
		break;
	case CLOSE_SESSION:mtp_close(s);break;
	case GET_STORAGE_IDS:
		add32(&p,s->storage?1:0);
		if(s->storage)add32(&p,MTP_STORAGE_ID);
		break;
	case GET_STORAGE_INFO:
		if(!valid_storage(s,arg[0])){status=INVALID_STORAGE;break;}
		add16(&p,3); /* Fixed RAM */
		add16(&p,1); /* Generic flat filesystem */
		add16(&p,1); /* Read only without object deletion */
		add64(&p,s->capacity);
		add64(&p,0);add32(&p,0);
		string(&p,"Read-only export");string(&p,"");
		break;
	case GET_NUM_OBJECTS:case GET_OBJECT_HANDLES:{
		if(arg[0]!=UINT32_MAX&&!valid_storage(s,arg[0])){status=INVALID_STORAGE;break;}
		if(arg[1]&&!format_supported(s,arg[1])){status=INVALID_FORMAT;break;}
		if(arg[2]&&arg[2]!=UINT32_MAX){status=INVALID_PARENT;break;}
		if(op==GET_OBJECT_HANDLES)add32(&p,0);
		for(unsigned i=0;i<s->count;i++)if(!arg[1]||arg[1]==s->objects[i].format){
			answer++;
			if(op==GET_OBJECT_HANDLES)add32(&p,i+1);
		}
		if(op==GET_OBJECT_HANDLES)put32(buf+MTP_HEADER,answer);
		else answer_arg=true;
		break;
	}
	case GET_OBJECT_INFO:case GET_OBJECT:case GET_PROP_VALUE:{
		if(!arg[0]||arg[0]>s->count){status=INVALID_HANDLE;break;}
		const mtp_object*object=&s->objects[arg[0]-1];
		if(op==GET_OBJECT_INFO)object_info(object,&p);
		else if(op==GET_OBJECT){
			r=send_object(object,tx,send,ctx,&status);
			if(r)return r;
		}else if(!property_type(arg[1]))status=INVALID_PROPERTY;
		else property_value(&p,arg[1],object);
		break;
	}
	case GET_PROPS:
		if(!format_supported(s,arg[0])){status=INVALID_FORMAT;break;}
		add32(&p,ARRAY_SIZE(properties));
		for(unsigned i=0;i<ARRAY_SIZE(properties);i++)add16(&p,properties[i]);
		break;
	case GET_PROP_DESC:{
		uint16_t type=property_type(arg[0]);
		if(!type){status=INVALID_PROPERTY;break;}
		if(!format_supported(s,arg[1])){status=INVALID_FORMAT;break;}
		add16(&p,arg[0]);add16(&p,type);*p++=0;
		property_value(&p,arg[0],NULL);
		add32(&p,0);*p++=0;
		break;
	}
	}
	if(p!=buf+MTP_HEADER){
		size_t len=p-buf;
		header(buf,len,DATA,op,tx);
		r=send(ctx,buf,len,true);
		if(r)return r;
	}
reply:
	size=answer_arg?MTP_HEADER+4:MTP_HEADER;
	header(buf,size,RESPONSE,status,tx);
	if(answer_arg)put32(buf+MTP_HEADER,answer);
	return send(ctx,buf,size,true);
}
