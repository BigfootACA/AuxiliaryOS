/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "i2c-bus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<linux/i2c.h>
#include<linux/i2c-dev.h>
#include<kernel/core/driver.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/ipcbus-snapshot.h>
#include<kernel/mm/shmem.h>
#include<kernel/ipc/kobject-bus.h>
#include"../core/i2c-core-private.h"

#define I2C_BUS_PATH "/kernel/i2c"
#define I2C_BUS_MAX_MESSAGES I2C_RDWR_IOCTL_MAX_MSGS
#define I2C_BUS_MAX_TRANSFER UINT16_MAX
/* The message flags a caller describes its own transfer with. */
#define I2C_BUS_USER_FLAGS (I2C_M_RECV_LEN|I2C_M_NO_RD_ACK|I2C_M_IGNORE_NAK| \
	I2C_M_REV_DIR_ADDR|I2C_M_NOSTART|I2C_M_STOP)

struct i2c_bus{
	struct i2c_bus*next;
	i2c_adapter*adapter;
	char path[256];
	uint32_t instance;
	uint64_t generation;
	bool removed;
	ipcbus_kproperty*device;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*clients;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*snapshot;
	ipcbus_kmethod*transfer;
	ipcbus_kmethod*smbus;
	ipcbus_kchannel*changed;
};

static mutex i2c_bus_lock=mutex_initiator("i2c-bus");
static ipcbus_collection i2c_collection;
static struct i2c_bus*i2c_buses;
static uint32_t i2c_bus_serial;
static bool i2c_root_ready;

static int i2c_bus_root(void){
	int r=0;
	mutex_lock_uninterruptible(&i2c_bus_lock);
	if(i2c_root_ready)goto out;
	if(!(r=ipcbus_collection_init(&i2c_collection,I2C_BUS_PATH)))
		i2c_root_ready=true;
out:
	mutex_unlock(&i2c_bus_lock);
	return r;
}
static int i2c_bus_root_prepare(void){return i2c_bus_root();}
REGISTER_IPCBUS_NAMESPACE(i2c_bus,I2C_BUS_PATH,i2c_bus_root_prepare);

static void i2c_bus_name(ipcbus_kchannel*ch,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!ch||!name)return;
	ipcbus_writer_init(&w,NULL,0);
	if(!ipcbus_write_string(&w,name)&&
	   !ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kchannel_send(ch,data,len);
	ipcbus_writer_fini(&w);
}

static void i2c_bus_changed(struct i2c_bus*bus,const char*name){
	if(!bus||bus->removed)return;
	i2c_bus_name(bus->changed,name);
}

static int i2c_bus_int(ipcbus_view view,const char*name,int64_t min,
	int64_t max,int64_t*out){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(view,name),&value))return EINVAL;
	if(value<min||value>max)return ERANGE;
	*out=value;
	return 0;
}

static int i2c_bus_keys(ipcbus_view view,const char*const*keys,size_t nkeys){
	for(size_t i=0;i<ipcbus_view_count(view);i++){
		const char*key=ipcbus_view_key_at(view,i,NULL);
		bool found=false;
		if(!key)return EINVAL;
		for(size_t k=0;k<nkeys;k++)if(!strcmp(key,keys[k])){found=true;break;}
		if(!found)return EINVAL;
	}
	return 0;
}

static int i2c_bus_device_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct i2c_bus*bus=priv;
	const char*id=bus->adapter->dev?bus->adapter->dev->id:bus->adapter->name;
	(void)read;
	return ipcbus_write_string(w,id);
}

static int i2c_bus_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct i2c_bus*bus=priv;
	(void)read;
	return ipcbus_write_int(w,bus->instance);
}

