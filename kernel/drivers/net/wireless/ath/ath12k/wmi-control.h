/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_WMI_CONTROL_H
#define ATH12K_WMI_CONTROL_H
#include"wmi.h"

enum ath12k_wmi_command_id{
	ATH12K_WMI_SCAN=0x3001,ATH12K_WMI_SCAN_STOP,ATH12K_WMI_SCAN_CHANNELS,
	ATH12K_WMI_PDEV_PARAM=0x4003,
	ATH12K_WMI_VDEV_CREATE=0x5001,ATH12K_WMI_VDEV_DELETE,
	ATH12K_WMI_VDEV_START,ATH12K_WMI_VDEV_RESTART,ATH12K_WMI_VDEV_UP,
	ATH12K_WMI_VDEV_STOP,ATH12K_WMI_VDEV_DOWN,ATH12K_WMI_VDEV_PARAM,
	ATH12K_WMI_PEER_CREATE=0x6001,ATH12K_WMI_PEER_DELETE,
	ATH12K_WMI_PEER_FLUSH,ATH12K_WMI_PEER_PARAM,ATH12K_WMI_PEER_ASSOC,
	ATH12K_WMI_MGMT_TX=0x7008,
};

enum ath12k_wmi_control_tag{
	ATH12K_WMI_TAG_SCAN=36,ATH12K_WMI_TAG_VDEV_STARTED=40,
	ATH12K_WMI_TAG_VDEV_STOPPED=41,ATH12K_WMI_TAG_MGMT_RX=44,
	ATH12K_WMI_TAG_SCAN_START=77,ATH12K_WMI_TAG_SCAN_STOP=78,
	ATH12K_WMI_TAG_SCAN_CHANNELS=79,ATH12K_WMI_TAG_CHANNEL=80,
	ATH12K_WMI_TAG_PDEV_PARAM=82,ATH12K_WMI_TAG_VDEV_CREATE=86,
	ATH12K_WMI_TAG_VDEV_DELETE=87,ATH12K_WMI_TAG_VDEV_START=88,
	ATH12K_WMI_TAG_VDEV_UP=92,ATH12K_WMI_TAG_VDEV_STOP=93,
	ATH12K_WMI_TAG_VDEV_DOWN=94,ATH12K_WMI_TAG_VDEV_PARAM=95,
	ATH12K_WMI_TAG_PEER_CREATE=97,ATH12K_WMI_TAG_PEER_DELETE=98,
	ATH12K_WMI_TAG_STREAMS=411,ATH12K_WMI_TAG_MGMT_TX=422,
	ATH12K_WMI_TAG_MGMT_COMPLETE=423,ATH12K_WMI_TAG_MGMT_BUNDLE=552,
};

struct ath12k_wmi_command{
	uint8_t data[2048];
	size_t length;
};

struct ath12k_wmi_channel{
	unsigned frequency,power;
	bool passive;
};

struct ath12k_wmi_mgmt_rx{
	const void*data;
	size_t length;
	unsigned frequency,pdev;
	int signal;
};

extern int ath12k_wmi_command(struct ath12k_wmi_command*command,unsigned id,
	unsigned tag,const uint32_t*words,size_t count);
extern int ath12k_wmi_vdev_create(struct ath12k_wmi_command*command,
	unsigned vdev,unsigned pdev,unsigned chains,const uint8_t address[6]);
extern int ath12k_wmi_vdev_start(struct ath12k_wmi_command*command,unsigned vdev,
	const struct ath12k_wmi_channel*channel,unsigned chains,bool restart);
extern int ath12k_wmi_scan_channels(struct ath12k_wmi_command*command,unsigned pdev,
	const struct ath12k_wmi_channel*channels,unsigned count);
extern int ath12k_wmi_scan_start(struct ath12k_wmi_command*command,unsigned vdev,
	unsigned scan,const uint32_t*frequencies,unsigned count,const void*ssid,
	size_t ssid_length,bool active);
extern int ath12k_wmi_mgmt_send(struct ath12k_wmi_command*command,unsigned vdev,
	unsigned cookie,unsigned frequency,uint64_t dma,const void*data,size_t length);
/* Validate the complete event, including trailing TLVs and duplicates. */
extern int ath12k_wmi_find(const void*data,size_t length,unsigned tag,
	const void**value,size_t*bytes);
extern int ath12k_wmi_mgmt_decode(const void*data,size_t length,
	struct ath12k_wmi_mgmt_rx*frame);
#endif
