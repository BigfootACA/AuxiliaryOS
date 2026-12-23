/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "sdhci-crypto-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include "../../drivers/soc/qcom/ice/qcom-ice.h"
#include"../../drivers/storage/mmc/sdhci-msm/sdhci-msm.h"
#include<kernel/tests/selftest.h>

#define SDHCI_CRYPTO_TEST_REGS 0x1000U

typedef struct sdhci_crypto_test{
	qcom_sdhci sdhci;
	qcom_sdhci_offsets offsets;
	uint8_t host_regs[SDHCI_CRYPTO_TEST_REGS];
	uint8_t cqe_regs[SDHCI_CRYPTO_TEST_REGS];
	uint8_t desc_storage[512];
	uint8_t trans_storage[512];
	device device;
	cqhci_host cqhci;
	unsigned passed,failed;
}sdhci_crypto_test;

static void check(sdhci_crypto_test*t,bool ok,const char*what){
	if(ok)t->passed++;
	else t->failed++,log_error("FAIL: %s",what);
}

static void*crypto_test_alloc(cqhci_host*h,size_t size,dma_addr_t*dma){
	sdhci_crypto_test*t=h->dev->data;
	(void)size;
	if(!t->cqhci.desc){
		*dma=0x76000000ULL;
		return t->desc_storage;
	}
	*dma=0x76001000ULL;
	return t->trans_storage;
}

static void crypto_test_free(cqhci_host*h,size_t size,void*ptr,
			     dma_addr_t dma){
	(void)h;(void)size;(void)ptr;(void)dma;
}

static const cqhci_ops crypto_test_ops={
	.alloc=crypto_test_alloc,.free=crypto_test_free,
};

static uint32_t crypto_reg(uint8_t*base,unsigned offset){
	uint32_t value;
	memcpy(&value,base+offset,sizeof(value));
	return value;
}

static void sdhci_crypto_test_dun(sdhci_crypto_test*t){
	mmc_crypto_ctx crypto={
		.data_unit_size=4096,.dun_bytes=4,.dun={0x1234U},.valid=true,
	};
	check(t,!qcom_sdhci_crypto_check_dun(&crypto),
	      "accept a 32-bit DUN");
	crypto.dun_bytes=8;
	check(t,qcom_sdhci_crypto_check_dun(&crypto)==EOVERFLOW,
	      "reject an 8-byte DUN instead of truncating it");
	crypto.dun_bytes=4;
	crypto.dun[0]=UINT64_C(0x100000000);
	check(t,qcom_sdhci_crypto_check_dun(&crypto)==EOVERFLOW,
	      "reject a DUN above the 32-bit register width");
	crypto.dun[0]=1;
	crypto.data_unit_size=0;
	check(t,qcom_sdhci_crypto_check_dun(&crypto)==EINVAL,
	      "reject a crypto context without a data unit");
	crypto.data_unit_size=4096;
	crypto.valid=false;
	check(t,qcom_sdhci_crypto_check_dun(&crypto)==EINVAL,
	      "reject an inactive crypto context");
}

static void sdhci_crypto_test_config(sdhci_crypto_test*t){
	mmc_crypto_ctx crypto={
		.data_unit_size=4096,.dun_bytes=4,.dun={0x77U},.valid=true,
	};

	memzero(t->cqe_regs,sizeof(t->cqe_regs));
	qcom_sdhci_crypto_write_config(&t->sdhci,&crypto);
	check(t,(crypto_reg(t->cqe_regs,0x70U)&BIT(8))&&
	      crypto_reg(t->cqe_regs,0x74U)==0x77U,
	      "program CE and the request DUN");
	check(t,(crypto_reg(t->cqe_regs,0x70U)&0xffU)==0U,
	      "slot zero is programmed only when it is really the keyslot");
	qcom_sdhci_crypto_write_config(&t->sdhci,NULL);
	check(t,!crypto_reg(t->cqe_regs,0x70U),
	      "plaintext clears CE");
}

