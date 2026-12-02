/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_TRANSPORT_H
#define ATH12K_TRANSPORT_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

struct ath12k_pci;
struct sk_buff;
struct ath12k_tx_request;
struct ath12k_wmi_command;
struct ath12k_wmi_caps;
struct ath12k_wmi_reg_domain;
struct ath12k_rx_info;
struct ath12k_peer_map;

struct ath12k_wmi_expect{
	unsigned event,tag,id,id_offset,status_offset;
	size_t minimum;
};

struct ath12k_ce_target{
	uint32_t pipe,direction,entries,bytes,flags;
};

struct ath12k_ce_service{
	uint32_t service,direction,pipe;
};

struct ath12k_ce_host{
	unsigned source,destination,bytes,flags;
};

struct ath12k_ce_config{
	uint32_t source_base,destination_base,stride;
	unsigned num_host,num_target,num_services;
	const struct ath12k_ce_target*target;
	const struct ath12k_ce_service*services;
	const struct ath12k_ce_host*host;
};

extern const struct ath12k_ce_config ath12k_ce_wcn7850;
/* Callers retain the PCI device until all transport users have drained. */
extern int ath12k_transport_step(struct ath12k_pci*ar,uint64_t now);
extern void ath12k_transport_rx_report(struct ath12k_pci*ar);
extern void ath12k_transport_census_start(struct ath12k_pci*ar,unsigned phy,unsigned frequency);
extern void ath12k_transport_discard(struct ath12k_pci*ar,unsigned service,const void*data,size_t length);
extern int ath12k_transport_quiesce(struct ath12k_pci*ar,bool dma_stopped);
extern int ath12k_transport_destroy(struct ath12k_pci*ar);
extern bool ath12k_transport_ready(struct ath12k_pci*ar);
extern int ath12k_transport_send(struct ath12k_pci*ar,unsigned service,const void*data,size_t length);
/* Explicit diagnostic caller; firmware support must be established separately. */
extern int ath12k_transport_sring_request(struct ath12k_pci*ar,unsigned pdev,uint64_t cookie);
/* EOVERFLOW reports lost events; the consumer must resynchronize its state. */
extern int ath12k_transport_receive(struct ath12k_pci*ar,unsigned*service,struct sk_buff**packet);
extern int ath12k_transport_tx_bank(struct ath12k_pci*ar,unsigned bank);
extern int ath12k_transport_tx(struct ath12k_pci*ar,const struct ath12k_tx_request*request,
	const void*data,size_t length);
/* Waits until every posted data frame has completed, or ETIMEDOUT after timeout_ms. */
extern int ath12k_transport_flush(struct ath12k_pci*ar,unsigned timeout_ms);
/* Command waits must run outside the CE worker. UINT_MAX means no status field. */
extern int ath12k_transport_command(struct ath12k_pci*ar,const struct ath12k_wmi_command*command,
	const struct ath12k_wmi_expect*reply);
/* Waits for CE consumption, not a firmware command acknowledgement. */
extern int ath12k_transport_command_sync(struct ath12k_pci*ar,const struct ath12k_wmi_command*command);
extern int ath12k_transport_caps(struct ath12k_pci*ar,struct ath12k_wmi_caps*caps);
extern int ath12k_transport_regulatory(struct ath12k_pci*ar,unsigned phy,
	struct ath12k_wmi_reg_domain*domain);
extern int ath12k_transport_reg_applied(struct ath12k_pci*ar,unsigned phy,uint64_t generation);
extern int ath12k_transport_mgmt(struct ath12k_pci*ar,unsigned vdev,unsigned frequency,
	const void*data,size_t length);
extern int ath12k_transport_peer(struct ath12k_pci*ar,unsigned vdev,const uint8_t address[6],bool create,
	struct ath12k_peer_map*peer);
extern int ath12k_transport_reorder(struct ath12k_pci*ar,unsigned tid,uint64_t*address);
extern int ath12k_transport_replay(struct ath12k_pci*ar,const uint64_t*addresses,bool enable);
extern int ath12k_transport_rx(struct ath12k_pci*ar,
	void(*receive)(void*context,const struct ath12k_rx_info*info),void*context);
#endif