static int i2c_bus_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct i2c_bus*bus=priv;
	uint32_t f;
	(void)read;
	if(bus->removed)return ENODEV;
	f=i2c_get_functionality(bus->adapter);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,bus->adapter->name);
	ipcbus_write_key(w,"address_bits");ipcbus_write_array_begin(w);
	ipcbus_write_int(w,7);
	if(f&I2C_FUNC_10BIT_ADDR)ipcbus_write_int(w,10);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"functionality");
	ipcbus_write_blob(w,&f,sizeof(f));
	ipcbus_write_key(w,"max_messages");ipcbus_write_int(w,I2C_BUS_MAX_MESSAGES);
	ipcbus_write_key(w,"max_message_bytes");ipcbus_write_int(w,I2C_BUS_MAX_TRANSFER);
	ipcbus_write_map_end(w);
	return w->error;
}

static void i2c_bus_client_row_locked(ipcbus_writer*w,i2c_client*client){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"address");ipcbus_write_int(w,client->addr);
	ipcbus_write_key(w,"ten_bit");
	ipcbus_write_bool(w,!!(client->flags&I2C_M_TEN));
	ipcbus_write_key(w,"device");ipcbus_write_string(w,client->name);
	ipcbus_write_key(w,"claimed");
	ipcbus_write_bool(w,!!(client->driver||client->owned_users||client->dev));
	ipcbus_write_map_end(w);
}

static int i2c_bus_clients_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct i2c_bus*bus=priv;
	size_t count=0;
	(void)read;
	if(bus->removed)return ENODEV;
	spinlock_lock(&i2c_lock);
	for(i2c_client*client=clients;client;client=client->next)
		if(client->registered&&client->adapter==bus->adapter)count++;
	spinlock_unlock(&i2c_lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,bus->generation);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
	ipcbus_write_key(w,"bytes");
	ipcbus_write_int(w,MIN(count*128U,(size_t)INT64_MAX));
	ipcbus_write_map_end(w);
	return w->error;
}

static int i2c_bus_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"snapshot_encoding");ipcbus_write_string(w,"ipcbus-value");
	ipcbus_write_key(w,"max_messages");ipcbus_write_int(w,I2C_BUS_MAX_MESSAGES);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,I2C_BUS_MAX_TRANSFER);
	ipcbus_write_map_end(w);
	return w->error;
}

static int i2c_bus_snapshot(ipcbus_kcall*call,void*priv){
	struct i2c_bus*bus=priv;
	ipcbus_writer value;
	const char*property;
	const void*data;
	size_t len;
	uint64_t generation,requested;
	int r;
	if(bus->removed)return -ENODEV;
	if((r=ipcbus_snapshot_request(call,&property,&requested)))return -r;
	if(strcmp(property,"Clients"))return -EOPNOTSUPP;
	generation=bus->generation;
	if(requested&&requested!=generation)return -EAGAIN;
	ipcbus_writer_init(&value,NULL,0);
	ipcbus_write_array_begin(&value);
	spinlock_lock(&i2c_lock);
	for(i2c_client*client=clients;client;client=client->next)
		if(client->registered&&client->adapter==bus->adapter)
			i2c_bus_client_row_locked(&value,client);
	spinlock_unlock(&i2c_lock);
	ipcbus_write_array_end(&value);
	if(!(r=value.error))r=ipcbus_writer_finish(&value,&data,&len);
	if(r){ipcbus_writer_fini(&value);return -r;}
	if(bus->generation!=generation){ipcbus_writer_fini(&value);return -EAGAIN;}
	r=ipcbus_snapshot_reply(call,data,len,1,bus->instance,generation,
		"ipcbus-value");
	ipcbus_writer_fini(&value);
	return r;
}

static int i2c_bus_client_busy(i2c_adapter*adapter,uint16_t address,bool ten){
	i2c_client*client;
	int r=0;
	spinlock_lock(&i2c_lock);
	for(client=clients;client;client=client->next)
		if(client->registered&&client->adapter==adapter&&
		   client->addr==address&&!!(client->flags&I2C_M_TEN)==ten){
			r=EBUSY;
			break;
		}
	if(!r&&i2c_remote_addr_busy_locked(adapter,address))r=EBUSY;
	spinlock_unlock(&i2c_lock);
	return r;
}

