/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_USB_TYPEC_QCOM_PMIC_TYPEC_H
#define KERNEL_DRIVERS_USB_TYPEC_QCOM_PMIC_TYPEC_H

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
#include<kernel/core/irq.h>
#include<kernel/soc/spmi.h>
#include<kernel/power/regulator.h>
#include<kernel/usb/tcpm.h>

#define TYPEC_SNK_STATUS                 0x06U
#define TYPEC_SNK_DAM_500MA              BIT(6)
#define TYPEC_SNK_DAM_1500MA             BIT(5)
#define TYPEC_SNK_DAM_3000MA             BIT(4)
#define TYPEC_SNK_RP_STD                 BIT(3)
#define TYPEC_SNK_RP_1P5                 BIT(2)
#define TYPEC_SNK_RP_3P0                 BIT(1)
#define TYPEC_SNK_RP_SHORT               BIT(0)
#define TYPEC_SRC_STATUS                 0x08U
#define TYPEC_SRC_DEBUG_ACCESS           BIT(4)
#define TYPEC_SRC_RD_OPEN                BIT(3)
#define TYPEC_SRC_RD_RA_VCONN            BIT(2)
#define TYPEC_SRC_RA_OPEN                BIT(1)
#define TYPEC_SRC_AUDIO_RA_RA            BIT(0)
#define TYPEC_SM_STATUS                  0x0aU
#define TYPEC_SM_VSAFE5V                 BIT(5)
#define TYPEC_SM_VSAFE0V                 BIT(6)
#define TYPEC_MISC_STATUS                0x0bU
#define TYPEC_SNK_SRC_MODE               BIT(6)
#define TYPEC_VBUS_DETECT                BIT(5)
#define TYPEC_CC_ORIENTATION             BIT(1)
#define TYPEC_CC_ATTACHED                BIT(0)
#define TYPEC_MODE_CFG                   0x44U
#define TYPEC_TRY_SNK                    BIT(4)
#define TYPEC_TRY_SRC                    BIT(3)
#define TYPEC_SRC_ONLY                   BIT(2)
#define TYPEC_SNK_ONLY                   BIT(1)
#define TYPEC_DISABLE                    BIT(0)
#define TYPEC_VCONN_CONTROL              0x46U
#define TYPEC_VCONN_ORIENTATION          BIT(2)
#define TYPEC_VCONN_VALUE                BIT(1)
#define TYPEC_VCONN_SOURCE               BIT(0)
#define TYPEC_EXIT_STATE_CFG             0x50U
#define TYPEC_SRC_UPPER_REF              BIT(2)
#define TYPEC_EXIT_SNK_TPD               BIT(1)
#define TYPEC_CURRSRC_CFG                0x52U
#define TYPEC_RP_3P0                     BIT(1)
#define TYPEC_RP_1P5                     BIT(0)
#define TYPEC_RP_DEF                     0U
#define TYPEC_RP_MASK                    (BIT(1)|BIT(0))
#define TYPEC_INTERRUPT_CFG1             0x5eU
#define TYPEC_INTERRUPT_CFG2             0x60U
#define TYPEC_INTERRUPT_CFG1_MASK        0xffU
#define TYPEC_INTERRUPT_CFG2_MASK        (BIT(4)|BIT(1)|BIT(0))

#define PDPHY_MSG_CONFIG                 0x40U
#define PDPHY_MSG_DATA_ROLE              BIT(3)
#define PDPHY_MSG_POWER_ROLE             BIT(2)
#define PDPHY_MSG_REV_MASK               (BIT(1)|BIT(0))
#define PDPHY_TX_SIZE                    0x42U
#define PDPHY_TX_CONTROL                 0x44U
#define PDPHY_TX_RETRY(n)                (((n)&3U)<<5)
#define PDPHY_TX_FRAME(n)                (((n)&7U)<<2)
#define PDPHY_TX_SIGNAL                  BIT(1)
#define PDPHY_TX_MESSAGE                 BIT(0)
#define PDPHY_ENABLE_CONTROL             0x46U
#define PDPHY_ENABLE                     BIT(0)
#define PDPHY_RX_SIZE                    0x48U
#define PDPHY_RX_STATUS                  0x4aU
#define PDPHY_RX_FRAME_MASK              7U
#define PDPHY_RX_ACK                     0x4bU
#define PDPHY_RX_BUFFER_TOKEN            BIT(0)
#define PDPHY_FRAME_FILTER               0x4cU
#define PDPHY_FILTER_HARD_RESET          BIT(5)
#define PDPHY_FILTER_SOP                 BIT(0)
#define PDPHY_BIST_MODE                  0x4eU
#define PDPHY_BIST_ENABLE                BIT(7)
#define PDPHY_BIST_TEST_DATA             0x08U
#define PDPHY_TX_HEADER                  0x60U
#define PDPHY_TX_DATA                    0x62U
#define PDPHY_RX_BUFFER                  0x80U

