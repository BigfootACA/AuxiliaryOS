/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm self-authenticating modem subsystem remote processor, adapted
 * from Linux qcom_q6v5_mss.c.
 */

#define TAG "qcom-q6v5-mss"
#include"qcom-q6v5-mss.h"

static device_mem*mss_nth_resource(device*dev,unsigned index){
	device_mem*resource=dev?dev->res:NULL;
	while(resource&&index--)resource=resource->next;
	return resource;
}

device_mem*mss_named_resource(device*dev,const char*name,unsigned fallback){
	fdt tree;
	int index,length;
	if(!dev)return NULL;
	tree=of_node_get_fdt(&dev->of);
	if(unlikely(!tree||!name))return NULL;
	if(!fdt_getprop(tree,dev->of.node,"reg-names",&length)){
		if(length==-FDT_ERR_NOTFOUND)
			return mss_nth_resource(dev,fallback);
		return NULL;
	}
	index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
	if(index>=0)
		return mss_nth_resource(dev,(unsigned)index);
	return NULL;
}

static bool mss_window_fits(const uint8_t*base,size_t size,size_t needed){
	size_t padding;
	if(!size)return false;
	if(size>=needed)return true;
	/* MMIO mappings cover the complete pages containing the resource. */
	padding=(PAGE_SIZE-(((uintptr_t)base+size)&(PAGE_SIZE-1U)))&(PAGE_SIZE-1U);
	return needed-size<=padding;
}

int mss_validate_mmio(qcom_mss*mss){
	size_t qdsp6_min,rmb_min;
	if(unlikely(!mss->desc||!mss->qdsp6||!mss->rmb))return ENODEV;
	if(mss->desc->downstream&&mss->desc->version==MSS_SDM845)
		qdsp6_min=QDSP6SS_BOOT_CMD+sizeof(uint32_t);
	else if(mss->desc->downstream)
		qdsp6_min=QDSP6SS_PWR_CTL_REG+sizeof(uint32_t);
	else switch(mss->desc->version){
		case MSS_SDM845:
		case MSS_SC7180:
		case MSS_SC7280:qdsp6_min=QDSP6SS_BOOT_CMD+sizeof(uint32_t);break;
		case MSS_MDM9607:
		case MSS_MSM8909:
		case MSS_MSM8917:
		case MSS_MSM8937:
		case MSS_MSM8940:
		case MSS_MSM8953:
		case MSS_MSM8996:
		case MSS_MSM8998:
		case MSS_SDM660:qdsp6_min=QDSP6SS_STRAP_ACC+sizeof(uint32_t);break;
		default:qdsp6_min=QDSP6SS_MEM_PWR_CTL+sizeof(uint32_t);break;
	}
	rmb_min=mss->desc->rmb_size;
	if(!rmb_min)return EINVAL;
	return mss_window_fits(mss->qdsp6,mss->qdsp6_size,qdsp6_min)&&
		mss_window_fits(mss->rmb,mss->rmb_size,rmb_min)?0:ERANGE;
}

uint32_t mss_qdsp_read(qcom_mss*mss,uint32_t offset){
	return mmio_read32(mss->qdsp6+offset);
}

void mss_qdsp_write(qcom_mss*mss,uint32_t offset,uint32_t value){
	mmio_write32(mss->qdsp6+offset,value);
}

uint32_t mss_rmb_read(qcom_mss*mss,uint32_t offset){
	return mmio_read32(mss->rmb+offset);
}

void mss_rmb_write(qcom_mss*mss,uint32_t offset,uint32_t value){
	mmio_write32(mss->rmb+offset,value);
}

int mss_poll_mmio_clear(qcom_mss*mss,uint32_t offset,uint32_t mask,uint64_t timeout_us){
	for(uint64_t elapsed=0;elapsed<=timeout_us;elapsed++){
		if(!(mss_qdsp_read(mss,offset)&mask))return 0;
		if(elapsed!=timeout_us)usleep(1);
	}
	return ETIMEDOUT;
}

int mss_poll_rmb_set(qcom_mss*mss,uint32_t offset,uint32_t mask,uint64_t timeout_us){
	for(uint64_t elapsed=0;elapsed<=timeout_us;elapsed+=10U){
		if(mss_rmb_read(mss,offset)&mask)return 0;
		if(elapsed+10U<=timeout_us)usleep(10);
	}
	return ETIMEDOUT;
}