static int i2c_bus_transfer(ipcbus_kcall*call,void*priv){
	struct i2c_bus*bus=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	static const char*const keys[]={"instance","messages","timeout_ms","retries"};
	static const char*const msg_keys[]={"address","ten_bit","read",
		"flags","data","length"};
	ipcbus_view messages,msg;
	i2c_msg*msgs=NULL;
	uint8_t**buffers=NULL;
	size_t rooms[I2C_BUS_MAX_MESSAGES]={0};
	size_t count=0;
	int64_t value;
	struct i2c_transfer_policy policy={0};
	int done=0,r=0;
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(bus->removed)return -ENODEV;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=i2c_bus_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if(!ipcbus_view_int(ipcbus_view_get(request,"instance"),&value)||
	   value<=0||(uint64_t)value!=bus->instance)return -ESTALE;
	if(ipcbus_view_get(request,"timeout_ms").at){
		if((r=i2c_bus_int(request,"timeout_ms",0,600000,&value)))return -r;
		policy.timeout_ms=(unsigned)value;
		policy.timeout_set=true;
	}
	if(ipcbus_view_get(request,"retries").at){
		if((r=i2c_bus_int(request,"retries",0,INT_MAX,&value)))return -r;
		policy.retries=(unsigned)value;
		policy.retries_set=true;
	}
	messages=ipcbus_view_get(request,"messages");
	if(!messages.at||ipcbus_view_type(messages)!=IPCBUS_TYPE_ARRAY)
		return -EINVAL;
	count=ipcbus_view_count(messages);
	if(count<1||count>I2C_BUS_MAX_MESSAGES)return -EINVAL;
	if(!(msgs=zalloc(count*sizeof(*msgs)))||
	   !(buffers=zalloc(count*sizeof(*buffers)))){r=ENOMEM;goto out;}
	for(size_t i=0;i<count;i++){
		bool ten=false,read=false;
		int64_t address,flags=0,length=0;
		msg=ipcbus_view_at(messages,i);
		if(ipcbus_view_type(msg)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
		if((r=i2c_bus_keys(msg,msg_keys,ARRAY_SIZE(msg_keys))))goto out;
		if((r=i2c_bus_int(msg,"address",0,0x3ff,&address)))goto out;
		if(ipcbus_view_get(msg,"ten_bit").at&&
		   !ipcbus_view_bool(ipcbus_view_get(msg,"ten_bit"),&ten)){r=EINVAL;goto out;}
		if(ipcbus_view_get(msg,"read").at&&
		   !ipcbus_view_bool(ipcbus_view_get(msg,"read"),&read)){r=EINVAL;goto out;}
		if(ipcbus_view_get(msg,"flags").at&&
		   (r=i2c_bus_int(msg,"flags",0,UINT16_MAX,&flags)))goto out;
		/* Direction and width have keys of their own, and buffers are the kernel's to describe. */
		if(flags&~(int64_t)I2C_BUS_USER_FLAGS){r=EINVAL;goto out;}
		if((flags&I2C_M_RECV_LEN)&&!read){r=EINVAL;goto out;}
		if(address>(ten?0x3ff:0x7f)){r=ERANGE;goto out;}
		if(ten&&!(i2c_get_functionality(bus->adapter)&I2C_FUNC_10BIT_ADDR)){
			r=EOPNOTSUPP;goto out;
		}
		if((r=i2c_bus_client_busy(bus->adapter,(uint16_t)address,ten)))
			goto out;
		if(ipcbus_view_get(msg,"length").at&&
		   (r=i2c_bus_int(msg,"length",0,I2C_BUS_MAX_TRANSFER,&length)))goto out;
		if(ipcbus_view_get(msg,"data").at){
			ipcbus_view blob=ipcbus_view_get(msg,"data");
			const void*bytes;
			if(ipcbus_view_type(blob)!=IPCBUS_TYPE_BLOB||
			   !(bytes=ipcbus_view_blob(blob,&len))){r=EINVAL;goto out;}
			if(!ipcbus_view_get(msg,"length").at)length=(int64_t)len;
			if((size_t)length!=len){r=EINVAL;goto out;}
		}
		if(length>I2C_BUS_MAX_TRANSFER){r=ERANGE;goto out;}
		msgs[i]=(i2c_msg){
			.addr=(uint16_t)address,
			.flags=(uint16_t)flags|(read?I2C_M_RD:0)|(ten?I2C_M_TEN:0),
			.len=(uint16_t)length,
		};
		/* The device says how long a length-prefixed read is: keep room for the longest. */
		size_t room=(size_t)length+((flags&I2C_M_RECV_LEN)?I2C_SMBUS_BLOCK_MAX:0);
		if((flags&I2C_M_RECV_LEN)&&(!length||room>UINT16_MAX)){r=EINVAL;goto out;}
		if(room&&!(buffers[i]=zalloc(room))){r=ENOMEM;goto out;}
		rooms[i]=room;
		msgs[i].buf=buffers[i];
		if(!read&&length&&ipcbus_view_get(msg,"data").at){
			size_t copy_len=0;
			const void*copy=ipcbus_view_blob(ipcbus_view_get(msg,"data"),
				&copy_len);
			if(!copy||copy_len!=(size_t)length){r=EINVAL;goto out;}
			memcpy(buffers[i],copy,copy_len);
		}
	}
	r=i2c_transfer_ex(bus->adapter,msgs,(int)count,&done,&policy);
	if(r<0)r=-r;
	if(r)goto out;
	if(done<(int)count)r=EIO;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"completed_messages");ipcbus_write_int(&w,done);
	ipcbus_write_key(&w,"reads");ipcbus_write_array_begin(&w);
	if(!r)for(size_t i=0;i<count;i++)
		if(msgs[i].flags&I2C_M_RD)
			ipcbus_write_blob(&w,buffers[i],MIN((size_t)msgs[i].len,
				rooms[i]));
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"error");ipcbus_write_int(&w,r);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
out:
	if(buffers)for(size_t i=0;i<count;i++)free(buffers[i]);
	free(buffers);free(msgs);
	return r<0?r:-r;
}