#define PMIC_TYPEC_VSAFE_TRIES           2500U
#define PMIC_TYPEC_MAX_IRQS              16U

typedef enum pmic_typec_irq_slot{
	PMIC_TYPEC_OR_RID,
	PMIC_TYPEC_VPD,
	PMIC_TYPEC_CC_STATE,
	PMIC_TYPEC_VCONN_OC,
	PMIC_TYPEC_VBUS,
	PMIC_TYPEC_ATTACH_DETACH,
	PMIC_TYPEC_LEGACY_CABLE,
	PMIC_TYPEC_TRY_SNK_SRC,
	PMIC_PDPHY_SIG_TX,
	PMIC_PDPHY_SIG_RX,
	PMIC_PDPHY_MSG_TX,
	PMIC_PDPHY_MSG_RX,
	PMIC_PDPHY_MSG_TX_FAIL,
	PMIC_PDPHY_MSG_TX_DISCARD,
	PMIC_PDPHY_MSG_RX_DISCARD,
	PMIC_PDPHY_FR_SWAP,
}pmic_typec_irq_slot;

typedef struct qcom_pmic_typec_variant{
	bool pdphy;
}qcom_pmic_typec_variant;

typedef struct qcom_pmic_typec{
	device*dev;
	spmi_device spmi;
	const qcom_pmic_typec_variant*variant;
	of_node connector;
	tcpc_dev tcpc;
	tcpm_port*port;
	regulator*vbus;
	regulator*vdd_pdphy;
	completion irq_event;
	task*irq_worker;
	mutex lock;
	uint16_t port_base;
	uint16_t pdphy_base;
	unsigned irqs[PMIC_TYPEC_MAX_IRQS];
	bool irq_registered[PMIC_TYPEC_MAX_IRQS];
	unsigned nr_irqs;
	uint32_t pending_irqs;
	bool worker_started;
	bool stopping;
	bool hw_touched;
	bool vbus_enabled;
	bool vdd_pdphy_enabled;
	bool pd_rx_enabled;
	bool try_source;
}qcom_pmic_typec;

extern const char*const pmic_typec_irq_names[PMIC_TYPEC_MAX_IRQS];
extern int pmic_typec_read(qcom_pmic_typec*tc,uint16_t base,unsigned offset,void*buffer,size_t length);
extern int pmic_typec_write(qcom_pmic_typec*tc,uint16_t base,unsigned offset,const void*buffer,size_t length);
extern int pmic_typec_read8(qcom_pmic_typec*tc,uint16_t base,unsigned offset,uint8_t*value);
extern int pmic_typec_write8(qcom_pmic_typec*tc,uint16_t base,unsigned offset,uint8_t value);
extern int pmic_typec_update(qcom_pmic_typec*tc,uint16_t base,unsigned offset,uint8_t mask,uint8_t value);
extern int pmic_typec_get_vbus(tcpc_dev*tcpc);
extern int pmic_typec_set_vbus(tcpc_dev*tcpc,bool on,bool charge);
extern int pmic_typec_get_cc(tcpc_dev*tcpc,typec_cc_status*cc1,typec_cc_status*cc2);
extern int pmic_typec_change_mode_locked(qcom_pmic_typec*tc,uint8_t mode);
extern int pmic_typec_set_cc(tcpc_dev*tcpc,typec_cc_status cc);
extern int pmic_typec_set_polarity(tcpc_dev*tcpc,typec_cc_polarity polarity);
extern int pmic_typec_set_vconn(tcpc_dev*tcpc,bool on);
extern int pmic_typec_start_toggling(tcpc_dev*tcpc,typec_port_type type,typec_cc_status rp);
extern int pmic_typec_try_role(tcpc_dev*tcpc,typec_role role);
extern int pmic_pdphy_reset_on_locked(qcom_pmic_typec*tc);
extern int pmic_pdphy_reset_locked(qcom_pmic_typec*tc);
extern int pmic_pdphy_set_pd_rx(tcpc_dev*tcpc,bool on);
extern int pmic_pdphy_set_roles(tcpc_dev*tcpc,bool attached,typec_role power,typec_data_role data);

#endif
