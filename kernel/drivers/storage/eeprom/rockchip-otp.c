/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip OTP NVMEM provider, based on Linux drivers/nvmem/rockchip-otp.c. */

#define TAG "rockchip-otp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/storage/eeprom.h>

#define OTPC_SBPI_CTRL          0x0020U
#define OTPC_SBPI_CMD_VALID_PRE 0x0024U
#define OTPC_INT_STATUS         0x0304U
#define OTPC_USER_CTRL          0x0100U
#define OTPC_USER_ADDR          0x0104U
#define OTPC_USER_ENABLE        0x0108U
#define OTPC_USER_QP            0x0120U
#define OTPC_USER_Q             0x0124U
#define OTPC_SBPI_CMD0          0x1000U
#define OTPC_SBPI_CMD1          0x1004U

#define OTPC_USE_USER           BIT(0)
#define OTPC_USE_USER_MASK      BIT(16)
#define OTPC_USER_FSM_ENABLE    BIT(0)
#define OTPC_USER_FSM_MASK      BIT(16)
#define OTPC_SBPI_DONE          BIT(1)
#define OTPC_USER_DONE          BIT(2)
#define OTPC_USER_ADDR_MASK     UINT32_C(0xffff0000)

#define SBPI_DAP_ADDR           0x02U
#define SBPI_DAP_ADDR_SHIFT     8U
#define SBPI_DAP_ADDR_MASK      UINT32_C(0xff000000)
#define SBPI_CMD_VALID_MASK     UINT32_C(0xffff0000)
#define SBPI_DAP_CMD_WRF        0xc0U
#define SBPI_DAP_REG_ECC        0x3aU
#define SBPI_ECC_ENABLE         0x00U
#define SBPI_ECC_DISABLE        0x09U
#define SBPI_ENABLE             BIT(0)
#define SBPI_ENABLE_MASK        BIT(16)

#define RK3588_OTPC_AUTO_CTRL   0x04U
#define RK3588_OTPC_AUTO_EN     0x08U
#define RK3588_OTPC_DOUT0       0x20U
#define RK3588_OTPC_INT_ST      0x84U
#define RK3588_BURST_NUM        1U
#define RK3588_BURST_SHIFT      8U
#define RK3588_ADDR_SHIFT       16U
#define RK3588_AUTO_EN          BIT(0)
#define RK3588_RD_DONE          BIT(1)

#define ROCKCHIP_OTP_MAX_CLOCKS 4U
#define ROCKCHIP_OTP_MAX_RESETS 4U
#define ROCKCHIP_OTP_TIMEOUT_US 10000U

typedef struct rockchip_otp rockchip_otp;
typedef int(*rockchip_otp_raw_read)(
	rockchip_otp*otp,uint32_t address,void*buffer,size_t words
);

typedef struct rockchip_otp_data{
	uint32_t size;
	uint32_t read_offset;
	uint16_t register_size;
	uint8_t word_size;
	uint8_t clock_count;
	const char*clock_names[ROCKCHIP_OTP_MAX_CLOCKS];
	rockchip_otp_raw_read read;
}rockchip_otp_data;

struct rockchip_otp{
	device*dev;
	uint8_t*base;
	const rockchip_otp_data*variant;
	clk*clocks[ROCKCHIP_OTP_MAX_CLOCKS];
	unsigned clock_count;
	reset_control*resets[ROCKCHIP_OTP_MAX_RESETS];
	unsigned reset_count;
	eeprom_device eeprom;
};

static inline uint32_t otp_read(rockchip_otp*otp,unsigned offset){
	return mmio_read32(otp->base+offset);
}

static inline void otp_write(rockchip_otp*otp,unsigned offset,uint32_t value){
	mmio_write32(otp->base+offset,value);
}

static int otp_wait(rockchip_otp*otp,unsigned offset,uint32_t flag){
	for(unsigned i=0;i<ROCKCHIP_OTP_TIMEOUT_US;i++){
		if(otp_read(otp,offset)&flag){
			otp_write(otp,offset,flag);
			return 0;
		}
		usleep(1);
	}
	return ETIMEDOUT;
}

