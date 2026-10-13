#include "igb-main-private.h"

igb_media_type igb_detect_media(igb_adapter*adapter){
	uint32_t mode=igb_read(adapter,IGB_REG_CTRL_EXT)&IGB_CTRL_EXT_LINK_MASK;
	if(mode==IGB_CTRL_EXT_LINK_SGMII)return IGB_MEDIA_SGMII;
	if(mode==IGB_CTRL_EXT_LINK_SERDES||mode==IGB_CTRL_EXT_LINK_KX)return IGB_MEDIA_SERDES;
	return adapter->info->media;
}

static int igb_mdic_wait(igb_adapter*adapter,uint32_t*result){
	for(unsigned i=0;i<IGB_MDIC_POLL_LIMIT;i++){
		uint32_t value=igb_read(adapter,IGB_REG_MDIC);
		if(value&IGB_MDIC_READY){
			if(result)*result=value;
			return value&IGB_MDIC_ERROR?-EIO:0;
		}
		cpu_relax();
	}
	return -ETIMEDOUT;
}

int igb_mdio_read(mii_bus*bus,int addr,int reg){
	igb_adapter*adapter=bus?bus->private:NULL;
	uint32_t command;
	uint32_t result;
	int r;
	if(!adapter||addr<0||addr>=PHY_MAX_ADDR||reg<0||reg>31)return -EINVAL;
	command=IGB_MDIC_OP_READ|((uint32_t)addr<<IGB_MDIC_PHY_SHIFT)|((uint32_t)reg<<IGB_MDIC_REG_SHIFT);
	igb_write(adapter,IGB_REG_MDIC,command);
	if((r=igb_mdic_wait(adapter,&result))<0)return r;
	return (int)(result&IGB_MDIC_DATA_MASK);
}

int igb_mdio_write(mii_bus*bus,int addr,int reg,uint16_t value){
	igb_adapter*adapter=bus?bus->private:NULL;
	uint32_t command;
	if(!adapter||addr<0||addr>=PHY_MAX_ADDR||reg<0||reg>31)return -EINVAL;
	command=IGB_MDIC_OP_WRITE|((uint32_t)addr<<IGB_MDIC_PHY_SHIFT)|((uint32_t)reg<<IGB_MDIC_REG_SHIFT)|value;
	igb_write(adapter,IGB_REG_MDIC,command);
	return igb_mdic_wait(adapter,NULL);
}
