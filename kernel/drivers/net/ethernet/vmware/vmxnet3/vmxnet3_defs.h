/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUX_VMXNET3_DEFS_H
#define _AUX_VMXNET3_DEFS_H

#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define VMXNET3_VENDOR_ID 0x15adU
#define VMXNET3_DEVICE_ID 0x07b0U

#define VMXNET3_BAR0 0U
#define VMXNET3_BAR1 1U
#define VMXNET3_BAR0_SIZE 0x1000U
#define VMXNET3_BAR1_SIZE 0x1000U

/* BAR1 device registers. All vmxnet3 registers are 32 bits wide. */
#define VMXNET3_REG_VRRS 0x00U
#define VMXNET3_REG_UVRS 0x08U
#define VMXNET3_REG_DSAL 0x10U
#define VMXNET3_REG_DSAH 0x18U
#define VMXNET3_REG_CMD  0x20U
#define VMXNET3_REG_MACL 0x28U
#define VMXNET3_REG_MACH 0x30U
#define VMXNET3_REG_ICR  0x38U
#define VMXNET3_REG_ECR  0x40U

/* BAR0 passthrough registers for interrupt 0 and queue 0. */
#define VMXNET3_REG_IMR     0x000U
#define VMXNET3_REG_TXPROD  0x600U
#define VMXNET3_REG_RXPROD  0x800U
#define VMXNET3_REG_RXPROD2 0xa00U

#define VMXNET3_CMD_ACTIVATE_DEV      0xcafe0000U
#define VMXNET3_CMD_QUIESCE_DEV       0xcafe0001U
#define VMXNET3_CMD_RESET_DEV         0xcafe0002U
#define VMXNET3_CMD_UPDATE_RX_MODE    0xcafe0003U
#define VMXNET3_CMD_UPDATE_MAC_FILTERS 0xcafe0004U
#define VMXNET3_CMD_UPDATE_VLAN_FILTERS 0xcafe0005U
#define VMXNET3_CMD_GET_QUEUE_STATUS  0xf00d0000U
#define VMXNET3_CMD_GET_STATS         0xf00d0001U
#define VMXNET3_CMD_GET_LINK          0xf00d0002U
#define VMXNET3_CMD_GET_PERM_MAC_LO   0xf00d0003U
#define VMXNET3_CMD_GET_PERM_MAC_HI   0xf00d0004U

#define VMXNET3_REV1_MAGIC 0xbabefee1U
#define VMXNET3_DRIVER_VERSION 0x00010000U
#define VMXNET3_REVISION_1 BIT(0)
#define VMXNET3_UPT_VERSION_1 BIT(0)

#define VMXNET3_GOS_BITS_32 1U
#define VMXNET3_GOS_BITS_64 2U
#define VMXNET3_GOS_TYPE_LINUX 1U

#define VMXNET3_INIT_GEN 1U
#define VMXNET3_RING_SIZE 128U
#define VMXNET3_RX_COMP_RING_SIZE (VMXNET3_RING_SIZE*2U)
#define VMXNET3_BUFFER_SIZE 2048U
#define VMXNET3_TX_DATA_DESC_SIZE 128U
#define VMXNET3_MAX_FRAME_SIZE 2048U

#define VMXNET3_TXD_LEN_MASK 0x3fffU
#define VMXNET3_TXD_GEN BIT(14)
#define VMXNET3_TXD_EOP BIT(12)
#define VMXNET3_TXD_CQ BIT(13)

#define VMXNET3_RXD_LEN_MASK 0x3fffU
#define VMXNET3_RXD_BTYPE_BODY BIT(14)
#define VMXNET3_RXD_GEN BIT(31)

#define VMXNET3_TCD_INDEX_MASK 0x0fffU
#define VMXNET3_TCD_GEN BIT(31)

#define VMXNET3_RCD_INDEX_MASK 0x0fffU
#define VMXNET3_RCD_EOP BIT(14)
#define VMXNET3_RCD_SOP BIT(15)
#define VMXNET3_RCD_RQID_SHIFT 16U
#define VMXNET3_RCD_RQID_MASK 0x03ffU
#define VMXNET3_RCD_LEN_MASK 0x3fffU
#define VMXNET3_RCD_ERR BIT(14)
#define VMXNET3_RCD_GEN BIT(31)

#define VMXNET3_IC_DISABLE_ALL BIT(0)
#define VMXNET3_ECR_RQERR BIT(0)
#define VMXNET3_ECR_TQERR BIT(1)
#define VMXNET3_ECR_LINK BIT(2)
#define VMXNET3_ECR_DIC BIT(3)
#define VMXNET3_ECR_DEBUG BIT(4)

