/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm QFPROM corrected-data provider, based on Linux qfprom.c. */

#define TAG "qcom-qfprom"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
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
#include<kernel/storage/eeprom.h>

typedef struct qfprom_keepout{
	uint32_t start;
	uint32_t end;
}qfprom_keepout;

typedef struct qfprom_soc_data{
	const qfprom_keepout*keepouts;
	unsigned keepout_count;
}qfprom_soc_data;

typedef struct qcom_qfprom{
	device*dev;
	uint8_t*base;
	const qfprom_soc_data*soc;
	eeprom_device eeprom;
}qcom_qfprom;

static const qfprom_keepout sc7180_keepouts[]={
	{0x128U,0x148U},
	{0x220U,0x228U},
};

static const qfprom_keepout sc7280_keepouts[]={
	{0x128U,0x148U},
	{0x238U,0x248U},
};

static const qfprom_soc_data sc7180_data={
	.keepouts=sc7180_keepouts,
	.keepout_count=ARRAY_SIZE(sc7180_keepouts),
};

static const qfprom_soc_data sc7280_data={
	.keepouts=sc7280_keepouts,
	.keepout_count=ARRAY_SIZE(sc7280_keepouts),
};

static int qfprom_read(
	eeprom_device*eeprom,uint32_t offset,void*buffer,size_t bytes
){
	qcom_qfprom*qfprom=eeprom->priv;
	uint8_t*temporary,*out=buffer;
	uint32_t aligned_offset=offset&~UINT32_C(3);
	uint64_t requested_end=(uint64_t)offset+bytes;
	uint64_t aligned_end=(requested_end+3U)&~UINT64_C(3);
	size_t total;
	if(unlikely(!qfprom||!qfprom->base||aligned_end<aligned_offset||aligned_end-aligned_offset>SIZE_MAX))return EINVAL;
	total=(size_t)(aligned_end-aligned_offset);
	if(unlikely(!(temporary=zalloc(total))))return ENOMEM;
	for(size_t at=0;at<total;at+=sizeof(uint32_t)){
		uint32_t value=mmio_read32(qfprom->base+aligned_offset+at);
		memcpy(temporary+at,&value,sizeof(value));
	}
	memcpy(out,temporary+(offset-aligned_offset),bytes);
	free(temporary);
	if(qfprom->soc)for(unsigned i=0;i<qfprom->soc->keepout_count;i++){
		uint64_t start=MAX((uint64_t)offset,(uint64_t)qfprom->soc->keepouts[i].start);
		uint64_t end=MIN(requested_end,(uint64_t)qfprom->soc->keepouts[i].end);
		if(start<end)memzero(out+(size_t)(start-offset),(size_t)(end-start));
	}
	return 0;
}

static const eeprom_ops qfprom_ops={.read=qfprom_read};

#define QFPROM_MATCH(_compatible,_data) {_compatible,_data}
static of_match qfprom_matches[]={
	QFPROM_MATCH("qcom,apq8064-qfprom",NULL),
	QFPROM_MATCH("qcom,apq8084-qfprom",NULL),
	QFPROM_MATCH("qcom,ipq5018-qfprom",NULL),
	QFPROM_MATCH("qcom,ipq5332-qfprom",NULL),
	QFPROM_MATCH("qcom,ipq5424-qfprom",NULL),
	QFPROM_MATCH("qcom,ipq6018-qfprom",NULL),
	QFPROM_MATCH("qcom,ipq8064-qfprom",NULL),
	QFPROM_MATCH("qcom,ipq8074-qfprom",NULL),
	QFPROM_MATCH("qcom,ipq9574-qfprom",NULL),
	QFPROM_MATCH("qcom,kaanapali-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8226-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8916-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8917-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8937-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8960-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8974-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8976-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8996-qfprom",NULL),
	QFPROM_MATCH("qcom,msm8998-qfprom",NULL),
	QFPROM_MATCH("qcom,qcm2290-qfprom",NULL),
	QFPROM_MATCH("qcom,qcs404-qfprom",NULL),
	QFPROM_MATCH("qcom,qcs615-qfprom",NULL),
	QFPROM_MATCH("qcom,qcs8300-qfprom",NULL),
	QFPROM_MATCH("qcom,sa8775p-qfprom",NULL),
	QFPROM_MATCH("qcom,sar2130p-qfprom",NULL),
	QFPROM_MATCH("qcom,sc7180-qfprom",&sc7180_data),
	QFPROM_MATCH("qcom,sc7280-qfprom",&sc7280_data),
	QFPROM_MATCH("qcom,sc8280xp-qfprom",NULL),
	QFPROM_MATCH("qcom,sdm630-qfprom",NULL),
	QFPROM_MATCH("qcom,sdm670-qfprom",NULL),
	QFPROM_MATCH("qcom,sdm845-qfprom",NULL),
	QFPROM_MATCH("qcom,sm6115-qfprom",NULL),
	QFPROM_MATCH("qcom,sm6350-qfprom",NULL),
	QFPROM_MATCH("qcom,sm6375-qfprom",NULL),
	QFPROM_MATCH("qcom,sm8150-qfprom",NULL),
	QFPROM_MATCH("qcom,sm8250-qfprom",NULL),
	QFPROM_MATCH("qcom,sm8450-qfprom",NULL),
	QFPROM_MATCH("qcom,sm8550-qfprom",NULL),
	QFPROM_MATCH("qcom,sm8650-qfprom",NULL),
	QFPROM_MATCH("qcom,sm8750-qfprom",NULL),
	QFPROM_MATCH("qcom,x1e80100-qfprom",NULL),
	QFPROM_MATCH("qcom,qfprom",NULL),
	{NULL,NULL},
};
#undef QFPROM_MATCH

static int qfprom_probe(device*dev){
	qcom_qfprom*qfprom;
	uint64_t size;
	int r;
	if(unlikely(!dev||!(qfprom=dev->data)||!dev->res||dev->res->length<sizeof(uint32_t)))RET(ENODEV);
	size=dev->res->length;
	if(size>UINT32_MAX)RET(EOVERFLOW);
	qfprom->dev=dev,qfprom->base=(uint8_t*)(uintptr_t)dev->res->base;
	qfprom->soc=dev->of.match?(const qfprom_soc_data*)dev->of.match->data:NULL;
	qfprom->eeprom=(eeprom_device){
		.name=dev->id,
		.dev=dev,
		.ops=&qfprom_ops,
		.priv=qfprom,
		.size=(uint32_t)size,
		.write_size=sizeof(uint32_t),
		.read_only=true,
	};
	if((r=eeprom_register_device(&qfprom->eeprom))!=0)return r;
	dev_info(dev,"Qualcomm QFPROM corrected region (%u bytes, %u keepouts)",qfprom->eeprom.size,qfprom->soc?qfprom->soc->keepout_count:0);
	return 0;
}

static driver qfprom_driver={
	.id="qcom-qfprom",
	.name="Qualcomm QFPROM NVMEM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_qfprom),
	.probe=qfprom_probe,
	.of=qfprom_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(qfprom_driver);