static int otp_reset(rockchip_otp*otp){
	unsigned i;
	int r;
	for(i=0;i<otp->reset_count;i++)
		if((r=reset_control_assert(otp->resets[i]))!=0){
			while(i)reset_control_deassert(otp->resets[--i]);
			return r;
		}
	usleep(2);
	for(i=0;i<otp->reset_count;i++)
		if((r=reset_control_deassert(otp->resets[i]))!=0){
			/* Restore a deterministic all-asserted state on a partial release. */
			for(unsigned j=0;j<i;j++)reset_control_assert(otp->resets[j]);
			return r;
		}
	return 0;
}

static int otp_ecc_enable(rockchip_otp*otp,bool enable){
	otp_write(otp,OTPC_SBPI_CTRL,SBPI_DAP_ADDR_MASK|(SBPI_DAP_ADDR<<SBPI_DAP_ADDR_SHIFT));
	otp_write(otp,OTPC_SBPI_CMD_VALID_PRE,SBPI_CMD_VALID_MASK|1U);
	otp_write(otp,OTPC_SBPI_CMD0,SBPI_DAP_CMD_WRF|SBPI_DAP_REG_ECC);
	otp_write(otp,OTPC_SBPI_CMD1,enable?SBPI_ECC_ENABLE:SBPI_ECC_DISABLE);
	otp_write(otp,OTPC_SBPI_CTRL,SBPI_ENABLE_MASK|SBPI_ENABLE);
	return otp_wait(otp,OTPC_INT_STATUS,OTPC_SBPI_DONE);
}

static int px30_otp_read(
	rockchip_otp*otp,uint32_t address,void*buffer,size_t words
){
	uint8_t*out=buffer;
	int r;
	if((r=otp_reset(otp))!=0)return r;
	if((r=otp_ecc_enable(otp,false))!=0)return r;
	otp_write(otp,OTPC_USER_CTRL,OTPC_USE_USER|OTPC_USE_USER_MASK);
	usleep(5);
	while(words--){
		otp_write(otp,OTPC_USER_ADDR,address++|OTPC_USER_ADDR_MASK);
		otp_write(otp,OTPC_USER_ENABLE,OTPC_USER_FSM_ENABLE|OTPC_USER_FSM_MASK);
		if((r=otp_wait(otp,OTPC_INT_STATUS,OTPC_USER_DONE))!=0)break;
		*out++=mmio_read8(otp->base+OTPC_USER_Q);
	}
	otp_write(otp,OTPC_USER_CTRL,OTPC_USE_USER_MASK);
	return r;
}

static int rk3568_otp_read(
	rockchip_otp*otp,uint32_t address,void*buffer,size_t words
){
	uint8_t*out=buffer;
	uint32_t qp;
	int r;
	if((r=otp_reset(otp))!=0)return r;
	if((r=otp_ecc_enable(otp,true))!=0)return r;
	otp_write(otp,OTPC_USER_CTRL,OTPC_USE_USER|OTPC_USE_USER_MASK);
	usleep(5);
	while(words--){
		uint16_t value;
		otp_write(otp,OTPC_USER_ADDR,address++|OTPC_USER_ADDR_MASK);
		otp_write(otp,OTPC_USER_ENABLE,OTPC_USER_FSM_ENABLE|OTPC_USER_FSM_MASK);
		if((r=otp_wait(otp,OTPC_INT_STATUS,OTPC_USER_DONE))!=0)break;
		qp=otp_read(otp,OTPC_USER_QP);
		if((qp&0xc0U)==0xc0U||(qp&0x20U)){
			r=EIO;
			break;
		}
		value=(uint16_t)otp_read(otp,OTPC_USER_Q);
		memcpy(out,&value,sizeof(value)),out+=sizeof(value);
	}
	otp_write(otp,OTPC_USER_CTRL,OTPC_USE_USER_MASK);
	return r;
}

