/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PRNG/TRNG, based on Linux drivers/crypto/qcom-rng.c. */

#define TAG "qcom-rng"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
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
#include<kernel/crypt/hwrng.h>

#define PRNG_DATA_OUT          0x0000U
#define PRNG_STATUS            0x0004U
#define PRNG_LFSR_CFG          0x0100U
#define PRNG_CONFIG            0x0104U
#define PRNG_LFSR_CFG_MASK     UINT32_C(0x0000ffff)
#define PRNG_LFSR_CFG_CLOCKS   UINT32_C(0x0000dddd)
#define PRNG_CONFIG_HW_ENABLE  BIT(1)
#define PRNG_STATUS_DATA_AVAIL BIT(0)
#define QCOM_RNG_POLL_US       200U
#define QCOM_RNG_TIMEOUT_US    10000U
#define QCOM_RNG_MAX_READ      32U

typedef struct qcom_rng_data{
	bool skip_init;
	bool downstream;
	unsigned quality;
	unsigned minimum_size;
}qcom_rng_data;

typedef struct qcom_rng{
	device*dev;
	uint8_t*base;
	clk*clock;
	const qcom_rng_data*variant;
	hwrng_device rng;
	bool skip_init;
	bool registered;
}qcom_rng;

static bool qcom_rng_property_present(qcom_rng*rng,const char*name){
	fdt tree;
	if(unlikely(!rng||!rng->dev||!name))return false;
	tree=device_get_fdt(rng->dev);
	return tree&&fdt_getprop(tree,rng->dev->of.node,name,NULL)!=NULL;
}

static int qcom_rng_clock_enable(qcom_rng*rng){
	if(rng->clock)
		return clk_prepare_enable(rng->clock);
	return 0;
}

static void qcom_rng_clock_disable(qcom_rng*rng){
	if(rng->clock)clk_disable_unprepare(rng->clock);
}

static int qcom_rng_wait(qcom_rng*rng){
	for(unsigned elapsed=0;elapsed<QCOM_RNG_TIMEOUT_US;elapsed+=QCOM_RNG_POLL_US){
		if(mmio_read32(rng->base+PRNG_STATUS)&PRNG_STATUS_DATA_AVAIL)
			return 0;
		usleep(QCOM_RNG_POLL_US);
	}
	return ETIMEDOUT;
}

/*
 * A blocking read polls for each word, a bounded amount at a time. A
 * nonblocking one takes only the words already waiting, as many as asked
 * for, and leaves a short read for the caller to retry.
 */
static int qcom_rng_read_common(
	hwrng_device*core,void*buffer,size_t maximum,size_t*actual,bool wait
){
	qcom_rng*rng=core->private;
	uint8_t*out=buffer;
	size_t count=wait?MIN(maximum,(size_t)QCOM_RNG_MAX_READ):maximum,done=0;
	int r;
	if(unlikely(!rng||!buffer||!actual||!maximum))return EINVAL;
	*actual=0;
	if((r=qcom_rng_clock_enable(rng))!=0)return r;
	while(done<count){
		uint32_t value;
		size_t bytes;
		if(wait){
			if((r=qcom_rng_wait(rng))!=0)break;
		}else if(!(mmio_read32(rng->base+PRNG_STATUS)&PRNG_STATUS_DATA_AVAIL))break;
		value=mmio_read32(rng->base+PRNG_DATA_OUT);
		if(!value){
			r=EIO;
			break;
		}
		bytes=MIN(count-done,sizeof(value));
		memcpy(out+done,&value,bytes),done+=bytes;
	}
	qcom_rng_clock_disable(rng);
	if(!r)*actual=done;
	return r;
}

static int qcom_rng_read(hwrng_device*core,void*buffer,size_t maximum,size_t*actual){
	return qcom_rng_read_common(core,buffer,maximum,actual,true);
}

static int qcom_rng_read_nonblock(hwrng_device*core,void*buffer,size_t maximum,size_t*actual){
	return qcom_rng_read_common(core,buffer,maximum,actual,false);
}

static const hwrng_ops qcom_rng_ops={
	.read=qcom_rng_read,
	.read_nonblock=qcom_rng_read_nonblock,
};

static int qcom_rng_initialize(qcom_rng*rng){
	uint32_t value;
	int r;
	if(rng->skip_init)return 0;
	if(rng->dev->res->length<PRNG_CONFIG+sizeof(uint32_t))return ERANGE;
	if((r=qcom_rng_clock_enable(rng))!=0)return r;
	value=mmio_read32(rng->base+PRNG_CONFIG);
	if(!(value&PRNG_CONFIG_HW_ENABLE)){
		value=mmio_read32(rng->base+PRNG_LFSR_CFG);
		value=(value&~PRNG_LFSR_CFG_MASK)|PRNG_LFSR_CFG_CLOCKS;
		mmio_write32(rng->base+PRNG_LFSR_CFG,value);
		value=mmio_read32(rng->base+PRNG_CONFIG);
		mmio_write32(rng->base+PRNG_CONFIG,value|PRNG_CONFIG_HW_ENABLE);
	}
	qcom_rng_clock_disable(rng);
	return 0;
}

