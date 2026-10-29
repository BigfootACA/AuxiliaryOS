/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm UFS interrupt dispatch, accounting and dual instances. */
#include"../../drivers/storage/ufs/ufs-qcom/ufs-qcom.h"
#include<kernel/core/irq.h>
#include<kernel/tests/selftest.h>

#define UFS_IRQ_TEST_REGS 0x1000U
#define UFS_IRQ_TEST_INSTANCES 2U

typedef struct ufs_irq_instance{
	qcom_ufs q;
	uint8_t registers[UFS_IRQ_TEST_REGS];
	uint8_t sq[QCOM_UFS_MCQ_DEPTH*sizeof(qcom_ufs_utrd)];
	uint8_t cq[QCOM_UFS_MCQ_DEPTH*sizeof(qcom_ufs_cqe)];
	unsigned irq;
}ufs_irq_instance;

typedef struct ufs_irq_test{
	irq_domain*domain;
	irq_chip chip;
	ufs_irq_instance instance[UFS_IRQ_TEST_INSTANCES];
	unsigned eois;
	unsigned passed,failed;
}ufs_irq_test;

static void ufs_irq_eoi(irq_data*data,uint64_t token){
	ufs_irq_test*t=data->chip_data;
	(void)token;
	if(t)t->eois++;
}

static void ufs_irq_check(ufs_irq_test*t,bool ok,const char*what){
	if(ok)t->passed++;
	else t->failed++,log_error("FAIL: %s",what);
}

static void ufs_irq_setup_instance(ufs_irq_test*t,unsigned index){
	ufs_irq_instance*instance=&t->instance[index];
	qcom_ufs*q=&instance->q;

	memzero(instance->registers,sizeof(instance->registers));
	memzero(instance->sq,sizeof(instance->sq));
	memzero(instance->cq,sizeof(instance->cq));
	*q=(qcom_ufs){
		.base=instance->registers,
		.length=sizeof(instance->registers),
		.physical=0x10000000U+(uint64_t)index*0x2000000U,
		.capabilities=UFS_CAP_MCQ,
		.mcq_sq=(qcom_ufs_utrd*)instance->sq,
		.mcq_sq_dma=0x420000U+(uint64_t)index*0x100000U,
		.mcq_cq=(qcom_ufs_cqe*)instance->cq,
		.mcq_cq_dma=0x421000U+(uint64_t)index*0x100000U,
		.hci_version=UFS_HCI_VERSION_20,
	};
	qcom_ufs_write(q,UFS_REG_MCQ_CAPABILITIES,2U<<16);
	qcom_ufs_write(q,2U*0x200U+UFS_MCQ_REG_SQDAO,0x500U);
	qcom_ufs_write(q,2U*0x200U+UFS_MCQ_REG_SQISAO,0x540U);
	qcom_ufs_write(q,2U*0x200U+UFS_MCQ_REG_CQDAO,0x580U);
	qcom_ufs_write(q,2U*0x200U+UFS_MCQ_REG_CQISAO,0x5c0U);
	ufs_irq_check(t,!qcom_ufs_setup_mcq(q)&&q->mcq_enabled,
		      "configure an MCQ queue for the interrupt instance");
}

