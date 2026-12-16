/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SPMI PMIC arbiter APID mapping and command transport. */

#define TAG "qcom-spmi-arb"
#include "qcom-spmi-pmic-arb.h"

static size_t pmic_arb_apid_map_offset(pmic_arb*arb,uint16_t apid){
	switch(arb->revision){
		case PMIC_ARB_V5:return 0x900U+4U*apid;
		case PMIC_ARB_V7:return 0x2000U+4U*apid;
		case PMIC_ARB_V8:
		case PMIC_ARB_V8P5:return 4U*apid;
		default:return 0x800U+4U*apid;
	}
}

static int pmic_arb_read_owner(pmic_arb_bus*bus,uint16_t apid,uint32_t*out){
	pmic_arb*arb;
	uint8_t*base;
	size_t size;
	size_t offset;
	if(unlikely(!bus||!(arb=bus->arb)||!out))return EINVAL;
	if(arb->revision>=PMIC_ARB_V7){
		if(apid<bus->base_apid)return ERANGE;
		offset=4U*(apid-bus->base_apid);
		if(pmic_arb_is_v8(arb->revision)){
			base=bus->apid_owner;
			size=bus->apid_owner_size;
		}else{
			base=bus->cnfg;
			size=bus->cnfg_size;
		}
	}else{
		base=bus->cnfg;
		size=bus->cnfg_size;
		offset=0x700U+4U*apid;
	}
	if(unlikely(!base||offset+sizeof(uint32_t)>size))return ERANGE;
	*out=arb_read(base,offset);
	return 0;
}

static int pmic_arb_map_ppid(pmic_arb_bus*bus,uint16_t ppid,uint16_t apid,uint8_t write_ee,uint8_t irq_ee){
	uint16_t old;
	struct pmic_arb_apid*entry,*previous;
	if(unlikely(!bus||!bus->arb||!bus->apids||!bus->ppid_to_apid))return EINVAL;
	if(unlikely(ppid>=PMIC_ARB_MAX_PPID||apid>=bus->arb->max_periphs))
		return ERANGE;
	entry=&bus->apids[apid];
	entry->ppid=ppid;
	entry->write_ee=write_ee;
	entry->irq_ee=irq_ee;
	entry->valid=true;
	old=bus->ppid_to_apid[ppid];
	if(!(old&PMIC_ARB_APID_VALID)||write_ee==bus->arb->ee)
		bus->ppid_to_apid[ppid]=apid|PMIC_ARB_APID_VALID;
	else if(irq_ee!=PMIC_ARB_INVALID_EE){
		previous=&bus->apids[old&~PMIC_ARB_APID_VALID];
		if(previous->write_ee==bus->arb->ee)previous->irq_ee=irq_ee;
	}
	if(apid>bus->last_apid)bus->last_apid=apid;
	return 0;
}

static int pmic_arb_read_apid_map(pmic_arb_bus*bus){
	pmic_arb*arb=bus->arb;
	uint8_t*map_base=pmic_arb_is_v8(arb->revision)?arb->apid_map:arb->core;
	size_t map_size=pmic_arb_is_v8(arb->revision)?arb->apid_map_size:arb->core_size;
	uint16_t end=bus->base_apid+bus->apid_count;
	uint32_t value,owner;
	uint16_t apid,ppid;
	uint8_t irq_ee;
	int r;
	for(apid=bus->base_apid;apid<end;apid++){
		size_t offset=pmic_arb_apid_map_offset(arb,apid);
		if(offset+sizeof(uint32_t)>map_size)break;
		value=arb_read(map_base,offset);
		if(!value)continue;
		ppid=pmic_arb_is_v8(arb->revision)?
			(uint16_t)(value&0x1fffU):(uint16_t)((value>>8)&0xfffU);
		if((r=pmic_arb_read_owner(bus,apid,&owner))!=0)return r;
		if(arb->revision<=PMIC_ARB_V3)irq_ee=(uint8_t)(owner&7U);
		else irq_ee=value&(pmic_arb_is_v8(arb->revision)?PMIC_ARB_IRQ_OWNER_V8:PMIC_ARB_IRQ_OWNER_V5)?
			(uint8_t)(owner&7U):PMIC_ARB_INVALID_EE;
		if((r=pmic_arb_map_ppid(bus,ppid,apid,(uint8_t)(owner&7U),irq_ee))!=0)return r;
	}
	return 0;
}

