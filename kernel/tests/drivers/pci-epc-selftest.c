// SPDX-License-Identifier: LGPL-3.0-or-later
#include<kernel/pci/epf.h>
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#undef TAG
#define TAG "pci-epc-test"
#include<kernel/tests/selftest.h>

typedef struct epc_mock{
	pci_epc epc;
	pci_epf epf;
	unsigned bar_calls;
	unsigned map_calls;
	unsigned unmap_calls;
	unsigned irq_calls;
	unsigned start_calls;
	unsigned stop_calls;
	unsigned bind_calls;
	unsigned unbind_calls;
	uint64_t last_bar_addr;
	size_t last_bar_size;
	unsigned last_bar_flags;
	enum pci_epc_irq_type last_irq_type;
	uint16_t last_irq_vector;
	bool fail_bar;
	bool fail_start;
	bool fail_epf_start;
	bool fail_bind;
	bool epf_stopped;
}epc_mock;

static epc_mock *epc_state;

static int epc_set_bar(pci_epc*epc,uint8_t function,unsigned bar,uint64_t addr,size_t size,unsigned flags){
	epc_mock*m=epc->private;
	(void)function;(void)bar;
	if(m->fail_bar)return EIO;
	m->bar_calls++;
	m->last_bar_addr=addr;
	m->last_bar_size=size;
	m->last_bar_flags=flags;
	return 0;
}

static int epc_map_addr(pci_epc*epc,uint8_t function,uint64_t addr,uint64_t pci_addr,size_t size){
	epc_mock*m=epc->private;
	(void)function;(void)addr;(void)pci_addr;(void)size;
	m->map_calls++;
	return 0;
}

static int epc_unmap_addr(pci_epc*epc,uint8_t function,uint64_t addr){
	epc_mock*m=epc->private;
	(void)function;(void)addr;
	m->unmap_calls++;
	return 0;
}

static int epc_raise_irq(pci_epc*epc,uint8_t function,enum pci_epc_irq_type type,uint16_t vector){
	epc_mock*m=epc->private;
	(void)function;
	m->irq_calls++;
	m->last_irq_type=type;
	m->last_irq_vector=vector;
	return 0;
}

static int epc_start(pci_epc*epc){
	epc_mock*m=epc->private;
	if(m->fail_start)return EIO;
	m->start_calls++;
	return 0;
}

static void epc_stop(pci_epc*epc){
	epc_mock*m=epc->private;
	m->stop_calls++;
}

static const pci_epc_ops epc_ops={
	.set_bar=epc_set_bar,.map_addr=epc_map_addr,.unmap_addr=epc_unmap_addr,
	.raise_irq=epc_raise_irq,.start=epc_start,.stop=epc_stop,
};

static int epf_bind(pci_epf*epf,pci_epc*epc){
	epc_mock*m=epc->private;
	(void)epf;
	if(m->fail_bind)return ENODEV;
	m->bind_calls++;
	return 0;
}

static void epf_unbind(pci_epf*epf){
	epc_mock*m=epf->epc->private;
	m->unbind_calls++;
}

static int epf_start(pci_epf*epf){
	epc_mock*m=epf->epc->private;
	if(m->fail_epf_start)return EIO;
	return 0;
}

static void epf_stop(pci_epf*epf){
	epc_mock*m=epf->epc->private;
	m->epf_stopped=true;
}

static const pci_epf_ops epf_ops={
	.bind=epf_bind,.unbind=epf_unbind,.start=epf_start,.stop=epf_stop,
};

static epc_mock epc_other;

static epc_mock* epc_mock_init(epc_mock*m,const char*name){
	if(!m)return NULL;
	memzero(m,sizeof(*m));
	m->epc=(pci_epc){
		.name=name,.ops=&epc_ops,.private=m,.max_functions=2,.num_bars=4,
		.bar_flags={PCI_EPC_BAR_MEM,PCI_EPC_BAR_MEM,PCI_EPC_BAR_MEM,PCI_EPC_BAR_IO},
	};
	mutex_init(&m->epc.lock,"pci-epc-test");
	m->epf=(pci_epf){.name="pci-epc-test-function",.ops=&epf_ops};
	return m;
}

static epc_mock* epc_setup(const char*name){
	return epc_mock_init(epc_state,name);
}

