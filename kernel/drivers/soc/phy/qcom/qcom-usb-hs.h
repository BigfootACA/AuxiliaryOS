/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_USB_HS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_USB_HS_H

#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>
#include<kernel/usb/ulpi.h>

#define QCOM_USB_HS_ULPI_PWR_CLK_MNG_REG 0x88U
#define QCOM_USB_HS_ULPI_PWR_OTG_COMP_DISABLE BIT(0)
#define QCOM_USB_HS_ULPI_MISC_A 0x96U
#define QCOM_USB_HS_ULPI_MISC_A_VBUSVLDEXTSEL BIT(1)
#define QCOM_USB_HS_ULPI_MISC_A_VBUSVLDEXT BIT(0)
#define QCOM_USB_HS_ULPI_EXT_VENDOR_SPECIFIC 0x80U
#define QCOM_USB_HS_ULPI_USB_INT_EN_RISE 0x0dU
#define QCOM_USB_HS_ULPI_USB_INT_EN_FALL 0x10U
#define QCOM_USB_HS_ULPI_INT_IDGRD BIT(4)
#define QCOM_USB_HS_ULPI_INT_SESS_VALID BIT(2)
#define QCOM_USB_HS_ULPI_SET(register) ((register)+1U)
#define QCOM_USB_HS_ULPI_CLR(register) ((register)+2U)

typedef struct qcom_usb_hs_seq{
	uint8_t address;
	uint8_t value;
}qcom_usb_hs_seq;

typedef struct qcom_usb_hs_phy{
	device*dev;
	ulpi*ulpi;
	clk*ref_clk;
	clk*sleep_clk;
	regulator*v1p8;
	regulator*v3p3;
	reset_control*phy_reset;
	reset_control*por_reset;
	qcom_usb_hs_seq*init_seq;
	unsigned init_seq_count;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	bool external_vbus;
	bool vbus_assumed;
	bool mode_valid;
	bool ref_enabled;
	bool sleep_enabled;
	bool v1p8_enabled;
	bool v3p3_enabled;
	bool provider_registered;
}qcom_usb_hs_phy;

extern int qcom_usb_hs_parse_init_seq(device*dev,qcom_usb_hs_phy*phy);
extern int qcom_usb_hs_get_resets(device*dev,qcom_usb_hs_phy*phy);
extern int qcom_usb_hs_set_mode(phy*lane,phy_mode mode,unsigned submode);
extern int qcom_usb_hs_power_on(phy*lane);
extern void qcom_usb_hs_power_off(phy*lane);

#endif