static const qcom_rng_data prng_data={false,false,700,0x108};
static const qcom_rng_data prng_ee_data={true,false,700,0x008};
static const qcom_rng_data trng_data={true,false,1024,0x008};
static const qcom_rng_data downstream_prng_data={false,true,700,0x008};

#endif
#define TRNG_MATCH(_compatible) OF_MATCH(_compatible,&trng_data)
static of_match qcom_rng_matches[]={
	OF_MATCH("qcom,msm-rng",&downstream_prng_data),
	OF_MATCH("qcom,prng",&prng_data),
	OF_MATCH("qcom,prng-ee",&prng_ee_data),
	TRNG_MATCH("qcom,ipq5332-trng"),
	TRNG_MATCH("qcom,ipq5424-trng"),
	TRNG_MATCH("qcom,ipq9574-trng"),
	TRNG_MATCH("qcom,kaanapali-trng"),
	TRNG_MATCH("qcom,milos-trng"),
	TRNG_MATCH("qcom,qcs615-trng"),
	TRNG_MATCH("qcom,qcs8300-trng"),
	TRNG_MATCH("qcom,sa8255p-trng"),
	TRNG_MATCH("qcom,sa8775p-trng"),
	TRNG_MATCH("qcom,sc7280-trng"),
	TRNG_MATCH("qcom,sm8450-trng"),
	TRNG_MATCH("qcom,sm8550-trng"),
	TRNG_MATCH("qcom,sm8650-trng"),
	TRNG_MATCH("qcom,sm8750-trng"),
	TRNG_MATCH("qcom,x1e80100-trng"),
	TRNG_MATCH("qcom,trng"),
	{NULL,NULL},
};
#undef TRNG_MATCH

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_rng_acpi,qcom_rng_matches,false);
#else
static int qcom_rng_acquire_clock(qcom_rng*rng){
	const char*name;
	if(qcom_rng_property_present(rng,"qcom,no-clock-support"))return 0;
	if(rng->variant->downstream){
		name=qcom_rng_property_present(rng,"qcom,msm-rng-iface-clk")?"iface_clk":"core_clk";
		rng->clock=clk_get(rng->dev,name);
	}else rng->clock=clk_get_optional(rng->dev,"core");
	if(!rng->clock&&errno)return errno;
	return 0;
}

static int qcom_rng_release(qcom_rng*rng){
	int r;
	if(unlikely(!rng))return EINVAL;
	if(rng->registered){
		if((r=hwrng_unregister(&rng->rng))!=0)return r;
		rng->registered=false;
	}
	clk_put(rng->clock);
	rng->clock=NULL;
	return 0;
}

static int qcom_rng_probe(device*dev){
	qcom_rng*rng;
	int r;
	if(unlikely(!dev||!(rng=dev->data)||!dev->res||!dev->of.match||!(rng->variant=dev->of.match->data)))RET(ENODEV);
	if(dev->res->length<rng->variant->minimum_size)RET(ERANGE);
	rng->dev=dev,rng->base=(uint8_t*)(uintptr_t)dev->res->base;
	rng->skip_init=rng->variant->skip_init||qcom_rng_property_present(rng,"qcom,no-qrng-config");
	if((r=qcom_rng_acquire_clock(rng))!=0)return r;
	if((r=qcom_rng_initialize(rng))!=0)goto fail;
	rng->rng=(hwrng_device){
		.name=dev->id,
		.dev=dev,
		.ops=&qcom_rng_ops,
		.private=rng,
		.quality=rng->variant->quality,
	};
	if((r=hwrng_register(&rng->rng))!=0)goto fail;
	rng->registered=true;
	dev_info(dev,"Qualcomm %s (quality %u)",rng->variant==&trng_data?"TRNG":"PRNG",rng->variant->quality);
	return 0;
fail:
	(void)qcom_rng_release(rng);
	return r;
}

static int qcom_rng_remove(device*dev){
	qcom_rng*rng=dev?dev->data:NULL;
	return qcom_rng_release(rng);
}

extern const struct driver_acpi_ops qcom_rng_acpi;

static driver qcom_rng_driver={
	.acpi=&qcom_rng_acpi,
	.id="qcom-rng",
	.name="Qualcomm random number generator",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_rng),
	.probe=qcom_rng_probe,
	.remove=qcom_rng_remove,
	.of=qcom_rng_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(qcom_rng_driver);
#endif