static int i2c_bus_protocol(const char*name,uint32_t*size,bool*uses_data){
	if(!strcmp(name,"quick")){*size=I2C_SMBUS_QUICK;*uses_data=false;return 0;}
	if(!strcmp(name,"byte")){*size=I2C_SMBUS_BYTE;*uses_data=true;return 0;}
	if(!strcmp(name,"byte-data")){*size=I2C_SMBUS_BYTE_DATA;*uses_data=true;return 0;}
	if(!strcmp(name,"word-data")){*size=I2C_SMBUS_WORD_DATA;*uses_data=true;return 0;}
	if(!strcmp(name,"proc-call")){*size=I2C_SMBUS_PROC_CALL;*uses_data=true;return 0;}
	if(!strcmp(name,"block")){*size=I2C_SMBUS_BLOCK_DATA;*uses_data=true;return 0;}
	if(!strcmp(name,"block-proc-call")){*size=I2C_SMBUS_BLOCK_PROC_CALL;*uses_data=true;return 0;}
	if(!strcmp(name,"i2c-block")){*size=I2C_SMBUS_I2C_BLOCK_DATA;*uses_data=true;return 0;}
	if(!strcmp(name,"i2c-block-broken")){*size=I2C_SMBUS_I2C_BLOCK_BROKEN;*uses_data=true;return 0;}
	return EOPNOTSUPP;
}