static int pmic_arb_ppid_to_apid_v1(pmic_arb_bus*bus,uint16_t ppid,uint16_t*out){
	uint16_t cached,apid;
	unsigned index=0;
	uint32_t value;
	int r;
	cached=bus->ppid_to_apid[ppid];
	if(cached&PMIC_ARB_APID_VALID){
		*out=cached&~PMIC_ARB_APID_VALID;
		return 0;
	}
	for(unsigned depth=0;depth<16;depth++){
		size_t offset=0xb00U+4U*index;
		unsigned bit,is_branch,result;
		if(offset+4>bus->cnfg_size)return ERANGE;
		value=arb_read(bus->cnfg,offset);
		bit=(value>>18)&0xfU;
		if(ppid&BIT(bit)){
			is_branch=(value>>8)&1U;
			result=value&0xffU;
		}else{
			is_branch=(value>>17)&1U;
			result=(value>>9)&0xffU;
		}
		if(is_branch){
			index=result;
			continue;
		}
		apid=(uint16_t)result;
		if((r=pmic_arb_map_ppid(bus,ppid,apid,bus->arb->ee,bus->arb->ee))!=0)return r;
		*out=apid;
		return 0;
	}
	return ENODEV;
}

int pmic_arb_ppid_to_apid(pmic_arb_bus*bus,uint16_t ppid,uint16_t*out){
	uint16_t value;
	if(unlikely(!bus||!bus->arb||!bus->ppid_to_apid||!out))return EINVAL;
	if(unlikely(ppid>=PMIC_ARB_MAX_PPID))return ERANGE;
	if(bus->arb->revision==PMIC_ARB_V1)
		return pmic_arb_ppid_to_apid_v1(bus,ppid,out);
	value=bus->ppid_to_apid[ppid];
	if(!(value&PMIC_ARB_APID_VALID))return ENODEV;
	*out=value&~PMIC_ARB_APID_VALID;
	return 0;
}

static int pmic_arb_refuse(
	pmic_arb_bus*bus,uint16_t apid,uint8_t sid,uint16_t address,uint8_t owner
){
	if(!__atomic_exchange_n(&bus->apids[apid].warned,true,__ATOMIC_RELAXED))
		dev_warn(
			bus->arb->dev,"SPMI access refused: SID %u address %#x owned by EE %u",
			sid,address,owner
		);
	return EPERM;
}

int pmic_arb_check_write(pmic_arb_bus*bus,uint16_t apid,uint8_t sid,uint16_t address){
	pmic_arb*arb;
	if(unlikely(!bus||!(arb=bus->arb)||!bus->apids||
		apid>=arb->max_periphs||!bus->apids[apid].valid))return ERANGE;
	if(bus->apids[apid].write_ee==arb->ee)return 0;
	return pmic_arb_refuse(bus,apid,sid,address,bus->apids[apid].write_ee);
}

int pmic_arb_check_irq(pmic_arb_bus*bus,uint16_t apid,uint8_t sid,uint16_t address){
	pmic_arb*arb;
	if(unlikely(!bus||!(arb=bus->arb)||!bus->apids||
		apid>=arb->max_periphs||!bus->apids[apid].valid))return ERANGE;
	if(bus->apids[apid].irq_ee==arb->ee)return 0;
	return pmic_arb_refuse(bus,apid,sid,address,bus->apids[apid].irq_ee);
}

