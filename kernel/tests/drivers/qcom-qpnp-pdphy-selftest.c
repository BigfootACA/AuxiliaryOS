/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/usb/typec/qcom-qpnp-pdphy-status.h"
#include<kernel/tests/selftest.h>

static int qcom_qpnp_pdphy_selftest(void){
	qcom_qpnp_pdphy_state state;
	uint8_t status[4]={0};
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(qcom_qpnp_pdphy_decode_status(NULL,&state)==EINVAL,"reject a NULL status buffer");
	check(qcom_qpnp_pdphy_decode_status(status,NULL)==EINVAL,"reject a NULL decoded state");
	check(
		qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_NONE&&state.orientation==-1&&!state.powered_cable,
		"decode a detached connector"
	);
	status[3]=QPNP_PDPHY_CC_ATTACHED;
	check(
		qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_NONE&&state.orientation==-1,
		"ignore a connector before Type-C debounce completes"
	);
	status[0]=QPNP_PDPHY_UFP_RD_STD;
	status[3]=QPNP_PDPHY_TYPEC_DEBOUNCE_DONE|QPNP_PDPHY_CC_ATTACHED;
	check(
		qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_DEVICE&&state.orientation==0&&!state.powered_cable,
		"decode a normal-orientation device connection"
	);
	status[0]=QPNP_PDPHY_UFP_RD_3P0;
	status[3]|=QPNP_PDPHY_CC_ORIENTATION;
	check(
		qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_DEVICE&&state.orientation==1&&!state.powered_cable,
		"decode a reverse-orientation device connection"
	);
	status[0]=QPNP_PDPHY_UFP_RD_STD|QPNP_PDPHY_UFP_RD_1P5;
	check(qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_NONE,"reject an invalid combined UFP status");
	status[0]=0;
	status[1]=QPNP_PDPHY_DFP_RD_OPEN;
	status[3]=QPNP_PDPHY_UFP_DFP_MODE|QPNP_PDPHY_TYPEC_DEBOUNCE_DONE|QPNP_PDPHY_CC_ATTACHED;
	check(
		qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_HOST&&state.orientation==0&&!state.powered_cable,
		"decode a normal host connection"
	);
	status[1]=QPNP_PDPHY_DFP_RD_RA_VCONN;
	status[3]|=QPNP_PDPHY_CC_ORIENTATION;
	check(
		qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_HOST&&state.orientation==1&&state.powered_cable,
		"decode a reverse host connection with a powered cable"
	);
	status[1]=QPNP_PDPHY_DFP_RD_RD;
	check(qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_NONE,"keep a debug accessory out of USB data roles");
	status[1]=QPNP_PDPHY_DFP_RA_RA;
	check(qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_NONE,"keep an audio accessory out of USB data roles");
	status[1]=QPNP_PDPHY_DFP_RD_OPEN|QPNP_PDPHY_DFP_RD_RA_VCONN;
	check(qcom_qpnp_pdphy_decode_status(status,&state)==0&&state.role==USB_ROLE_NONE,"reject an invalid combined DFP status");
	log_info("=== Qualcomm QPNP PD PHY self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qpnp_pdphy,"qcom-qpnp-pdphy","Qualcomm QPNP PD PHY role self test",qcom_qpnp_pdphy_selftest,SELFTEST_DEFAULT);
