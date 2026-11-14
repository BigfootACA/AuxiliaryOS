/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "downstream-dt-test"
#include"../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include<kernel/core/of.h>
#include"../../drivers/interaction/display/backlight/qcom-wled/qcom-wled.h"
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<value.h>
#include<kernel/core/cmdline.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>

static char dt_test_path[128];
REGISTER_CMDLINE(dt_driver_selftest){
	.key="dt_driver_selftest=",.type=cmd_cb_str,
	.target.ptr=dt_test_path,.val_len=sizeof(dt_test_path),
};

static int downstream_dt_test(void){
	static const char*const required[]={
		"qcom,dsi-ctrl-hw-v2.2","qcom,qpnp-wled","st,fts","atmel,mxt-ts",
		"focaltech,focal","ft,ft5x46_i2c","synaptics,dsx-i2c-force",
		"qcom,fg-gen3","qcom,smb1355","qcom,sdm845-tsens",
		"qcom,refgen-regulator","qcom,msm-hw-limits","qcom,msm-bcl-lmh",
		"qcom,leds-qpnp","qcom,qpnp-flash-led-v2","leds-lm3644","qcom,qpnp-haptics",
		"qcom,clk-cpu-osm-v2","qcom,qpnp-pwm",
		"qcom,qpnp-smb2","idt,p9220",
	};
	const char*path=dt_test_path;
	file*handle=NULL;
	fdt tree=NULL;
	size_t length,done;
	unsigned matched=0,missing=0,displays=0;
	int depth=0,r;
	if(!*path)return ENODEV;
	if((r=file_open(NULL,&handle,path,FILE_READ))!=0)return r;
	if((r=file_get_size(handle,&length))!=0)goto out;
	if(length<sizeof(struct fdt_header)||length>4U*1024U*1024U){r=EINVAL;goto out;}
	if(!(tree=malloc(length))){r=ENOMEM;goto out;}
	if((r=file_read(handle,tree,length,&done))!=0)goto out;
	if(done!=length||fdt_check_header(tree)||fdt_totalsize(tree)>length){r=EINVAL;goto out;}
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		bool enabled=true;
		for(int at=node;at>=0;at=of_parent_offset(tree,at))if(!fdt_is_enabled(tree,at))enabled=false;
		if(!enabled)continue;
		for(unsigned i=0;i<ARRAY_SIZE(required);i++){
			if(fdt_node_check_compatible(tree,node,required[i]))continue;
			of_match*match=NULL;
			const driver*drv=driver_find_by_node(tree,node,&match);
			if(!drv){
				missing++;
				log_error("FAIL: no driver for %s at %s",required[i],fdt_get_name(tree,node,NULL));
			}else{
				matched++;
				log_debug("%s -> %s",required[i],drv->id);
			}
			if(i==0){
				qcom_dsi*d=zalloc(sizeof(*d));
				device*dev=zalloc(sizeof(*dev));
				if(!d||!dev){free(d);free(dev);r=ENOMEM;goto out;}
				dev->of=(of_node){.fdt=&tree,.node=node,.match=match};
				strcpy(dev->id,"dt-dsi-check");
				d->dev=dev;
				int result=dsi_downstream_resolve(d);
				if(result){missing++;log_error("FAIL: DSI binding: %s",strerror(result));}
				else if(d->downstream_active){
					displays++;
					log_debug("active DSI: %ux%u, %u on / %u off commands",d->downstream_mode.hdisplay,
						d->downstream_mode.vdisplay,d->downstream_on_command_count,d->downstream_off_command_count);
					char*kind=of_read_string(&d->downstream_panel,"qcom,mdss-dsi-bl-pmic-control-type",NULL);
					if(kind&&!strcmp(kind,"bl_ctrl_dcs")){
						result=dsi_downstream_backlight_init(d);
						if(!result)result=dsi_downstream_backlight_release(d);
						if(result){missing++;log_error("FAIL: DCS backlight configuration: %s",strerror(result));}
					}
					free(kind);
				}
				free(dev);
				free(d);
			}else if(i==1){
				device*dev=zalloc(sizeof(*dev));
				qcom_wled*wled=zalloc(sizeof(*wled));
				if(!dev||!wled){free(dev);free(wled);r=ENOMEM;goto out;}
				dev->of=(of_node){.fdt=&tree,.node=node,.match=match};
				wled->dev=dev;wled->version=4;
				int result=wled_parse_config(wled);
				if(result){missing++;log_error("FAIL: WLED resources: %s",strerror(result));}
				else log_debug("WLED4: control %#x, sink %#x, %u strings",wled->ctrl_base,wled->sink_base,wled->config.num_strings);
				free(wled);free(dev);
			}
			break;
		}
	}
	log_debug("DT driver check: %u matched, %u missing or invalid, %u active displays",matched,missing,displays);
	r=missing||!matched||!displays?EIO:0;
out:
	file_close(handle);
	free(tree);
	return r;
}

REGISTER_DRIVER_SELFTEST(downstream_dt,"downstream-dt","Downstream DT driver matching",downstream_dt_test,SELFTEST_ALLOW_ENODEV);