static int pmic_arb_channel_offset(pmic_arb_bus*bus,uint8_t sid,uint16_t address,enum pmic_arb_channel channel,size_t*result){
	pmic_arb*arb;
	uint16_t ppid=(uint16_t)(((uint16_t)sid<<8)|(address>>8)),apid;
	int r;
	if(unlikely(!bus||!(arb=bus->arb)||!result||sid>=SPMI_MAX_SLAVE_ID))return EINVAL;
	if(arb->revision==PMIC_ARB_V1){
		*result=0x800U+0x80U*arb->channel;
		return 0;
	}
	if((r=pmic_arb_ppid_to_apid(bus,ppid,&apid))!=0)return r;
	if(unlikely(apid>=arb->max_periphs||!bus->apids[apid].valid))return ERANGE;
	switch(arb->revision){
		case PMIC_ARB_V2:
		case PMIC_ARB_V3:
			if(channel==PMIC_ARB_CHANNEL_RW&&
				(r=pmic_arb_check_write(bus,apid,sid,address))!=0)return r;
			*result=0x1000U*arb->ee+0x8000U*apid;
			break;
		case PMIC_ARB_V5:
			if(channel==PMIC_ARB_CHANNEL_OBSERVER)
				*result=0x10000U*arb->ee+0x80U*apid;
			else{
				if((r=pmic_arb_check_write(bus,apid,sid,address))!=0)return r;
				*result=0x10000U*apid;
			}
			break;
		case PMIC_ARB_V7:
			if(channel==PMIC_ARB_CHANNEL_OBSERVER)
				*result=0x8000U*arb->ee+0x20U*apid;
			else{
				if((r=pmic_arb_check_write(bus,apid,sid,address))!=0)return r;
				*result=0x1000U*apid;
			}
			break;
		case PMIC_ARB_V8:
		case PMIC_ARB_V8P5:
			if(channel==PMIC_ARB_CHANNEL_OBSERVER)
				*result=0x40000U*arb->ee+0x20U*apid;
			else{
				if((r=pmic_arb_check_write(bus,apid,sid,address))!=0)return r;
				*result=0x200U*apid;
			}
			break;
		default:return ENOTSUP;
	}
	return 0;
}

static uint32_t pmic_arb_format_cmd(pmic_arb*arb,uint8_t opcode,uint8_t sid,uint16_t address,uint8_t byte_count){
	if(arb->revision==PMIC_ARB_V1)
		return ((uint32_t)opcode<<27)|((uint32_t)(sid&0xfU)<<20)|
			((uint32_t)address<<4)|(byte_count&7U);
	return ((uint32_t)opcode<<27)|((uint32_t)(address&0xffU)<<4)|
		(byte_count&7U);
}

static int pmic_arb_status_error(pmic_arb*arb,uint32_t status){
	if(!(status&PMIC_ARB_STATUS_DONE))return EAGAIN;
	if(status&PMIC_ARB_STATUS_FAILURE)return EIO;
	if(arb->revision==PMIC_ARB_V8P5){
		if(status&PMIC_ARB_STATUS_V8P5_CRC)return EIO;
		if(status&PMIC_ARB_STATUS_V8P5_PARITY)return EIO;
		if(status&PMIC_ARB_STATUS_V8P5_NACK)return EIO;
		if(status&PMIC_ARB_STATUS_V8P5_DENIED)return EPERM;
		if(status&PMIC_ARB_STATUS_V8P5_DROPPED)return EIO;
	}else{
		if(status&PMIC_ARB_STATUS_DENIED)return EPERM;
		if(status&PMIC_ARB_STATUS_DROPPED)return EIO;
	}
	return 0;
}

static bool pmic_arb_status_nack(pmic_arb*arb,uint32_t status){
	if(!(status&PMIC_ARB_STATUS_DONE))return false;
	if(status&PMIC_ARB_STATUS_FAILURE)return true;
	return arb->revision==PMIC_ARB_V8P5&&
		(status&PMIC_ARB_STATUS_V8P5_NACK);
}

