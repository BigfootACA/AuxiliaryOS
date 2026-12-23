/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_QCA_H
#define _KERNEL_BLUETOOTH_QCA_H
#include<kernel/firmware/firmware.h>

struct hci_dev;
struct bdaddr_t;
enum qca_btsoc_type{
	QCA_WCN3950,
	QCA_WCN3988,
	QCA_WCN3990,
	QCA_WCN3991,
	QCA_WCN3998,
	QCA_WCN6750,
	QCA_WCN6855,
	QCA_WCN7850,
	QCA_WCN7860,
	QCA_BTSOC_COUNT,
};
enum qca_tlv_type{TLV_TYPE_PATCH=1,TLV_TYPE_NVM,ELF_TYPE_PATCH};
enum qca_tlv_dnld_mode{QCA_SKIP_EVT_NONE,QCA_SKIP_EVT_VSE,QCA_SKIP_EVT_CC,QCA_SKIP_EVT_VSE_CC};

struct qca_btsoc_data{
	enum qca_btsoc_type type;
	const char*name;
	const char*patch_stem;
	const char*nvm_stem;
	const char*const*supply_names;
	unsigned supply_count;
	const char*const*supply_aliases;
	const char*const*optional_supply_names;
	const char*const*optional_supply_aliases;
	unsigned optional_supply_count;
	uint8_t patch_type;
	uint8_t rom_shift;
	uint8_t nvm_baud_index;
	bool board_id;
	bool vendor_events;
	bool power_pulse;
	bool peripheral_baud;
	bool power_off_pulse;
};

extern const struct qca_btsoc_data qca_btsoc_data[];

struct qca_btsoc_version{
	uint32_t product_id;
	uint16_t patch_ver,rom_ver;
	uint32_t soc_id;
};

struct qca_fw_config{
	uint8_t type,user_baud_rate;
	uint8_t nvm_baud_index;
	char fwname[128];
	enum qca_tlv_dnld_mode dnld_mode;
	/* The NVM's BD address tag: a placeholder shared by every unit. */
	uint8_t bdaddr[6];
	/* Machine NVM overrides, see include/dt-bindings/firmware/machine.md. */
	const uint8_t*overrides;
	size_t overrides_size;
	bool vendor_events;
};

#define QCA_BAUDRATE_3200000 17U
#define QCA_BAUDRATE_3000000 14U
#define QCA_BAUDRATE_2000000 13U
#define QCA_BAUDRATE_1000000 11U
#define QCA_BAUDRATE_921600 10U
#define QCA_IBS_SLEEP_IND 0xfeU
#define QCA_IBS_WAKE_IND 0xfdU
#define QCA_IBS_WAKE_ACK 0xfcU
#define QCA_PERI_CMD_PKT 0x31U
#define QCA_PERI_EVENT_PKT 0x34U

