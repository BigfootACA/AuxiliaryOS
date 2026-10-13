/* Marvell MV78230 I2C transaction-generator offload. */

#include<errno.h>
#include<string.h>
#include<kernel/mm/mmio.h>
#include"mv64xxx-i2c.h"

#define MV64XXX_TX_DATA_LO      0xc0
#define MV64XXX_TX_DATA_HI      0xc4
#define MV64XXX_RX_DATA_LO      0xc8
#define MV64XXX_RX_DATA_HI      0xcc
#define MV64XXX_BRIDGE_CONTROL  0xd0
#define MV64XXX_BRIDGE_STATUS   0xd4
#define MV64XXX_BRIDGE_CAUSE    0xd8
#define MV64XXX_BRIDGE_MASK     0xdc
#define MV64XXX_BRIDGE_TIMING   0xe0

#define MV64XXX_BRIDGE_WRITE          BIT(0)
#define MV64XXX_BRIDGE_READ           BIT(1)
#define MV64XXX_BRIDGE_ADDRESS_SHIFT  2
#define MV64XXX_BRIDGE_ADDRESS_EXT    BIT(12)
#define MV64XXX_BRIDGE_TX_SIZE_SHIFT  13
#define MV64XXX_BRIDGE_RX_SIZE_SHIFT  16
#define MV64XXX_BRIDGE_ENABLE         BIT(19)
#define MV64XXX_BRIDGE_REPEATED_START BIT(20)
#define MV64XXX_BRIDGE_STATUS_ERROR   BIT(0)

static inline uint32_t offload_read(mv64xxx_i2c*d,unsigned reg){
	return mmio_read32(d->base+reg);
}

static inline void offload_write(mv64xxx_i2c*d,unsigned reg,uint32_t value){
	mmio_write32(d->base+reg,value);
}

static bool valid_offload_message(i2c_msg*msg){
	return msg&&msg->len>=1&&msg->len<=8;
}

bool mv64xxx_i2c_can_offload(mv64xxx_i2c*d,i2c_msg*msgs,int count){
	if(!d||!d->profile||!d->profile->offload||!msgs)return false;
	if(count==1)return valid_offload_message(&msgs[0]);
	if(count!=2||!valid_offload_message(&msgs[0])||!valid_offload_message(&msgs[1]))return false;
	return !(msgs[0].flags&I2C_M_RD)&&(msgs[1].flags&I2C_M_RD);
}

void mv64xxx_i2c_offload_reset(mv64xxx_i2c*d){
	if(!d||!d->profile||!d->profile->offload)return;
	offload_write(d,MV64XXX_BRIDGE_CONTROL,0);
	offload_write(d,MV64XXX_BRIDGE_TIMING,0);
	offload_write(d,MV64XXX_BRIDGE_CAUSE,0);
	offload_write(d,MV64XXX_BRIDGE_MASK,0);
	d->offload_active=false;
}

void mv64xxx_i2c_offload_quiesce(mv64xxx_i2c*d){
	if(!d||!d->profile||!d->profile->offload)return;
	offload_write(d,MV64XXX_BRIDGE_CONTROL,0);
	offload_write(d,MV64XXX_BRIDGE_CAUSE,0);
	d->offload_active=false;
}

static void prepare_tx(mv64xxx_i2c*d,i2c_msg*msg){
	uint32_t data[2]={0};
	memcpy(data,msg->buf,msg->len);
	offload_write(d,MV64XXX_TX_DATA_LO,data[0]);
	offload_write(d,MV64XXX_TX_DATA_HI,data[1]);
}

static void read_rx(mv64xxx_i2c*d,i2c_msg*msg){
	uint32_t data[2];
	data[0]=offload_read(d,MV64XXX_RX_DATA_LO);
	data[1]=offload_read(d,MV64XXX_RX_DATA_HI);
	memcpy(msg->buf,data,msg->len);
}

void mv64xxx_i2c_offload_start_locked(mv64xxx_i2c*d){
	i2c_msg*msgs=d->msgs;
	uint32_t control=MV64XXX_BRIDGE_ENABLE|((uint32_t)msgs[0].addr<<MV64XXX_BRIDGE_ADDRESS_SHIFT);
	if(msgs[0].flags&I2C_M_TEN)control|=MV64XXX_BRIDGE_ADDRESS_EXT;
	if(d->num_msgs==1&&!(msgs[0].flags&I2C_M_RD)){
		control|=MV64XXX_BRIDGE_WRITE|((uint32_t)(msgs[0].len-1)<<MV64XXX_BRIDGE_TX_SIZE_SHIFT);
		prepare_tx(d,&msgs[0]);
	}else if(d->num_msgs==1){
		control|=MV64XXX_BRIDGE_READ|((uint32_t)(msgs[0].len-1)<<MV64XXX_BRIDGE_RX_SIZE_SHIFT);
	}else{
		control|=MV64XXX_BRIDGE_READ|MV64XXX_BRIDGE_WRITE|MV64XXX_BRIDGE_REPEATED_START;
		control|=(uint32_t)(msgs[0].len-1)<<MV64XXX_BRIDGE_TX_SIZE_SHIFT;
		control|=(uint32_t)(msgs[1].len-1)<<MV64XXX_BRIDGE_RX_SIZE_SHIFT;
		prepare_tx(d,&msgs[0]);
	}
	d->offload_active=true;
	offload_write(d,MV64XXX_BRIDGE_CONTROL,control);
}

bool mv64xxx_i2c_offload_irq_locked(mv64xxx_i2c*d){
	uint32_t cause=offload_read(d,MV64XXX_BRIDGE_CAUSE);
	if(!cause)return false;
	if(offload_read(d,MV64XXX_BRIDGE_STATUS)&MV64XXX_BRIDGE_STATUS_ERROR)d->result=EIO;
	else{
		d->result=0;
		if(d->num_msgs==1&&(d->msgs[0].flags&I2C_M_RD))read_rx(d,&d->msgs[0]);
		else if(d->num_msgs==2)read_rx(d,&d->msgs[1]);
		d->completed=d->num_msgs;
	}
	offload_write(d,MV64XXX_BRIDGE_CONTROL,0);
	offload_write(d,MV64XXX_BRIDGE_CAUSE,0);
	d->offload_active=false;
	d->active=false;
	return true;
}

void mv64xxx_i2c_offload_abort_locked(mv64xxx_i2c*d,int result){
	offload_write(d,MV64XXX_BRIDGE_CONTROL,0);
	offload_write(d,MV64XXX_BRIDGE_CAUSE,0);
	d->result=result;
	d->offload_active=false;
	d->active=false;
}
