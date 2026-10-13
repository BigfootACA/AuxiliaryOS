/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * FSA4480 USB Type-C analog/SBU switch, adapted from Linux mainline.
 *
 * The audio accessory path is intentionally not exposed: audio support is
 * outside this kernel port's requested scope.  USB and DisplayPort SBU modes
 * retain the complete hardware sequencing used by the upstream driver.
 */

#define TAG "fsa4480"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/power/regulator.h>
#include<kernel/usb/typec.h>

#define FSA4480_DEVICE_ID              0x00U
#define FSA4480_SWITCH_ENABLE          0x04U
#define FSA4480_SWITCH_SELECT          0x05U
#define FSA4480_SLOW_L                 0x08U
#define FSA4480_SLOW_R                 0x09U
#define FSA4480_SLOW_MIC               0x0aU
#define FSA4480_SLOW_SENSE             0x0bU
#define FSA4480_SLOW_GND               0x0cU
#define FSA4480_DELAY_L_R              0x0dU
#define FSA4480_DELAY_L_MIC            0x0eU
#define FSA4480_DELAY_L_SENSE          0x0fU
#define FSA4480_DELAY_L_AGND           0x10U

#define FSA4480_ENABLE_DEVICE          BIT(7)
#define FSA4480_ENABLE_SBU             (BIT(6)|BIT(5))
#define FSA4480_ENABLE_USB             (BIT(4)|BIT(3))

#define FSA4480_SEL_SBU_REVERSE        (BIT(6)|BIT(5))
#define FSA4480_SEL_USB                (BIT(4)|BIT(3))

typedef struct fsa4480_data{
	i2c_client*client;
	device dev;
	regulator*vcc;
	typec_switch_dev*sw;
	typec_mux_dev*mux;
	mutex lock;
	typec_orientation orientation;
	unsigned long mode;
	uint16_t svid;
	uint8_t current_enable;
	uint8_t current_select;
	bool swap_sbu_lanes;
	bool vcc_enabled;
	bool initialized;
}fsa4480_data;

static int fsa4480_read(fsa4480_data*fsa,uint8_t reg,uint8_t*value){
	if(fsa&&fsa->client&&value)return i2c_smbus_read_byte_data(fsa->client,reg,value);
	return EINVAL;
}

static int fsa4480_write(fsa4480_data*fsa,uint8_t reg,uint8_t value){
	if(fsa&&fsa->client)return i2c_smbus_write_byte_data(fsa->client,reg,value);
	return EINVAL;
}

static int fsa4480_write_defaults(fsa4480_data*fsa){
	static const struct{
		uint8_t reg;
		uint8_t value;
	}defaults[]={
		{FSA4480_SLOW_L,0x00},
		{FSA4480_SLOW_R,0x00},
		{FSA4480_SLOW_MIC,0x00},
		{FSA4480_SLOW_SENSE,0x00},
		{FSA4480_SLOW_GND,0x00},
		{FSA4480_DELAY_L_R,0x00},
		{FSA4480_DELAY_L_MIC,0x00},
		{FSA4480_DELAY_L_SENSE,0x00},
		{FSA4480_DELAY_L_AGND,0x09},
		{FSA4480_SWITCH_SELECT,FSA4480_SEL_USB},
		{FSA4480_SWITCH_ENABLE,FSA4480_ENABLE_DEVICE|FSA4480_ENABLE_USB},
	};
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(defaults);i++){
		r=fsa4480_write(fsa,defaults[i].reg,defaults[i].value);
		if(r)return r;
	}
	fsa->current_select=FSA4480_SEL_USB;
	fsa->current_enable=FSA4480_ENABLE_DEVICE|FSA4480_ENABLE_USB;
	return 0;
}

static int fsa4480_restore(fsa4480_data*fsa,uint8_t select,uint8_t enable){
	int first=0,r;
	r=fsa4480_write(fsa,FSA4480_SWITCH_SELECT,select);
	if(r)first=r;
	r=fsa4480_write(fsa,FSA4480_SWITCH_ENABLE,enable);
	if(r&&!first)first=r;
	return first;
}