/* Peripheral (PERI) protocol of Brahma controllers, as the vendor HAL speaks it. */
#define QCA_PERI_EDL 0xfff0U
#define QCA_PERI_GENERAL 0xfff1U
/* Packet type, host id, opcode and length precede the parameters. */
#define QCA_PERI_CMD_HEADER 5U
#define QCA_PERI_GETVER 0x05U
#define QCA_PERI_TLV 0x06U
#define QCA_PERI_ARBITRATE 0x08U
#define QCA_PERI_BUILD_INFO 0x09U
#define QCA_PERI_BOARD_ID 0x0aU
#define QCA_PERI_ACTIVATE 0x00U
#define QCA_PERI_SET_BAUD 0x02U
#define QCA_PERI_BAUD_SET 1U
#define QCA_PERI_RESET 0x03U
#define QCA_PERI_SS 0U
#define QCA_PERI_BT_SS 1U
#define QCA_TMEL_SS 3U
#define QCA_PERI_ACTION_ACTIVATE 1U
#define QCA_PERI_UNPATCHED 0x00U
#define QCA_PERI_PATCHING 0x0bU
#define QCA_PERI_PATCHED 0x17U
/* TME-L arbitration only: absent, or patched by another subsystem. */
#define QCA_TMEL_ABSENT 0x05U
#define QCA_TMEL_FOREIGN 0x06U
/* Sub-command, subsystem and length precede each download segment. */
#define QCA_PERI_TLV_HEADER 3U
#define QCA_PERI_SEGMENT 243U
#define QCA_PERI_BOARD_ID_SIZE 2U
/* Event bytes after the packet type. */
#define QCA_PERI_EVT_CODE 1U
#define QCA_PERI_EVT_LEN 2U
#define QCA_PERI_EVT_CLASS 3U
#define QCA_PERI_EVT_KIND 4U
#define QCA_PERI_VENDOR_EVENT 0xffU
#define QCA_PERI_NOTIFY_CLASS 0xf0U
#define QCA_PERI_CC_OPCODE 6U
#define QCA_PERI_CC_STATUS 8U
#define QCA_PERI_CC_SUBCMD 9U
#define QCA_PERI_CC_SS 10U
#define QCA_PERI_CC_DATA 11U
#define QCA_PERI_ST_RESULT 5U
#define QCA_PERI_ST_OPCODE 7U
#define QCA_PERI_NTF_FIRST 5U
#define QCA_PERI_NTF_SECOND 6U
enum qca_peri_kind{QCA_PERI_STATUS,QCA_PERI_COMPLETE,QCA_PERI_ACTIVATED,QCA_PERI_DONE};

#define QCA_FIRMWARE_PARTITION_DIR "vfat://[block:partlabel:bluetooth]/image"
/* Patch and NVM images larger than this are rejected before download. */
#define QCA_FIRMWARE_MAX_SIZE (4U*1024U*1024U)
/* The TME-L patch ships with the modem firmware, not the Bluetooth one. */
#define QCA_TMEL_FIRMWARE_DIR "vfat://[block:partlabel:modem]/image"

extern int qca_request_firmware(const firmware**out,const char*name,device*dev);
extern int qca_get_firmware_url(char*out,size_t size,const char*name);
extern const struct qca_btsoc_data*qca_btsoc_get_data(enum qca_btsoc_type type);
extern int qca_read_soc_version(struct hci_dev*hdev,struct qca_btsoc_version*version);
extern int qca_read_soc_version_for_type(struct hci_dev*hdev,struct qca_btsoc_version*version,
	enum qca_btsoc_type type);
extern int qca_tlv_check_data(struct qca_fw_config*config,uint8_t*data,size_t size);
extern int qca_validate_vendor_response(uint8_t request,const uint8_t*data,unsigned len);
extern int qca_command_result(struct hci_dev*hdev,int transport_result);
extern int qca_download_firmware(struct hci_dev*hdev,struct qca_fw_config*config);
extern int qca_get_firmware_name(char*out,size_t size,enum qca_btsoc_type type,
	struct qca_btsoc_version version,const char*name,uint16_t id,bool nvm);
extern int qca_get_peri_firmware_name(char*out,size_t size,
	struct qca_btsoc_version version,uint16_t id,bool nvm);
extern int qca_get_tmel_firmware_name(char*out,size_t size,struct qca_btsoc_version version);
/* Returns how many override records were applied to the main NVM. */
extern unsigned qca_nvm_apply_overrides(struct hci_dev*hdev,uint8_t*nvm,size_t size,
	const uint8_t*records,size_t count);
extern int qca_set_bdaddr(struct hci_dev*hdev,const struct bdaddr_t*bdaddr);
extern int qca_uart_setup(struct hci_dev*hdev,uint8_t baud,enum qca_btsoc_type type,
	struct qca_btsoc_version version,const char*firmware_name,const char*rampatch_name,
	const uint8_t*overrides,size_t overrides_size);
#endif
