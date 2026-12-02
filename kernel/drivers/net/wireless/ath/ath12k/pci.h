/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_PCI_H
#define ATH12K_PCI_H
#include<kernel/task/workqueue.h>
#include<kernel/task/sync.h>
#include<kernel/net/qrtr-mhi.h>
#include"qmi.h"
#include"firmware.h"
struct ath12k_transport;
struct ath12k_radio;

struct ath12k_pci{
	pci_dev*pdev;
	const struct ath12k_hw_params*hw;
	void*bar;
	size_t bar_size;
	spinlock window_lock;
	mhi_controller mhi;
	mhi_event_config events[2];
	mhi_controller_config config;
	qrtr_mhi*qrtr;
	struct ath12k_qmi qmi;
	struct ath12k_fw firmware;
	struct ath12k_transport*transport;
	struct ath12k_radio*radio;
	workqueue*queue;
	delayed_work work;
	unsigned vectors,handlers;
	uint64_t retry,deadline;
	uint16_t link_control;
	const char*stage;
	uint32_t error_offset,error_value;
	int mmio_error;
	bool stopping,started,qrtr_started,failed,aspm_saved;
	/* Its reboot notifier stops MHI and DMA before the next boot runs. */
	bool reboot_registered;
	/* The reboot notifier and the final probe step: once rebooting, probe never starts ar. */
	mutex reboot_lock;
	bool rebooting;
};

extern int ath12k_pci_read32(struct ath12k_pci*ar,uint32_t off,uint32_t*value);
extern int ath12k_pci_write32(struct ath12k_pci*ar,uint32_t off,uint32_t value);
extern int ath12k_pci_msi_user(unsigned vectors,const char*name,unsigned*base,unsigned*count);
extern int ath12k_pci_record_error(struct ath12k_pci*ar,uint32_t off,uint32_t value,int error);
extern int ath12k_pci_start(struct ath12k_pci*ar);
/* The reboot notifier: detach fails, keeping ar alive, once a reboot has begun. */
extern int ath12k_pci_reboot_attach(struct ath12k_pci*ar);
extern int ath12k_pci_reboot_detach(struct ath12k_pci*ar);
/* What the reboot notifier does: latch rebooting, then quiesce a published device. */
extern void ath12k_pci_reboot_quiesce(struct ath12k_pci*ar);
/* The final probe step: publish and start ar, or false once a reboot has begun. */
extern bool ath12k_pci_publish(struct ath12k_pci*ar);
extern int ath12k_pci_mhi_reset(mhi_controller*c);

struct ath12k_pci_snapshot{
	uint32_t mhi[18],command,link,window;
	uint16_t msi;
	unsigned mapped;
	int command_error,link_error,msi_error;
};

extern void ath12k_pci_snapshot(struct ath12k_pci*ar,struct ath12k_pci_snapshot*s);
extern void ath12k_pci_diagnose(struct ath12k_pci*ar);
#endif
