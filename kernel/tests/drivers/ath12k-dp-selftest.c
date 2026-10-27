/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-dp-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/net/wireless/ath/ath12k/dp.h"

static int dp_selftest(void){
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_dp*dp=NULL;
	struct ath12k_dp_config bad;
	struct ath12k_hw_params params;
	struct ath12k_ring_layout layout;
	uint32_t value;
	unsigned count,checks=0;
	int r=ENOMEM;
	ar=(struct ath12k_pci){.pdev=&pdev,.bar_size=1U<<20};
	ar.bar=zalloc(ar.bar_size);
	if(!ar.bar)return r;
	spinlock_init(&ar.window_lock);
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	for(unsigned chip=0;chip<2;chip++){
		ar.hw=ath12k_hw_params_find(0x17cb,chip?0x110e:0x1107,2);
		check(ar.hw&&ar.hw->dp);
		const struct ath12k_dp_config*c=ar.hw->dp;
		check(!ath12k_dp_link_entries(c,&count)&&count==8192);
		check(!ath12k_dp_layout(c,ATH12K_DP_REO,&layout,&count)&&layout.destination&&count==2048);
		check(layout.config==(chip?0xa38500U:0xa384e4U)&&layout.doorbell==0xa3b04c);
		check(!ath12k_dp_layout(c,ATH12K_DP_COMMAND,&layout,&count)&&layout.words==(chip?10U:12U));
		check(!ath12k_dp_layout(c,ATH12K_DP_REFILL,&layout,&count)&&layout.firmware&&layout.id==160&&count==4096);
		check(!ath12k_dp_layout(c,ATH12K_DP_RX_MAC+1,&layout,&count)&&layout.id==169);
		check(ath12k_dp_layout(c,ATH12K_DP_TX+3,&layout,&count)==ENOENT);
		check(ath12k_dp_layout(c,ATH12K_DP_RING_COUNT,&layout,&count)==EINVAL);
		check(!ath12k_dp_alloc(&ar,&dp));
		check(ath12k_dp_alloc(&ar,&dp)==EBUSY);
		check(dp->link_entries==8192&&dp->num_banks&&dp->banks[0].cpu);
		check(!ath12k_pci_write32(&ar,c->reo_base+c->reo_cookie,BIT(19)|BIT(20)|BIT(7)));
		check(!ath12k_pci_write32(&ar,c->wbm_base+0x94,BIT(8)|BIT(1)));
		check(!ath12k_pci_write32(&ar,c->wbm_base+0x90,BIT(0)|BIT(1)|BIT(3)|BIT(16)));
		check(!ath12k_dp_program(dp,0x17a50040,7,0,1)&&dp->ready);
		check(!ath12k_pci_read32(&ar,c->reo_base+c->reo_cookie,&value)&&value==BIT(7));
		check(!ath12k_pci_read32(&ar,c->wbm_base+0x94,&value)&&value==BIT(1));
		check(!ath12k_pci_read32(&ar,c->wbm_base+0x90,&value)&&value==BIT(16));
		check(!ath12k_pci_read32(&ar,c->reo_base+0xc,&value)&&value==0x43214321);
		check(dp->ring[ATH12K_DP_IDLE].position==(dp->link_entries-1)*2);
		uint32_t*desc=dp->ring[ATH12K_DP_IDLE].desc.cpu;
		check(le32toh(desc[0])==(uint32_t)dp->banks[0].dma);
		check(le32toh(desc[1])==((dp->banks[0].dma>>32)|(1U<<8)|(1U<<12)));
		check(!desc[(dp->link_entries-1)*2]&&!desc[(dp->link_entries-1)*2+1]);
		struct ath12k_ring*command=&dp->ring[ATH12K_DP_COMMAND];
		check(le32toh(((uint32_t*)command->desc.cpu)[c->command_header])==1);
		check(le32toh(((uint32_t*)command->desc.cpu)[255*c->command_words+c->command_header])==256);
		check(ath12k_dp_free(&dp,false)==EBUSY&&dp&&dp->banks[0].cpu);
		check(!ath12k_dp_program(dp,0x17a50040,7,0,1));
		check(ath12k_dp_program(dp,0x17a50040,8,0,1)==EBUSY);
		check(!ath12k_dp_free(&dp,true)&&!dp);
	}
	params=*ar.hw,bad=*ar.hw->dp;
	params.dp=&bad,ar.hw=&params;
	bad.tids=0;
	check(ath12k_dp_link_entries(&bad,&count)==EINVAL);
	bad.tids=UINT32_MAX;
	check(ath12k_dp_link_entries(&bad,&count)==E2BIG);
	bad.tids=32,bad.tx_completion[1]=bad.tx_completion[0];
	check(ath12k_dp_alloc(&ar,&dp)==EEXIST&&!dp);
	log_info("ath12k datapath resource self-test: %u checks passed",checks);
	r=0;
out:
	if(dp){int cleanup=ath12k_dp_free(&dp,true);if(cleanup)return cleanup;}
	free(ar.bar);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_dp,"ath12k-dp","ath12k DMA ring resources and reset ownership",dp_selftest,SELFTEST_DEFAULT);
