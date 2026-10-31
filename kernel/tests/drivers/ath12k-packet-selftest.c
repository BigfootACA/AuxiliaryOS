/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-packet-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/net/wireless/ath/ath12k/packet.h"

static int packet_selftest(void){
	static const uint8_t empty[2048];
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_packets*pool=NULL;
	struct ath12k_packet*packet[8],*found,*unpublished;
	unsigned old_cookie,checks=0;
	dma_addr_t old_address;
	int r=ENOMEM;
	ar=(struct ath12k_pci){.pdev=&pdev};
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	check(ath12k_packets_alloc(&ar,3,2048,&pool)==EINVAL&&!pool);
	check(ath12k_packets_alloc(&ar,32768,2048,&pool)==EINVAL&&!pool);
	check(ath12k_packets_alloc(&ar,8,65536,&pool)==EINVAL&&!pool);
	check(!ath12k_packets_alloc(&ar,8,2048,&pool));
	check(ath12k_packets_alloc(&ar,8,2048,&pool)==EBUSY);
	for(unsigned i=0;i<8;i++){
		check(!ath12k_packet_reserve(pool,&packet[i]));
		check(packet[i]->cpu&&!(packet[i]->dma&127)&&packet[i]->cookie<=0xfffff);
		check(ath12k_packet_lookup(pool,packet[i]->cookie,packet[i]->dma,&found)==EBADMSG&&!found);
		memset(packet[i]->cpu,0xa5,2048);
		check(!ath12k_packet_publish(pool,packet[i]->cookie));
		check(ath12k_packet_cancel(pool,packet[i]->cookie)==EBADMSG);
	}
	check(ath12k_packet_reserve(pool,&found)==ENOSPC&&!found);
	old_cookie=packet[0]->cookie,old_address=packet[0]->dma;
	check(ath12k_packet_lookup(pool,old_cookie,old_address+1,&found)==EBADMSG&&!found);
	check(ath12k_packet_complete(pool,old_cookie,old_address+128)==EBADMSG);
	check(!ath12k_packet_lookup(pool,old_cookie,old_address,&found)&&found==packet[0]);
	check(ath12k_packets_free(&pool,false)==EBUSY&&pool&&pool->banks[0].cpu);
	check(!ath12k_packet_complete(pool,old_cookie,old_address));
	check(ath12k_packet_complete(pool,old_cookie,old_address)==EBADMSG);
	check(!ath12k_packet_reserve(pool,&found)&&found==packet[0]&&found->cookie!=old_cookie);
	check(!memcmp(found->cpu,empty,sizeof(empty)));
	check(ath12k_packet_lookup(pool,old_cookie,old_address,&found)==EBADMSG&&!found);
	check(!ath12k_packet_cancel(pool,packet[0]->cookie));
	check(ath12k_packet_publish(pool,packet[0]->cookie)==EBADMSG);
	for(unsigned i=1;i<8;i++)check(!ath12k_packet_complete(pool,packet[i]->cookie,packet[i]->dma));
	check(!ath12k_packet_reserve(pool,&unpublished));
	check(!ath12k_packet_publish(pool,unpublished->cookie));
	check(!ath12k_packet_unpublish(pool,unpublished->cookie));
	check(ath12k_packet_lookup(pool,unpublished->cookie,unpublished->dma,&found)==EBADMSG);
	for(unsigned i=0;i<pool->count;i++){
		check(!ath12k_packet_reserve(pool,&found));
		if(found==unpublished)break;
		check(!ath12k_packet_cancel(pool,found->cookie));
	}
	check(found==unpublished);
	check(!ath12k_packet_cancel(pool,found->cookie));
	check(ath12k_packets_free(&pool,false)==EBUSY&&pool);
	check(!ath12k_packets_free(&pool,true)&&!pool);
	log_info("ath12k packet ownership self-test: %u checks passed",checks);
	r=0;
out:
	if(pool){int cleanup=ath12k_packets_free(&pool,true);if(cleanup)return cleanup;}
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_packet,"ath12k-packet","ath12k packet DMA ownership and stale cookies",packet_selftest,SELFTEST_DEFAULT);
