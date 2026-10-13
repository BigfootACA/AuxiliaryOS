/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_USB_TYPEC_FUSB302_FUSB302_H
#define KERNEL_DRIVERS_USB_TYPEC_FUSB302_FUSB302_H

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
#include<kernel/core/irq.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/regulator.h>
#include<kernel/usb/tcpm.h>

#define FUSB_REG_DEVICE_ID              0x01U
#define FUSB_REG_SWITCHES0              0x02U
#define FUSB_SW0_CC2_PU                 BIT(7)
#define FUSB_SW0_CC1_PU                 BIT(6)
#define FUSB_SW0_VCONN_CC2              BIT(5)
#define FUSB_SW0_VCONN_CC1              BIT(4)
#define FUSB_SW0_MEAS_CC2               BIT(3)
#define FUSB_SW0_MEAS_CC1               BIT(2)
#define FUSB_SW0_CC2_PD                 BIT(1)
#define FUSB_SW0_CC1_PD                 BIT(0)
#define FUSB_REG_SWITCHES1              0x03U
#define FUSB_SW1_POWERROLE              BIT(7)
#define FUSB_SW1_SPECREV_MASK           (BIT(6)|BIT(5))
#define FUSB_SW1_SPECREV_20             BIT(5)
#define FUSB_SW1_SPECREV_30             BIT(6)
#define FUSB_SW1_DATAROLE               BIT(4)
#define FUSB_SW1_AUTO_GCRC              BIT(2)
#define FUSB_SW1_TXCC2                  BIT(1)
#define FUSB_SW1_TXCC1                  BIT(0)
#define FUSB_REG_MEASURE                0x04U
#define FUSB_REG_CONTROL0               0x06U
#define FUSB_CTL0_TX_FLUSH              BIT(6)
#define FUSB_CTL0_INT_MASK              BIT(5)
#define FUSB_CTL0_HOST_CUR_MASK         (BIT(3)|BIT(2))
#define FUSB_CTL0_HOST_CUR_HIGH         (BIT(3)|BIT(2))
#define FUSB_CTL0_HOST_CUR_MED          BIT(3)
#define FUSB_CTL0_HOST_CUR_DEF          BIT(2)
#define FUSB_REG_CONTROL1               0x07U
#define FUSB_CTL1_BIST_MODE2            BIT(4)
#define FUSB_CTL1_RX_FLUSH              BIT(2)
#define FUSB_REG_CONTROL2               0x08U
#define FUSB_CTL2_MODE_MASK             (BIT(2)|BIT(1))
#define FUSB_CTL2_MODE_DFP              (BIT(2)|BIT(1))
#define FUSB_CTL2_MODE_UFP              BIT(2)
#define FUSB_CTL2_MODE_DRP              BIT(1)
#define FUSB_CTL2_TOGGLE                BIT(0)
#define FUSB_REG_CONTROL3               0x09U
#define FUSB_CTL3_SEND_HARDRESET        BIT(6)
#define FUSB_CTL3_BIST_TMODE            BIT(5)
#define FUSB_CTL3_N_RETRIES_MASK        (BIT(2)|BIT(1))
#define FUSB_CTL3_N_RETRIES_3           (BIT(2)|BIT(1))
#define FUSB_CTL3_N_RETRIES_2           BIT(2)
#define FUSB_CTL3_AUTO_RETRY            BIT(0)
#define FUSB_REG_MASK                   0x0aU
#define FUSB_MASK_VBUSOK                BIT(7)
#define FUSB_MASK_COMP_CHNG             BIT(5)
#define FUSB_MASK_COLLISION             BIT(1)
#define FUSB_MASK_BC_LVL                BIT(0)
#define FUSB_REG_POWER                  0x0bU
#define FUSB_POWER_ALL                  0x0fU
#define FUSB_REG_RESET                  0x0cU
#define FUSB_RESET_PD                   BIT(1)
#define FUSB_RESET_SW                   BIT(0)
#define FUSB_REG_MASKA                  0x0eU
#define FUSB_MASKA_TOGDONE              BIT(6)
#define FUSB_MASKA_SOFTFAIL             BIT(5)
#define FUSB_MASKA_RETRYFAIL            BIT(4)
#define FUSB_MASKA_HARDSENT             BIT(3)
#define FUSB_MASKA_TX_SUCCESS           BIT(2)
#define FUSB_MASKA_SOFTRESET            BIT(1)
#define FUSB_MASKA_HARDRESET            BIT(0)
#define FUSB_REG_MASKB                  0x0fU
#define FUSB_MASKB_GCRCSENT             BIT(0)
#define FUSB_REG_STATUS1A               0x3dU
#define FUSB_TOGSS_SHIFT                3U
#define FUSB_TOGSS_MASK                 7U
#define FUSB_TOGSS_SRC1                 1U
#define FUSB_TOGSS_SRC2                 2U
#define FUSB_TOGSS_SNK1                 5U
#define FUSB_TOGSS_SNK2                 6U
#define FUSB_TOGSS_AUDIO                7U
#define FUSB_REG_INTERRUPTA             0x3eU
#define FUSB_INTA_TOGDONE               BIT(6)
#define FUSB_INTA_SOFTFAIL              BIT(5)
#define FUSB_INTA_RETRYFAIL             BIT(4)
#define FUSB_INTA_HARDSENT              BIT(3)
#define FUSB_INTA_TX_SUCCESS            BIT(2)
#define FUSB_INTA_SOFTRESET             BIT(1)
#define FUSB_INTA_HARDRESET             BIT(0)
#define FUSB_REG_INTERRUPTB             0x3fU
#define FUSB_INTB_GCRCSENT              BIT(0)
#define FUSB_REG_STATUS0                0x40U
#define FUSB_STATUS0_VBUSOK             BIT(7)
#define FUSB_STATUS0_ACTIVITY           BIT(6)
#define FUSB_STATUS0_COMP               BIT(5)
#define FUSB_STATUS0_BC_LVL_MASK        3U
#define FUSB_REG_STATUS1                0x41U
#define FUSB_STATUS1_RX_EMPTY           BIT(5)
#define FUSB_REG_INTERRUPT              0x42U
#define FUSB_INT_VBUSOK                 BIT(7)
#define FUSB_INT_COMP_CHNG              BIT(5)
#define FUSB_INT_COLLISION              BIT(1)
#define FUSB_INT_BC_LVL                 BIT(0)
#define FUSB_REG_FIFO                   0x43U

