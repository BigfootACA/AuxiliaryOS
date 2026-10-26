/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include"pci.h"

static int read_mhi(struct ath12k_pci*ar,unsigned off,uint32_t*value){
	int r;
	*value=UINT32_MAX;
	r=ar->mhi.read_reg(&ar->mhi,off,value);
	if(!r&&*value==UINT32_MAX)r=ENODEV;
	return r?ath12k_pci_record_error(ar,off,*value,r):0;
}

static int enable_msi(struct ath12k_pci*ar){
	uint16_t control,check;
	int cap,r;
	if(ar->pdev->irq_mode!=PCI_IRQ_MSI||ar->pdev->msi_pending)return EINVAL;
	cap=pci_find_capability(ar->pdev,PCI_CAP_ID_MSI);
	if(!cap)return ENODEV;
	if((r=pci_read_config_word(ar->pdev,cap+2,&control))||
		(r=pci_write_config_word(ar->pdev,cap+2,control|1))||
		(r=pci_read_config_word(ar->pdev,cap+2,&check)))return r;
	return (check&0x71U)==((control|1)&0x71U)?0:EIO;
}

static int disable_aspm(struct ath12k_pci*ar){
	uint16_t control,check;
	int r;
	if(!ar->pdev->pcie_cap)return 0;
	if((r=pci_read_config_word(ar->pdev,ar->pdev->pcie_cap+0x10,&control)))return r;
	if(!ar->aspm_saved)ar->link_control=control,ar->aspm_saved=true;
	if((r=pci_write_config_word(ar->pdev,ar->pdev->pcie_cap+0x10,control&~3U))||
		(r=pci_read_config_word(ar->pdev,ar->pdev->pcie_cap+0x10,&check)))return r;
	return check&3U?EIO:0;
}

int ath12k_pci_start(struct ath12k_pci*ar){
	uint32_t bhi,ctrl,status,ee;
	uint64_t deadline;
	int r;
	if(!ar||!ar->pdev||!ar->mhi.host)return EINVAL;
	ar->mmio_error=0;
	ar->stage="PCI memory enable";
	if((r=pci_enable_device(ar->pdev)))return r;
	ar->stage="PCI bus master";
	if((r=pci_set_master_checked(ar->pdev)))return r;
	ar->stage="PCIe ASPM disable";
	if((r=disable_aspm(ar)))return r;
	ar->stage="MSI enable";
	if((r=enable_msi(ar)))return r;
	ar->stage="MHI BHI offset";
	if((r=read_mhi(ar,0x28,&bhi)))return r;
	if(!bhi||(bhi&3)||ar->mhi.reg_len<0x34||bhi>ar->mhi.reg_len-0x34)
		return ath12k_pci_record_error(ar,0x28,bhi,ERANGE);
	ar->stage="MHI reset completion";
	deadline=timer_read_milliseconds()+1000;
	for(;;){
		if((r=read_mhi(ar,0x38,&ctrl)))return r;
		if(!(ctrl&2))break;
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		task_msleep(10);
	}
	ar->stage="MHI execution environment";
	if((r=read_mhi(ar,0x48,&status))||(r=read_mhi(ar,bhi+0x28,&ee)))return r;
	if(ee!=MHI_EE_PBL&&ee!=MHI_EE_AMSS&&ee!=MHI_EE_WFW)return ENOTSUP;
	if((status&4)||((status>>8)&255)==MHI_STATE_SYS_ERR||ee!=MHI_EE_PBL){
		ar->stage="MHI controller reset";
		if((r=ar->mhi.reset(&ar->mhi)))return r;
		ar->stage="PCI bus master after reset";
		if((r=pci_set_master_checked(ar->pdev)))return r;
		ar->stage="MSI enable after reset";
		if((r=enable_msi(ar)))return r;
	}
	dev_info(ar->mhi.cntrl_dev,"ath12k MHI power-up: EE %u status 0x%08x",ee,status);
	ar->stage="MHI DMA preparation";
	if((r=mhi_prepare_for_power_up(&ar->mhi)))return r;
	ar->stage="MHI power-up";
	return mhi_async_power_up(&ar->mhi);
}