static int rk3588_otp_read(
	rockchip_otp*otp,uint32_t address,void*buffer,size_t words
){
	uint8_t*out=buffer;
	int r=0;
	while(words--){
		uint32_t value;
		otp_write(otp,RK3588_OTPC_AUTO_CTRL,(address++<<RK3588_ADDR_SHIFT)|(RK3588_BURST_NUM<<RK3588_BURST_SHIFT));
		otp_write(otp,RK3588_OTPC_AUTO_EN,RK3588_AUTO_EN);
		if((r=otp_wait(otp,RK3588_OTPC_INT_ST,RK3588_RD_DONE))!=0)break;
		value=otp_read(otp,RK3588_OTPC_DOUT0);
		memcpy(out,&value,sizeof(value)),out+=sizeof(value);
	}
	return r;
}

static int otp_enable_clocks(rockchip_otp*otp){
	unsigned i;
	int r;
	for(i=0;i<otp->clock_count;i++)if((r=clk_prepare_enable(otp->clocks[i]))!=0){
		while(i)clk_disable_unprepare(otp->clocks[--i]);
		return r;
	}
	return 0;
}

static void otp_disable_clocks(rockchip_otp*otp){
	for(unsigned i=otp->clock_count;i;i--)
		clk_disable_unprepare(otp->clocks[i-1U]);
}

static int otp_eeprom_read(
	eeprom_device*eeprom,uint32_t offset,void*buffer,size_t bytes
){
	rockchip_otp*otp=eeprom->priv;
	uint32_t start,end;
	size_t words,total;
	uint8_t*temporary;
	int r;
	if(unlikely(!otp||!otp->variant||!otp->variant->read))return EINVAL;
	offset+=otp->variant->read_offset;
	start=offset/otp->variant->word_size;
	end=(uint32_t)(((uint64_t)offset+bytes+otp->variant->word_size-1U)/
		otp->variant->word_size);
	words=end-start,total=words*otp->variant->word_size;
	if(unlikely(total/otp->variant->word_size!=words))return EOVERFLOW;
	if(unlikely(!(temporary=zalloc(total))))return ENOMEM;
	if((r=otp_enable_clocks(otp))==0){
		r=otp->variant->read(otp,start,temporary,words);
		otp_disable_clocks(otp);
	}
	if(!r)memcpy(buffer,temporary+(offset%otp->variant->word_size),bytes);
	free(temporary);
	return r;
}

static const eeprom_ops otp_eeprom_ops={.read=otp_eeprom_read};

static const rockchip_otp_data px30_data={
	.size=0x40,
	.register_size=0x1008,
	.word_size=1,
	.clock_count=3,
	.clock_names={"otp","apb_pclk","phy"},
	.read=px30_otp_read,
};
static const rockchip_otp_data rk3528_data={
	.size=0x80,
	.register_size=0x1008,
	.word_size=2,
	.clock_count=3,
	.clock_names={"otp","apb_pclk","sbpi"},
	.read=rk3568_otp_read,
};
static const rockchip_otp_data rk3568_data={
	.size=0x80,
	.register_size=0x1008,
	.word_size=2,
	.clock_count=4,
	.clock_names={"otp","apb_pclk","phy","sbpi"},
	.read=rk3568_otp_read,
};
static const rockchip_otp_data rk3576_data={
	.size=0x100,
	.read_offset=0x700,
	.register_size=0x88,
	.word_size=4,
	.clock_count=3,
	.clock_names={"otp","apb_pclk","phy"},
	.read=rk3588_otp_read,
};
static const rockchip_otp_data rk3588_data={
	.size=0x400,
	.read_offset=0xc00,
	.register_size=0x88,
	.word_size=4,
	.clock_count=4,
	.clock_names={"otp","apb_pclk","phy","arb"},
	.read=rk3588_otp_read,
};