static void epc_register_cases(unsigned*passed,unsigned*failed){
	epc_mock*m;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: epc: %s",what);}}while(0)
	m=epc_setup("epc-test-register");
	if(!m){check(false,"allocates the EPC fixture");return;}
	check(pci_epc_register(&m->epc)==0,"registers the EPC");
	check(pci_epc_register(&m->epc)==EEXIST,"rejects a duplicate EPC name");
	check(pci_epc_unregister(&m->epc)==0,"unregisters an idle EPC");
	check(pci_epc_unregister(&m->epc)==ENOENT,"rejects a second unregister");
	check(pci_epc_get("epc-test-register")==NULL,"drops the EPC from the lookup");
	check(pci_epc_register(&m->epc)==0,"registers the EPC again");
	check(pci_epc_get("epc-test-register")==&m->epc,"finds the registered EPC");
	check(pci_epc_unregister(&m->epc)==EBUSY,"keeps an EPC with a reference");
	pci_epc_put(&m->epc);
	check(pci_epc_unregister(&m->epc)==0,"unregisters after the last reference");
	m->epc.num_bars=PCI_EPC_MAX_BARS+1U;
	check(pci_epc_register(&m->epc)==EINVAL,"rejects an EPC with too many BARs");
	m->epc.num_bars=4;
	m->epc.max_functions=PCI_EPC_MAX_FUNCTIONS+1U;
	check(pci_epc_register(&m->epc)==EINVAL,"rejects an EPC with too many functions");
	m->epc.max_functions=0;
	check(pci_epc_register(&m->epc)==EINVAL,"rejects an EPC without functions");
	m->epc.max_functions=1;
	m->epc.ops=NULL;
	check(pci_epc_register(&m->epc)==EINVAL,"rejects an EPC without ops");
	#undef check
}