static int i2c_bus_smbus(ipcbus_kcall*call,void*priv){
	struct i2c_bus*bus=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	static const char*const keys[]={"instance","address","ten_bit","read",
		"command","protocol","pec","data"};
	union i2c_smbus_data smbus;
	const char*protocol;
	const void*blob=NULL;
	size_t blob_len=0,out_len=0;
	uint32_t size;
	bool ten=false,read=false,pec=false,uses_data;
	int64_t address,command,instance;
	uint16_t flags=0;
	int r;
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(bus->removed)return -ENODEV;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=i2c_bus_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if(!ipcbus_view_int(ipcbus_view_get(request,"instance"),&instance)||
	   instance<=0||(uint64_t)instance!=bus->instance)return -ESTALE;
	if((r=i2c_bus_int(request,"address",0,0x3ff,&address)))return -r;
	if((r=i2c_bus_int(request,"command",0,UINT8_MAX,&command)))return -r;
	if(ipcbus_view_get(request,"ten_bit").at&&
	   !ipcbus_view_bool(ipcbus_view_get(request,"ten_bit"),&ten))return -EINVAL;
	if(ipcbus_view_get(request,"read").at&&
	   !ipcbus_view_bool(ipcbus_view_get(request,"read"),&read))return -EINVAL;
	if(ipcbus_view_get(request,"pec").at&&
	   !ipcbus_view_bool(ipcbus_view_get(request,"pec"),&pec))return -EINVAL;
	if(!(protocol=ipcbus_view_string(ipcbus_view_get(request,"protocol"),
	   NULL)))return -EINVAL;
	if((r=i2c_bus_protocol(protocol,&size,&uses_data)))return -r;
	if(address>(ten?0x3ff:0x7f))return -ERANGE;
	if(ten&&!(i2c_get_functionality(bus->adapter)&I2C_FUNC_10BIT_ADDR))
		return -EOPNOTSUPP;
	if((r=i2c_bus_client_busy(bus->adapter,(uint16_t)address,ten)))return -r;
	if(ten)flags|=I2C_M_TEN;
	if(pec)flags|=I2C_CLIENT_PEC;
	if(ipcbus_view_get(request,"data").at){
		ipcbus_view view=ipcbus_view_get(request,"data");
		if(ipcbus_view_type(view)!=IPCBUS_TYPE_BLOB||
		   !(blob=ipcbus_view_blob(view,&blob_len)))return -EINVAL;
	}
	memzero(&smbus,sizeof(smbus));
	switch(size){
		case I2C_SMBUS_QUICK:
			if(blob_len)return -EINVAL;
			break;
		case I2C_SMBUS_BYTE:
			if(read){
				if(blob_len)return -EINVAL;
			}else{
				if(blob_len!=1)return -EINVAL;
				smbus.byte=((const uint8_t*)blob)[0];
			}
			break;
		case I2C_SMBUS_BYTE_DATA:
			if(read){
				if(blob_len)return -EINVAL;
			}else{
				if(blob_len!=1)return -EINVAL;
				smbus.byte=((const uint8_t*)blob)[0];
			}
			break;
		case I2C_SMBUS_WORD_DATA:
			if(read){
				if(blob_len)return -EINVAL;
			}else{
				if(blob_len!=2)return -EINVAL;
				smbus.word=(uint16_t)((const uint8_t*)blob)[0]|
					(uint16_t)((const uint8_t*)blob)[1]<<8;
			}
			break;
		case I2C_SMBUS_PROC_CALL:
			if(blob_len!=2)return -EINVAL;
			smbus.word=(uint16_t)((const uint8_t*)blob)[0]|
				(uint16_t)((const uint8_t*)blob)[1]<<8;
			break;
		case I2C_SMBUS_BLOCK_DATA:
		case I2C_SMBUS_BLOCK_PROC_CALL:
		case I2C_SMBUS_I2C_BLOCK_DATA:
		case I2C_SMBUS_I2C_BLOCK_BROKEN:
			if(read&&size!=I2C_SMBUS_BLOCK_PROC_CALL){
				uint8_t limit=size==I2C_SMBUS_I2C_BLOCK_DATA||
					size==I2C_SMBUS_I2C_BLOCK_BROKEN?
					I2C_SMBUS_BLOCK_MAX:0;
				if(blob_len&&blob_len!=1)return -EINVAL;
				if(blob_len){
					if(((const uint8_t*)blob)[0]<1||
					   ((const uint8_t*)blob)[0]>I2C_SMBUS_BLOCK_MAX)
						return -EINVAL;
					limit=((const uint8_t*)blob)[0];
				}
				if(!limit)return -EINVAL;
				smbus.block[0]=limit;
			}else{
				if(blob_len<1||blob_len>I2C_SMBUS_BLOCK_MAX+1)
					return -EINVAL;
				memcpy(smbus.block,blob,blob_len);
			}
			break;
	}
	r=i2c_smbus_xfer(bus->adapter,(uint16_t)address,flags,
		read?I2C_SMBUS_READ:I2C_SMBUS_WRITE,(uint8_t)command,size,
		uses_data?&smbus:NULL);
	if(r<0)r=-r;
	if(r)return -r;
	if(uses_data)switch(size){
		case I2C_SMBUS_BYTE:
		case I2C_SMBUS_BYTE_DATA:out_len=read?1:0;break;
		case I2C_SMBUS_WORD_DATA:
		case I2C_SMBUS_PROC_CALL:out_len=2;break;
		case I2C_SMBUS_BLOCK_DATA:
		case I2C_SMBUS_BLOCK_PROC_CALL:
			out_len=1U+MIN(smbus.block[0],I2C_SMBUS_BLOCK_MAX);break;
		case I2C_SMBUS_I2C_BLOCK_DATA:
		case I2C_SMBUS_I2C_BLOCK_BROKEN:
			out_len=read?1U+MIN(smbus.block[0],I2C_SMBUS_BLOCK_MAX):0;break;
		default:out_len=0;break;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"data");
	if(out_len){
		uint8_t out[I2C_SMBUS_BLOCK_MAX+1];
		if(size==I2C_SMBUS_WORD_DATA||size==I2C_SMBUS_PROC_CALL){
			out[0]=(uint8_t)smbus.word;
			out[1]=(uint8_t)(smbus.word>>8);
		}else if(size==I2C_SMBUS_BLOCK_DATA||
			size==I2C_SMBUS_BLOCK_PROC_CALL||
			size==I2C_SMBUS_I2C_BLOCK_DATA||
			size==I2C_SMBUS_I2C_BLOCK_BROKEN)
			memcpy(out,smbus.block,out_len);
		else out[0]=smbus.byte;
		ipcbus_write_blob(&w,out,out_len);
	}else ipcbus_write_blob(&w,NULL,0);
	ipcbus_write_map_end(&w);
	if(!(r=w.error))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static void i2c_bus_destroy(struct i2c_bus*bus){
	if(!bus)return;
	mutex_lock_uninterruptible(&i2c_bus_lock);
	bus->removed=true;
	ipcbus_collection_remove(&i2c_collection,bus->path);
	mutex_unlock(&i2c_bus_lock);
	if(bus->transfer)ipcbus_kmethod_destroy(bus->transfer);
	if(bus->smbus)ipcbus_kmethod_destroy(bus->smbus);
	if(bus->snapshot)ipcbus_kmethod_destroy(bus->snapshot);
	if(bus->changed)ipcbus_kchannel_destroy(bus->changed);
	if(bus->capabilities)ipcbus_kproperty_destroy(bus->capabilities);
	if(bus->clients)ipcbus_kproperty_destroy(bus->clients);
	if(bus->info)ipcbus_kproperty_destroy(bus->info);
	if(bus->instance_prop)ipcbus_kproperty_destroy(bus->instance_prop);
	if(bus->device)ipcbus_kproperty_destroy(bus->device);
	free(bus);
}

#define I2C_CREATE(_what,_call) do{ \
	if((r=(_call))){log_error("i2c ipcbus: %s: %s",_what,strerror(r));goto fail;} \
}while(0)

