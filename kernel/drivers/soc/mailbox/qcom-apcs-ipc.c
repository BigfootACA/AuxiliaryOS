/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm APCS/APSS IPC doorbell controller, adapted from Linux mainline. */

#define TAG "qcom-apcs-ipc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/mailbox.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/regmap.h>

#define QCOM_APCS_IPC_BITS 32U

typedef struct qcom_apcs_ipc_data{
	uint32_t offset;
}qcom_apcs_ipc_data;

typedef struct qcom_apcs_ipc{
	device*dev;
	const qcom_apcs_ipc_data*variant;
	regmap*map;
	mbox_chan chans[QCOM_APCS_IPC_BITS];
	mbox_controller controller;
	bool controller_registered;
}qcom_apcs_ipc;

static int qcom_apcs_send(mbox_chan*chan,const void*message,size_t length,uint64_t cookie){
	qcom_apcs_ipc*apcs=chan&&chan->controller?
		chan->controller->con_priv:NULL;
	int r;
	(void)message,(void)length,(void)cookie;
	if(unlikely(!apcs||!apcs->map||chan->index>=QCOM_APCS_IPC_BITS))
		return EINVAL;
	if((r=regmap_write(apcs->map,apcs->variant->offset,(uint32_t)BIT(chan->index)))!=0)return r;
	(void)mbox_chan_txdone(chan,0);
	return 0;
}

static const mbox_chan_ops qcom_apcs_ops={
	.send_data=qcom_apcs_send,
};

static mbox_chan*qcom_apcs_xlate(mbox_controller*controller,const uint32_t*args,unsigned count){
	if(unlikely(!controller||!args||count!=1||args[0]>=controller->num_chans))return NULL;
	return &controller->chans[args[0]];
}

static int qcom_apcs_probe(device*dev){
	qcom_apcs_ipc*apcs;
	regmap_config config={
		.reg_bits=32,
		.val_bits=32,
		.reg_stride=4,
	};
	uint32_t cells;
	size_t length;
	int r;
	if(unlikely(!dev||!(apcs=dev->data)||!dev->of.match||!dev->res))return EINVAL;
	apcs->variant=dev->of.match->data;
	if(unlikely(!apcs->variant))return EINVAL;
	if(dev->res->length>SIZE_MAX)return EOVERFLOW;
	length=(size_t)dev->res->length;
	if(length<sizeof(uint32_t)||apcs->variant->offset>length-sizeof(uint32_t))return ERANGE;
	if(of_read_u32(&dev->of,"#mbox-cells",&cells)!=0||cells!=1)
		return EINVAL;
	apcs->dev=dev;
	config.max_register=length-sizeof(uint32_t)>UINT32_MAX?UINT32_MAX:
		(uint32_t)(length-sizeof(uint32_t));
	apcs->map=regmap_init_mmio(dev,(void*)(uintptr_t)dev->res->base,length,&config);
	if(!apcs->map)return errno?:ENOMEM;
	for(unsigned i=0;i<ARRAY_SIZE(apcs->chans);i++)
		apcs->chans[i]=(mbox_chan){.dev=dev,.name=dev->id,.index=i};
	apcs->controller=(mbox_controller){
		.name=dev->id,
		.dev=dev,
		.chans=apcs->chans,
		.num_chans=ARRAY_SIZE(apcs->chans),
		.ops=&qcom_apcs_ops,
		.of_xlate=qcom_apcs_xlate,
		.con_priv=apcs,
	};
	if((r=mbox_controller_register(&apcs->controller))!=0){
		(void)regmap_exit(apcs->map),apcs->map=NULL;
		return r;
	}
	apcs->controller_registered=true;
	dev_info(dev,"Qualcomm APCS IPC doorbell at offset %#x",apcs->variant->offset);
	return 0;
}

static int qcom_apcs_remove(device*dev){
	qcom_apcs_ipc*apcs;
	int r;
	if(unlikely(!dev||!(apcs=dev->data)))return EINVAL;
	if(apcs->controller_registered){
		if((r=mbox_controller_unregister(&apcs->controller))!=0)return r;
		apcs->controller_registered=false;
	}
	if(apcs->map){
		if((r=regmap_exit(apcs->map))!=0){
			if(mbox_controller_register(&apcs->controller)==0)
				apcs->controller_registered=true;
			return r;
		}
		apcs->map=NULL;
	}
	return 0;
}

static const qcom_apcs_ipc_data qcom_apcs_offset_8={.offset=0x8};
static const qcom_apcs_ipc_data qcom_apcs_offset_c={.offset=0xc};
static const qcom_apcs_ipc_data qcom_apcs_offset_10={.offset=0x10};
static const qcom_apcs_ipc_data qcom_apcs_offset_1008={.offset=0x1008};

static const of_match qcom_apcs_matches[]={
	{"qcom,ipq5018-apcs-apps-global",&qcom_apcs_offset_8},
	{"qcom,ipq5332-apcs-apps-global",&qcom_apcs_offset_8},
	{"qcom,ipq5424-apcs-apps-global",&qcom_apcs_offset_8},
	{"qcom,ipq6018-apcs-apps-global",&qcom_apcs_offset_8},
	{"qcom,ipq8074-apcs-apps-global",&qcom_apcs_offset_8},
	{"qcom,ipq9574-apcs-apps-global",&qcom_apcs_offset_8},
	{"qcom,msm8226-apcs-kpss-global",&qcom_apcs_offset_8},
	{"qcom,msm8916-apcs-kpss-global",&qcom_apcs_offset_8},
	{"qcom,msm8939-apcs-kpss-global",&qcom_apcs_offset_8},
	{"qcom,msm8953-apcs-kpss-global",&qcom_apcs_offset_8},
	{"qcom,msm8974-apcs-kpss-global",&qcom_apcs_offset_8},
	{"qcom,msm8976-apcs-kpss-global",&qcom_apcs_offset_8},
	{"qcom,msm8994-apcs-kpss-global",&qcom_apcs_offset_8},
	{"qcom,msm8996-apcs-hmss-global",&qcom_apcs_offset_10},
	{"qcom,msm8998-apcs-hmss-global",&qcom_apcs_offset_8},
	{"qcom,qcm2290-apcs-hmss-global",&qcom_apcs_offset_8},
	{"qcom,qcs404-apcs-apps-global",&qcom_apcs_offset_8},
	{"qcom,qcs615-apss-shared",&qcom_apcs_offset_c},
	{"qcom,sc7180-apss-shared",&qcom_apcs_offset_c},
	{"qcom,sc8180x-apss-shared",&qcom_apcs_offset_c},
	{"qcom,sdm660-apcs-hmss-global",&qcom_apcs_offset_8},
	{"qcom,sdm845-apss-shared",&qcom_apcs_offset_c},
	{"qcom,sdx55-apcs-gcc",&qcom_apcs_offset_1008},
	{"qcom,sm4250-apcs-hmss-global",&qcom_apcs_offset_8},
	{"qcom,sm6115-apcs-hmss-global",&qcom_apcs_offset_8},
	{"qcom,sm6125-apcs-hmss-global",&qcom_apcs_offset_8},
	{"qcom,sm7150-apss-shared",&qcom_apcs_offset_c},
	{"qcom,sm8150-apss-shared",&qcom_apcs_offset_c},
	{NULL,NULL},
};

static driver qcom_apcs_driver={
	.id="qcom-apcs-ipc",
	.name="Qualcomm APCS IPC Mailbox",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_apcs_ipc),
	.probe=qcom_apcs_probe,
	.remove=qcom_apcs_remove,
	.of=(of_match*)qcom_apcs_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_apcs_driver);
