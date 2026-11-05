/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_USB_CHIPIDEA_CI_H
#define KERNEL_DRIVERS_USB_CHIPIDEA_CI_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/usb/usb.h>
#include<kernel/usb/ulpi.h>

#define CI_CAP_OFFSET 0x100U
#define CI_CAP_HCCPARAMS 0x08U
#define CI_CAP_DCCPARAMS 0x24U
#define CI_OP_USBCMD 0x00U
#define CI_OP_USBSTS 0x04U
#define CI_OP_USBINTR 0x08U
#define CI_OP_FRINDEX 0x0cU
#define CI_OP_DEVICEADDR 0x14U
#define CI_OP_ENDPTLISTADDR 0x18U
#define CI_OP_ULPI_VIEWPORT 0x30U
#define CI_OP_PORTSC 0x44U
#define CI_OP_DEVLC 0x84U
#define CI_OP_MIN_LENGTH (CI_OP_ULPI_VIEWPORT+4U)
#define CI_OP_USBMODE 0x68U
#define CI_OP_ENDPTSETUPSTAT 0x6cU
#define CI_OP_ENDPTPRIME 0x70U
#define CI_OP_ENDPTFLUSH 0x74U
#define CI_OP_ENDPTSTAT 0x78U
#define CI_OP_ENDPTCOMPLETE 0x7cU
#define CI_OP_ENDPTCTRL 0x80U
#define CI_USBCMD_RS BIT(0)
#define CI_USBCMD_RST BIT(1)
#define CI_USBCMD_SUTW BIT(13)
#define CI_USBCMD_ATDTW BIT(14)
#define CI_USBCMD_HSPHY_SESS_VLD_CTRL BIT(25)
#define CI_USBSTS_UI BIT(0)
#define CI_USBSTS_UEI BIT(1)
#define CI_USBSTS_PCI BIT(2)
#define CI_USBSTS_URI BIT(6)
#define CI_USBSTS_SLI BIT(8)
#define CI_USBMODE_CM 0x3U
#define CI_USBMODE_CM_IDLE 0x0U
#define CI_USBMODE_CM_DC 0x2U
#define CI_USBMODE_CM_HC 0x3U
#define CI_USBMODE_SLOM BIT(3)
#define CI_USBMODE_CI_SDIS BIT(4)
#define CI_DEVICEADDR_USBADRA BIT(24)
#define CI_DEVICEADDR_USBADR (0x7fU<<25)
#define CI_DCCPARAMS_DEN 0x1fU
#define CI_DCCPARAMS_DC BIT(7)
#define CI_PORTSC_HSP BIT(9)
#define CI_PORTSC_FPR BIT(6)
#define CI_PORTSC_SUSP BIT(7)
#define CI_DEVLC_PSPD (0x3U<<25)
#define CI_DEVLC_PSPD_HS (0x2U<<25)
#define CI_ENDPTCTRL_RXS BIT(0)
#define CI_ENDPTCTRL_RXT (0x03U<<2)
#define CI_ENDPTCTRL_RXR BIT(6)
#define CI_ENDPTCTRL_RXE BIT(7)
#define CI_ENDPTCTRL_TXS BIT(16)
#define CI_ENDPTCTRL_TXT (0x03U<<18)
#define CI_ENDPTCTRL_TXR BIT(22)
#define CI_ENDPTCTRL_TXE BIT(23)
#define CI_HCCPARAMS_LEN (1U<<17)
#define CI_PORTSC_PTS_ULPI 0x80000000U
#define CI_PORTSC_PTS_MASK 0xc0000000U
#define CI_DEVLC_PTS_ULPI 0x40000000U
#define CI_DEVLC_PTS_MASK 0xe0000000U

#define CI_ULPI_WAKEUP (1U<<31)
#define CI_ULPI_RUN (1U<<30)
#define CI_ULPI_WRITE (1U<<29)
#define CI_ULPI_ADDR(address) ((uint32_t)(address)<<16)
#define CI_ULPI_DATA(value) ((uint32_t)(value))
#define CI_ULPI_DATA_MASK (0xffU<<8)
#define CI_ULPI_POLL_COUNT 10000U

#define CI_MSM_HS_PHY_CTRL 0x0040U
#define CI_MSM_HS_PHY_SEC_CTRL 0x0078U
#define CI_MSM_HS_PHY_AHB_MODE 0x0098U
#define CI_MSM_HS_PHY_GENCONFIG 0x009cU
#define CI_MSM_HS_PHY_GENCONFIG_2 0x00a0U
#define CI_MSM_HS_PHY_POR_ASSERT (1U<<0)
#define CI_MSM_HS_PHY_TXFIFO_IDLE_FORCE_DIS (1U<<4)
#define CI_MSM_HS_PHY_ULPI_TX_PKT_EN_CLR_FIX (1U<<19)
/* Ask the PHY to ignore session-valid when the board reports VBUS by other means. */
#define CI_MSM_HS_PHY_SESS_VLD_CTRL_EN (1U<<7)
#define CI_MSM_HS_PHY_MIN_LENGTH (CI_MSM_HS_PHY_SEC_CTRL+4U)

