/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * TCG TIS over I2C.
 *
 * The transport follows the register and FIFO rules from the Linux
 * tpm_tis_i2c driver.  This kernel exposes the same raw command ABI as the
 * MMIO TIS transport, while keeping the I2C transaction and command locks
 * separate so unrelated buses are never serialized.
 */

#define TAG "tpm-tis-i2c"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/kernel.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/connections/i2c.h>
#include<kernel/mm/vma.h>
#include<kernel/task/poll.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define TPM_TIS_I2C_CHAR_MAJOR       225U
#define TPM_TIS_I2C_MAX_BUFFER       4096U
#define TPM_TIS_I2C_TIMEOUT_MS       4000U
#define TPM_TIS_I2C_RETRIES          3U
#define TPM_TIS_I2C_CHUNK            32U
#define TPM_TIS_I2C_DEFAULT_GUARD_US 300U
#define TPM_TIS_I2C_ERROR_GUARD_US   300U

#define TPM_I2C_LOC_SEL              0x00U
#define TPM_I2C_ACCESS               0x04U
#define TPM_I2C_INTERFACE_CAPABILITY 0x30U
#define TPM_I2C_DID_VID              0x48U
#define TPM_I2C_DATA_CSUM_ENABLE     0x40U
#define TPM_DATA_CSUM                0x44U
#define TPM_LOC_SEL                  0x0fffU
#define TPM_INT_ENABLE(_l)           (0x0008U+((_l)<<12U))
#define TPM_INTF_CAPS(_l)            (0x0014U+((_l)<<12U))
#define TPM_GUARD_TIME_RR_MASK       0x00100000U
#define TPM_GUARD_TIME_RW_MASK       0x00080000U
#define TPM_GUARD_TIME_WR_MASK       0x00040000U
#define TPM_GUARD_TIME_WW_MASK       0x00020000U
#define TPM_GUARD_TIME_MIN_MASK      0x0001fe00U
#define TPM_GUARD_TIME_MIN_SHIFT     9U

#define TPM_ACCESS(_l)               (0x0000U+((_l)<<12U))
#define TPM_STS(_l)                  (0x0018U+((_l)<<12U))
#define TPM_DATA_FIFO(_l)            (0x0024U+((_l)<<12U))
#define TPM_DID_VID(_l)              (0x0f00U+((_l)<<12U))

#define TPM_ACCESS_VALID             BIT(7)
#define TPM_ACCESS_ACTIVE_LOCALITY   BIT(5)
#define TPM_ACCESS_REQUEST_USE       BIT(1)
#define TPM_STS_VALID                BIT(7)
#define TPM_STS_COMMAND_READY        BIT(6)
#define TPM_STS_GO                   BIT(5)
#define TPM_STS_DATA_AVAIL           BIT(4)
#define TPM_STS_DATA_EXPECT          BIT(3)
#define TPM_ACCESS_READ_ZERO         0x48U
#define TPM_INT_ENABLE_READ_ZERO     0x7fffff60U
#define TPM_STS_READ_ZERO            0x23U
#define TPM_INTF_CAPS_READ_ZERO      0x0ffff000U
#define TPM_I2C_INTF_CAPS_READ_ZERO  0x80000000U

typedef struct tpm_tis_i2c_device tpm_tis_i2c_device;
typedef struct tpm_tis_i2c_file tpm_tis_i2c_file;

struct tpm_tis_i2c_file{
	tpm_tis_i2c_device*tpm;
	mutex lock;
	uint8_t response[TPM_TIS_I2C_MAX_BUFFER];
	size_t response_len;
	size_t response_pos;
};

struct tpm_tis_i2c_device{
	i2c_client*client;
	mutex command_lock;
	unsigned index;
	unsigned open_count;
	bool online;
	bool published;
	bool indexed;
	bool guard_read;
	bool guard_write;
	char name[32];
	unsigned guard_us;
	uint8_t io_buffer[TPM_TIS_I2C_CHUNK+1U];
};

static spinlock tpm_tis_i2c_index_lock=spinlock_initiator;
static uint32_t tpm_tis_i2c_index_map;

