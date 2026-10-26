// SPDX-License-Identifier: GPL-2.0
/* QCA8081 subset of Linux drivers/net/phy/qcom/qca808x.c. */
/* Copyright (c) 2021, The Linux Foundation. */
#include<kernel/net/phy.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<linux/mii.h>

static int qca808x_debug(phy_device*phy,uint16_t reg,uint16_t mask,uint16_t set){
	int r,value;
	if((r=phy_write(phy,0x1d,reg))<0)return r;
	if((value=phy_read(phy,0x1e))<0)return value;
	return phy_write(phy,0x1e,((uint16_t)value&~mask)|set);
}

static int qca808x_seed(phy_device*phy){
	int status=phy_read(phy,MII_STAT1000),control=phy_read(phy,MII_CTRL1000);
	uint32_t seed;
	bool master,enable;
	int r;
	if(status<0||control<0)return status<0?status:control;
	master=(control&BIT(10))||((control&(BIT(12)|BIT(11)))==(BIT(12)|BIT(11)));
	enable=!(status&BIT(15))&&!master;
	if(!enable)return qca808x_debug(phy,9,BIT(1),0);
	/* Match Linux's bounded random slave seed, without modulo bias. */
	do{
		r=hwrng_read_random(&seed,sizeof(seed),true);
		if(r==EAGAIN)return qca808x_debug(phy,9,BIT(1),0);
		if(r)return -r;
	}while(seed>=UINT32_MAX-UINT32_MAX%50U);
	return qca808x_debug(phy,9,0x1ffe,((seed%50U)<<2)|BIT(1));
}

static int qca808x_probe(phy_device*phy){
	int type=phy_read_mmd(phy,7,0x901d);
	if(type<0)return type;
	if(!(type&BIT(0)))phy->supported|=PHY_FEATURE_2500;
	phy->supported&=~(PHY_FEATURE_PAUSE|PHY_FEATURE_ASYM);
	phy->advertising=phy->supported;
	return 0;
}

static int qca808x_init(phy_device*phy){
	static const struct{
		uint8_t devad;
		uint16_t reg,value;
	} tuning[]={
		{7,0x901c,0},{1,0x8014,0x529},{1,0x800e,0x341},
		{1,0x801e,0x419},{1,0x8020,0x341},{3,0xa100,0x9203},
		{3,0xa105,0x8001},{3,0xa106,0x1111},{3,0xa103,0x1698},
		{3,0xa011,0x5f85},{3,0xa101,0x48ad},
	};
	int r;
	if((r=phy_modify_mmd(phy,3,0x8007,0x1f0,0x90))<0)return r;
	if((r=phy_write_mmd(phy,3,0x8008,0x1c32))<0)return r;
	if(phy->supported&PHY_FEATURE_2500){
		if((r=phy_modify_mmd(phy,7,32,0,BIT(5)))<0)return r;
		if((r=phy_modify_mmd(phy,7,64,0,BIT(3)))<0)return r;
		if((r=phy_modify_mmd(phy,1,147,0,BIT(0)))<0)return r;
		for(unsigned i=0;i<ARRAYLEN(tuning);i++)
			if((r=phy_write_mmd(phy,tuning[i].devad,tuning[i].reg,tuning[i].value))<0)return r;
		if((r=qca808x_seed(phy))<0)return r;
	}
	return qca808x_debug(phy,0x2c80,0xff,0xf0);
}

static int qca808x_forced(phy_device*phy){
	uint16_t speed,type;
	uint64_t feature;
	int ctrl1,ctrl2,r;
	if(phy->duplex!=DUPLEX_FULL)return -ENOTSUP;
	switch(phy->speed){
		case SPEED_10:speed=0;type=15;feature=PHY_FEATURE_10;break;
		case SPEED_100:speed=BMCR_SPEED100;type=14;feature=PHY_FEATURE_100;break;
		case SPEED_1000:speed=BMCR_SPEED1000;type=12;feature=PHY_FEATURE_1000;break;
		default:return -ENOTSUP;
	}
	if(!(phy->supported&feature))return -ENOTSUP;
	if((ctrl1=phy_read_mmd(phy,1,0))<0)return ctrl1;
	if((ctrl2=phy_read_mmd(phy,1,7))<0)return ctrl2;
	if((r=phy_write_mmd(phy,1,0,((uint16_t)ctrl1&~0x207c)|speed))<0)return r;
	if((r=phy_write_mmd(phy,1,7,((uint16_t)ctrl2&~0x3f)|type))<0)return r;
	if((r=phy_modify_mmd(phy,7,0,BMCR_ANENABLE,0))<0)return r;
	return genphy_config_aneg(phy);
}