static void ufs_irq_test_body(ufs_irq_test*t){
	ufs_irq_instance*first=&t->instance[0];
	ufs_irq_instance*second=&t->instance[1];
	qcom_ufs*q0=&first->q;
	qcom_ufs*q1=&second->q;

	ufs_irq_check(t,qcom_ufs_irq_register(NULL,first->irq)==EINVAL,
		      "reject an interrupt registration without controller state");
	ufs_irq_check(t,qcom_ufs_irq_init(NULL)==EINVAL,
		      "reject interrupt setup without controller state");
	ufs_irq_check(t,!qcom_ufs_irq_register(q0,first->irq),
		      "register the first controller interrupt");
	ufs_irq_check(t,qcom_ufs_irq_register(q0,first->irq)==EBUSY,
		      "reject a second registration on one controller");
	ufs_irq_check(t,!qcom_ufs_irq_register(q1,second->irq),
		      "register the second controller interrupt");
	ufs_irq_check(t,qcom_ufs_read(q0,UFS_REG_INTERRUPT_ENABLE)!=0U&&
		      qcom_ufs_read(q1,UFS_REG_INTERRUPT_ENABLE)!=0U,
		      "enable controller interrupt sources on both instances");
	q0->mcq_enabled = false;
	qcom_ufs_release_mcq(q0);
	ufs_irq_check(t, !qcom_ufs_setup_mcq(q0) && q0->mcq_enabled &&
		      qcom_ufs_read(q0, UFS_REG_INTERRUPT_ENABLE) ==
		      QCOM_UFS_IRQ_MASK,
		      "reconfiguring MCQ preserves the registered interrupt mask");

	qcom_ufs_mcq_write(q0,QCOM_UFS_MCQ_CQD,sizeof(uint32_t),
			   2U*sizeof(qcom_ufs_cqe));
	qcom_ufs_write(q0,UFS_REG_INTERRUPT_STATUS,UFS_INT_MCQ_CQ_EVENT);
	ufs_irq_check(t,irq_dispatch_domain(t->domain,1,1)&&
		      q0->irq_completions==1U&&
		      q0->irq_esi==2U*sizeof(qcom_ufs_cqe)&&
		      q0->irq_status==UFS_INT_MCQ_CQ_EVENT&&
		      !q1->irq_completions&&!q1->irq_status,
		      "dispatch an MCQ event to the owning controller only");

	/*
	 * Interrupt status is write-one-to-clear; a RAM fixture latches the ack,
	 * so the test clears the line before the next dispatch.
	 */
	qcom_ufs_write(q0,UFS_REG_INTERRUPT_STATUS,0);
	ufs_irq_check(t,!irq_dispatch_domain(t->domain,1,1)&&
		      q0->irq_completions==1U,
		      "a cleared status is not claimed as an interrupt");

	/*
	 * The polling owner holds mcq_inflight from submission until it has
	 * retired the CQE.  An interrupt in that window only accounts for the
	 * event and must leave the queue tail and head untouched.
	 */
	q0->mcq_inflight = true;
	qcom_ufs_mcq_write(q0, QCOM_UFS_MCQ_CQD, sizeof(uint32_t),
			   5U * sizeof(qcom_ufs_cqe));
	qcom_ufs_write(q0, UFS_REG_INTERRUPT_STATUS, UFS_INT_MCQ_CQ_EVENT);
	ufs_irq_check(t, irq_dispatch_domain(t->domain, 1, 1) &&
		      q0->irq_completions == 2U &&
		      q0->irq_esi == 2U * sizeof(qcom_ufs_cqe) &&
		      !q0->mcq_cq_head,
		      "an interrupt skips the CQ tail owned by the poller");
	q0->mcq_inflight = false;
	qcom_ufs_write(q0, UFS_REG_INTERRUPT_STATUS, 0);
	qcom_ufs_mcq_write(q0, QCOM_UFS_MCQ_CQD, sizeof(uint32_t),
			   3U * sizeof(qcom_ufs_cqe));
	qcom_ufs_write(q0, UFS_REG_INTERRUPT_STATUS, UFS_INT_MCQ_CQ_EVENT);
	ufs_irq_check(t, irq_dispatch_domain(t->domain, 1, 1) &&
		      q0->irq_completions == 3U &&
		      q0->irq_esi == 3U * sizeof(qcom_ufs_cqe),
		      "the interrupt observes the CQ tail after the poller retires it");
	qcom_ufs_write(q0, UFS_REG_INTERRUPT_STATUS, 0);

	qcom_ufs_write(q1,UFS_REG_INTERRUPT_STATUS,UFS_INT_UIC_LINK_LOST);
	ufs_irq_check(t,irq_dispatch_domain(t->domain,2,2)&&
		      q1->irq_errors==1U&&!q0->irq_errors,
		      "account a fatal link interrupt on the second controller only");
	qcom_ufs_write(q1,UFS_REG_INTERRUPT_STATUS,0);

	qcom_ufs_irq_release(q0);
	ufs_irq_check(t,!q0->irq_registered&&
		      qcom_ufs_read(q0,UFS_REG_INTERRUPT_ENABLE)==0U,
		      "release the first interrupt and mask its sources");
	qcom_ufs_write(q0,UFS_REG_INTERRUPT_STATUS,UFS_INT_MCQ_CQ_EVENT);
	ufs_irq_check(t,!irq_dispatch_domain(t->domain,1,1)&&
		      q0->irq_completions == 3U,
		      "a released controller no longer claims its interrupt");
	qcom_ufs_mcq_write(q1,QCOM_UFS_MCQ_CQD,sizeof(uint32_t),
			   3U*sizeof(qcom_ufs_cqe));
	qcom_ufs_write(q1,UFS_REG_INTERRUPT_STATUS,UFS_INT_MCQ_IAG_EVENT);
	ufs_irq_check(t,irq_dispatch_domain(t->domain,2,2)&&
		      q1->irq_completions==1U&&
		      q1->irq_esi==3U*sizeof(qcom_ufs_cqe),
		      "the remaining controller keeps working after one is released");
	qcom_ufs_irq_release(q1);
}

static int ufs_irq_selftest(void){
	ufs_irq_test*t=zalloc(sizeof(*t));
	unsigned failed;
	int r;

	if(!t)return ENOMEM;
	t->chip=(irq_chip){.name="ufs-qcom-irq-test",.eoi=ufs_irq_eoi};
	t->domain=irq_domain_create("ufs-qcom-irq-test",t,0,128,&t->chip,
				    NULL,t,NULL,0);
	if(!t->domain){
		r=errno?:ENOMEM;
		free(t);
		return r;
	}
	for(unsigned i=0;i<UFS_IRQ_TEST_INSTANCES;i++){
		ufs_irq_setup_instance(t,i);
		if(irq_domain_create_mapping(t->domain,i+1U,IRQ_TYPE_LEVEL_HIGH,
					      &t->instance[i].irq)){
			ufs_irq_check(t,false,"map a controller interrupt line");
			continue;
		}
	}
	ufs_irq_test_body(t);
	for(unsigned i=0;i<UFS_IRQ_TEST_INSTANCES;i++)
		if(t->instance[i].q.mcq_enabled){
			t->instance[i].q.mcq_enabled=false;
			qcom_ufs_release_mcq(&t->instance[i].q);
		}
	irq_domain_dispose_mappings(t->domain);
	irq_domain_remove(t->domain);
	log_info("=== Qualcomm UFS IRQ self test: %u passed, %u failed ===",
		 t->passed,t->failed);
	failed=t->failed;
	free(t);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ufs_qcom_irq,"ufs-qcom-irq",
			 "Qualcomm UFS interrupt dispatch",ufs_irq_selftest,
			 SELFTEST_DEFAULT);