static int tpm_tis_i2c_alloc_index(unsigned*index){
	uintn_t flags;
	if(unlikely(!index))RET(EINVAL);
	flags=spinlock_lock_irqsave(&tpm_tis_i2c_index_lock);
	for(unsigned candidate=0;candidate<32U;candidate++){
		uint32_t mask=(uint32_t)BIT(candidate);
		if(tpm_tis_i2c_index_map&mask)continue;
		tpm_tis_i2c_index_map|=mask;
		*index=candidate;
		spinlock_unlock_irqrestore(&tpm_tis_i2c_index_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&tpm_tis_i2c_index_lock,flags);
	return ENOSPC;
}

static void tpm_tis_i2c_free_index(unsigned index){
	uintn_t flags;
	if(unlikely(index>=32U))return;
	flags=spinlock_lock_irqsave(&tpm_tis_i2c_index_lock);
	tpm_tis_i2c_index_map&=~(uint32_t)BIT(index);
	spinlock_unlock_irqrestore(&tpm_tis_i2c_index_lock,flags);
}

static int tpm_tis_i2c_transfer(
	tpm_tis_i2c_device*tpm,i2c_msg*messages,int count
){
	unsigned attempt;
	int done,r;
	if(unlikely(!tpm||!tpm->client||!tpm->client->adapter||!messages||count<1))
		RET(EINVAL);
	for(attempt=0;attempt<TPM_TIS_I2C_RETRIES;attempt++){
		done=0;
		r=i2c_transfer(tpm->client->adapter,messages,count,&done);
		if(!r&&done==count){
			bool guard=messages[count-1].flags&I2C_M_RD?tpm->guard_read:tpm->guard_write;
			if(guard&&tpm->guard_us)usleep(tpm->guard_us);
			return 0;
		}
		if(!r)r=EIO;
		usleep(TPM_TIS_I2C_ERROR_GUARD_US);
	}
	return r;
}

static unsigned tpm_tis_i2c_register(unsigned address){
	address&=0x0fffU;
	if(address==TPM_LOC_SEL)return TPM_I2C_LOC_SEL;
	if(address==TPM_ACCESS(0))return TPM_I2C_ACCESS;
	if(address==TPM_DID_VID(0))return TPM_I2C_DID_VID;
	return address;
}

static int tpm_tis_i2c_sanity_check(unsigned address,const uint8_t*buffer,size_t length){
	uint32_t mask,value;
	if(length==sizeof(uint8_t))value=buffer[0];
	else if(length==sizeof(uint16_t))value=(uint32_t)buffer[0]|((uint32_t)buffer[1]<<8U);
	else if(length==sizeof(uint32_t))value=(uint32_t)buffer[0]|((uint32_t)buffer[1]<<8U)|
		((uint32_t)buffer[2]<<16U)|((uint32_t)buffer[3]<<24U);
	else return 0;
	switch(tpm_tis_i2c_register(address)){
		case TPM_I2C_ACCESS:mask=TPM_ACCESS_READ_ZERO;break;
		case TPM_INT_ENABLE(0):mask=TPM_INT_ENABLE_READ_ZERO;break;
		case TPM_STS(0):mask=TPM_STS_READ_ZERO;break;
		case TPM_INTF_CAPS(0):mask=TPM_INTF_CAPS_READ_ZERO;break;
		case TPM_I2C_INTERFACE_CAPABILITY:mask=TPM_I2C_INTF_CAPS_READ_ZERO;break;
		default:return 0;
	}
	return value&mask?EIO:0;
}

static int tpm_tis_i2c_read_reg(
	tpm_tis_i2c_device*tpm,unsigned address,uint8_t*buffer,size_t length
){
	i2c_msg message;
	uint8_t reg;
	int r=EIO;
	if(unlikely(!tpm||(!buffer&&length)||length>UINT16_MAX))RET(EINVAL);
	reg=(uint8_t)tpm_tis_i2c_register(address);
	for(unsigned attempt=0;attempt<TPM_TIS_I2C_RETRIES;attempt++){
		size_t offset=0;
		while(offset<length){
			size_t count=MIN(length-offset,(size_t)TPM_TIS_I2C_CHUNK);
			message=(i2c_msg){.addr=tpm->client->addr,.flags=0,.len=1,.buf=&reg};
			if((r=tpm_tis_i2c_transfer(tpm,&message,1))!=0)return r;
			message=(i2c_msg){
				.addr=tpm->client->addr,.flags=I2C_M_RD,
				.len=(uint16_t)count,.buf=buffer+offset
			};
			if((r=tpm_tis_i2c_transfer(tpm,&message,1))!=0)return r;
			offset+=count;
		}
		if((r=tpm_tis_i2c_sanity_check(address,buffer,length))==0)return 0;
		if(attempt+1U<TPM_TIS_I2C_RETRIES)usleep(TPM_TIS_I2C_ERROR_GUARD_US);
	}
	return r;
}

static int tpm_tis_i2c_write_reg(
	tpm_tis_i2c_device*tpm,unsigned address,const uint8_t*buffer,size_t length
){
	i2c_msg message;
	size_t offset=0;
	if(unlikely(!tpm||(!buffer&&length)||length>UINT16_MAX))RET(EINVAL);
	while(offset<length||(!length&&offset==0)){
		size_t count=MIN(length-offset,(size_t)TPM_TIS_I2C_CHUNK);
		tpm->io_buffer[0]=(uint8_t)tpm_tis_i2c_register(address);
		if(count)memcpy(tpm->io_buffer+1U,buffer+offset,count);
		message=(i2c_msg){
			.addr=tpm->client->addr,.flags=0,
			.len=(uint16_t)(count+1U),.buf=tpm->io_buffer
		};
		if(tpm_tis_i2c_transfer(tpm,&message,1)!=0)return EIO;
		offset+=count;
		if(!length)break;
	}
	return 0;
}

static uint32_t tpm_tis_i2c_get32(const uint8_t*value){
	return (uint32_t)value[0]|((uint32_t)value[1]<<8U)|
		((uint32_t)value[2]<<16U)|((uint32_t)value[3]<<24U);
}

static uint16_t tpm_tis_i2c_crc_ccitt(const uint8_t*buffer,size_t length){
	uint16_t crc=0;
	while(length--){
		crc^=*buffer++;
		for(unsigned bit=0;bit<8U;bit++)
			crc=crc&1U?(uint16_t)((crc>>1U)^0x8408U):(uint16_t)(crc>>1U);
	}
	return crc;
}

static void tpm_tis_i2c_put8(uint8_t*value,uint8_t data){*value=data;}

static int tpm_tis_i2c_read8(tpm_tis_i2c_device*tpm,unsigned address,uint8_t*value){
	return tpm_tis_i2c_read_reg(tpm,address,value,sizeof(*value));
}

static int tpm_tis_i2c_read32(tpm_tis_i2c_device*tpm,unsigned address,uint32_t*value){
	uint8_t bytes[sizeof(*value)];
	int r=tpm_tis_i2c_read_reg(tpm,address,bytes,sizeof(bytes));
	if(!r)*value=tpm_tis_i2c_get32(bytes);
	return r;
}

static int tpm_tis_i2c_write8(tpm_tis_i2c_device*tpm,unsigned address,uint8_t value){
	tpm_tis_i2c_put8(tpm->io_buffer+1U,value);
	return tpm_tis_i2c_write_reg(tpm,address,tpm->io_buffer+1U,sizeof(value));
}

static int tpm_tis_i2c_verify_checksum(
	tpm_tis_i2c_device*tpm,const uint8_t*buffer,size_t length
){
	uint8_t bytes[2];
	uint16_t device_crc,host_crc;
	int r=tpm_tis_i2c_read_reg(tpm,TPM_DATA_CSUM,bytes,sizeof(bytes));
	if(r)return r;
	device_crc=(uint16_t)bytes[0]|((uint16_t)bytes[1]<<8U);
	host_crc=tpm_tis_i2c_crc_ccitt(buffer,length);
	host_crc=(uint16_t)((host_crc<<8U)|(host_crc>>8U));
	return device_crc==host_crc?0:EIO;
}

static int tpm_tis_i2c_wait_status(
	tpm_tis_i2c_device*tpm,unsigned locality,uint8_t mask
){
	uint64_t deadline=timer_read_milliseconds()+TPM_TIS_I2C_TIMEOUT_MS;
	while(timer_read_milliseconds()<=deadline){
		uint8_t status;
		if(tpm_tis_i2c_read8(tpm,TPM_STS(locality),&status)!=0)return EIO;
		if((status&mask)==mask)return 0;
		task_msleep(1);
	}
	return ETIMEDOUT;
}

static int tpm_tis_i2c_request_locality(tpm_tis_i2c_device*tpm){
	uint64_t deadline=timer_read_milliseconds()+TPM_TIS_I2C_TIMEOUT_MS;
	uint8_t access;
	if(tpm_tis_i2c_read8(tpm,TPM_ACCESS(0),&access)!=0)return EIO;
	if((access&(TPM_ACCESS_VALID|TPM_ACCESS_ACTIVE_LOCALITY|TPM_ACCESS_REQUEST_USE))==
		(TPM_ACCESS_VALID|TPM_ACCESS_ACTIVE_LOCALITY))return 0;
	if(tpm_tis_i2c_write8(tpm,TPM_ACCESS(0),TPM_ACCESS_REQUEST_USE)!=0)return EIO;
	while(timer_read_milliseconds()<=deadline){
		if(tpm_tis_i2c_read8(tpm,TPM_ACCESS(0),&access)!=0)return EIO;
		if((access&(TPM_ACCESS_VALID|TPM_ACCESS_ACTIVE_LOCALITY|TPM_ACCESS_REQUEST_USE))==
			(TPM_ACCESS_VALID|TPM_ACCESS_ACTIVE_LOCALITY))return 0;
		task_msleep(1);
	}
	return ETIMEDOUT;
}

static int tpm_tis_i2c_get_burstcount(tpm_tis_i2c_device*tpm,unsigned*burst){
	uint64_t deadline=timer_read_milliseconds()+TPM_TIS_I2C_TIMEOUT_MS;
	while(timer_read_milliseconds()<=deadline){
		uint32_t status;
		int r=tpm_tis_i2c_read32(tpm,TPM_STS(0),&status);
		if(r)return r;
		*burst=(unsigned)((status>>8U)&0xffffU);
		if(*burst)return 0;
		task_msleep(1);
	}
	return ETIMEDOUT;
}

static int tpm_tis_i2c_fifo_write(
	tpm_tis_i2c_device*tpm,const uint8_t*command,size_t length
){
	size_t offset=0;
	uint8_t status;
	int r;
	if(unlikely(!length))RET(EINVAL);
	while(offset+1U<length){
		unsigned burst;
		if((r=tpm_tis_i2c_get_burstcount(tpm,&burst))!=0)return r;
		burst=MIN(burst,(unsigned)(length-offset-1U));
		if(tpm_tis_i2c_write_reg(tpm,TPM_DATA_FIFO(0),command+offset,burst)!=0)return EIO;
		offset+=burst;
		if((r=tpm_tis_i2c_wait_status(tpm,0,TPM_STS_VALID))!=0)return r;
		if((r=tpm_tis_i2c_read8(tpm,TPM_STS(0),&status))!=0)return r;
		if(!(status&TPM_STS_DATA_EXPECT))return EIO;
	}
	if((r=tpm_tis_i2c_write8(tpm,TPM_DATA_FIFO(0),command[offset]))!=0)return r;
	if((r=tpm_tis_i2c_wait_status(tpm,0,TPM_STS_VALID))!=0)return r;
	if((r=tpm_tis_i2c_read8(tpm,TPM_STS(0),&status))!=0)return r;
	if(status&TPM_STS_DATA_EXPECT)return EIO;
	return 0;
}

static int tpm_tis_i2c_fifo_read(
	tpm_tis_i2c_device*tpm,uint8_t*response,size_t length
){
	size_t offset=0;
	while(offset<length){
		unsigned burst;
		int r;
		if((r=tpm_tis_i2c_wait_status(tpm,0,TPM_STS_VALID|TPM_STS_DATA_AVAIL))!=0)
			return r;
		if((r=tpm_tis_i2c_get_burstcount(tpm,&burst))!=0)return r;
		burst=MIN(burst,(unsigned)(length-offset));
		if(tpm_tis_i2c_read_reg(tpm,TPM_DATA_FIFO(0),response+offset,burst)!=0)return EIO;
		offset+=burst;
	}
	return 0;
}

static int tpm_tis_i2c_submit(
	tpm_tis_i2c_device*tpm,const uint8_t*command,size_t command_len,
	uint8_t*response,size_t*response_len
){
	uint8_t header[10];
	uint8_t status;
	uint32_t reported;
	int r;
	if(unlikely(!tpm||!command||!response||!response_len||command_len<10U||
		command_len>TPM_TIS_I2C_MAX_BUFFER))RET(EINVAL);
	mutex_lock(&tpm->command_lock);
	*response_len=0;
	r=tpm_tis_i2c_request_locality(tpm);
	if(r)goto out;
	r=tpm_tis_i2c_read8(tpm,TPM_STS(0),&status);
	if(r)goto release;
	if(!(status&TPM_STS_COMMAND_READY)){
		r=tpm_tis_i2c_write8(tpm,TPM_STS(0),TPM_STS_COMMAND_READY);
		if(!r)r=tpm_tis_i2c_wait_status(tpm,0,TPM_STS_VALID|TPM_STS_COMMAND_READY);
	}
	if(!r)r=tpm_tis_i2c_fifo_write(tpm,command,command_len);
	if(!r)r=tpm_tis_i2c_verify_checksum(tpm,command,command_len);
	if(!r)r=tpm_tis_i2c_write8(tpm,TPM_STS(0),TPM_STS_GO);
	if(!r)r=tpm_tis_i2c_fifo_read(tpm,header,sizeof(header));
	if(r)goto release;
	reported=((uint32_t)header[2]<<24U)|((uint32_t)header[3]<<16U)|
		((uint32_t)header[4]<<8U)|header[5];
	if(reported<sizeof(header)||reported>TPM_TIS_I2C_MAX_BUFFER){r=EIO;goto release;}
	memcpy(response,header,sizeof(header));
	if(reported>sizeof(header))r=tpm_tis_i2c_fifo_read(
		tpm,response+sizeof(header),reported-sizeof(header));
	if(!r)r=tpm_tis_i2c_verify_checksum(tpm,response,reported);
	if(!r)r=tpm_tis_i2c_wait_status(tpm,0,TPM_STS_VALID);
	if(!r)r=tpm_tis_i2c_read8(tpm,TPM_STS(0),&status);
	if(!r&&(status&TPM_STS_DATA_AVAIL))r=EIO;
	if(!r)*response_len=(size_t)reported;
release:
	(void)tpm_tis_i2c_write8(tpm,TPM_STS(0),TPM_STS_COMMAND_READY);
	(void)tpm_tis_i2c_write8(tpm,TPM_ACCESS(0),TPM_ACCESS_ACTIVE_LOCALITY);
out:
	mutex_unlock(&tpm->command_lock);
	return r;
}

static int tpm_tis_i2c_open(file*fo,void*argument){
	tpm_tis_i2c_device*tpm=argument;
	tpm_tis_i2c_file*opened;
	if(unlikely(!fo||!tpm))RET(EINVAL);
	if(unlikely(!(opened=zalloc(sizeof(*opened)))))RET(ENOMEM);
	mutex_init(&opened->lock,"tpm-tis-i2c-file");
	mutex_lock(&tpm->command_lock);
	if(!tpm->online){mutex_unlock(&tpm->command_lock);free(opened);RET(ENODEV);}
	tpm->open_count++,opened->tpm=tpm,fo->private=opened;
	mutex_unlock(&tpm->command_lock);
	return 0;
}

static int tpm_tis_i2c_close(file*fo){
	tpm_tis_i2c_file*opened=fo?fo->private:NULL;
	if(!opened)return 0;
	fo->private=NULL;
	mutex_lock(&opened->tpm->command_lock);
	if(opened->tpm->open_count)opened->tpm->open_count--;
	mutex_unlock(&opened->tpm->command_lock);
	free(opened);
	return 0;
}

static int tpm_tis_i2c_write_common(
	tpm_tis_i2c_file*opened,const uint8_t*command,size_t length,size_t*writes
){
	size_t declared;
	int r;
	if(writes)*writes=0;
	if(unlikely(!opened||(!command&&length)||length<10U||length>TPM_TIS_I2C_MAX_BUFFER))RET(EINVAL);
	declared=((size_t)command[2]<<8U)|command[3];
	declared=(declared<<16U)|((size_t)command[4]<<8U)|command[5];
	if(declared!=length)RET(EINVAL);
	mutex_lock(&opened->lock);
	if(opened->response_pos<opened->response_len){
		mutex_unlock(&opened->lock);
		return EBUSY;
	}
	opened->response_len=0;
	opened->response_pos=0;
	r=tpm_tis_i2c_submit(opened->tpm,command,length,opened->response,&opened->response_len);
	if(!r&&writes)*writes=length;
	mutex_unlock(&opened->lock);
	return r;
}

static int tpm_tis_i2c_write(file*fo,const void*buffer,size_t length,size_t*writes){
	return tpm_tis_i2c_write_common(fo?fo->private:NULL,buffer,length,writes);
}

static int tpm_tis_i2c_write_user(
	file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*writes
){
	uint8_t*command;
	int r;
	if(unlikely(!mm||(!buffer&&length)))RET(EFAULT);
	if(unlikely(length<10U||length>TPM_TIS_I2C_MAX_BUFFER))RET(EINVAL);
	if(unlikely(!(command=malloc(length))))RET(ENOMEM);
	r=mm_copy_from_user(mm,command,buffer,length)==0?0:EFAULT;
	if(!r)r=tpm_tis_i2c_write_common(fo?fo->private:NULL,command,length,writes);
	free(command);
	return r;
}

static int tpm_tis_i2c_read(file*fo,void*buffer,size_t length,size_t*reads){
	tpm_tis_i2c_file*opened=fo?fo->private:NULL;
	size_t count;
	if(reads)*reads=0;
	if(unlikely(!opened||(!buffer&&length)))RET(EINVAL);
	mutex_lock(&opened->lock);
	count=opened->response_pos<opened->response_len?
		MIN(length,opened->response_len-opened->response_pos):0;
	if(count)memcpy(buffer,opened->response+opened->response_pos,count);
	opened->response_pos+=count;
	if(reads)*reads=count;
	mutex_unlock(&opened->lock);
	return 0;
}

static int tpm_tis_i2c_read_user(
	file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*reads
){
	tpm_tis_i2c_file*opened=fo?fo->private:NULL;
	size_t count;
	int r=0;
	if(reads)*reads=0;
	if(unlikely(!mm||!opened||(!buffer&&length)))RET(EFAULT);
	mutex_lock(&opened->lock);
	count=opened->response_pos<opened->response_len?
		MIN(length,opened->response_len-opened->response_pos):0;
	if(count&&mm_copy_to_user(mm,buffer,opened->response+opened->response_pos,count)!=0)r=EFAULT;
	else opened->response_pos+=count;
	if(reads&&!r)*reads=count;
	mutex_unlock(&opened->lock);
	return r;
}

static uint32_t tpm_tis_i2c_poll(file*fo,poll_table*table){
	tpm_tis_i2c_file*opened=fo?fo->private:NULL;
	uint32_t events;
	(void)table;
	if(!opened||!opened->tpm)return POLLNVAL;
	mutex_lock(&opened->lock);
	events=opened->response_pos<opened->response_len?POLLIN|POLLRDNORM:POLLOUT;
	mutex_unlock(&opened->lock);
	return events;
}

static int tpm_tis_i2c_set_pos(file*fo,off_t position){
	tpm_tis_i2c_file*opened=fo?fo->private:NULL;
	int r=0;
	if(unlikely(!opened||position<0))RET(EINVAL);
	mutex_lock(&opened->lock);
	if((uint64_t)position>opened->response_len)r=EINVAL;
	else opened->response_pos=(size_t)position;
	mutex_unlock(&opened->lock);
	return r;
}

static int tpm_tis_i2c_get_pos(file*fo,off_t*position){
	tpm_tis_i2c_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||!position))RET(EINVAL);
	mutex_lock(&opened->lock);
	*position=(off_t)opened->response_pos;
	mutex_unlock(&opened->lock);
	return 0;
}