int i2c_bus_add_adapter(i2c_adapter*adapter){
	struct i2c_bus*bus;
	const char*id;
	int r=0;
	if(!adapter)return EINVAL;
	if((r=i2c_bus_root()))return r;
	id=adapter->dev&&adapter->dev->id[0]?adapter->dev->id:adapter->name;
	if(!(bus=zalloc(sizeof(*bus))))return ENOMEM;
	bus->adapter=adapter;
	if((r=kobject_bus_path(bus->path,sizeof(bus->path),I2C_BUS_PATH,id))){
		free(bus);return r;
	}
	mutex_lock_uninterruptible(&i2c_bus_lock);
	for(struct i2c_bus*other=i2c_buses;other;other=other->next)
		if(!strcmp(other->path,bus->path)){
			char unique[80];
			snprintf(unique,sizeof(unique),"%s-%d",id,adapter->nr);
			mutex_unlock(&i2c_bus_lock);
			if((r=kobject_bus_path(bus->path,sizeof(bus->path),
			   I2C_BUS_PATH,unique))){free(bus);return r;}
			goto path_done;
		}
	mutex_unlock(&i2c_bus_lock);
path_done:
	bus->generation=1;
	I2C_CREATE("Device",ipcbus_kproperty_create_lazy(bus->path,"Device",
		0,0444,NULL,i2c_bus_device_read,bus,&bus->device));
	I2C_CREATE("Instance",ipcbus_kproperty_create_lazy(bus->path,"Instance",
		0,0444,NULL,i2c_bus_instance_read,bus,&bus->instance_prop));
	I2C_CREATE("Info",ipcbus_kproperty_create_lazy(bus->path,"Info",
		0,0444,NULL,i2c_bus_info_read,bus,&bus->info));
	I2C_CREATE("Clients",ipcbus_kproperty_create_lazy(bus->path,"Clients",
		0,0444,NULL,i2c_bus_clients_read,bus,&bus->clients));
	I2C_CREATE("Capabilities",ipcbus_kproperty_create_lazy(bus->path,
		"Capabilities",0,0444,NULL,i2c_bus_capabilities_read,bus,
		&bus->capabilities));
	I2C_CREATE("Snapshot",ipcbus_kmethod_create_group(bus->path,"Snapshot",0,0,0555,i2c_bus_snapshot,bus,&bus->snapshot));
	I2C_CREATE("Transfer",ipcbus_kmethod_create_group(bus->path,"Transfer",0,0,0700,i2c_bus_transfer,bus,&bus->transfer));
	I2C_CREATE("Smbus",ipcbus_kmethod_create_group(bus->path,"Smbus",0,0,0700,i2c_bus_smbus,bus,&bus->smbus));
	I2C_CREATE("Changed",ipcbus_kchannel_create_mode(bus->path,"Changed",
		0444,&bus->changed));
	mutex_lock_uninterruptible(&i2c_bus_lock);
	bus->instance=++i2c_bus_serial;
	if(!bus->instance)bus->instance=++i2c_bus_serial;
	if((r=ipcbus_collection_add(&i2c_collection,bus->path,bus->instance))){
		mutex_unlock(&i2c_bus_lock);goto fail;
	}
	bus->next=i2c_buses;
	i2c_buses=bus;
	mutex_unlock(&i2c_bus_lock);
	return 0;
fail:
	i2c_bus_destroy(bus);
	return r;
}

void i2c_bus_remove_adapter(i2c_adapter*adapter){
	struct i2c_bus**at,*bus;
	if(!adapter||!i2c_root_ready)return;
	mutex_lock_uninterruptible(&i2c_bus_lock);
	for(at=&i2c_buses;*at&&(*at)->adapter!=adapter;at=&(*at)->next);
	if((bus=*at))*at=bus->next;
	mutex_unlock(&i2c_bus_lock);
	if(bus)i2c_bus_destroy(bus);
}

void i2c_bus_clients_changed(i2c_adapter*adapter){
	struct i2c_bus*bus;
	if(!adapter||!i2c_root_ready)return;
	mutex_lock_uninterruptible(&i2c_bus_lock);
	for(bus=i2c_buses;bus&&bus->adapter!=adapter;bus=bus->next);
	if(bus&&!bus->removed){
		if(++bus->generation>INT64_MAX)bus->generation=1;
		i2c_bus_changed(bus,"Clients");
	}
	mutex_unlock(&i2c_bus_lock);
}