static void sdhci_crypto_test_request(sdhci_crypto_test*t){
	mmc_host*host=&t->sdhci.host;
	mmc_command cmd={.opcode=17};
	mmc_data data={0};
	mmc_request request={.cmd=&cmd,.data=&data};
	mmc_crypto_ctx crypto={
		.data_unit_size=4096,.dun_bytes=4,.dun={0x42U},.valid=true,
	};
	mmc_crypto_ctx wide={
		.data_unit_size=4096,.dun_bytes=8,.dun={1U},.valid=true,
	};

	host->ops=&qcom_sdhci_mmc_ops;
	check(t,qcom_sdhci_crypto_prepare(host,&request)==ENOTSUP,
	      "refuse crypto work when the ICE profile is not initialised");
	t->sdhci.crypto_initialized=true;
	check(t,!qcom_sdhci_crypto_prepare(host,&request),
	      "a plaintext request needs no ICE programming");
	data.crypto=&wide;
	check(t,qcom_sdhci_crypto_prepare(host,&request)==EOVERFLOW,
	      "a 64-bit mode DUN is rejected before programming");
	data.crypto=&crypto;
	memzero(t->cqe_regs,sizeof(t->cqe_regs));
	check(t,!qcom_sdhci_crypto_prepare(host,&request)&&
	      (crypto_reg(t->cqe_regs,0x70U)&BIT(8))&&
	      crypto_reg(t->cqe_regs,0x74U)==0x42U,
	      "an encrypted request programs CE and its DUN");
	qcom_sdhci_crypto_finish(host,&request,true);
	check(t,!crypto_reg(t->cqe_regs,0x70U),
	      "finishing a request clears the crypto configuration");
	t->sdhci.cqe_initialized=true;
	t->sdhci.cqe.enabled=true;
	check(t,qcom_sdhci_crypto_prepare(host,&request)==ENOTSUP,
	      "the unwired queued path refuses inline encryption");
	t->sdhci.cqe.enabled=false;
	t->sdhci.cqe_initialized=false;
	t->sdhci.crypto_initialized=false;
}

static void sdhci_crypto_test_desc(sdhci_crypto_test*t){
	cqhci_config cfg={.slots=4,.depth=4,.max_segs=1,.dma64=true};
	mmc_crypto_ctx crypto={
		.data_unit_size=4096,.dun_bytes=4,.dun={0x99U},.valid=true,
	};
	uint64_t upper;
	unsigned tag;

	memzero(t->host_regs,sizeof(t->host_regs));
	memzero(t->desc_storage,sizeof(t->desc_storage));
	memzero(t->trans_storage,sizeof(t->trans_storage));
	t->device=(device){.data=t};
	t->host_regs[CQHCI_CAP]=CQHCI_CAP_TASK_DESC_SZ_128;
	check(t,!cqhci_init(&t->cqhci,&t->device,t->host_regs,
			    sizeof(t->host_regs),&cfg,&crypto_test_ops),
	      "allocate a 128-bit task descriptor table");
	check(t,!cqhci_tag_alloc(&t->cqhci,NULL,&tag),
	      "allocate a crypto tag");
	check(t,!cqhci_set_crypto_desc(&t->cqhci,tag,&crypto),
	      "encode the crypto context in the descriptor");
	memcpy(&upper,cqhci_task_desc(&t->cqhci,tag)+8,sizeof(upper));
	check(t,upper==(CQHCI_CRYPTO_ENABLE|CQHCI_CRYPTO_DUN(0x99)),
	      "the descriptor carries the enable bit and 32-bit DUN");
	crypto.dun[0]=UINT64_C(0x100000000);
	check(t,cqhci_set_crypto_desc(&t->cqhci,tag,&crypto)==EOVERFLOW,
	      "a wide DUN is refused for a queued descriptor");
	cqhci_tag_free(&t->cqhci,tag);
	cqhci_release(&t->cqhci);

	cfg.dma64=false;
	t->host_regs[CQHCI_CAP]=0;
	memzero(&t->cqhci,sizeof(t->cqhci));
	check(t,!cqhci_init(&t->cqhci,&t->device,t->host_regs,
			    sizeof(t->host_regs),&cfg,&crypto_test_ops),
	      "allocate a 64-bit task descriptor table");
	check(t,!cqhci_tag_alloc(&t->cqhci,NULL,&tag),
	      "allocate a tag on the narrow table");
	crypto.dun[0]=1U;
	check(t,cqhci_set_crypto_desc(&t->cqhci,tag,&crypto)==ENOTSUP,
	      "crypto needs the 128-bit task descriptor form");
	cqhci_tag_free(&t->cqhci,tag);
	cqhci_release(&t->cqhci);
}

