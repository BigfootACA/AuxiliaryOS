/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_QCA_H
#define _KERNEL_BLUETOOTH_QCA_H
#include<kernel/firmware/firmware.h>

struct hci_dev;
struct bdaddr_t;
enum qca_btsoc_type{QCA_WCN7850,QCA_WCN7860};
enum qca_tlv_type{TLV_TYPE_PATCH=1,TLV_TYPE_NVM,ELF_TYPE_PATCH};
enum qca_tlv_dnld_mode{QCA_SKIP_EVT_NONE,QCA_SKIP_EVT_VSE,QCA_SKIP_EVT_CC,QCA_SKIP_EVT_VSE_CC};

struct qca_btsoc_version{
	uint32_t product_id;
	uint16_t patch_ver,rom_ver;
	uint32_t soc_id;
};

struct qca_fw_config{
	uint8_t type,user_baud_rate;
	char fwname[128];
	enum qca_tlv_dnld_mode dnld_mode;
	/* The NVM's BD address tag: a placeholder shared by every unit. */
	uint8_t bdaddr[6];
};

#define QCA_BAUDRATE_3200000 17U
#define QCA_BAUDRATE_3000000 14U
#define QCA_BAUDRATE_2000000 13U
#define QCA_BAUDRATE_1000000 11U
#define QCA_BAUDRATE_921600 10U
#define QCA_IBS_SLEEP_IND 0xfeU
#define QCA_IBS_WAKE_IND 0xfdU
#define QCA_IBS_WAKE_ACK 0xfcU

#define QCA_FIRMWARE_PARTITION_DIR "vfat://[block:partlabel:bluetooth]/image"

extern int qca_request_firmware(const firmware**out,const char*name,device*dev);
extern int qca_read_soc_version(struct hci_dev*hdev,struct qca_btsoc_version*version);
extern int qca_tlv_check_data(struct qca_fw_config*config,uint8_t*data,size_t size);
extern int qca_download_firmware(struct hci_dev*hdev,struct qca_fw_config*config);
extern int qca_get_firmware_name(char*out,size_t size,enum qca_btsoc_type type,
	struct qca_btsoc_version version,const char*name,uint16_t id,bool nvm);
extern int qca_set_bdaddr(struct hci_dev*hdev,const struct bdaddr_t*bdaddr);
extern int qca_uart_setup(struct hci_dev*hdev,uint8_t baud,enum qca_btsoc_type type,
	struct qca_btsoc_version version,const char*firmware_name,const char*rampatch_name);
#endif