#define VMXNET3_RXM_UCAST 0x01U
#define VMXNET3_RXM_MCAST 0x02U
#define VMXNET3_RXM_BCAST 0x04U
#define VMXNET3_RXM_ALL_MULTI 0x08U
#define VMXNET3_RXM_PROMISC 0x10U

#define VMXNET3_MAX_INTRS 25U
#define VMXNET3_EXT_MAX_INTRS 65U
#define VMXNET3_VFT_SIZE 128U

typedef struct vmxnet3_tx_desc{
	uint64_t addr;
	uint32_t flags;
	uint32_t control;
}vmxnet3_tx_desc;

typedef struct vmxnet3_tx_comp_desc{
	uint32_t index;
	uint32_t reserved1;
	uint32_t reserved2;
	uint32_t flags;
}vmxnet3_tx_comp_desc;

typedef struct vmxnet3_rx_desc{
	uint64_t addr;
	uint32_t flags;
	uint32_t reserved;
}vmxnet3_rx_desc;

typedef struct vmxnet3_rx_comp_desc{
	uint32_t index;
	uint32_t rss_hash;
	uint32_t length;
	uint32_t flags;
}vmxnet3_rx_comp_desc;

typedef struct vmxnet3_driver_info{
	uint32_t version;
	uint32_t gos;
	uint32_t vmxnet3_rev_supported;
	uint32_t upt_version_supported;
}vmxnet3_driver_info;

typedef struct vmxnet3_misc_conf{
	vmxnet3_driver_info driver_info;
	uint64_t upt_features;
	uint64_t driver_data_pa;
	uint64_t queue_desc_pa;
	uint32_t driver_data_len;
	uint32_t queue_desc_len;
	uint32_t mtu;
	uint16_t max_num_rx_sg;
	uint8_t num_tx_queues;
	uint8_t num_rx_queues;
	uint32_t reserved[4];
}vmxnet3_misc_conf;

typedef struct vmxnet3_intr_conf{
	bool auto_mask;
	uint8_t num_intrs;
	uint8_t event_intr_idx;
	uint8_t mod_levels[VMXNET3_MAX_INTRS];
	uint32_t intr_ctrl;
	uint32_t reserved[2];
}vmxnet3_intr_conf;

typedef struct vmxnet3_rx_filter_conf{
	uint32_t rx_mode;
	uint16_t multicast_table_len;
	uint16_t reserved;
	uint64_t multicast_table_pa;
	uint32_t vlan_filter[VMXNET3_VFT_SIZE];
}vmxnet3_rx_filter_conf;

typedef struct vmxnet3_variable_conf{
	uint32_t version;
	uint32_t length;
	uint64_t pa;
}vmxnet3_variable_conf;

typedef struct vmxnet3_device_read{
	vmxnet3_misc_conf misc;
	vmxnet3_intr_conf intr;
	vmxnet3_rx_filter_conf rx_filter;
	vmxnet3_variable_conf rss;
	vmxnet3_variable_conf power;
	vmxnet3_variable_conf plugin;
}vmxnet3_device_read;

typedef struct vmxnet3_intr_conf_ext{
	uint8_t auto_mask;
	uint8_t num_intrs;
	uint8_t event_intr_idx;
	uint8_t reserved;
	uint32_t intr_ctrl;
	uint32_t reserved1;
	uint8_t mod_levels[VMXNET3_EXT_MAX_INTRS];
	uint8_t reserved2[3];
}vmxnet3_intr_conf_ext;

typedef struct vmxnet3_driver_shared{
	uint32_t magic;
	uint32_t size;
	vmxnet3_device_read device_read;
	uint32_t event_cause;
	uint32_t reserved;
	uint8_t command_info[16];
	vmxnet3_intr_conf_ext device_read_ext;
}vmxnet3_driver_shared;

typedef struct vmxnet3_queue_status{
	bool stopped;
	uint8_t reserved[3];
	uint32_t error;
}vmxnet3_queue_status;

typedef struct vmxnet3_tx_queue_control{
	uint32_t num_deferred;
	uint32_t threshold;
	uint64_t reserved;
}vmxnet3_tx_queue_control;

typedef struct vmxnet3_rx_queue_control{
	bool update_rx_prod;
	uint8_t reserved1[7];
	uint64_t reserved2;
}vmxnet3_rx_queue_control;

