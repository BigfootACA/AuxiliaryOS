/* SPDX-License-Identifier: GPL-2.0-or-later */
/* USB Power Delivery wire definitions shared by TCPM and TCPC drivers. */

#ifndef _KERNEL_USB_PD_H
#define _KERNEL_USB_PD_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>

#define PD_MAX_PAYLOAD 7U
#define PDO_MAX_OBJECTS 7U

typedef enum pd_ctrl_msg_type{
	PD_CTRL_GOOD_CRC=1,
	PD_CTRL_GOTO_MIN=2,
	PD_CTRL_ACCEPT=3,
	PD_CTRL_REJECT=4,
	PD_CTRL_PING=5,
	PD_CTRL_PS_RDY=6,
	PD_CTRL_GET_SOURCE_CAP=7,
	PD_CTRL_GET_SINK_CAP=8,
	PD_CTRL_DR_SWAP=9,
	PD_CTRL_PR_SWAP=10,
	PD_CTRL_VCONN_SWAP=11,
	PD_CTRL_WAIT=12,
	PD_CTRL_SOFT_RESET=13,
	PD_CTRL_NOT_SUPP=16,
	PD_CTRL_GET_SOURCE_CAP_EXT=17,
	PD_CTRL_GET_STATUS=18,
	PD_CTRL_FR_SWAP=19,
	PD_CTRL_GET_PPS_STATUS=20,
	PD_CTRL_GET_COUNTRY_CODES=21,
	PD_CTRL_GET_SINK_CAP_EXT=22,
	PD_CTRL_GET_REVISION=24,
}pd_ctrl_msg_type;

typedef enum pd_data_msg_type{
	PD_DATA_SOURCE_CAP=1,
	PD_DATA_REQUEST=2,
	PD_DATA_BIST=3,
	PD_DATA_SINK_CAP=4,
	PD_DATA_BATT_STATUS=5,
	PD_DATA_ALERT=6,
	PD_DATA_GET_COUNTRY_INFO=7,
	PD_DATA_ENTER_USB=8,
	PD_DATA_REVISION=12,
	PD_DATA_VENDOR_DEF=15,
}pd_data_msg_type;

#define PD_REV10 0U
#define PD_REV20 1U
#define PD_REV30 2U
#define PD_MAX_REV PD_REV30

#define PD_HEADER_EXT_HDR       BIT(15)
#define PD_HEADER_CNT_SHIFT     12U
#define PD_HEADER_CNT_MASK      0x7U
#define PD_HEADER_ID_SHIFT      9U
#define PD_HEADER_ID_MASK       0x7U
#define PD_HEADER_PWR_ROLE      BIT(8)
#define PD_HEADER_REV_SHIFT     6U
#define PD_HEADER_REV_MASK      0x3U
#define PD_HEADER_DATA_ROLE     BIT(5)
#define PD_HEADER_TYPE_MASK     0x1fU

#define PD_HEADER(type,pwr,data,rev,id,cnt,ext) (uint16_t)( \
	(((type)&PD_HEADER_TYPE_MASK))| \
	((pwr)?PD_HEADER_PWR_ROLE:0U)|((data)?PD_HEADER_DATA_ROLE:0U)| \
	(((rev)&PD_HEADER_REV_MASK)<<PD_HEADER_REV_SHIFT)| \
	(((id)&PD_HEADER_ID_MASK)<<PD_HEADER_ID_SHIFT)| \
	(((cnt)&PD_HEADER_CNT_MASK)<<PD_HEADER_CNT_SHIFT)| \
	((ext)?PD_HEADER_EXT_HDR:0U))

