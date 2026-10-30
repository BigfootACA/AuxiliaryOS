/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_WMI_CONTROL_H
#define ATH12K_WMI_CONTROL_H
#include"wmi.h"
struct ieee80211_tx_queue_params;

enum ath12k_wmi_command_id{
	ATH12K_WMI_SCAN=0x3001,ATH12K_WMI_SCAN_STOP,ATH12K_WMI_SCAN_CHANNELS,
	ATH12K_WMI_PDEV_PARAM=0x4003,
	ATH12K_WMI_VDEV_CREATE=0x5001,ATH12K_WMI_VDEV_DELETE,
	ATH12K_WMI_VDEV_START,ATH12K_WMI_VDEV_RESTART,ATH12K_WMI_VDEV_UP,
	ATH12K_WMI_VDEV_STOP,ATH12K_WMI_VDEV_DOWN,ATH12K_WMI_VDEV_PARAM,
	ATH12K_WMI_VDEV_KEY,
	ATH12K_WMI_VDEV_WMM=0x500d,
	ATH12K_WMI_PEER_CREATE=0x6001,ATH12K_WMI_PEER_DELETE,
	ATH12K_WMI_PEER_FLUSH,ATH12K_WMI_PEER_PARAM,ATH12K_WMI_PEER_ASSOC,
	ATH12K_WMI_PEER_REORDER=0x6013,
	ATH12K_WMI_MGMT_TX=0x7008,
	ATH12K_WMI_STA_PS_MODE=0x9001,ATH12K_WMI_STA_PS_PARAM,
	ATH12K_WMI_ECHO=0x1d001,
	ATH12K_WMI_SET_COUNTRY=0x3a001,
};

enum ath12k_wmi_control_tag{
	ATH12K_WMI_TAG_SCAN=36,ATH12K_WMI_TAG_VDEV_STARTED=40,
	ATH12K_WMI_TAG_VDEV_STOPPED=41,ATH12K_WMI_TAG_MGMT_RX=44,
	ATH12K_WMI_TAG_KEY_COMPLETE=42,ATH12K_WMI_TAG_VDEV_KEY=96,
	ATH12K_WMI_TAG_ECHO_EVENT=54,ATH12K_WMI_TAG_ECHO=149,
	ATH12K_WMI_TAG_SCAN_START=77,ATH12K_WMI_TAG_SCAN_STOP=78,
	ATH12K_WMI_TAG_SCAN_CHANNELS=79,ATH12K_WMI_TAG_CHANNEL=80,
	ATH12K_WMI_TAG_PDEV_PARAM=82,ATH12K_WMI_TAG_VDEV_CREATE=86,
	ATH12K_WMI_TAG_VDEV_DELETE=87,ATH12K_WMI_TAG_VDEV_START=88,
	ATH12K_WMI_TAG_VDEV_UP=92,ATH12K_WMI_TAG_VDEV_STOP=93,
	ATH12K_WMI_TAG_VDEV_DOWN=94,ATH12K_WMI_TAG_VDEV_PARAM=95,
	ATH12K_WMI_TAG_PEER_CREATE=97,ATH12K_WMI_TAG_PEER_DELETE=98,
	ATH12K_WMI_TAG_PEER_PARAM=100,ATH12K_WMI_TAG_PEER_ASSOC=101,
	ATH12K_WMI_TAG_VHT_RATES=102,ATH12K_WMI_TAG_STA_PS_MODE=108,
	ATH12K_WMI_TAG_STA_PS_PARAM=109,
	ATH12K_WMI_TAG_VDEV_WMM=199,
	ATH12K_WMI_TAG_REORDER=549,
	ATH12K_WMI_TAG_STREAMS=411,ATH12K_WMI_TAG_MGMT_TX=422,
	ATH12K_WMI_TAG_MGMT_COMPLETE=423,ATH12K_WMI_TAG_MGMT_BUNDLE=552,
	ATH12K_WMI_TAG_SET_COUNTRY=607,
};