static of_match otp_matches[]={
	{"rockchip,px30-otp",&px30_data},
	{"rockchip,rk3308-otp",&px30_data},
	{"rockchip,rk3528-otp",&rk3528_data},
	{"rockchip,rk3562-otp",&rk3568_data},
	{"rockchip,rk3568-otp",&rk3568_data},
	{"rockchip,rk3576-otp",&rk3576_data},
	{"rockchip,rk3588-otp",&rk3588_data},
	{NULL,NULL},
};

static void otp_cleanup(rockchip_otp*otp){
	if(!otp)return;
	for(unsigned i=0;i<otp->reset_count;i++)
		reset_control_put(otp->resets[i]),otp->resets[i]=NULL;
	otp->reset_count=0;
	for(unsigned i=0;i<otp->clock_count;i++)
		clk_put(otp->clocks[i]),otp->clocks[i]=NULL;
	otp->clock_count=0;
}

static int otp_get_resets(rockchip_otp*otp){
	int count=of_count_string(&otp->dev->of,"reset-names"),r;
	if(count==-FDT_ERR_NOTFOUND){
		/* Linux acquires the complete unnamed reset array, not only index 0. */
		for(unsigned i=0;i<=ROCKCHIP_OTP_MAX_RESETS;i++){
			reset_control*reset=reset_control_get_index(otp->dev,i);
			if(!reset){
				r=errno?:ENOENT;
				if(r==ENOENT||r==ENODEV){
					errno=0;
					return otp->reset_count?0:ENOENT;
				}
				return r;
			}
			if(i==ROCKCHIP_OTP_MAX_RESETS){
				reset_control_put(reset);
				return E2BIG;
			}
			otp->resets[otp->reset_count++]=reset;
		}
		return E2BIG;
	}
	if(count<0)return EINVAL;
	if(!count)return ENOENT;
	if(count>(int)ROCKCHIP_OTP_MAX_RESETS)return E2BIG;
	for(int i=0;i<count;i++){
		char*name=of_read_string_index(&otp->dev->of,"reset-names",i,NULL);
		reset_control*reset;
		if(!name)return errno?:EINVAL;
		reset=reset_control_get(otp->dev,name);
		free(name);
		if(!reset)return errno?:EPROBE_DEFER;
		otp->resets[otp->reset_count++]=reset;
	}
	return 0;
}

static int otp_probe(device*dev){
	rockchip_otp*otp;
	int r;
	if(unlikely(!dev||!(otp=dev->data)||!dev->res))
		RET(ENODEV);
	otp->dev=dev,otp->base=(uint8_t*)(uintptr_t)dev->res->base;
	otp->variant=dev->of.match?(const rockchip_otp_data*)dev->of.match->data:NULL;
	if(!otp->variant||!otp->variant->word_size||dev->res->length<otp->variant->register_size)RET(ENODEV);
	for(unsigned i=0;i<otp->variant->clock_count;i++){
		otp->clocks[i]=clk_get(dev,otp->variant->clock_names[i]);
		if(!otp->clocks[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		otp->clock_count++;
	}
	if((r=otp_get_resets(otp))!=0)goto fail;
	otp->eeprom=(eeprom_device){
		.name=dev->id,
		.dev=dev,
		.ops=&otp_eeprom_ops,
		.priv=otp,
		.size=otp->variant->size,
		.write_size=1,
		.read_only=true,
	};
	if((r=eeprom_register_device(&otp->eeprom))!=0)goto fail;
	dev_info(dev,"Rockchip OTP (%u bytes, %u-byte access, %u clocks)",otp->variant->size,otp->variant->word_size,otp->clock_count);
	return 0;
fail:
	otp_cleanup(otp);
	return r;
}

static int otp_remove(device*dev){
	rockchip_otp*otp=dev?dev->data:NULL;
	int r;
	if(unlikely(!otp))return 0;
	if(otp->eeprom.registered&&(r=eeprom_unregister_device(&otp->eeprom))!=0)return r;
	otp_cleanup(otp);
	return 0;
}

static driver otp_driver={
	.id="rockchip-otp",
	.name="Rockchip OTP NVMEM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_otp),
	.probe=otp_probe,
	.remove=otp_remove,
	.of=otp_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(otp_driver);