int mss_poll_regmap(regmap*map,uint32_t offset,uint32_t mask,bool set,uint64_t interval_us,uint64_t timeout_us){
	uint32_t value;
	int r;
	if(unlikely(!map||!interval_us))return EINVAL;
	for(uint64_t elapsed=0;elapsed<=timeout_us;elapsed+=interval_us){
		if((r=regmap_read(map,offset,&value))!=0)return r;
		if(!!(value&mask)==set)return 0;
		if(elapsed+interval_us<=timeout_us)usleep(interval_us);
	}
	return ETIMEDOUT;
}

int mss_rmb_wait(qcom_mss*mss,int expected,uint64_t timeout_ms){
	int32_t value;
	for(uint64_t elapsed=0;elapsed<=timeout_ms;elapsed++){
		value=(int32_t)mss_rmb_read(mss,RMB_MBA_STATUS_REG);
		if(value<0||(!expected&&value)||(expected&&value==expected))return value;
		if(elapsed!=timeout_ms)task_msleep(1);
	}
	return -ETIMEDOUT;
}

int mss_pbl_wait(qcom_mss*mss,uint64_t timeout_ms){
	int32_t value;
	for(uint64_t elapsed=0;elapsed<=timeout_ms;elapsed++){
		value=(int32_t)mss_rmb_read(mss,RMB_PBL_STATUS_REG);
		if(value)return value;
		if(elapsed!=timeout_ms)task_msleep(1);
	}
	return -ETIMEDOUT;
}

int mss_init_clocks(qcom_mss*mss,clk**clocks,unsigned capacity,const char*const*names,unsigned*count){
	int r;
	*count=0;
	if(!names)return 0;
	for(unsigned index=0;names[index];index++){
		if(unlikely(index>=capacity)){
			r=E2BIG;
			goto fail;
		}
		errno=0,clocks[index]=clk_get(mss->dev,names[index]);
		if(!clocks[index]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		(*count)++;
	}
	return 0;
fail:
	while(*count)clk_put(clocks[--(*count)]),clocks[*count]=NULL;
	return r;
}

int mss_enable_clocks(clk**clocks,unsigned count,unsigned*enabled){
	int r;
	if(unlikely(!enabled||*enabled>count))return EINVAL;
	while(*enabled<count){
		if((r=clk_prepare_enable(clocks[*enabled]))!=0)return r;
		(*enabled)++;
	}
	return 0;
}

void mss_disable_clocks(clk**clocks,unsigned*enabled){
	if(!enabled)return;
	while(*enabled)clk_disable_unprepare(clocks[--(*enabled)]);
}

void mss_put_clocks(clk**clocks,unsigned*count,unsigned*enabled){
	mss_disable_clocks(clocks,enabled);
	while(*count)clk_put(clocks[--(*count)]),clocks[*count]=NULL;
}

int mss_init_supplies(qcom_mss*mss,qcom_mss_supply*supplies,unsigned capacity,const qcom_mss_supply_desc*descriptors,unsigned*count){
	int r;
	*count=0;
	if(!descriptors)return 0;
	for(unsigned index=0;descriptors[index].name;index++){
		if(unlikely(index>=capacity)){
			r=E2BIG;
			goto fail;
		}
		errno=0,supplies[index].reg=regulator_get(mss->dev,descriptors[index].name);
		if(!supplies[index].reg){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		supplies[index].voltage_uv=descriptors[index].voltage_uv;
		supplies[index].load_ua=descriptors[index].load_ua;
		(*count)++;
	}
	return 0;
fail:
	while(*count)regulator_put(supplies[--(*count)].reg),supplies[*count].reg=NULL;
	return r;
}

int mss_disable_supplies(qcom_mss_supply*supplies,unsigned count){
	int first=0,r;
	for(unsigned index=count;index>0;index--){
		qcom_mss_supply*supply=&supplies[index-1U];
		if(!supply->enabled)continue;
		if((r=regulator_disable(supply->reg))!=0){
			if(!first)first=r;
			continue;
		}
		supply->enabled=false;
		if(supply->load_ua>0&&(r=regulator_set_load(supply->reg,0))!=0&&r!=ENOTSUP&&!first)first=r;
		if(supply->voltage_uv>0&&(r=regulator_set_voltage(supply->reg,0,INT_MAX))!=0&&!first)first=r;
	}
	return first;
}
