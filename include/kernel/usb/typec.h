/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * USB Type-C orientation switch and mode mux framework.
 */

#ifndef _KERNEL_TYPEC_H
#define _KERNEL_TYPEC_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/of.h>

#ifdef __cplusplus
extern "C"{
#endif

struct device;
typedef struct typec_switch typec_switch;
typedef struct typec_switch_dev typec_switch_dev;
typedef struct typec_switch_desc typec_switch_desc;
typedef struct typec_mux typec_mux;
typedef struct typec_mux_dev typec_mux_dev;
typedef struct typec_mux_desc typec_mux_desc;
typedef struct typec_mux_state typec_mux_state;
typedef struct typec_retimer typec_retimer;
typedef struct typec_retimer_dev typec_retimer_dev;
typedef struct typec_retimer_desc typec_retimer_desc;
typedef struct typec_mux_state typec_retimer_state;
typedef struct typec_displayport_data typec_displayport_data;
typedef struct typec_dp_mode typec_dp_mode;
typedef struct typec_thunderbolt_data typec_thunderbolt_data;
typedef struct typec_enter_usb_data typec_enter_usb_data;

typedef enum typec_orientation{
	TYPEC_ORIENTATION_NONE,
	TYPEC_ORIENTATION_NORMAL,
	TYPEC_ORIENTATION_REVERSE,
}typec_orientation;

enum typec_state{
	TYPEC_STATE_SAFE,
	TYPEC_STATE_USB,
	TYPEC_STATE_MODAL,
	TYPEC_DP_STATE_A=TYPEC_STATE_MODAL,
	TYPEC_DP_STATE_B,
	TYPEC_DP_STATE_C,
	TYPEC_DP_STATE_D,
	TYPEC_DP_STATE_E,
	TYPEC_DP_STATE_F,
	TYPEC_MODE_USB4,
};

#define USB_TYPEC_DP_SID 0xff01U
#define USB_TYPEC_DP_MODE 1U
#define USB_TYPEC_TBT_SID 0x8087U
#define TYPEC_TBT_MODE TYPEC_STATE_MODAL

#define DP_STATUS_ENABLED   BIT(3)
#define DP_STATUS_HPD_STATE BIT(7)
#define DP_STATUS_IRQ_HPD   BIT(8)
#define DP_CONF_SET_PIN_ASSIGN(assignment) ((uint32_t)(assignment)<<8)

#define TBT_MODE                         BIT(0)
#define TBT_ADAPTER_TBT3                 1U
#define TBT_CABLE_USB3_PASSIVE           2U
#define TBT_CABLE_10_AND_20GBPS          3U
#define TBT_CABLE_ACTIVE_PASSIVE         BIT(25)
#define TBT_SET_ADAPTER(adapter)         (((uint32_t)(adapter)&1U)<<16)
#define TBT_SET_CABLE_SPEED(speed)       (((uint32_t)(speed)&7U)<<16)
#define TBT_SET_CABLE_ROUNDED(rounded)   (((uint32_t)(rounded)&3U)<<19)
#define TBT_ENTER_MODE_CABLE_SPEED(speed) TBT_SET_CABLE_SPEED(speed)

#define EUDO_USB_MODE_USB4        2U
#define EUDO_CABLE_SPEED_USB4_GEN2 2U
#define EUDO_CABLE_SPEED_USB4_GEN3 3U
#define EUDO_SET_USB_MODE(mode)    (((uint32_t)(mode)&7U)<<28)
#define EUDO_SET_CABLE_SPEED(speed) (((uint32_t)(speed)&7U)<<21)
#define EUDO_SET_CABLE_TYPE(type)  (((uint32_t)(type)&3U)<<19)

struct typec_displayport_data{
	uint32_t status;
	uint32_t conf;
};

struct typec_dp_mode {
	unsigned int lanes;
	uint8_t pin_assignment;
	bool active;
	bool usb3;
	bool hpd;
	bool irq;
};

struct typec_thunderbolt_data{
	uint32_t device_mode;
	uint32_t cable_mode;
	uint32_t enter_vdo;
};

struct typec_enter_usb_data{
	uint32_t eudo;
	bool active_link_training;
};

struct typec_mux_state{
	uint16_t svid;
	unsigned long mode;
	void*data;
};

typedef int(*typec_switch_set_fn)(typec_switch_dev*sw,typec_orientation orientation);
typedef int(*typec_switch_set_port_fn)(typec_switch_dev*sw,bool connected,typec_orientation orientation);
typedef int(*typec_mux_set_fn)(typec_mux_dev*mux,const typec_mux_state*state);
typedef int(*typec_retimer_set_fn)(typec_retimer_dev*retimer,const typec_retimer_state*state);

struct typec_switch_desc{
	const char*name;
	const of_node*of_node;
	typec_switch_set_fn set;
	typec_switch_set_port_fn set_port;
	void*driver_data;
};

struct typec_mux_desc{
	const char*name;
	const of_node*of_node;
	typec_mux_set_fn set;
	void*driver_data;
};

struct typec_retimer_desc{
	const char*name;
	const of_node*of_node;
	typec_retimer_set_fn set;
	void*driver_data;
};

extern typec_switch_dev*typec_switch_register(struct device*provider,const typec_switch_desc*desc);
extern void typec_switch_unregister(typec_switch_dev*sw);
extern typec_switch*typec_switch_get(struct device*consumer);
extern typec_switch*typec_switch_get_node(const of_node*consumer);
extern typec_switch*typec_switch_get_provider(const of_node*provider);
extern void typec_switch_put(typec_switch*sw);
extern int typec_switch_set(typec_switch*sw,typec_orientation orientation);
extern int typec_switch_set_port(typec_switch*sw,bool connected,typec_orientation orientation);
extern void typec_switch_set_drvdata(typec_switch_dev*sw,void*data);
extern void*typec_switch_get_drvdata(typec_switch_dev*sw);

extern typec_mux_dev*typec_mux_register(struct device*provider,const typec_mux_desc*desc);
extern void typec_mux_unregister(typec_mux_dev*mux);
extern typec_mux*typec_mux_get(struct device*consumer);
extern typec_mux*typec_mux_get_node(const of_node*consumer);
extern void typec_mux_put(typec_mux*mux);
extern int typec_mux_set(typec_mux*mux,const typec_mux_state*state);
extern void typec_mux_set_drvdata(typec_mux_dev*mux,void*data);
extern void*typec_mux_get_drvdata(typec_mux_dev*mux);

extern typec_retimer_dev*typec_retimer_register(struct device*provider,const typec_retimer_desc*desc);
extern void typec_retimer_unregister(typec_retimer_dev*retimer);
extern typec_retimer*typec_retimer_get(struct device*consumer);
extern typec_retimer*typec_retimer_get_node(const of_node*consumer);
extern void typec_retimer_put(typec_retimer*retimer);
extern int typec_retimer_set(typec_retimer*retimer,const typec_retimer_state*state);
extern void typec_retimer_set_drvdata(typec_retimer_dev*retimer,void*data);
extern void*typec_retimer_get_drvdata(typec_retimer_dev*retimer);

extern const char*typec_orientation_string(typec_orientation orientation);
/* Copies any DP data; the caller retains ownership of state->data. */
extern int typec_dp_mode_decode(const typec_mux_state *state,
				typec_dp_mode *mode);

#ifdef __cplusplus
}
#endif
#endif