#define FUSB_TOKEN_TXON                 0xa1U
#define FUSB_TOKEN_SYNC1                0x12U
#define FUSB_TOKEN_SYNC2                0x13U
#define FUSB_TOKEN_PACKSYM              0x80U
#define FUSB_TOKEN_JAMCRC               0xffU
#define FUSB_TOKEN_EOP                  0x14U
#define FUSB_TOKEN_TXOFF                0xfeU
#define FUSB_BC_DEBOUNCE_MS             30U

typedef enum fusb_toggle_mode{
	FUSB_TOGGLE_OFF,
	FUSB_TOGGLE_DRP,
	FUSB_TOGGLE_SINK,
	FUSB_TOGGLE_SOURCE,
}fusb_toggle_mode;

typedef enum fusb_source_current{
	FUSB_SOURCE_DEFAULT,
	FUSB_SOURCE_1A5,
	FUSB_SOURCE_3A0,
}fusb_source_current;

typedef struct fusb302_data{
	i2c_client*client;
	device dev;
	of_node connector;
	tcpc_dev tcpc;
	tcpm_port*port;
	regulator*vbus;
	gpio_desc*int_gpio;
	task*irq_worker;
	completion irq_event;
	mutex lock;
	unsigned irq;
	irq_type irq_type;
	fusb_toggle_mode toggling;
	fusb_source_current source_current;
	typec_cc_status cc1;
	typec_cc_status cc2;
	typec_cc_status pull;
	typec_cc_polarity polarity;
	bool irq_registered;
	bool worker_started;
	bool stopping;
	bool irq_pending;
	bool hw_touched;
	bool vbus_on;
	bool charge_on;
	bool vbus_present;
	bool vconn_on;
	bool pd_rx_on;
	bool intr_toggle;
	bool intr_bc;
	bool intr_comp;
	bool force_vbus_toggle;
}fusb302_data;

extern const uint8_t fusb_ra_mdac[3];
extern const uint8_t fusb_rd_mdac[3];
extern bool fusb_prop_present(const of_node*node,const char*name);
extern int fusb_read(fusb302_data*fusb,uint8_t reg,uint8_t*value);
extern int fusb_write(fusb302_data*fusb,uint8_t reg,uint8_t value);
extern int fusb_block_write(fusb302_data*fusb,uint8_t reg,const uint8_t*data,size_t length);
extern int fusb_block_read(fusb302_data*fusb,uint8_t reg,uint8_t*data,size_t length);
extern int fusb_update(fusb302_data*fusb,uint8_t reg,uint8_t mask,uint8_t value);
extern int fusb_set_bits(fusb302_data*fusb,uint8_t reg,uint8_t bits);
extern int fusb_clear_bits(fusb302_data*fusb,uint8_t reg,uint8_t bits);
extern int fusb_set_source_current(fusb302_data*fusb,fusb_source_current current);
extern fusb_source_current fusb_cc_current(typec_cc_status cc);
extern typec_cc_status fusb_current_cc(fusb_source_current current);
extern int fusb_set_toggling_locked(fusb302_data*fusb,fusb_toggle_mode mode);
extern int fusb_set_polarity_pull_locked(fusb302_data*fusb,typec_cc_polarity polarity,bool pull_up,bool pull_down);
extern int fusb_tcpc_init(tcpc_dev*tcpc);
extern int fusb_tcpc_get_vbus(tcpc_dev*tcpc);
extern int fusb_tcpc_get_cc(tcpc_dev*tcpc,typec_cc_status*cc1,typec_cc_status*cc2);
extern int fusb_tcpc_set_cc(tcpc_dev*tcpc,typec_cc_status cc);
extern int fusb_tcpc_set_polarity(tcpc_dev*tcpc,typec_cc_polarity polarity);
extern int fusb_tcpc_set_vconn(tcpc_dev*tcpc,bool on);
extern int fusb_tcpc_set_vbus(tcpc_dev*tcpc,bool on,bool charge);
extern int fusb_pd_interrupts_locked(fusb302_data*fusb,bool on);
extern int fusb_tcpc_set_pd_rx(tcpc_dev*tcpc,bool on);
extern int fusb_tcpc_set_roles(tcpc_dev*tcpc,bool attached,typec_role power,typec_data_role data);
extern int fusb_tcpc_start_toggling(tcpc_dev*tcpc,typec_port_type type,typec_cc_status rp);
extern int fusb_tcpc_try_role(tcpc_dev*tcpc,typec_role role);
extern int fusb_tcpc_pd_transmit(tcpc_dev*tcpc,tcpm_transmit_type type,const pd_message*message,unsigned revision);
extern bool fusb_irq(unsigned irq,void*argument);
extern int fusb_irq_worker(void*argument);

#endif
