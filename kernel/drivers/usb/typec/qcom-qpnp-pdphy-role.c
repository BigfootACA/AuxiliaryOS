/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm downstream QPNP PD PHY USB role source. */

#define TAG "qcom-qpnp-pdphy-role"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/power/regulator.h>
#include<kernel/usb/usb.h>
#include"qcom-qpnp-pdphy-status.h"

#define SMB2_USBIN_BASE                 0x1300U
#define SMB2_TYPE_C_STATUS_1            (SMB2_USBIN_BASE+0x0bU)
#define QPNP_PDPHY_VDD_UV               3088000
#define QPNP_PDPHY_LOAD_UA              3000

typedef struct qcom_qpnp_pdphy_role{
	device*dev;
	spmi_device spmi;
	usb_role_switch*role_switch;
	regulator*vdd;
	regulator*vbus;
	regulator*vconn;
	bool vdd_enabled;
	bool vbus_enabled;
	bool vconn_enabled;
	int last_error;
}qcom_qpnp_pdphy_role;

int qcom_qpnp_pdphy_decode_status(const uint8_t status[4],qcom_qpnp_pdphy_state*state){
	uint8_t dfp,ufp;
	if(unlikely(!status||!state))return EINVAL;
	*state=(qcom_qpnp_pdphy_state){
		.role=USB_ROLE_NONE,
		.orientation=-1,
		.powered_cable=false,
	};
	if(!(status[3]&QPNP_PDPHY_TYPEC_DEBOUNCE_DONE)||!(status[3]&QPNP_PDPHY_CC_ATTACHED))return 0;
	state->orientation=!!(status[3]&QPNP_PDPHY_CC_ORIENTATION);
	if(status[3]&QPNP_PDPHY_UFP_DFP_MODE){
		dfp=status[1]&QPNP_PDPHY_DFP_TYPEC_MASK;
		if(dfp==QPNP_PDPHY_DFP_RD_OPEN)state->role=USB_ROLE_HOST;
		else if(dfp==QPNP_PDPHY_DFP_RD_RA_VCONN){
			state->role=USB_ROLE_HOST;
			state->powered_cable=true;
		}
		return 0;
	}
	ufp=status[0]&QPNP_PDPHY_UFP_TYPEC_MASK;
	if(ufp==QPNP_PDPHY_UFP_RD_STD||ufp==QPNP_PDPHY_UFP_RD_1P5||ufp==QPNP_PDPHY_UFP_RD_3P0)state->role=USB_ROLE_DEVICE;
	return 0;
}

static int qcom_qpnp_pdphy_set_power(qcom_qpnp_pdphy_role*pdphy,bool enabled){
	int cleanup,r;
	if(unlikely(!pdphy||!pdphy->vdd))return EINVAL;
	if(pdphy->vdd_enabled==enabled)return 0;
	if(!enabled){
		if((r=regulator_disable(pdphy->vdd))!=0)return r;
		pdphy->vdd_enabled=false;
		return regulator_set_load(pdphy->vdd,0);
	}
	if((r=regulator_set_load(pdphy->vdd,QPNP_PDPHY_LOAD_UA))!=0)return r;
	if((r=regulator_set_voltage(pdphy->vdd,QPNP_PDPHY_VDD_UV,QPNP_PDPHY_VDD_UV))!=0){
		(void)regulator_set_load(pdphy->vdd,0);
		return r;
	}
	if((r=regulator_enable(pdphy->vdd))!=0){
		cleanup=regulator_set_load(pdphy->vdd,0);
		return cleanup?:r;
	}
	pdphy->vdd_enabled=true;
	return 0;
}

static int qcom_qpnp_pdphy_read_state(qcom_qpnp_pdphy_role*pdphy,qcom_qpnp_pdphy_state*state){
	uint8_t status[4];
	int r;
	if(unlikely(!pdphy||!state))return EINVAL;
	if((r=spmi_read(&pdphy->spmi,SMB2_TYPE_C_STATUS_1,status,sizeof(status)))!=0)return r;
	return qcom_qpnp_pdphy_decode_status(status,state);
}

static int qcom_qpnp_pdphy_set_rail(regulator*rail,bool*enabled,bool target){
	int r;
	if(unlikely(!enabled))return EINVAL;
	if(*enabled==target)return 0;
	if(!rail)return target?ENODEV:0;
	if(target)r=regulator_enable(rail);
	else r=regulator_disable(rail);
	if(!r)*enabled=target;
	return r;
}

static int qcom_qpnp_pdphy_sync_power(qcom_qpnp_pdphy_role*pdphy,const qcom_qpnp_pdphy_state*state){
	int cleanup,first=0,r;
	if(unlikely(!pdphy||!state))return EINVAL;
	if(state->role==USB_ROLE_HOST){
		if(!state->powered_cable&&(r=qcom_qpnp_pdphy_set_rail(pdphy->vconn,&pdphy->vconn_enabled,false))!=0)return r;
		if((r=qcom_qpnp_pdphy_set_rail(pdphy->vbus,&pdphy->vbus_enabled,true))!=0)return r;
		if(state->powered_cable&&(r=qcom_qpnp_pdphy_set_rail(pdphy->vconn,&pdphy->vconn_enabled,true))!=0){
			cleanup=qcom_qpnp_pdphy_set_rail(pdphy->vbus,&pdphy->vbus_enabled,false);
			return cleanup?:r;
		}
		return 0;
	}
	if((r=qcom_qpnp_pdphy_set_rail(pdphy->vconn,&pdphy->vconn_enabled,false))!=0)first=r;
	if((r=qcom_qpnp_pdphy_set_rail(pdphy->vbus,&pdphy->vbus_enabled,false))!=0&&!first)first=r;
	return first;
}

