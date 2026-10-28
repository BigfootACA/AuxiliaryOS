// SPDX-License-Identifier: GPL-2.0
/* Qualcomm QMP USB-C PHY provider and pipe clock registration. */

#define TAG "qcom-qmp-usbc-phy"
#include"qcom-qmp-usbc.h"

static int qmp_usbc_probe(device*dev){
	qcom_qmp_usbc*qmp;
	int r;
	if(unlikely(!dev||!(qmp=dev->data)||!dev->of.match||
	   !(qmp->cfg=dev->of.match->data)||!dev->res))return EINVAL;
	qmp->dev=dev;
	qmp->orientation=QMP_USBC_ORIENTATION;
	qmp->mode=PHY_MODE_USB_OTG;
	mutex_init(&qmp->lock,"qmp-usbc");
	if((r=qmp_usbc_find_legacy_child(qmp))!=0)return r;
	if(qmp->legacy)r=qmp_usbc_parse_legacy(qmp);
	else r=qmp_usbc_parse_modern(qmp);
	if(r||(r=qmp_usbc_validate(qmp))!=0)return r;
	if(!qmp->pcs_misc)return EINVAL;
	if((r=qmp_usbc_register_pipe_clock(qmp))!=0)goto fail_resources;
	if((r=qmp_usbc_get_clocks(qmp))!=0)goto fail_pipe;
	if((r=qmp_usbc_get_resets(qmp))!=0)goto fail_pipe;
	if((r=qmp_usbc_get_regulators(qmp))!=0)goto fail_pipe;
	if((r=qmp_usbc_register_typec(qmp))!=0)goto fail_pipe;
	if((r=qmp_usbc_register_phy_provider(qmp))!=0)goto fail_typec;
	dev_info(dev,"Qualcomm QMP USB-C PHY registered%s",
		qmp->legacy?" (legacy DT)":"");
	return 0;
fail_typec:
	qmp_usbc_unregister_typec(qmp);
fail_pipe:
	qmp_usbc_unregister_pipe_clock(qmp);
fail_resources:
	qmp_usbc_put_resources(qmp);
	return r;
}

int qmp_usbc_remove(device*dev){
	qcom_qmp_usbc*qmp=dev?dev->data:NULL;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	if(qmp->common_users||qmp->power_users)r=EBUSY;
	else r=0;
	mutex_unlock(&qmp->lock);
	if(r)return r;
	if((r=qmp_usbc_unregister_phy_provider(qmp))!=0)return r;
	qmp_usbc_unregister_typec(qmp);
	qmp_usbc_unregister_pipe_clock(qmp);
	qmp_usbc_put_resources(qmp);
	return 0;
}

static const of_match qmp_usbc_of_match_table[]={
	{"qcom,msm8998-qmp-usb3-phy",(void*)&qmp_usbc_msm8998_cfg},
	{"qcom,sdm660-qmp-usb3-phy",(void*)&qmp_usbc_sdm660_cfg},
	{NULL,NULL},
};

static driver qmp_usbc_driver={
	.id="qcom-qmp-usbc-phy",
	.name="Qualcomm QMP USB-C PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_qmp_usbc),
	.probe=qmp_usbc_probe,
	.remove=qmp_usbc_remove,
	.of=(of_match*)qmp_usbc_of_match_table,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qmp_usbc_driver);
