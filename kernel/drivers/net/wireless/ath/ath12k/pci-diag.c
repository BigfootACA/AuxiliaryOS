/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include"pci.h"
#include<kernel/soc/iommu.h>

static void raw_mhi(struct ath12k_pci*ar,struct ath12k_pci_snapshot*s,unsigned index,uint32_t off){
	size_t limit=MIN(ar->bar_size,ar->mhi.reg_len);
	if(!ar->bar||(off&3)||limit<4||off>limit-4)return;
	s->mhi[index]=mmio_read32(ar->bar+off);
	s->mapped|=1U<<index;
}

void ath12k_pci_snapshot(struct ath12k_pci*ar,struct ath12k_pci_snapshot*s){
	static const uint32_t offsets[]={0,8,0x38,0x48,0x28,0x2c};
	*s=(struct ath12k_pci_snapshot){.command=UINT32_MAX,.link=UINT32_MAX,
		.window=UINT32_MAX,.msi=UINT16_MAX,.command_error=ENODEV,.link_error=ENOENT,.msi_error=ENOENT};
	for(unsigned i=0;i<ARRAY_SIZE(s->mhi);i++)s->mhi[i]=UINT32_MAX;
	if(!ar->pdev)return;
	s->command_error=pci_read_config_dword(ar->pdev,PCI_COMMAND,&s->command);
	if(ar->pdev->pcie_cap)
		s->link_error=pci_read_config_dword(ar->pdev,ar->pdev->pcie_cap+0x10,&s->link);
	int cap=ar->pdev->msi_cap?:pci_find_capability(ar->pdev,PCI_CAP_ID_MSI);
	if(cap)s->msi_error=pci_read_config_word(ar->pdev,cap+2,&s->msi);
	if(s->command_error||s->command==UINT32_MAX||!(s->command&PCI_COMMAND_MEMORY)||
		s->link_error||s->link==UINT32_MAX||!((s->link>>16)&0x3f0U)||!((s->link>>16)&15U))return;
	for(unsigned i=0;i<ARRAY_SIZE(offsets);i++)raw_mhi(ar,s,i,offsets[i]);
	uint32_t bhi=s->mhi[4];
	if((s->mapped&BIT(4))&&bhi&&!(bhi&3)&&bhi<=UINT32_MAX-0x30){
		raw_mhi(ar,s,6,bhi+0x28);
		raw_mhi(ar,s,7,bhi+0x2c);
		raw_mhi(ar,s,8,bhi+0x30);
		raw_mhi(ar,s,9,bhi+0x34);
		raw_mhi(ar,s,10,bhi+0x38);
		raw_mhi(ar,s,11,bhi+0x3c);
	}
	uint32_t bhie=s->mhi[5];
	if((s->mapped&BIT(5))&&bhie&&!(bhie&3)&&bhie<=UINT32_MAX-0x7c){
		static const uint32_t vec[]={0x2c,0x30,0x34,0x3c,0x44,0x78};
		for(unsigned i=0;i<ARRAY_SIZE(vec);i++)raw_mhi(ar,s,12+i,bhie+vec[i]);
	}
	if(ar->bar&&ar->hw&&ar->bar_size>=4&&ar->hw->window_reg<=ar->bar_size-4)
		s->window=mmio_read32(ar->bar+ar->hw->window_reg);
}

static void sbl_log(struct ath12k_pci*ar,const struct ath12k_pci_snapshot*s){
	const struct ath12k_hw_params*hw=ar->hw;
	uint32_t start=s->mhi[10],length=s->mhi[11],value;
	char line[96];
	unsigned used=0,zeros=0;
	if(!hw||!hw->sbl_log_size||(s->mapped&(BIT(6)|BIT(10)|BIT(11)))!=
		(BIT(6)|BIT(10)|BIT(11))||s->mhi[6]>1||(start&3)||!length)return;
	length=MIN(length,hw->sbl_log_size);
	if(start<hw->sram_start||start>=hw->sram_end||length>hw->sram_end-start)return;
	dev_debug(ar->mhi.cntrl_dev,"ath12k SBL log: address 0x%x length %u",start,length);
	for(unsigned offset=0;offset+4<=length;offset+=4){
		if(ath12k_pci_read32(ar,start+offset,&value))break;
		if(!value){if(++zeros>=3)break;continue;}
		zeros=0;
		for(unsigned i=0;i<4;i++){
			unsigned ch=(value>>(8*i))&255;
			if(ch=='\n'||used==sizeof(line)-1){
				line[used]=0;
				if(used)dev_debug(ar->mhi.cntrl_dev,"ath12k SBL: %s",line);
				used=0;
			}
			if(ch>=32&&ch<127)line[used++]=ch;
		}
	}
	line[used]=0;
	if(used)dev_debug(ar->mhi.cntrl_dev,"ath12k SBL: %s",line);
}

void ath12k_pci_diagnose(struct ath12k_pci*ar){
	struct ath12k_pci_snapshot s;
	ath12k_pci_snapshot(ar,&s);
	if(ar->mmio_error)dev_warn(ar->mhi.cntrl_dev,"ath12k MMIO failure: offset 0x%08x raw 0x%08x errno %d",
		ar->error_offset,ar->error_value,ar->mmio_error);
	dev_debug(ar->mhi.cntrl_dev,"ath12k PCI: command/status 0x%08x (%d), link ctl/status 0x%08x (%d), MSI 0x%04x (%d), window 0x%08x",
		s.command,s.command_error,s.link,s.link_error,s.msi,s.msi_error,s.window);
	dev_debug(ar->mhi.cntrl_dev,"ath12k MHI raw: MHIREGLEN 0x%08x MHIVER 0x%08x MHICTRL 0x%08x MHISTATUS 0x%08x",
		s.mhi[0],s.mhi[1],s.mhi[2],s.mhi[3]);
	dev_debug(ar->mhi.cntrl_dev,"ath12k BHI raw: BHIOFF 0x%08x BHIEOFF 0x%08x BHI_EXECENV 0x%08x BHI_STATUS 0x%08x BHI_ERRCODE 0x%08x ERRDBG %08x/%08x/%08x, mapped 0x%03x",
		s.mhi[4],s.mhi[5],s.mhi[6],s.mhi[7],s.mhi[8],s.mhi[9],s.mhi[10],s.mhi[11],s.mapped);
	dev_debug(ar->mhi.cntrl_dev,"ath12k BHIe raw: TX address %08x/%08x size 0x%x DB 0x%08x status 0x%08x RX status 0x%08x",
		s.mhi[13],s.mhi[12],s.mhi[14],s.mhi[15],s.mhi[16],s.mhi[17]);
	mhi_debug_state(&ar->mhi);
	device*dev=ar->mhi.cntrl_dev;
	const iommu_domain*domain=iommu_device_domain(dev);
	if(domain){
		dev_debug(dev,"ath12k DMA aperture %#llx-%#llx",
			(unsigned long long)domain->aperture_start,(unsigned long long)domain->aperture_end);
		(void)iommu_report_faults(dev);
		int cap=ar->pdev->msi_cap;
		uint32_t lo,hi=0;
		if(cap&&!s.msi_error&&!pci_read_config_dword(ar->pdev,cap+4,&lo)&&
			(!(s.msi&BIT(7))||!pci_read_config_dword(ar->pdev,cap+8,&hi))){
			uint64_t address=((uint64_t)hi<<32)|lo;
			dev_debug(dev,"ath12k MSI address %#llx translated %#llx",
				(unsigned long long)address,(unsigned long long)iommu_iova_to_phys_device(dev,address));
		}
	}
	sbl_log(ar,&s);
}