static int qca808x_aneg(phy_device*phy){
	int r,advertise=ADVERTISE_CSMA,gb=0;
	uint16_t mask=ADVERTISE_ALL|ADVERTISE_100BASE4|ADVERTISE_PAUSE_CAP|ADVERTISE_PAUSE_ASYM;
	if(!phy->autoneg)return qca808x_forced(phy);
	/* Advertise full duplex modes without pause. */
	if(phy->advertising&PHY_FEATURE_10)advertise|=ADVERTISE_10FULL;
	if(phy->advertising&PHY_FEATURE_100)advertise|=ADVERTISE_100FULL;
	if(phy->advertising&PHY_FEATURE_1000)gb|=ADVERTISE_1000FULL;
	if((r=phy_modify_mmd(phy,7,32,BIT(7),
		phy->advertising&PHY_FEATURE_2500?BIT(7):0))<0)return r;
	if((r=phy_modify(phy,MII_ADVERTISE,mask,advertise&mask))<0)return r;
	if((r=phy_modify(phy,MII_CTRL1000,ADVERTISE_1000HALF|ADVERTISE_1000FULL,gb))<0)return r;
	return phy_modify(phy,MII_BMCR,BMCR_ISOLATE|BMCR_PDOWN,BMCR_ANENABLE|BMCR_ANRESTART);
}

static int qca808x_fifo(phy_device*phy){
	int addr=phy->addr+1,value;
	uint16_t next;
	if(addr>=PHY_MAX_ADDR)return -EINVAL;
	if((value=mdiobus_read_c45(phy->bus,addr,1,0x9072))<0)return value;
	next=((uint16_t)value&~BIT(11))|(phy->link?BIT(11):0);
	if(next==(uint16_t)value)return 0;
	return mdiobus_write_c45(phy->bus,addr,1,0x9072,next);
}

static int qca808x_sample(phy_device*phy){
	static const int speeds[]={SPEED_10,SPEED_100,SPEED_1000,0,SPEED_2500};
	int r=genphy_read_status(phy),status;
	unsigned speed;
	if(r<0)return r;
	if(phy->link){
		if((status=phy_read(phy,0x11))<0)return status;
		speed=((unsigned)status>>7)&7;
		if(!(status&BIT(11))){
			phy->link=false;
			phy->speed=SPEED_UNKNOWN;
			phy->duplex=DUPLEX_UNKNOWN;
		}else{
			if(speed>=ARRAYLEN(speeds)||!speeds[speed])return -EIO;
			phy->speed=speeds[speed];
			phy->duplex=status&BIT(13)?DUPLEX_FULL:DUPLEX_HALF;
			phy->interface=phy->speed==SPEED_2500?
				PHY_INTERFACE_MODE_2500BASEX:PHY_INTERFACE_MODE_SGMII;
		}
	}else if(phy->supported&PHY_FEATURE_2500){
		if((r=qca808x_seed(phy))<0)return r;
	}
	return 0;
}

static int qca808x_status(phy_device*phy){
	int speed=phy->speed,duplex=phy->duplex;
	phy_interface_t interface=phy->interface;
	bool link=phy->link,pause=phy->pause,asym=phy->asym_pause;
	bool autoneg=phy->autoneg,complete=phy->autoneg_complete;
	int r=qca808x_sample(phy);
	if(!r&&link!=phy->link)r=qca808x_fifo(phy);
	if(r<0){
		/* Preserve the transition for the state worker's next good sample. */
		phy->speed=speed;
		phy->duplex=duplex;
		phy->interface=interface;
		phy->link=link;
		phy->pause=pause;
		phy->asym_pause=asym;
		phy->autoneg=autoneg;
		phy->autoneg_complete=complete;
	}
	return r;
}

static phy_driver qca808x_driver={
	.name="Qualcomm QCA8081",.phy_id=0x004dd101,.phy_id_mask=UINT32_MAX,
	.features=PHY_FEATURE_GBIT|PHY_FEATURE_2500,.probe=qca808x_probe,
	.soft_reset=genphy_soft_reset,.config_init=qca808x_init,
	.config_aneg=qca808x_aneg,.read_status=qca808x_status,
	.suspend=genphy_suspend,.resume=genphy_resume,
};

static void qca808x_register(void){
	(void)phy_driver_register(&qca808x_driver);
}
KERNEL_CONSTRUCTOR(qca808x_register);