static void sdhci_crypto_test_release(sdhci_crypto_test *t)
{
	qcom_ice ice = {
		.provider = true, .ready = true,
		.hardware_supported = true, .users = 1,
	};
	int r;

	spinlock_init(&ice.lock);
	mutex_init(&ice.state_lock, "sdhci-crypto-ice");
	t->sdhci.offsets = &t->offsets;
	t->sdhci.core_base = t->host_regs;
	t->offsets.pwrctl_mask = 0x100U;
	t->device.data = &t->sdhci;
	t->sdhci.crypto_initialized = true;
	t->sdhci.ice = &ice;
	check(t, !blk_crypto_profile_init(&t->sdhci.crypto, 1),
	      "allocate an SDCC crypto profile for the release test");
	t->sdhci.crypto.active_users = 1;
	r = qcom_sdhci_crypto_release(&t->sdhci);
	check(t, r == EBUSY && t->sdhci.ice == &ice && ice.users == 1 &&
	      t->sdhci.crypto_initialized,
	      "a busy SDCC profile keeps its ICE reference");
	t->sdhci.crypto.active_users = 0;
	check(t, !qcom_sdhci_crypto_release(&t->sdhci) &&
	      !t->sdhci.crypto_initialized && !t->sdhci.ice && !ice.users,
	      "a retried SDCC crypto release completes the cleanup");

	/*
	 * Fault injection through the remove callback: a busy crypto profile
	 * stops it before anything is released, and the retry finishes.
	 */
	t->sdhci.crypto_initialized = true;
	t->sdhci.ice = &ice;
	ice.users = 1;
	spinlock_init(&ice.lock);
	check(t, !blk_crypto_profile_init(&t->sdhci.crypto, 1),
	      "allocate an SDCC crypto profile for the remove test");
	t->sdhci.crypto.active_users = 1;
	r = qcom_sdhci_remove(&t->device);
	check(t, r == EBUSY && t->sdhci.ice == &ice && ice.users == 1 &&
	      t->sdhci.crypto_initialized,
	      "SDCC remove keeps ICE while its crypto profile is busy");
	t->sdhci.crypto.active_users = 0;
	check(t, !qcom_sdhci_remove(&t->device) &&
	      !t->sdhci.crypto_initialized && !t->sdhci.ice && !ice.users,
	      "a retried SDCC remove finishes and stays idempotent");
	qcom_sdhci_release(&t->sdhci);
}

static int sdhci_crypto_selftest(void){
	sdhci_crypto_test*t=zalloc(sizeof(*t));
	unsigned failed;
	if(!t)return ENOMEM;
	t->sdhci.base=t->host_regs;
	t->sdhci.cqe_base=t->cqe_regs;
	t->sdhci.cqe_length=sizeof(t->cqe_regs);
	sdhci_crypto_test_dun(t);
	sdhci_crypto_test_config(t);
	sdhci_crypto_test_request(t);
	sdhci_crypto_test_desc(t);
	sdhci_crypto_test_release(t);
	log_info("=== SDCC crypto self test: %u passed, %u failed ===",
		 t->passed,t->failed);
	failed=t->failed;
	free(t);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_sdhci_crypto,"qcom-sdhci-crypto",
			 "SDCC inline encryption",sdhci_crypto_selftest,
			 SELFTEST_DEFAULT);