static int pmic_arb_wait(pmic_arb_bus*bus,uint8_t*base,size_t base_size,size_t offset,uint8_t sid,uint16_t address){
	uint32_t status=0;
	uint64_t started=timer_is_initialized()?timer_read_milliseconds():0;
	int r;
	for(unsigned i=0;i<100000U;i++){
		if(unlikely(offset+PMIC_ARB_STATUS+4>base_size))return ERANGE;
		status=arb_read(base,offset+PMIC_ARB_STATUS);
		if((r=pmic_arb_status_error(bus->arb,status))!=EAGAIN){
			uint16_t apid,ppid=((uint16_t)sid<<8)|(address>>8);
			if(r&&!pmic_arb_status_nack(bus->arb,status)&&
			   !pmic_arb_ppid_to_apid(bus,ppid,&apid)&&
			   !__atomic_exchange_n(&bus->apids[apid].transfer_warned,true,__ATOMIC_RELAXED))
				dev_warn(bus->arb->dev,
					"SPMI SID %u address %#x APID %u status %#x EE %u write/IRQ owner %u/%u",
					sid,address,apid,status,bus->arb->ee,
					bus->apids[apid].write_ee,bus->apids[apid].irq_ee);
			return r;
		}
		if(started&&timer_read_milliseconds()-started>=2U)break;
		cpu_relax();
	}
	dev_err(bus->arb->dev,"SPMI transaction timed out (status %#x)",status);
	return ETIMEDOUT;
}

static void pmic_arb_read_word(uint8_t*base,size_t offset,uint8_t*buffer,size_t length){
	uint32_t value=arb_read(base,offset);
	memcpy(buffer,&value,length);
}

static void pmic_arb_write_word(uint8_t*base,size_t offset,const uint8_t*buffer,size_t length){
	uint32_t value=0;
	memcpy(&value,buffer,length);
	arb_write(base,offset,value);
}

static int pmic_arb_decode_read_opcode(uint8_t opcode,uint8_t*out){
	if(opcode>=SPMI_CMD_READ&&opcode<=0x7f)*out=PMIC_ARB_OP_READ;
	else if(opcode>=SPMI_CMD_EXT_READ&&opcode<=0x2f)*out=PMIC_ARB_OP_EXT_READ;
	else if(opcode>=SPMI_CMD_EXT_READL&&opcode<=0x3f)*out=PMIC_ARB_OP_EXT_READL;
	else return EINVAL;
	return 0;
}

static int pmic_arb_decode_write_opcode(uint8_t opcode,uint8_t*out){
	if(opcode>=SPMI_CMD_WRITE&&opcode<=0x5f)*out=PMIC_ARB_OP_WRITE;
	else if(opcode<=0x0f)*out=PMIC_ARB_OP_EXT_WRITE;
	else if(opcode>=SPMI_CMD_EXT_WRITEL&&opcode<=0x37)*out=PMIC_ARB_OP_EXT_WRITEL;
	else if(opcode>=SPMI_CMD_ZERO_WRITE)*out=PMIC_ARB_OP_ZERO_WRITE;
	else return EINVAL;
	return 0;
}

static int pmic_arb_read_unlocked(pmic_arb_bus*bus,uint8_t opcode,uint8_t sid,uint16_t address,uint8_t*buffer,size_t length){
	pmic_arb*arb=bus->arb;
	size_t offset;
	uint32_t command;
	uint8_t hw_opcode;
	int r;
	if(unlikely(!length||length>PMIC_ARB_MAX_TRANS_BYTES||!buffer))return EINVAL;
	if((r=pmic_arb_decode_read_opcode(opcode,&hw_opcode))!=0)return r;
	if((r=pmic_arb_channel_offset(bus,sid,address,PMIC_ARB_CHANNEL_OBSERVER,&offset))!=0)return r;
	if(unlikely(offset+PMIC_ARB_RDATA1+4>arb->rd_size))return ERANGE;
	command=pmic_arb_format_cmd(arb,hw_opcode,sid,address,(uint8_t)(length-1));
	arb_write(arb->rd_base,offset+PMIC_ARB_CMD,command);
	if((r=pmic_arb_wait(bus,arb->rd_base,arb->rd_size,offset,sid,address))!=0)return r;
	pmic_arb_read_word(arb->rd_base,offset+PMIC_ARB_RDATA0,buffer,MIN(length,(size_t)4));
	if(length>4)pmic_arb_read_word(arb->rd_base,offset+PMIC_ARB_RDATA1,buffer+4,length-4);
	return 0;
}

