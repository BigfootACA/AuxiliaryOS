/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Audio interface pins a vendor sound card switches to their active state. */

#define TAG "cdc-pinctrl"
#include<string.h>
#include<errno.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/of-tree.h>
#include<kernel/connections/pinctrl.h>

#define CDC_PINCTRL_MI2S_SUFFIX "mi2s_pinctrl"
#define CDC_PINCTRL_ACTIVE "aud_active"
#define CDC_PINCTRL_SLEEP "aud_sleep"

static bool cdc_pinctrl_is_mi2s(device*dev){
	size_t suffix=strlen(CDC_PINCTRL_MI2S_SUFFIX);
	const char*unit;
	const char*name;
	int length;
	if(!(name=of_node_name(&dev->of,&length))||length<0)return false;
	if((unit=memchr(name,'@',(size_t)length)))length=(int)(unit-name);
	return (size_t)length>=suffix&&!memcmp(name+length-suffix,CDC_PINCTRL_MI2S_SUFFIX,suffix);
}

static int cdc_pinctrl_probe(device*dev){
	int r;
	if(unlikely(!dev))return EINVAL;
	if(!cdc_pinctrl_is_mi2s(dev))return 0;
	r=pinctrl_select_state(dev,CDC_PINCTRL_ACTIVE);
	if(r==ENOENT){
		dev_dbg(dev,"%s state not defined; skipped",CDC_PINCTRL_ACTIVE);
		return 0;
	}
	if(r!=0){
		dev_warn(dev,"%s state not applied: %s",CDC_PINCTRL_ACTIVE,strerror(r));
		return r;
	}
	dev_dbg(dev,"%s applied",CDC_PINCTRL_ACTIVE);
	return 0;
}

static int cdc_pinctrl_remove(device*dev){
	int r;
	if(unlikely(!dev))return EINVAL;
	if(!cdc_pinctrl_is_mi2s(dev))return 0;
	r=pinctrl_select_state(dev,CDC_PINCTRL_SLEEP);
	if(r==ENOENT)return 0;
	return r;
}

static of_match cdc_pinctrl_matches[]={
	{"qcom,msm-cdc-pinctrl",NULL},
	{NULL,NULL},
};

static driver cdc_pinctrl_driver={
	.id="qcom-cdc-pinctrl",
	.name="Qualcomm Audio Interface Pins",
	.type=DRIVER_GENERIC,
	.probe=cdc_pinctrl_probe,
	.remove=cdc_pinctrl_remove,
	.of=cdc_pinctrl_matches,
};

REGISTER_DRIVER(cdc_pinctrl_driver);