static inline uint16_t pd_le16(uint16_t value){
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static inline uint32_t pd_le32(uint32_t value){
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static inline unsigned pd_header_cnt(uint16_t header){
	return (header>>PD_HEADER_CNT_SHIFT)&PD_HEADER_CNT_MASK;
}
static inline unsigned pd_header_type(uint16_t header){
	return header&PD_HEADER_TYPE_MASK;
}
static inline unsigned pd_header_msgid(uint16_t header){
	return (header>>PD_HEADER_ID_SHIFT)&PD_HEADER_ID_MASK;
}
static inline unsigned pd_header_rev(uint16_t header){
	return (header>>PD_HEADER_REV_SHIFT)&PD_HEADER_REV_MASK;
}
static inline unsigned pd_header_cnt_le(uint16_t header){
	return pd_header_cnt(pd_le16(header));
}
static inline unsigned pd_header_type_le(uint16_t header){
	return pd_header_type(pd_le16(header));
}
static inline unsigned pd_header_msgid_le(uint16_t header){
	return pd_header_msgid(pd_le16(header));
}
static inline unsigned pd_header_rev_le(uint16_t header){
	return pd_header_rev(pd_le16(header));
}

typedef struct pd_message{
	uint16_t header;
	uint32_t payload[PD_MAX_PAYLOAD];
}__attribute__((packed))pd_message;

typedef enum pd_pdo_type{
	PDO_TYPE_FIXED,
	PDO_TYPE_BATT,
	PDO_TYPE_VAR,
	PDO_TYPE_APDO,
}pd_pdo_type;

typedef enum pd_apdo_type{
	APDO_TYPE_PPS,
	APDO_TYPE_EPR_AVS,
	APDO_TYPE_SPR_AVS,
}pd_apdo_type;

#define PDO_TYPE_SHIFT 30U
#define PDO_TYPE_MASK  3U
#define PDO_TYPE(t) ((uint32_t)(t)<<PDO_TYPE_SHIFT)
#define PDO_VOLT_MASK 0x3ffU
#define PDO_CURR_MASK 0x3ffU
#define PDO_PWR_MASK  0x3ffU

#define PDO_FIXED_DUAL_ROLE    BIT(29)
#define PDO_FIXED_SUSPEND      BIT(28)
#define PDO_FIXED_HIGHER_CAP   BIT(28)
#define PDO_FIXED_EXTPOWER     BIT(27)
#define PDO_FIXED_USB_COMM     BIT(26)
#define PDO_FIXED_DATA_SWAP    BIT(25)
#define PDO_FIXED_UNCHUNK_EXT  BIT(24)
#define PDO_FIXED_FRS_CURR_MASK (BIT(24)|BIT(23))
#define PDO_FIXED_VOLT_SHIFT 10U
#define PDO_FIXED_CURR_SHIFT 0U
#define PDO_FIXED(mv,ma,flags) (PDO_TYPE(PDO_TYPE_FIXED)|(flags)| \
	((((mv)/50U)&PDO_VOLT_MASK)<<PDO_FIXED_VOLT_SHIFT)| \
	((((ma)/10U)&PDO_CURR_MASK)<<PDO_FIXED_CURR_SHIFT))

#define PDO_BATT_MAX_VOLT_SHIFT 20U
#define PDO_BATT_MIN_VOLT_SHIFT 10U
#define PDO_BATT_MAX_PWR_SHIFT  0U
#define PDO_BATT(min_mv,max_mv,max_mw) (PDO_TYPE(PDO_TYPE_BATT)| \
	((((max_mv)/50U)&PDO_VOLT_MASK)<<PDO_BATT_MAX_VOLT_SHIFT)| \
	((((min_mv)/50U)&PDO_VOLT_MASK)<<PDO_BATT_MIN_VOLT_SHIFT)| \
	((((max_mw)/250U)&PDO_PWR_MASK)<<PDO_BATT_MAX_PWR_SHIFT))

#define PDO_VAR_MAX_VOLT_SHIFT 20U
#define PDO_VAR_MIN_VOLT_SHIFT 10U
#define PDO_VAR_MAX_CURR_SHIFT 0U
#define PDO_VAR(min_mv,max_mv,max_ma) (PDO_TYPE(PDO_TYPE_VAR)| \
	((((max_mv)/50U)&PDO_VOLT_MASK)<<PDO_VAR_MAX_VOLT_SHIFT)| \
	((((min_mv)/50U)&PDO_VOLT_MASK)<<PDO_VAR_MIN_VOLT_SHIFT)| \
	((((max_ma)/10U)&PDO_CURR_MASK)<<PDO_VAR_MAX_CURR_SHIFT))

#define PDO_APDO_TYPE_SHIFT 28U
#define PDO_APDO_TYPE_MASK 3U
#define PDO_PPS_APDO_MAX_VOLT_SHIFT 17U
#define PDO_PPS_APDO_MIN_VOLT_SHIFT 8U
#define PDO_PPS_APDO_MAX_CURR_SHIFT 0U
#define PDO_PPS_APDO_VOLT_MASK 0xffU
#define PDO_PPS_APDO_CURR_MASK 0x7fU
#define PDO_PPS_APDO(min_mv,max_mv,max_ma) (PDO_TYPE(PDO_TYPE_APDO)| \
	((((min_mv)/100U)&PDO_PPS_APDO_VOLT_MASK)<<PDO_PPS_APDO_MIN_VOLT_SHIFT)| \
	((((max_mv)/100U)&PDO_PPS_APDO_VOLT_MASK)<<PDO_PPS_APDO_MAX_VOLT_SHIFT)| \
	((((max_ma)/50U)&PDO_PPS_APDO_CURR_MASK)<<PDO_PPS_APDO_MAX_CURR_SHIFT))

