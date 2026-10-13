/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _QCOM_QPNP_PDPHY_STATUS_H
#define _QCOM_QPNP_PDPHY_STATUS_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/usb/usb-common.h>

#define QPNP_PDPHY_UFP_TYPEC_MASK       (BIT(7)|BIT(6)|BIT(5))
#define QPNP_PDPHY_UFP_RD_STD           BIT(7)
#define QPNP_PDPHY_UFP_RD_1P5           BIT(6)
#define QPNP_PDPHY_UFP_RD_3P0           BIT(5)
#define QPNP_PDPHY_DFP_TYPEC_MASK       (BIT(3)|BIT(2)|BIT(1)|BIT(0))
#define QPNP_PDPHY_DFP_RD_OPEN          BIT(3)
#define QPNP_PDPHY_DFP_RD_RA_VCONN      BIT(2)
#define QPNP_PDPHY_DFP_RD_RD            BIT(1)
#define QPNP_PDPHY_DFP_RA_RA            BIT(0)
#define QPNP_PDPHY_UFP_DFP_MODE         BIT(7)
#define QPNP_PDPHY_TYPEC_DEBOUNCE_DONE  BIT(4)
#define QPNP_PDPHY_CC_ORIENTATION       BIT(1)
#define QPNP_PDPHY_CC_ATTACHED          BIT(0)

typedef struct qcom_qpnp_pdphy_state{
	usb_role role;
	int orientation;
	bool powered_cable;
}qcom_qpnp_pdphy_state;

extern int qcom_qpnp_pdphy_decode_status(const uint8_t status[4],qcom_qpnp_pdphy_state*state);

#endif