static int fsa4480_program_locked(fsa4480_data*fsa){
	bool reverse=fsa->orientation==TYPEC_ORIENTATION_REVERSE;
	uint8_t old_enable=fsa->current_enable;
	uint8_t old_select=fsa->current_select;
	uint8_t enable=FSA4480_ENABLE_DEVICE,select=0;
	int r,cleanup;
	if(fsa->swap_sbu_lanes)reverse=!reverse;
	if(fsa->mode<TYPEC_STATE_MODAL){
		enable|=FSA4480_ENABLE_USB;
		select=FSA4480_SEL_USB;
	}else if(fsa->svid){
		switch(fsa->mode){
			case TYPEC_DP_STATE_C:
			case TYPEC_DP_STATE_E:
				enable|=FSA4480_ENABLE_SBU;
				if(reverse)select=FSA4480_SEL_SBU_REVERSE;
				break;
			case TYPEC_DP_STATE_D:
			case TYPEC_DP_STATE_F:
				enable|=FSA4480_ENABLE_USB|FSA4480_ENABLE_SBU;
				select=FSA4480_SEL_USB;
				if(reverse)select|=FSA4480_SEL_SBU_REVERSE;
				break;
			default:
				return ENOTSUP;
		}
	}else return ENOTSUP;
	if(enable==old_enable&&select==old_select)return 0;
	if(old_enable&FSA4480_ENABLE_SBU){
		r=fsa4480_write(fsa,FSA4480_SWITCH_ENABLE,old_enable&~FSA4480_ENABLE_SBU);
		if(r)return r;
		usleep(35);
	}
	r=fsa4480_write(fsa,FSA4480_SWITCH_SELECT,select);
	if(r)goto rollback;
	r=fsa4480_write(fsa,FSA4480_SWITCH_ENABLE,enable);
	if(r)goto rollback;
	if(enable&FSA4480_ENABLE_SBU)usleep(15);
	fsa->current_enable=enable;
	fsa->current_select=select;
	return 0;
rollback:
	cleanup=fsa4480_restore(fsa,old_select,old_enable);
	if(cleanup)return cleanup;
	return r;
}

static int fsa4480_switch_set(typec_switch_dev*sw,typec_orientation orientation){
	fsa4480_data*fsa=typec_switch_get_drvdata(sw);
	typec_orientation old;
	int r;
	if(unlikely(!fsa||orientation<TYPEC_ORIENTATION_NONE||orientation>TYPEC_ORIENTATION_REVERSE))return EINVAL;
	if((r=mutex_lock(&fsa->lock))!=0)return r;
	old=fsa->orientation;
	if(old!=orientation){
		fsa->orientation=orientation;
		if((r=fsa4480_program_locked(fsa))!=0)fsa->orientation=old;
	}else r=0;
	mutex_unlock(&fsa->lock);
	return r;
}

static int fsa4480_mux_set(typec_mux_dev*mux,const typec_mux_state*state){
	fsa4480_data*fsa=typec_mux_get_drvdata(mux);
	unsigned long old_mode;
	uint16_t old_svid;
	int r;
	if(unlikely(!fsa||!state))return EINVAL;
	if((r=mutex_lock(&fsa->lock))!=0)return r;
	old_mode=fsa->mode;
	old_svid=fsa->svid;
	if(old_mode!=state->mode||old_svid!=state->svid){
		fsa->mode=state->mode;
		fsa->svid=state->svid;
		if((r=fsa4480_program_locked(fsa))!=0){
			fsa->mode=old_mode;
			fsa->svid=old_svid;
		}
	}else r=0;
	mutex_unlock(&fsa->lock);
	return r;
}

static int fsa4480_parse_data_lanes(fsa4480_data*fsa){
	of_node endpoint;
	uint32_t first,second;
	int count,r;
	r=of_graph_get_next_endpoint(&fsa->client->of_node,NULL,&endpoint);
	if(r)return r==ENOENT?0:r;
	count=of_count_u32(&endpoint,"data-lanes");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<0)return EINVAL;
	if(count!=2)return EINVAL;
	r=of_read_u32_index(&endpoint,"data-lanes",0,&first);
	if(r)return EINVAL;
	r=of_read_u32_index(&endpoint,"data-lanes",1,&second);
	if(r)return EINVAL;
	if(first==0&&second==1)return 0;
	if(first==1&&second==0){
		fsa->swap_sbu_lanes=true;
		return 0;
	}
	return EINVAL;
}

static int fsa4480_power_off(fsa4480_data*fsa){
	int r=0;
	if(!fsa)return EINVAL;
	if(fsa->vcc_enabled){
		r=regulator_disable(fsa->vcc);
		if(!r)fsa->vcc_enabled=false;
	}
	return r;
}