typedef uint32_t(*ci_read32_fn)(void*context,volatile void*address);
typedef void(*ci_write32_fn)(void*context,volatile void*address,uint32_t value);
typedef struct ci_gadget ci_gadget;
typedef struct ci_role ci_role;
typedef struct ci_host ci_host;
typedef struct ci_role_ops ci_role_ops;

/* Return 0 or an errno; a failed start must undo whatever it created. */
struct ci_role_ops{
	int(*start_host)(void*context);
	int(*stop_host)(void*context);
	int(*start_device)(void*context);
	int(*stop_device)(void*context);
	int(*set_vbus)(void*context,bool on);
};

struct ci_role{
	device*dev;
	void*context;
	const ci_role_ops*ops;
	usb_role_switch*provider;
	usb_role_switch*connector;
	task*monitor;
	wait_queue wait;
	mutex lock;
	usb_role active;
	ci_role*next;
	bool vbus;
	bool stopping;
	/* The device PHY was still probing; bring it up once it registers. */
	bool phy_deferred;
	bool dynamic;
	bool legacy_extcon;
};

typedef struct ci_hdrc{
	device*dev;
	volatile uint8_t*base;
	size_t base_length;
	volatile uint8_t*vendor;
	size_t vendor_length;
	volatile uint8_t*op;
	size_t op_length;
	ci_read32_fn read32;
	ci_write32_fn write32;
	void*io_context;
	int(*reset_done)(struct ci_hdrc*ci);
	clk*core_clk;
	clk*iface_clk;
	clk*fs_clk;
	reset_control*core_reset;
	reset_controller por_reset;
	ulpi*ulpi;
	ci_gadget*gadget;
	ci_role*role;
	ci_host*host;
	unsigned irq;
	bool lpm;
	bool core_enabled;
	bool iface_enabled;
	bool fs_enabled;
	bool por_registered;
	bool active;
}ci_hdrc;

extern uint32_t ci_hdrc_mmio_read32(void*context,volatile void*address);
extern void ci_hdrc_mmio_write32(void*context,volatile void*address,uint32_t value);
extern int ci_hdrc_msm_parse_resources(device*dev,ci_hdrc*ci);
extern int ci_hdrc_msm_reset_config(ci_hdrc*ci);
extern int ci_hdrc_map(ci_hdrc*ci);
extern int ci_ulpi_register(ci_hdrc*ci);
extern int ci_ulpi_read(ci_hdrc*ci,uint8_t address);
extern int ci_ulpi_write(ci_hdrc*ci,uint8_t address,uint8_t value);
extern int ci_ulpi_wait(ci_hdrc*ci,uint32_t mask);
extern int ci_hw_phymode_ulpi(ci_hdrc*ci);
extern int ci_hdrc_msm_por_reset(reset_controller*controller,uint32_t id);
extern int ci_hdrc_msm_ahb_config(ci_hdrc*ci);
extern int ci_gadget_register(device*dev,ci_hdrc*ci);
extern int ci_gadget_unregister(device*dev,ci_hdrc*ci);

extern int ci_host_probe(device*dev,ci_hdrc*ci);
extern int ci_host_remove(device*dev,ci_hdrc*ci);
extern int ci_host_start(ci_hdrc*ci);
extern int ci_host_stop(ci_hdrc*ci);
extern int ci_host_vbus(ci_hdrc*ci,bool on);
extern int ci_host_phy_prepare(ci_hdrc*ci);
extern int ci_host_phy_power_on(ci_hdrc*ci);
extern int ci_host_phy_set_mode(ci_hdrc*ci,phy_mode mode);
extern void ci_host_phy_stop(ci_hdrc*ci);

extern int ci_role_initial(device*dev,usb_role*role,bool*dynamic,bool*legacy);
extern void ci_role_init(ci_role*r,device*dev,void*context,const ci_role_ops*ops);
extern int ci_role_apply(ci_role*r,usb_role role);
extern usb_role ci_role_active(ci_role*r);
extern int ci_role_attach_connector(ci_role*r);
extern int ci_role_follow_connector(ci_role*r);
extern int ci_role_poll(ci_role*r);
extern int ci_role_retry_phy(ci_role*r);
extern size_t ci_role_retry_phy_all(void);
extern int ci_role_start_monitor(ci_role*r);
extern int ci_role_stop_monitor(ci_role*r);
extern int ci_role_register_provider(ci_role*r);
extern void ci_role_unregister_provider(ci_role*r);
extern int ci_role_shutdown(ci_role*r);
extern int ci_role_probe(device*dev,ci_hdrc*ci);
extern int ci_role_remove(device*dev,ci_hdrc*ci);

#endif