static int pmic_arb_write_unlocked(pmic_arb_bus*bus,uint8_t opcode,uint8_t sid,uint16_t address,const uint8_t*buffer,size_t length){
	pmic_arb*arb=bus->arb;
	size_t offset;
	uint32_t command;
	uint8_t hw_opcode;
	int r;
	if(unlikely(!length||length>PMIC_ARB_MAX_TRANS_BYTES||!buffer))return EINVAL;
	if((r=pmic_arb_decode_write_opcode(opcode,&hw_opcode))!=0)return r;
	if((r=pmic_arb_channel_offset(bus,sid,address,PMIC_ARB_CHANNEL_RW,&offset))!=0)return r;
	if(unlikely(offset+PMIC_ARB_WDATA1+4>arb->wr_size))return ERANGE;
	pmic_arb_write_word(arb->wr_base,offset+PMIC_ARB_WDATA0,buffer,MIN(length,(size_t)4));
	if(length>4)pmic_arb_write_word(arb->wr_base,offset+PMIC_ARB_WDATA1,buffer+4,length-4);
	command=pmic_arb_format_cmd(arb,hw_opcode,sid,address,(uint8_t)(length-1));
	arb_write(arb->wr_base,offset+PMIC_ARB_CMD,command);
	return pmic_arb_wait(bus,arb->wr_base,arb->wr_size,offset,sid,address);
}

int pmic_arb_controller_read(spmi_controller*controller,uint8_t opcode,uint8_t sid,uint16_t address,uint8_t*buffer,size_t length){
	pmic_arb_bus*bus=controller?controller->private:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!bus||!bus->arb))return EINVAL;
	flags=spinlock_lock_irqsave(&bus->hw_lock);
	r=pmic_arb_read_unlocked(bus,opcode,sid,address,buffer,length);
	spinlock_unlock_irqrestore(&bus->hw_lock,flags);
	return r;
}

int pmic_arb_controller_write(spmi_controller*controller,uint8_t opcode,uint8_t sid,uint16_t address,const uint8_t*buffer,size_t length){
	pmic_arb_bus*bus=controller?controller->private:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!bus||!bus->arb))return EINVAL;
	flags=spinlock_lock_irqsave(&bus->hw_lock);
	r=pmic_arb_write_unlocked(bus,opcode,sid,address,buffer,length);
	spinlock_unlock_irqrestore(&bus->hw_lock,flags);
	return r;
}

int pmic_arb_controller_masked_write(spmi_controller*controller,uint8_t sid,uint16_t address,const uint8_t*value,const uint8_t*mask,size_t length){
	pmic_arb_bus*bus=controller?controller->private:NULL;
	uint8_t current[PMIC_ARB_MAX_TRANS_BYTES];
	uintn_t flags;
	int r;
	if(unlikely(!bus||!bus->arb||!value||!mask||!length||length>sizeof(current)))return EINVAL;
	flags=spinlock_lock_irqsave(&bus->hw_lock);
	r=pmic_arb_read_unlocked(bus,SPMI_CMD_EXT_READL,sid,address,current,length);
	if(!r){
		for(size_t i=0;i<length;i++)current[i]=(current[i]&~mask[i])|(value[i]&mask[i]);
		r=pmic_arb_write_unlocked(bus,SPMI_CMD_EXT_WRITEL,sid,address,current,length);
	}
	spinlock_unlock_irqrestore(&bus->hw_lock,flags);
	return r;
}

static int pmic_arb_controller_command(spmi_controller*controller,uint8_t opcode,uint8_t sid){
	pmic_arb_bus*bus=controller?controller->private:NULL;
	pmic_arb*arb;
	size_t offset;
	uint32_t command;
	uintn_t flags;
	int r;
	if(unlikely(!bus||(arb=bus->arb)==NULL||opcode<SPMI_CMD_RESET||opcode>SPMI_CMD_WAKEUP))return EINVAL;
	if(arb->revision!=PMIC_ARB_V1)return ENOTSUP;
	if((r=pmic_arb_channel_offset(bus,sid,0,PMIC_ARB_CHANNEL_RW,&offset))!=0)return r;
	if(unlikely(offset+PMIC_ARB_STATUS+sizeof(uint32_t)>arb->wr_size))return ERANGE;
	command=((uint32_t)(opcode|0x40U)<<27)|((uint32_t)(sid&0xfU)<<20);
	flags=spinlock_lock_irqsave(&bus->hw_lock);
	arb_write(arb->wr_base,offset+PMIC_ARB_CMD,command);
	r=pmic_arb_wait(bus,arb->wr_base,arb->wr_size,offset,sid,0);
	spinlock_unlock_irqrestore(&bus->hw_lock,flags);
	return r;
}