static int qcom_qpnp_pdphy_refresh(qcom_qpnp_pdphy_role*pdphy,qcom_qpnp_pdphy_state*state){
	int r;
	if((r=qcom_qpnp_pdphy_read_state(pdphy,state))==0)r=qcom_qpnp_pdphy_sync_power(pdphy,state);
	if(r&&r!=pdphy->last_error)dev_warn(pdphy->dev,"failed to refresh USB role: %s",strerror(r));
	pdphy->last_error=r;
	return r;
}

static int qcom_qpnp_pdphy_role_set(usb_role_switch*role_switch,usb_role requested){
	qcom_qpnp_pdphy_role*pdphy=usb_role_switch_get_drvdata(role_switch);
	qcom_qpnp_pdphy_state state;
	int r;
	if(unlikely(!pdphy||requested>USB_ROLE_DEVICE))return EINVAL;
	if((r=qcom_qpnp_pdphy_refresh(pdphy,&state))!=0)return r;
	return state.role==requested?0:ENOTSUP;
}

static usb_role qcom_qpnp_pdphy_role_get(usb_role_switch*role_switch){
	qcom_qpnp_pdphy_role*pdphy=usb_role_switch_get_drvdata(role_switch);
	qcom_qpnp_pdphy_state state;
	if(!pdphy||qcom_qpnp_pdphy_refresh(pdphy,&state)!=0)return USB_ROLE_NONE;
	return state.role;
}

static int qcom_qpnp_pdphy_orientation_get(usb_role_switch*role_switch){
	qcom_qpnp_pdphy_role*pdphy=usb_role_switch_get_drvdata(role_switch);
	qcom_qpnp_pdphy_state state;
	if(!pdphy||qcom_qpnp_pdphy_refresh(pdphy,&state)!=0)return -1;
	return state.orientation;
}

static int qcom_qpnp_pdphy_release(qcom_qpnp_pdphy_role*pdphy){
	qcom_qpnp_pdphy_state detached={
		.role=USB_ROLE_NONE,
		.orientation=-1,
		.powered_cable=false,
	};
	int r;
	if(!pdphy)return 0;
	if(pdphy->role_switch){
		usb_role_switch_unregister(pdphy->role_switch);
		pdphy->role_switch=NULL;
	}
	if((r=qcom_qpnp_pdphy_sync_power(pdphy,&detached))!=0)return r;
	if(pdphy->vdd&&(r=qcom_qpnp_pdphy_set_power(pdphy,false))!=0)return r;
	if(pdphy->vconn){
		regulator_put(pdphy->vconn);
		pdphy->vconn=NULL;
	}
	if(pdphy->vbus){
		regulator_put(pdphy->vbus);
		pdphy->vbus=NULL;
	}
	if(pdphy->vdd){
		regulator_put(pdphy->vdd);
		pdphy->vdd=NULL;
	}
	return 0;
}

static int qcom_qpnp_pdphy_probe(device*dev){
	qcom_qpnp_pdphy_role*pdphy;
	qcom_qpnp_pdphy_state state;
	usb_role_switch_desc desc;
	int cleanup,r;
	if(unlikely(!dev||!(pdphy=dev->data)))return EINVAL;
	memzero(pdphy,sizeof(*pdphy));
	pdphy->dev=dev;
	if((r=spmi_device_init(dev,&pdphy->spmi))!=0)return r;
	errno=0;
	pdphy->vdd=regulator_get(dev,"vdd-pdphy");
	if(!pdphy->vdd)return errno?:EPROBE_DEFER;
	if((r=qcom_qpnp_pdphy_set_power(pdphy,true))!=0)goto fail;
	errno=0;
	pdphy->vbus=regulator_get(dev,"vbus");
	if(!pdphy->vbus){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	errno=0;
	pdphy->vconn=regulator_get_optional(dev,"vconn");
	if(!pdphy->vconn&&errno!=ENODEV&&errno!=ENOENT){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=qcom_qpnp_pdphy_refresh(pdphy,&state))!=0)goto fail;
	desc=(usb_role_switch_desc){
		.name=dev->id,
		.set=qcom_qpnp_pdphy_role_set,
		.get=qcom_qpnp_pdphy_role_get,
		.get_orientation=qcom_qpnp_pdphy_orientation_get,
		.driver_data=pdphy,
	};
	pdphy->role_switch=usb_role_switch_register(dev,&desc);
	if(!pdphy->role_switch){
		r=errno?:EIO;
		goto fail;
	}
	dev_info(dev,"Qualcomm QPNP PD PHY role source at SID %u (%s)",pdphy->spmi.sid,usb_role_string(state.role));
	return 0;
fail:
	cleanup=qcom_qpnp_pdphy_release(pdphy);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int qcom_qpnp_pdphy_remove(device*dev){
	qcom_qpnp_pdphy_role*pdphy=dev?dev->data:NULL;
	if(!pdphy)return EINVAL;
	return qcom_qpnp_pdphy_release(pdphy);
}

static const of_match qcom_qpnp_pdphy_matches[]={
	{"qcom,qpnp-pdphy",NULL},
	{NULL,NULL},
};

static driver qcom_qpnp_pdphy_driver={
	.id="qcom-qpnp-pdphy-role",
	.name="Qualcomm QPNP PD PHY role source",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_qpnp_pdphy_role),
	.probe=qcom_qpnp_pdphy_probe,
	.remove=qcom_qpnp_pdphy_remove,
	.of=(of_match*)qcom_qpnp_pdphy_matches,
};

REGISTER_DRIVER(qcom_qpnp_pdphy_driver);