typedef struct vmxnet3_tx_queue_conf{
	uint64_t tx_ring_pa;
	uint64_t data_ring_pa;
	uint64_t comp_ring_pa;
	uint64_t driver_data_pa;
	uint64_t reserved;
	uint32_t tx_ring_size;
	uint32_t data_ring_size;
	uint32_t comp_ring_size;
	uint32_t driver_data_len;
	uint8_t intr_idx;
	uint8_t reserved1;
	uint16_t data_desc_size;
	uint8_t reserved2[4];
}vmxnet3_tx_queue_conf;

typedef struct vmxnet3_rx_queue_conf{
	uint64_t rx_ring_pa[2];
	uint64_t comp_ring_pa;
	uint64_t driver_data_pa;
	uint64_t data_ring_pa;
	uint32_t rx_ring_size[2];
	uint32_t comp_ring_size;
	uint32_t driver_data_len;
	uint8_t intr_idx;
	uint8_t reserved1;
	uint16_t data_desc_size;
	uint8_t reserved2[4];
}vmxnet3_rx_queue_conf;

typedef struct vmxnet3_tx_stats{
	uint64_t counter[10];
}vmxnet3_tx_stats;
typedef struct vmxnet3_rx_stats{
	uint64_t counter[10];
}vmxnet3_rx_stats;

typedef struct vmxnet3_tx_ts_conf{
	uint64_t ring_pa;
	uint16_t desc_size;
	uint16_t reserved;
	uint16_t sample_rate;
	uint16_t reserved2;
}vmxnet3_tx_ts_conf;

typedef struct vmxnet3_rx_ts_conf{
	uint64_t ring_pa;
	uint16_t desc_size;
	uint16_t reserved[3];
}vmxnet3_rx_ts_conf;

typedef struct vmxnet3_tx_queue_desc{
	vmxnet3_tx_queue_control control;
	vmxnet3_tx_queue_conf conf;
	vmxnet3_queue_status status;
	vmxnet3_tx_stats stats;
	vmxnet3_tx_ts_conf timestamp;
	uint8_t padding[72];
}vmxnet3_tx_queue_desc;

typedef struct vmxnet3_rx_queue_desc{
	vmxnet3_rx_queue_control control;
	vmxnet3_rx_queue_conf conf;
	vmxnet3_queue_status status;
	vmxnet3_rx_stats stats;
	vmxnet3_rx_ts_conf timestamp;
	uint8_t padding[72];
}vmxnet3_rx_queue_desc;

typedef struct vmxnet3_queue_table{
	vmxnet3_tx_queue_desc tx;
	vmxnet3_rx_queue_desc rx;
}vmxnet3_queue_table;

static_assert(sizeof(vmxnet3_tx_desc)==16,"vmxnet3 TX descriptor ABI");
static_assert(sizeof(vmxnet3_tx_comp_desc)==16,"vmxnet3 TX completion ABI");
static_assert(sizeof(vmxnet3_rx_desc)==16,"vmxnet3 RX descriptor ABI");
static_assert(sizeof(vmxnet3_rx_comp_desc)==16,"vmxnet3 RX completion ABI");
static_assert(sizeof(vmxnet3_misc_conf)==72,"vmxnet3 misc configuration ABI");
static_assert(sizeof(vmxnet3_intr_conf)==40,"vmxnet3 interrupt configuration ABI");
static_assert(sizeof(vmxnet3_rx_filter_conf)==528,"vmxnet3 receive filter ABI");
static_assert(sizeof(vmxnet3_driver_shared)==800,"vmxnet3 driver shared ABI");
static_assert(sizeof(vmxnet3_tx_queue_conf)==64,"vmxnet3 TX queue configuration ABI");
static_assert(sizeof(vmxnet3_rx_queue_conf)==64,"vmxnet3 RX queue configuration ABI");
static_assert(sizeof(vmxnet3_tx_queue_desc)==256,"vmxnet3 TX queue descriptor ABI");
static_assert(sizeof(vmxnet3_rx_queue_desc)==256,"vmxnet3 RX queue descriptor ABI");
static_assert(offsetof(vmxnet3_driver_shared,event_cause)==696,"vmxnet3 event cause ABI");

#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
static inline uint16_t vmxnet3_le16(uint16_t value){
	return __builtin_bswap16(value);
}
static inline uint32_t vmxnet3_le32(uint32_t value){
	return __builtin_bswap32(value);
}
static inline uint64_t vmxnet3_le64(uint64_t value){
	return __builtin_bswap64(value);
}
#else
static inline uint16_t vmxnet3_le16(uint16_t value){
	return value;
}
static inline uint32_t vmxnet3_le32(uint32_t value){
	return value;
}
static inline uint64_t vmxnet3_le64(uint64_t value){
	return value;
}
#endif

#endif