static int fsa4480_release(fsa4480_data*fsa){
	int first=0,r;
	if(!fsa)return EINVAL;
	if(fsa->mux){
		typec_mux_unregister(fsa->mux);
		fsa->mux=NULL;
	}
	if(fsa->sw){
		typec_switch_unregister(fsa->sw);
		fsa->sw=NULL;
	}
	if(fsa->initialized&&mutex_lock_uninterruptible(&fsa->lock)==0){
		r=fsa4480_write(fsa,FSA4480_SWITCH_ENABLE,FSA4480_ENABLE_DEVICE);
		if(r)first=r;
		r=fsa4480_write(fsa,FSA4480_SWITCH_SELECT,0);
		if(r&&!first)first=r;
		mutex_unlock(&fsa->lock);
	}
	if((r=fsa4480_power_off(fsa))!=0)return r;
	/* Once the external rail is off, a failed safe-state write cannot leave
	 * an active route.  Without a controllable rail retain state so remove
	 * can be retried instead of silently abandoning an enabled switch. */
	if(first&&fsa->vcc)first=0;
	if(first)return first;
	regulator_put(fsa->vcc);
	fsa->vcc=NULL;
	fsa->initialized=false;
	return 0;
}

static int fsa4480_probe(i2c_client*client,const i2c_device_id*id){
	fsa4480_data*fsa;
	typec_switch_desc sw_desc;
	typec_mux_desc mux_desc;
	uint8_t device_id;
	int r,cleanup;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))return EINVAL;
	if(unlikely(!(fsa=zalloc(sizeof(*fsa)))))return ENOMEM;
	fsa->client=client;
	fsa->orientation=TYPEC_ORIENTATION_NONE;
	fsa->mode=TYPEC_STATE_SAFE;
	strlcpy(fsa->dev.id,"fsa4480",sizeof(fsa->dev.id));
	fsa->dev.parent=client->adapter->dev;
	fsa->dev.of=client->of_node;
	fsa->dev.status=DEVICE_STARTED;
	mutex_init(&fsa->lock,"fsa4480");
	client->data=fsa;
	r=fsa4480_parse_data_lanes(fsa);
	if(r)goto fail;
	errno=0;
	fsa->vcc=regulator_get_optional(&fsa->dev,"vcc");
	if(!fsa->vcc&&errno!=ENOENT&&errno!=ENODEV&&errno){
		r=errno;
		goto fail;
	}
	if(fsa->vcc){
		r=regulator_enable(fsa->vcc);
		if(r)goto fail;
	}
	fsa->vcc_enabled=fsa->vcc!=NULL;
	r=fsa4480_read(fsa,FSA4480_DEVICE_ID,&device_id);
	if(r)goto fail;
	fsa->initialized=true;
	r=fsa4480_write_defaults(fsa);
	if(r)goto fail;
	sw_desc=(typec_switch_desc){
		.name="fsa4480-orientation",
		.set=fsa4480_switch_set,
		.driver_data=fsa,
	};
	fsa->sw=typec_switch_register(&fsa->dev,&sw_desc);
	if(!fsa->sw){
		r=errno?:EIO;
		goto fail;
	}
	mux_desc=(typec_mux_desc){
		.name="fsa4480-mode",
		.set=fsa4480_mux_set,
		.driver_data=fsa,
	};
	fsa->mux=typec_mux_register(&fsa->dev,&mux_desc);
	if(!fsa->mux){
		r=errno?:EIO;
		goto fail;
	}
	log_info(
		"FSA4480 v%u.%u vendor %u at I2C 0x%02x%s",
		(device_id>>3)&7U,device_id&7U,(device_id>>6)&3U,client->addr,
		fsa->swap_sbu_lanes?" with inverted SBU lanes":""
	);
	return 0;
fail:
	cleanup=fsa4480_release(fsa);
	if(cleanup){
		dev_warn(&fsa->dev,"keeping failed probe state because rollback failed: %s",strerror(cleanup));
		return 0;
	}
	client->data=NULL;
	free(fsa);
	if(cleanup)return cleanup;
	return r;
}

static int fsa4480_remove(i2c_client*client){
	fsa4480_data*fsa=client?client->data:NULL;
	int r;
	if(!fsa)return 0;
	if((r=fsa4480_release(fsa))!=0)return r;
	client->data=NULL;
	free(fsa);
	return 0;
}

static const of_match fsa4480_of_matches[]={
	{"fcs,fsa4480",NULL},
	{NULL,NULL},
};
static const i2c_device_id fsa4480_ids[]={
	{"fsa4480",0},
	{{0},0},
};
static i2c_driver fsa4480_driver={
	.name="fsa4480",
	.id_table=fsa4480_ids,
	.of_match_table=fsa4480_of_matches,
	.probe=fsa4480_probe,
	.remove=fsa4480_remove,
};

static void fsa4480_init(void){
	int r=i2c_register_driver(&fsa4480_driver);
	if(r&&r!=EEXIST)log_warn("FSA4480 registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(fsa4480_init);