static void epc_bar_cases(unsigned*passed,unsigned*failed){
	epc_mock*m;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: epc: %s",what);}}while(0)
	m=epc_setup("epc-test-bar");
	if(!m){check(false,"allocates the BAR fixture");return;}
	check(pci_epc_register(&m->epc)==0,"registers the BAR EPC");
	check(pci_epc_set_bar(&m->epc,0,0,0x10000000,0x10000,PCI_EPC_BAR_MEM)==0&&
		m->bar_calls==1&&m->last_bar_addr==0x10000000&&m->last_bar_size==0x10000,
		"passes a memory BAR to the controller");
	check(pci_epc_set_bar(&m->epc,0,1,0x20000000,0x10000,PCI_EPC_BAR_MEM|PCI_EPC_BAR_64BIT)==0,
		"accepts a 64-bit BAR backed by a spare slot");
	check(pci_epc_set_bar(&m->epc,0,0,0x10000000,0x10000,PCI_EPC_BAR_IO)==EINVAL,
		"rejects an I/O BAR outside the controller's set");
	check(pci_epc_set_bar(&m->epc,0,0,0x10001000,0x10000,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects a misaligned BAR address");
	check(pci_epc_set_bar(&m->epc,0,0,0x10000000,0x1234,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects a BAR size that is not a power of two");
	check(pci_epc_set_bar(&m->epc,0,0,0,0x1000,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects a missing BAR address");
	check(pci_epc_set_bar(&m->epc,0,4,0x10000000,0x1000,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects a BAR past the controller");
	check(pci_epc_set_bar(&m->epc,2,0,0x10000000,0x1000,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects a function past the controller");
	check(pci_epc_set_bar(&m->epc,0,0,0x10000000,0x1000,1U<<5)==EINVAL,
		"rejects unknown BAR flags");
	m->fail_bar=true;
	check(pci_epc_set_bar(&m->epc,0,0,0x10000000,0x1000,PCI_EPC_BAR_MEM)==EIO,
		"returns the controller's BAR error");
	check(pci_epc_unregister(&m->epc)==0,"unregisters the BAR EPC");
	#undef check
}

static void epc_mem_cases(unsigned*passed,unsigned*failed){
	epc_mock*m;
	uint64_t phys;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: epc: %s",what);}}while(0)
	m=epc_setup("epc-test-mem");
	if(!m){check(false,"allocates the memory fixture");return;}
	check(pci_epc_mem_add_window(&m->epc,0x80000000,0x10000,0x1000)==EINVAL,
		"rejects a window on an unregistered EPC");
	check(pci_epc_register(&m->epc)==0,"registers the memory EPC");
	check(pci_epc_mem_add_window(&m->epc,0x80000000,0x10000,0x1000)==0,
		"adds an aligned memory window");
	check(pci_epc_mem_add_window(&m->epc,0x80000800,0x10000,0x1000)==EINVAL,
		"rejects a window that is not page aligned");
	check(pci_epc_mem_add_window(&m->epc,0x90000000,0x10001,0x1000)==EINVAL,
		"rejects a window that is not a page multiple");
	check(pci_epc_mem_alloc(&m->epc,0,0x3000,&phys)==0&&phys==0x80000000,
		"allocates the first three pages");
	check(pci_epc_mem_alloc(&m->epc,0,0x3000,&phys)==0&&phys==0x80003000,
		"allocates the next three pages");
	check(pci_epc_mem_free(&m->epc,0,0x80000000,0x3000)==0,
		"frees the first allocation");
	check(pci_epc_mem_alloc(&m->epc,0,0x1000,&phys)==0&&phys==0x80000000,
		"reuses a freed page");
	check(pci_epc_mem_free(&m->epc,0,0x80001000,0x1000)==ENOENT,
		"rejects freeing a page that is not allocated");
	check(pci_epc_mem_free(&m->epc,0,0x70000000,0x1000)==EINVAL,
		"rejects freeing a page outside the window");
	check(pci_epc_mem_alloc(&m->epc,1,0x1000,&phys)==EINVAL,
		"rejects an unknown window");
	check(pci_epc_mem_alloc(&m->epc,0,0x1001,&phys)==EINVAL,
		"rejects a size that is not a page multiple");
	for(unsigned i=0;i<12;i++)
		check(pci_epc_mem_alloc(&m->epc,0,0x1000,&phys)==0,"fills the remaining window");
	check(pci_epc_mem_alloc(&m->epc,0,0x1000,&phys)==ENOSPC,
		"reports an exhausted window");
	check(pci_epc_mem_alloc(&m->epc,0,0x20000,&phys)==ERANGE,
		"rejects an allocation larger than its window");
	check(pci_epc_mem_add_window(&m->epc,0xa0000000,0x40000,0x1000)==0,
		"adds a second window");
	check(pci_epc_mem_add_window(&m->epc,0xb0000000,0x1000,0x1000)==0,
		"adds a third window");
	check(pci_epc_mem_add_window(&m->epc,0xc0000000,0x1000,0x1000)==0,
		"adds a fourth window");
	check(pci_epc_mem_add_window(&m->epc,0xd0000000,0x1000,0x1000)==EINVAL,
		"rejects a fifth window");
	check(pci_epc_unregister(&m->epc)==0,"unregisters the memory EPC");
	#undef check
}

static void epf_cases(unsigned*passed,unsigned*failed){
	epc_mock*m;
	pci_epc*other;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: epf: %s",what);}}while(0)
	m=epc_setup("epc-test-epf");
	if(!m){check(false,"allocates the EPF fixture");return;}
	check(pci_epf_register(&m->epf)==0,"registers the endpoint function");
	check(pci_epf_register(&m->epf)==EEXIST,"rejects a duplicate function name");
	check(pci_epf_bind(&m->epf,&m->epc)==EINVAL,
		"rejects binding to an unregistered EPC");
	check(pci_epc_register(&m->epc)==0,"registers the function's EPC");
	other=epc_mock_init(&epc_other,"epc-test-epf-other")?&epc_other.epc:NULL;
	check(other&&pci_epc_register(other)==0,"registers a second EPC");
	check(pci_epf_bind(&m->epf,&m->epc)==0&&m->bind_calls==1&&m->epf.bound,
		"binds the function to its EPC");
	check(pci_epf_bind(&m->epf,&m->epc)==EINVAL,"rejects a second bind");
	check(pci_epf_set_bar(&m->epf,0,0x10000000,0x10000,PCI_EPC_BAR_MEM)==0,
		"sets a function BAR through the EPC");
	check(pci_epf_set_bar(&m->epf,0,0x10000000,0x10000,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects a BAR that is already set");
	check(pci_epf_unbind(&m->epf)==EBUSY,"keeps a function with a live BAR bound");
	check(pci_epf_clear_bar(&m->epf,0)==0,"clears the function BAR");
	check(pci_epf_clear_bar(&m->epf,0)==EINVAL,"rejects clearing an empty BAR");
	check(pci_epf_start(&m->epf)==0&&m->start_calls==1&&m->epf.started,
		"starts the function and its EPC");
	check(pci_epf_start(&m->epf)==EBUSY,"rejects a second start");
	check(pci_epc_unregister(&m->epc)==EBUSY,"keeps a started EPC registered");
	check(pci_epf_unregister(&m->epf)==EBUSY,"keeps a started function registered");
	check(pci_epf_stop(&m->epf)==0&&m->stop_calls==1&&m->epf_stopped,
		"stops the function and its EPC");
	check(pci_epf_unbind(&m->epf)==0&&m->unbind_calls==1&&!m->epf.bound,
		"unbinds the stopped function");
	check(pci_epf_unregister(&m->epf)==0,"unregisters the unbound function");
	check(pci_epf_unregister(&m->epf)==ENOENT,"rejects a second unregister");
	check(pci_epc_unregister(&m->epc)==0,"unregisters the idle EPC");
	check(other&&pci_epc_unregister(other)==0,"unregisters the second EPC");
	#undef check
}

static void epf_rollback_cases(unsigned*passed,unsigned*failed){
	epc_mock*m;
	#define check(ok,what) do{if(ok)(*passed)++;else{(*failed)++;log_error("FAIL: epf: %s",what);}}while(0)
	m=epc_setup("epc-test-rollback");
	if(!m){check(false,"allocates the rollback fixture");return;}
	memzero(m,sizeof(*m));
	m->epc=(pci_epc){
		.name="epc-test-rollback",.ops=&epc_ops,.private=m,.max_functions=1,.num_bars=2,
		.bar_flags={PCI_EPC_BAR_MEM,PCI_EPC_BAR_MEM},
	};
	mutex_init(&m->epc.lock,"pci-epc-test");
	m->epf=(pci_epf){.name="pci-epc-test-rollback",.ops=&epf_ops};
	m->fail_bind=true;
	check(pci_epf_register(&m->epf)==0,"registers the rollback function");
	check(pci_epc_register(&m->epc)==0,"registers the rollback EPC");
	check(pci_epf_bind(&m->epf,&m->epc)==ENODEV&&!m->epf.bound&&!m->epf.epc,
		"rolls back a failed bind");
	check(pci_epf_set_bar(&m->epf,0,0x1000,0x1000,PCI_EPC_BAR_MEM)==EINVAL,
		"rejects BAR setup before bind");
	m->fail_bind=false;
	check(pci_epf_bind(&m->epf,&m->epc)==0,"binds after the failure clears");
	m->fail_epf_start=true;
	check(pci_epf_start(&m->epf)==EIO&&!m->epf.started&&!m->start_calls,
		"rolls back a failed function start without starting the EPC");
	m->fail_epf_start=false;
	m->fail_start=true;
	check(pci_epf_start(&m->epf)==EIO&&!m->epf.started,
		"leaves the function stopped when the EPC start fails");
	m->fail_start=false;
	check(pci_epf_start(&m->epf)==0&&m->start_calls==1,"starts once the EPC succeeds");
	check(pci_epf_stop(&m->epf)==0,"stops the function");
	check(pci_epf_unbind(&m->epf)==0,"unbinds after the stop");
	check(pci_epf_unregister(&m->epf)==0,"unregisters the rollback function");
	check(pci_epc_unregister(&m->epc)==0,"unregisters the rollback EPC");
	#undef check
}

static int pci_epc_selftest(void){
	unsigned passed=0,failed=0;
	epc_state=zalloc(sizeof(*epc_state));
	if(!epc_state)return ENOMEM;
	epc_register_cases(&passed,&failed);
	epc_bar_cases(&passed,&failed);
	epc_mem_cases(&passed,&failed);
	epf_cases(&passed,&failed);
	epf_rollback_cases(&passed,&failed);
	free(epc_state);
	epc_state=NULL;
	log_info("pci-epc self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(pci_epc,"pci-epc","PCI endpoint controller and function core",pci_epc_selftest,SELFTEST_ALLOW_ENODEV);