static int tpm_tis_i2c_get_size(file*fo,size_t*size){
	tpm_tis_i2c_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||!size))RET(EINVAL);
	mutex_lock(&opened->lock);
	*size=opened->response_len;
	mutex_unlock(&opened->lock);
	return 0;
}

static const file_operations tpm_tis_i2c_fops={
	.open=tpm_tis_i2c_open,
	.close=tpm_tis_i2c_close,
	.read=tpm_tis_i2c_read,
	.write=tpm_tis_i2c_write,
	.read_user=tpm_tis_i2c_read_user,
	.write_user=tpm_tis_i2c_write_user,
	.poll=tpm_tis_i2c_poll,
	.set_pos=tpm_tis_i2c_set_pos,
	.get_pos=tpm_tis_i2c_get_pos,
	.get_size=tpm_tis_i2c_get_size,
};

static int tpm_tis_i2c_probe(i2c_client*client,const i2c_device_id*id){
	tpm_tis_i2c_device*tpm;
	uint32_t did_vid;
	int r;
	(void)id;
	if(unlikely(!client||!client->adapter))RET(ENODEV);
	if(unlikely(!(tpm=zalloc(sizeof(*tpm)))))RET(ENOMEM);
	tpm->client=client;
	tpm->guard_read=true;
	tpm->guard_write=true;
	tpm->guard_us=TPM_TIS_I2C_DEFAULT_GUARD_US;
	if((r=tpm_tis_i2c_read32(tpm,TPM_DID_VID(0),&did_vid))!=0)goto fail;
	if(did_vid==0U||did_vid==UINT32_MAX){
		r=ENODEV;
		goto fail;
	}
	{
		uint32_t capabilities;
		unsigned minimum;
		if((r=tpm_tis_i2c_read32(tpm,TPM_I2C_INTERFACE_CAPABILITY,&capabilities))!=0)goto fail;
		tpm->guard_read=capabilities&(TPM_GUARD_TIME_RR_MASK|TPM_GUARD_TIME_RW_MASK);
		tpm->guard_write=capabilities&(TPM_GUARD_TIME_WR_MASK|TPM_GUARD_TIME_WW_MASK);
		minimum=(capabilities&TPM_GUARD_TIME_MIN_MASK)>>TPM_GUARD_TIME_MIN_SHIFT;
		tpm->guard_us=minimum+(minimum/5U);
	}
	/* Select locality zero before accessing the TIS FIFO. */
	if((r=tpm_tis_i2c_write8(tpm,TPM_LOC_SEL,0))!=0)goto fail;
	if((r=tpm_tis_i2c_write8(tpm,TPM_I2C_DATA_CSUM_ENABLE,1))!=0)goto fail;
	mutex_init(&tpm->command_lock,"tpm-tis-i2c-command");
	if((r=tpm_tis_i2c_alloc_index(&tpm->index))!=0)goto fail;
	tpm->indexed=true;
	r=snprintf(tpm->name,sizeof(tpm->name),"tpm-i2c%u",tpm->index);
	if(r<0||(size_t)r>=sizeof(tpm->name)){
		r=EOVERFLOW;
		goto fail;
	}
	r=devfs_register(tpm->name,FILE_CHAR,makedev(TPM_TIS_I2C_CHAR_MAJOR,tpm->index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&tpm_tis_i2c_fops,tpm);
	if(r)goto fail;
	tpm->online=true,tpm->published=true;
	client->data=tpm;
	dev_info(client->adapter->dev,"TCG TIS I2C TPM 0x%08x at 0x%02x as /dev/%s",
		did_vid,client->addr,tpm->name);
	return 0;
fail:
	if(tpm->indexed)tpm_tis_i2c_free_index(tpm->index);
	free(tpm);
	return r;
}

static int tpm_tis_i2c_remove(i2c_client*client){
	tpm_tis_i2c_device*tpm=client?client->data:NULL;
	int r;
	if(!tpm)return 0;
	mutex_lock(&tpm->command_lock);
	if(tpm->open_count){
		mutex_unlock(&tpm->command_lock);
		return EBUSY;
	}
	tpm->online=false;
	mutex_unlock(&tpm->command_lock);
	if(tpm->published){
		r=devfs_unregister(tpm->name,FILE_CHAR,makedev(TPM_TIS_I2C_CHAR_MAJOR,tpm->index));
		if(r&&r!=ENODEV)return r;
		tpm->published=false;
	}
	if(tpm->indexed){
		tpm_tis_i2c_free_index(tpm->index);
		tpm->indexed=false;
	}
	client->data=NULL;
	free(tpm);
	return 0;
}

static const i2c_device_id tpm_tis_i2c_ids[]={{"tpm_tis_i2c",0},{{0},0}};

static const of_match tpm_tis_i2c_matches[]={
	{"infineon,slb9673",NULL},
	{"nuvoton,npct75x",NULL},
	{"st,st33ktpm2xi2c",NULL},
	{"st,st33tphf2ei2c",NULL},
	{"tcg,tpm-tis-i2c",NULL},
	{NULL,NULL},
};

static i2c_driver tpm_tis_i2c_driver={
	.name="tpm_tis_i2c",
	.id_table=tpm_tis_i2c_ids,
	.of_match_table=tpm_tis_i2c_matches,
	.probe=tpm_tis_i2c_probe,
	.remove=tpm_tis_i2c_remove,
};

static void tpm_tis_i2c_init(void){
	int r=i2c_register_driver(&tpm_tis_i2c_driver);
	if(r&&r!=EEXIST)log_warn("TPM TIS I2C driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(tpm_tis_i2c_init);