enum ath12k_wmi_sta_ps_mode{ATH12K_WMI_STA_PS_DISABLED,ATH12K_WMI_STA_PS_ENABLED};
enum ath12k_wmi_sta_ps_param{
	ATH12K_WMI_STA_PS_RX_WAKE_POLICY,ATH12K_WMI_STA_PS_TX_WAKE_THRESHOLD,
	ATH12K_WMI_STA_PS_PSPOLL_COUNT,
};
enum ath12k_wmi_sta_ps_value{
	ATH12K_WMI_STA_PS_RX_WAKE=0,ATH12K_WMI_STA_PS_TX_WAKE_ALWAYS=1,
	ATH12K_WMI_STA_PS_PSPOLL_NO_MAX=0,
};

struct ath12k_wmi_command{
	uint8_t data[2048];
	size_t length;
};

struct ath12k_wmi_channel{
	unsigned frequency,power;
	bool passive,radar;
};

struct ath12k_wmi_mgmt_rx{
	const void*data;
	size_t length;
	unsigned frequency,pdev;
	int signal;
};

struct ath12k_wmi_rule{unsigned low,high,bandwidth,power,flags;};

struct ath12k_wmi_reg_domain{
	struct ath12k_wmi_rule rules[64];
	unsigned phy,count,status;
	uint64_t generation;
	uint8_t country[2];
	bool valid;
};

extern int ath12k_wmi_command(struct ath12k_wmi_command*command,unsigned id,
	unsigned tag,const uint32_t*words,size_t count);
extern int ath12k_wmi_set_country(struct ath12k_wmi_command*command,unsigned pdev,const uint8_t alpha2[2]);
extern int ath12k_wmi_vdev_encap(struct ath12k_wmi_command*command,unsigned vdev,bool receive,unsigned encap);
extern int ath12k_wmi_install_key(struct ath12k_wmi_command*command,unsigned vdev,
	const uint8_t address[6],unsigned index,bool pairwise,unsigned cipher,
	const void*key,size_t length,uint64_t pn);
extern int ath12k_wmi_vdev_create(struct ath12k_wmi_command*command,
	unsigned vdev,unsigned pdev,unsigned chains,const uint8_t address[6]);
extern int ath12k_wmi_vdev_start(struct ath12k_wmi_command*command,unsigned vdev,
	const struct ath12k_wmi_channel*channel,unsigned chains,bool restart);
extern int ath12k_wmi_peer_create(struct ath12k_wmi_command*command,unsigned vdev,const uint8_t address[6]);
extern int ath12k_wmi_peer_authorize(struct ath12k_wmi_command*command,unsigned vdev,
	const uint8_t address[6],bool authorized);
extern int ath12k_wmi_peer_routing(struct ath12k_wmi_command*command,unsigned vdev,
	const uint8_t address[6]);
extern int ath12k_wmi_peer_reorder(struct ath12k_wmi_command*command,unsigned vdev,
	const uint8_t address[6],unsigned tid,uint64_t queue);
extern int ath12k_wmi_peer_assoc(struct ath12k_wmi_command*command,unsigned vdev,
	const uint8_t address[6],unsigned aid,unsigned caps,unsigned frequency,const void*ies,size_t length,bool pmf,bool qos);
extern int ath12k_wmi_wmm(struct ath12k_wmi_command*command,unsigned vdev,
	const struct ieee80211_tx_queue_params*params);
extern int ath12k_wmi_sta_ps_mode(struct ath12k_wmi_command*command,unsigned vdev,bool enable);
extern int ath12k_wmi_sta_ps_param(struct ath12k_wmi_command*command,unsigned vdev,
	unsigned param,unsigned value);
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
extern int ath12k_wmi_reg_decode(const void*data,size_t length,struct ath12k_wmi_reg_domain*domain);
#endif