static inline pd_pdo_type pdo_type(uint32_t pdo){
	return (pd_pdo_type)((pdo>>PDO_TYPE_SHIFT)&PDO_TYPE_MASK);
}
static inline pd_apdo_type pdo_apdo_type(uint32_t pdo){
	return (pd_apdo_type)((pdo>>PDO_APDO_TYPE_SHIFT)&PDO_APDO_TYPE_MASK);
}
static inline unsigned pdo_fixed_voltage(uint32_t pdo){
	return ((pdo>>PDO_FIXED_VOLT_SHIFT)&PDO_VOLT_MASK)*50U;
}
static inline unsigned pdo_fixed_current(uint32_t pdo){
	return ((pdo>>PDO_FIXED_CURR_SHIFT)&PDO_CURR_MASK)*10U;
}
static inline unsigned pdo_min_voltage(uint32_t pdo){
	return ((pdo>>PDO_VAR_MIN_VOLT_SHIFT)&PDO_VOLT_MASK)*50U;
}
static inline unsigned pdo_max_voltage(uint32_t pdo){
	return ((pdo>>PDO_VAR_MAX_VOLT_SHIFT)&PDO_VOLT_MASK)*50U;
}
static inline unsigned pdo_max_current(uint32_t pdo){
	return ((pdo>>PDO_VAR_MAX_CURR_SHIFT)&PDO_CURR_MASK)*10U;
}
static inline unsigned pdo_max_power(uint32_t pdo){
	return ((pdo>>PDO_BATT_MAX_PWR_SHIFT)&PDO_PWR_MASK)*250U;
}
static inline unsigned pdo_pps_apdo_min_voltage(uint32_t pdo){
	return ((pdo>>PDO_PPS_APDO_MIN_VOLT_SHIFT)&PDO_PPS_APDO_VOLT_MASK)*100U;
}
static inline unsigned pdo_pps_apdo_max_voltage(uint32_t pdo){
	return ((pdo>>PDO_PPS_APDO_MAX_VOLT_SHIFT)&PDO_PPS_APDO_VOLT_MASK)*100U;
}
static inline unsigned pdo_pps_apdo_max_current(uint32_t pdo){
	return ((pdo>>PDO_PPS_APDO_MAX_CURR_SHIFT)&PDO_PPS_APDO_CURR_MASK)*50U;
}

#define RDO_OBJ_POS_SHIFT 28U
#define RDO_OBJ_POS_MASK 7U
#define RDO_GIVE_BACK    BIT(27)
#define RDO_CAP_MISMATCH BIT(26)
#define RDO_USB_COMM     BIT(25)
#define RDO_NO_SUSPEND   BIT(24)
#define RDO_OBJ(idx) (((uint32_t)(idx)&RDO_OBJ_POS_MASK)<<RDO_OBJ_POS_SHIFT)
#define RDO_FIXED(idx,op_ma,max_ma,flags) (RDO_OBJ(idx)|(flags)| \
	((((op_ma)/10U)&0x3ffU)<<10)|(((max_ma)/10U)&0x3ffU))
#define RDO_BATT(idx,op_mw,max_mw,flags) (RDO_OBJ(idx)|(flags)| \
	((((op_mw)/250U)&0x3ffU)<<10)|(((max_mw)/250U)&0x3ffU))
#define RDO_PROG(idx,out_mv,op_ma,flags) (RDO_OBJ(idx)|(flags)| \
	((((out_mv)/20U)&0x7ffU)<<9)|(((op_ma)/50U)&0x7fU))

static inline unsigned rdo_index(uint32_t rdo){
	return (rdo>>RDO_OBJ_POS_SHIFT)&RDO_OBJ_POS_MASK;
}
static inline unsigned rdo_op_current(uint32_t rdo){
	return ((rdo>>10)&0x3ffU)*10U;
}
static inline unsigned rdo_max_current(uint32_t rdo){
	return (rdo&0x3ffU)*10U;
}
static inline unsigned rdo_op_power(uint32_t rdo){
	return ((rdo>>10)&0x3ffU)*250U;
}
static inline unsigned rdo_max_power(uint32_t rdo){
	return (rdo&0x3ffU)*250U;
}
static inline unsigned rdo_prog_voltage(uint32_t rdo){
	return ((rdo>>9)&0x7ffU)*20U;
}
static inline unsigned rdo_prog_current(uint32_t rdo){
	return (rdo&0x7fU)*50U;
}

#define BDO_MODE_CARRIER2 (5U<<28)
#define BDO_MODE_TESTDATA (8U<<28)
#define BDO_MODE_MASK(mode) ((mode)&0xf0000000U)

#define PD_T_SEND_SOURCE_CAP 150U
#define PD_T_SENDER_RESPONSE 60U
#define PD_T_SINK_WAIT_CAP   310U
#define PD_T_PS_TRANSITION   500U
#define PD_T_SRC_TRANSITION  35U
#define PD_T_PS_HARD_RESET   30U
#define PD_T_SRC_RECOVER     760U
#define PD_T_SAFE_0V         650U
#define PD_T_VCONN_SOURCE_ON 100U
#define PD_T_ERROR_RECOVERY  100U
#define PD_T_BIST_CONT_MODE  50U
#define PD_T_NEWSRC          250U
#define PD_T_SWAP_SRC_START  20U
#define PD_T_DRP_TRY         100U
#define PD_T_DRP_TRYWAIT     600U
#define PD_T_CC_DEBOUNCE     200U
#define PD_T_PD_DEBOUNCE     20U
#define PD_N_HARD_RESET_COUNT 2U

#endif
