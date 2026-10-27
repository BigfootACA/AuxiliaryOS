/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-srng-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"
#include"../../drivers/net/wireless/ath/ath12k/hal-srng.h"

static int srng_selftest(void){
	device dev={0};
	pci_dev pdev={.dev=&dev};
	static struct ath12k_pci ar;
	struct ath12k_ring_layout layout={.config=0x1b80000,.doorbell=0x1b80400,
		.max_words=0xffff,.id=64,.words=4};
	struct ath12k_ring ring={0};
	void*desc;
	uint32_t value;
	unsigned index,checks=0;
	int r=ENOMEM;
	ar=(struct ath12k_pci){.pdev=&pdev,.hw=ath12k_hw_params_find(0x17cb,0x1107,2),.bar_size=1U<<20};
	ar.bar=zalloc(ar.bar_size);
	if(!ar.bar)return r;
	spinlock_init(&ar.window_lock);
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!dma_set_mask_and_coherent(&dev,(1ULL<<36)-1));
	check(ath12k_ring_alloc(&ar,&ring,&layout,3)==EINVAL&&!ring.desc.cpu);
	check(!ath12k_ring_alloc(&ar,&ring,&layout,4));
	check(ath12k_ring_program_shared(&ring)==EINVAL&&!ring.published);
	check(ath12k_ring_alloc(&ar,&ring,&layout,4)==EBUSY&&ring.desc.cpu&&ring.remote.cpu);
	check(ath12k_ring_get(&ring,&desc,&index)==ENOTCONN&&!desc);
	check(!ath12k_ring_program(&ring,0x17a50040,7));
	check(!ath12k_pci_read32(&ar,layout.config,&value)&&value==(uint32_t)ring.desc.dma);
	check(!ath12k_pci_read32(&ar,layout.config+4,&value)&&value==((ring.desc.dma>>32)|(16U<<8)));
	check(!ath12k_pci_read32(&ar,layout.config+0x4c,&value)&&value==BIT(8));
	check(ath12k_ring_program(&ring,0,0)==EALREADY);
	check(ath12k_ring_free(&ring,false)==EBUSY&&ring.desc.cpu&&ring.remote.cpu);
	for(unsigned i=0;i<3;i++){
		check(!ath12k_ring_get(&ring,&desc,&index)&&index==i);
		((uint32_t*)desc)[0]=htole32(0x12340000+i);
		check(!ath12k_ring_advance(&ring));
	}
	check(ath12k_ring_get(&ring,&desc,&index)==EAGAIN&&!desc);
	*(uint32_t*)ring.remote.cpu=htole32(4);
	check(ath12k_ring_get(&ring,&desc,&index)==EAGAIN);
	check(!ath12k_ring_reap(&ring,&index)&&index==0);
	check(!ath12k_ring_get(&ring,&desc,&index)&&index==3&&!ath12k_ring_advance(&ring));
	for(unsigned i=1;i<4;i++){
		*(uint32_t*)ring.remote.cpu=htole32(((i+1)*4)%16);
		check(!ath12k_ring_reap(&ring,&index)&&index==i);
	}
	check(ath12k_ring_reap(&ring,&index)==EAGAIN);
	*(uint32_t*)ring.remote.cpu=htole32(4);
	check(ath12k_ring_get(&ring,&desc,&index)==EBADMSG&&!desc&&!ring.position);
	*(uint32_t*)ring.remote.cpu=htole32(1);
	check(ath12k_ring_reap(&ring,&index)==EBADMSG);
	*(uint32_t*)ring.remote.cpu=htole32(16);
	check(ath12k_ring_get(&ring,&desc,&index)==EBADMSG);
	check(!ath12k_ring_free(&ring,true)&&!ring.desc.cpu&&!ring.remote.cpu);
	layout=(struct ath12k_ring_layout){.config=0x1b81058,.doorbell=0x1b8140c,
		.max_words=0xffff,.id=100,.words=4,.destination=true};
	check(!ath12k_ring_alloc(&ar,&ring,&layout,4)&&!ath12k_ring_program(&ring,0x17a50040,0));
	check(!ath12k_pci_read32(&ar,layout.config+8,&value)&&value==((100U<<8)|4));
	check(ath12k_ring_get(&ring,&desc,&index)==EAGAIN);
	for(unsigned i=0;i<12;i++){
		*(uint32_t*)ring.remote.cpu=htole32((ring.position+4)%16);
		check(!ath12k_ring_get(&ring,&desc,&index)&&index==i%4);
		check(!ath12k_ring_advance(&ring));
		check(!ath12k_pci_read32(&ar,layout.doorbell,&value)&&value==ring.position);
	}
	check(!ath12k_ring_free(&ring,true));
	check(!ath12k_ring_alloc(&ar,&ring,&layout,4));
	ar.bar_size=0x80000;
	check(ath12k_ring_program(&ring,0,0)==ERANGE&&ring.published&&!ring.ready);
	check(ath12k_ring_free(&ring,false)==EBUSY&&ring.desc.cpu);
	check(!ath12k_ring_free(&ring,true));
	ar.bar_size=0;
	layout=(struct ath12k_ring_layout){.max_words=0xffff,.id=160,.words=2,.firmware=true};
	check(!ath12k_ring_alloc(&ar,&ring,&layout,4)&&ring.local.cpu);
	check(ath12k_ring_program(&ring,0,0)==EINVAL&&!ring.published);
	check(!ath12k_ring_program_shared(&ring));
	check(ath12k_ring_program_shared(&ring)==EALREADY);
	for(unsigned i=0;i<3;i++){
		check(!ath12k_ring_get(&ring,&desc,&index)&&index==i);
		check(!ath12k_ring_advance(&ring));
		check(le32toh(*(uint32_t*)ring.local.cpu)==(i+1)*2);
	}
	*(uint32_t*)ring.remote.cpu=htole32(2);
	check(ath12k_ring_get(&ring,&desc,&index)==EAGAIN);
	check(!ath12k_ring_reap(&ring,&index)&&index==0);
	check(!ath12k_ring_get(&ring,&desc,&index)&&index==3&&!ath12k_ring_advance(&ring));
	check(!le32toh(*(uint32_t*)ring.local.cpu));
	check(ath12k_ring_free(&ring,false)==EBUSY&&ring.local.cpu);
	check(!ath12k_ring_free(&ring,true)&&!ring.local.cpu);
	layout.id=186,layout.words=4,layout.destination=true;
	check(!ath12k_ring_alloc(&ar,&ring,&layout,4)&&!ath12k_ring_program_shared(&ring));
	check(ath12k_ring_get(&ring,&desc,&index)==EAGAIN);
	*(uint32_t*)ring.remote.cpu=htole32(4);
	check(!ath12k_ring_get(&ring,&desc,&index)&&index==0&&!ath12k_ring_advance(&ring));
	check(le32toh(*(uint32_t*)ring.local.cpu)==4);
	*(uint32_t*)ring.remote.cpu=htole32(3);
	check(ath12k_ring_get(&ring,&desc,&index)==EBADMSG);
	check(ath12k_ring_free(&ring,false)==EBUSY&&ring.local.cpu);
	check(!ath12k_ring_free(&ring,true));
	ar.bar_size=1U<<20;
	layout=(struct ath12k_ring_layout){.config=0xa34d3c,.doorbell=0xa370b8,
		.max_words=0xfffff,.id=120,.words=2,.idle=true};
	check(!ath12k_ring_alloc(&ar,&ring,&layout,4));
	check(!ath12k_pci_write32(&ar,layout.config+0x1c,0x5aa55aa5));
	check(!ath12k_ring_program(&ring,0,0));
	check(!ath12k_pci_read32(&ar,layout.config+0x1c,&value)&&value==0x5aa55aa5);
	check(!ath12k_pci_read32(&ar,layout.config+0x10,&value)&&value==(BIT(6)|BIT(1)|BIT(0)));
	check(ath12k_ring_reap(&ring,&index)==ENOTSUP);
	check(ath12k_ring_free(&ring,false)==EBUSY&&ring.desc.cpu);
	check(!ath12k_ring_free(&ring,true));
	layout.firmware=true;
	check(ath12k_ring_alloc(&ar,&ring,&layout,4)==EINVAL);
	layout.firmware=false,layout.destination=true;
	check(ath12k_ring_alloc(&ar,&ring,&layout,4)==EINVAL);
	log_info("ath12k SRNG self-test: %u checks passed",checks);
	r=0;
out:
	if(ring.ar){int cleanup=ath12k_ring_free(&ring,true);if(cleanup)return cleanup;}
	free(ar.bar);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_srng,"ath12k-srng","ath12k ring ownership and register setup",srng_selftest,SELFTEST_DEFAULT);