static bool pmic_arb_controller_address_owned(
	spmi_controller*controller,uint8_t sid,uint16_t address
){
	pmic_arb_bus*bus=controller?controller->private:NULL;
	pmic_arb*arb=bus?bus->arb:NULL;
	uint16_t ppid,apid;
	if(unlikely(!arb||sid>=SPMI_MAX_SLAVE_ID))return false;
	ppid=(uint16_t)(((uint16_t)sid<<8)|(address>>8));
	if(pmic_arb_ppid_to_apid(bus,ppid,&apid)!=0)return false;
	if(unlikely(apid>=arb->max_periphs||!bus->apids[apid].valid))return false;
	return (bus->apids[apid].write_ee&7U)==(arb->ee&7U);
}

static bool pmic_arb_controller_address_observable(
	spmi_controller*controller,uint8_t sid,uint16_t address
){
	pmic_arb_bus*bus=controller?controller->private:NULL;
	size_t offset;
	if(!bus||!bus->arb||bus->arb->revision==PMIC_ARB_V1)return false;
	return !pmic_arb_channel_offset(bus,sid,address,PMIC_ARB_CHANNEL_OBSERVER,&offset)&&
		offset+PMIC_ARB_RDATA1+4<=bus->arb->rd_size;
}

const spmi_controller_ops pmic_arb_controller_ops={
	.command=pmic_arb_controller_command,
	.read=pmic_arb_controller_read,
	.write=pmic_arb_controller_write,
	.masked_write=pmic_arb_controller_masked_write,
	.address_owned=pmic_arb_controller_address_owned,
	.address_observable=pmic_arb_controller_address_observable,
};

int pmic_arb_init_mapping(pmic_arb_bus*bus){
	pmic_arb*arb;
	unsigned index;
	uint16_t previous_count=0;
	if(unlikely(!bus||!(arb=bus->arb)))return EINVAL;
	dev_debug(arb->dev,"SPMI bus %u: allocate APID maps",bus->id);
	index=bus->id;
	if(
		(arb->revision<=PMIC_ARB_V5&&index)||
		(arb->revision==PMIC_ARB_V7&&index>=2U)||index>=PMIC_ARB_MAX_BUSES
	)return EINVAL;
	bus->ppid_to_apid=zalloc(PMIC_ARB_MAX_PPID*sizeof(*bus->ppid_to_apid));
	bus->apids=zalloc(arb->max_periphs*sizeof(*bus->apids));
	if(!bus->ppid_to_apid||!bus->apids)return ENOMEM;
	if(arb->revision<=PMIC_ARB_V3){
		bus->base_apid=0;
		bus->apid_count=arb->max_periphs;
	}else{
		for(unsigned i=0;i<=index;i++){
			size_t offset=PMIC_ARB_FEATURES+4U*i;
			if(unlikely(offset+sizeof(uint32_t)>arb->core_size))return ERANGE;
			bus->base_apid+=previous_count;
			previous_count=(uint16_t)(arb_read(arb->core,offset)&
				(pmic_arb_is_v8(arb->revision)?PMIC_ARB_FEATURES_V8_PERIPH_MASK:PMIC_ARB_FEATURES_PERIPH_MASK));
		}
		bus->apid_count=previous_count;
	}
	if(!bus->apid_count||bus->base_apid+bus->apid_count>arb->max_periphs)return ERANGE;
	dev_debug(arb->dev,"SPMI bus %u: APID window base %u count %u",bus->id,bus->base_apid,bus->apid_count);
	bus->min_apid=arb->max_periphs-1U;
	bus->max_apid=0;
	if(arb->revision!=PMIC_ARB_V1){
		int r=pmic_arb_read_apid_map(bus);
		dev_debug(arb->dev,"SPMI bus %u: APID map read returned %d",bus->id,r);
		return r;
	}
	return 0;
}
