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

static int write_target(struct ath12k_pci*ar,unsigned off,uint32_t value){
	int r=ar->mhi.write_reg(&ar->mhi,off,value);
	return r?ath12k_pci_record_error(ar,off,value,r):0;
}

static int update_target(struct ath12k_pci*ar,unsigned off,uint32_t clear,uint32_t set){
	uint32_t value,check;
	int r;
	if((r=read_mhi(ar,off,&value))||
		(r=write_target(ar,off,(value&~clear)|set))||
		(r=read_mhi(ar,off,&check)))return r;
	return (check&(clear|set))==set?0:ath12k_pci_record_error(ar,off,check,EIO);
}

/* Linux ath12k_pci_sw_reset, power-on half: LTSSM, hot reset and interrupt clear. */
static int target_power_on(struct ath12k_pci*ar){
	uint32_t value;
	int r;
	ar->stage="PCIe LTSSM";
	for(unsigned i=0;i<5;i++){
		if((r=read_mhi(ar,0x1e081b0,&value)))return r;
		if(value==0x111)break;
		if((r=write_target(ar,0x1e081b0,0x111)))return r;
		task_msleep(5);
	}
	if((r=read_mhi(ar,0x1e081b0,&value)))return r;
	if(value!=0x111)return ath12k_pci_record_error(ar,0x1e081b0,value,EIO);
	/* Chips without a known hot reset register still get the SoC reset below. */
	if(ar->hw->pcie_hot_reset){
		ar->stage="PCIe target hot reset";
		if((r=update_target(ar,ar->hw->pcie_hot_reset,0,BIT(4))))
			return r;
		task_msleep(5);
	}
	ar->stage="target interrupt clear";
	if((r=write_target(ar,0x1e08228,UINT32_MAX))||
		(r=update_target(ar,0x1f8031c,BIT(2),0)))return r;
	return 0;
}

/* Linux ath12k_pci_sw_reset, common half: MHI vectors, debug registers, SoC
 * global reset and MHICTRL reset. It leaves the chip in PBL, also from RDDM. */
static int target_sw_reset(struct ath12k_pci*ar){
	static const unsigned vectors[]={0x360,0x368,0x394,0x39c};
	uint32_t value,warm,cause;
	int r;
	ar->stage="target vector clear";
	for(unsigned i=0;i<ARRAY_SIZE(vectors);i++)if((r=write_target(ar,vectors[i],0)))return r;
	ar->stage="target warm entry clear";
	if((r=read_mhi(ar,0x1f80504,&warm)))return r;
	task_msleep(10);
	if((r=write_target(ar,0x1f80504,0)))return r;
	task_msleep(10);
	if((r=read_mhi(ar,0x1f80504,&value)))return r;
	if((r=read_mhi(ar,0x1f8060c,&cause)))return r;
	dev_debug(ar->mhi.cntrl_dev,"ath12k target reset: warm entry 0x%x -> 0x%x cause 0x%x",warm,value,cause);
	ar->stage="target SoC reset";
	if((r=read_mhi(ar,0x3008,&value)))return r;
	r=write_target(ar,0x3008,value|BIT(0));
	uint32_t check;
	if(!r)r=read_mhi(ar,0x3008,&check);
	task_msleep(10);
	int clear=write_target(ar,0x3008,value&~BIT(0));
	task_msleep(10);
	if(r||clear)return r?:clear;
	if((r=read_mhi(ar,0x3008,&value)))return r;
	if(value&BIT(0))return ath12k_pci_record_error(ar,0x3008,value,EIO);
	ar->stage="MHI controller reset";
	return ar->mhi.reset(&ar->mhi);
}

static int target_reset(struct ath12k_pci*ar){
	int r=target_power_on(ar);
	return r?:target_sw_reset(ar);
}

int ath12k_pci_target_state(struct ath12k_pci*ar,uint32_t*ee,uint32_t*status){
	uint32_t bhi;
	int r;
	if((r=read_mhi(ar,0x28,&bhi)))return r;
	if(!bhi||(bhi&3)||ar->mhi.reg_len<0x34||bhi>ar->mhi.reg_len-0x34)
		return ath12k_pci_record_error(ar,0x28,bhi,ERANGE);
	if((r=read_mhi(ar,bhi+0x28,ee)))return r;
	return read_mhi(ar,0x48,status);
}

/* Linux ath12k_pci_power_down: the SoC reset half of ath12k_pci_sw_reset and
 * ath12k_pci_aspm_restore. The chip stays powered and on the link, in PBL. */
int ath12k_pci_power_down(struct ath12k_pci*ar){
	uint32_t ee,status;
	int r;
	if(!ar||!ar->hw||!ar->mhi.reset)return EINVAL;
	ar->mmio_error=0;
	if((r=target_sw_reset(ar)))return r;
	ar->stage="power down state";
	if((r=ath12k_pci_target_state(ar,&ee,&status)))return r;
	dev_debug(ar->mhi.cntrl_dev,"ath12k power down: EE %u status 0x%08x",ee,status);
	/* Only PBL is what the next driver starts from: AMSS, SBL, WFW, EDL or RDDM is not. */
	if(ee!=MHI_EE_PBL||(status&4)||((status>>8)&255)==MHI_STATE_SYS_ERR)
		return ath12k_pci_record_error(ar,0x48,status,EIO);
	if(ar->aspm_saved&&ar->pdev->pcie_cap){
		ar->stage="PCIe ASPM restore";
		if((r=pci_write_config_word(ar->pdev,ar->pdev->pcie_cap+0x10,ar->link_control)))return r;
	}
	return 0;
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
	/* A firmware left running by the previous boot must not survive into this one. */
	if(ar->hw){
		if((r=target_reset(ar)))return r;
		ar->stage="PCI bus master after reset";
		if((r=pci_set_master_checked(ar->pdev)))return r;
	}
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
	dev_debug(ar->mhi.cntrl_dev,"ath12k MHI power-up: EE %u status 0x%08x",ee,status);
	ar->stage="MHI DMA preparation";
	if((r=mhi_prepare_for_power_up(&ar->mhi)))return r;
	ar->stage="MHI power-up";
	return mhi_async_power_up(&ar->mhi);
}
