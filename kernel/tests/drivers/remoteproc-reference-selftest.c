/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

static int load(remoteproc*rproc,const firmware*fw){(void)rproc;(void)fw;return 0;}
static int noop(remoteproc*rproc){(void)rproc;return 0;}
static const remoteproc_ops ops={.load=load,.start=noop,.stop=noop};
static int remoteproc_reference_selftest(void){
	device dev={0};
	remoteproc rproc,*first=NULL,*second=NULL;
	unsigned passed=0,failed=0;
	int error=0;
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	check(!remoteproc_get_by_device(&dev)&&errno==ENOENT,"reject an unpublished remote processor");
	error=remoteproc_init(&rproc,&dev,"remoteproc-reference-test",&ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_register(&rproc);
	check(!error,"register a processor without starting firmware");
	if(error)return error;
	first=remoteproc_get_by_device(&dev),second=remoteproc_get_by_device(&dev);
	check(first==&rproc&&second==&rproc&&rproc.users==2U,"hold two independent processor references");
	check(remoteproc_unregister(&rproc)==EBUSY&&rproc.registered,
		"keep a referenced processor published during attempted removal");
	remoteproc_put(first);first=NULL;
	check(remoteproc_unregister(&rproc)==EBUSY&&rproc.users==1U,"retain the second consumer reference");
	remoteproc_put(second);second=NULL;
	check(!remoteproc_unregister(&rproc)&&!rproc.registered,"remove the processor after its last reference");
	check(!remoteproc_get_by_device(&dev)&&errno==ENOENT,"lookup cannot return a removed processor");
	check(!remoteproc_register(&rproc)&&!remoteproc_unregister(&rproc),"republish and remove the same processor cleanly");
	if(rproc.registered)(void)remoteproc_unregister(&rproc);
	log_info("Remoteproc reference self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(remoteproc_reference,"remoteproc-reference","Remote processor consumer references",remoteproc_reference_selftest,SELFTEST_DEFAULT);
