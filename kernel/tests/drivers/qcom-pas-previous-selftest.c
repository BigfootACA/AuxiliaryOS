/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-pas-previous-test"
#include<kernel/tests/selftest.h>
#include"../../drivers/remoteproc/qcom-q6v5-pas/qcom-q6v5-pas.h"
#include"../../drivers/soc/qcom/smp2p/qcom-smp2p.h"

/*
 * A remote a previous system left running is stopped before anything is
 * loaded, in the order a subsystem restart uses; one that cannot be shut down,
 * or whose state cannot be read, is not loaded. The hardware steps are
 * recorded as letters: S stop handshake, M main PAS shutdown, D DTB PAS
 * shutdown, L SMEM lock release. The SCM assignments and the DT regions go
 * through the driver's own code with only the SCM call and the DT lookup
 * replaced.
 */
#define ASSIGN_MAX 8U

struct previous_fixture{
	qcom_pas pas;
	device dev;
	int running_error;
	bool running;
	int stop_error;
	int main_errors[4];	/* the main shutdown's answers, in order; then 0 */
	unsigned main_calls;
	int dtb_errors[4];
	unsigned dtb_calls;
	int smem_error;
	char steps[32];
	unsigned count;
	int assign_errors[ASSIGN_MAX];
	unsigned assigns;
	uint64_t assign_source[ASSIGN_MAX];
	uint64_t assign_dest[ASSIGN_MAX];
	uint64_t assign_phys[ASSIGN_MAX];
};

static struct previous_fixture*current;

static struct previous_fixture*fixture_of(qcom_pas*pas){
	return container_of(pas,struct previous_fixture,pas);
}

static void step(struct previous_fixture*f,char value){
	if(f->count+1U<sizeof(f->steps))f->steps[f->count++]=value,f->steps[f->count]=0;
}

static int fake_left_running(qcom_pas*pas,bool*running){
	struct previous_fixture*f=fixture_of(pas);
	*running=f->running_error?false:f->running;
	return f->running_error;
}

static int fake_stop(qcom_pas*pas){
	struct previous_fixture*f=fixture_of(pas);
	step(f,'S');
	return f->stop_error;
}

static int fake_shutdown(qcom_pas*pas,unsigned pas_id){
	struct previous_fixture*f=fixture_of(pas);
	if(pas_id==pas->desc->dtb_pas_id){
		step(f,'D');
		return f->dtb_calls<4U?f->dtb_errors[f->dtb_calls++]:0;
	}
	step(f,'M');
	return f->main_calls<4U?f->main_errors[f->main_calls++]:0;
}

static int fake_release_smem(qcom_pas*pas){
	struct previous_fixture*f=fixture_of(pas);
	step(f,'L');
	return f->smem_error;
}

static const qcom_pas_previous_ops fake_ops={
	.left_running=fake_left_running,
	.stop=fake_stop,
	.shutdown=fake_shutdown,
	.release_smem=fake_release_smem,
};

/* As TZ: a refused call leaves the owners as they were; an accepted one hands the region over. */
static int fake_assign(uint64_t physical,size_t size,uint64_t*owners,const qcom_scm_vmperm*perm,unsigned count){
	struct previous_fixture*f=current;
	uint64_t dest=0;
	unsigned index;
	int r;
	(void)size;
	if(!f||(index=f->assigns++)>=ASSIGN_MAX)return EOVERFLOW;
	for(unsigned i=0;i<count;i++)dest|=UINT64_C(1)<<perm[i].vmid;
	f->assign_source[index]=*owners;
	f->assign_dest[index]=dest;
	f->assign_phys[index]=physical;
	if((r=f->assign_errors[index])==0)*owners=dest;
	return r;
}

static int fake_region(qcom_pas*pas,unsigned index,uint64_t*physical,size_t*size){
	(void)pas;
	*physical=UINT64_C(0x80000000)+(uint64_t)index*0x100000U;
	*size=0x100000;
	return 0;
}

static const qcom_pas_data plain_desc={.pas_id=1,.dtb_pas_id=0x24};
static const qcom_pas_data decrypt_desc={.pas_id=4,.dtb_pas_id=0x26,.decrypt_shutdown=true};
/* As an MPSS: two regions handed to MSS-MSA alone. */
static const qcom_pas_data owned_desc={.pas_id=4,.dtb_pas_id=0x26,
	.region_assign_idx=2,.region_assign_count=2,.region_assign_vmid=QCOM_SCM_VMID_MSS_MSA};
static const qcom_pas_data shared_desc={.pas_id=18,
	.region_assign_idx=2,.region_assign_count=1,.region_assign_vmid=QCOM_SCM_VMID_CDSP,.region_assign_shared=true};

static void fixture_init(struct previous_fixture*f,const qcom_pas_data*desc,bool running){
	memzero(f,sizeof(*f));
	strlcpy(f->dev.id,"remoteproc-test",sizeof(f->dev.id));
	f->pas.dev=&f->dev;
	f->pas.desc=desc;
	f->pas.rproc.private=&f->pas;
	f->pas.previous_ops=&fake_ops;
	f->pas.assign_mem=fake_assign;
	f->pas.region=fake_region;
	f->running=running;
	current=f;
}

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

/*
 * The ready line as the q6v5 core reads it: bit 1 of an inbound entry on a
 * private SMP2P domain, which a remote publishes when it starts. The stop,
 * shutdown and SMEM steps stay recorded.
 */
#define READY_FDT_SIZE 4096U
#define READY_BIT 1U
#define READY_INDEX 2U	/* the q6v5 core's interrupts: wdog, fatal, ready */

struct ready_line{
	uint64_t storage[READY_FDT_SIZE/sizeof(uint64_t)];	/* libfdt wants it 8-byte aligned */
	qcom_smp2p smp2p;
	smp2p_entry entry;
	uint8_t inbound[SMP2P_ITEM_SIZE];
	fdt tree;
	irq_domain*domain;
	unsigned irq;
	bool mapped;
};

static int ready_line_init(struct ready_line*l){
	int node;
	memzero(l,sizeof(*l));
	l->tree=l->storage;
	if(fdt_create_empty_tree(l->tree,READY_FDT_SIZE))return EIO;
	if((node=fdt_add_subnode(l->tree,0,"smp2p-ready"))<0)return EIO;
	l->smp2p=(qcom_smp2p){.in=l->inbound,.in_size=sizeof(l->inbound),.local_pid=SMP2P_APPS_PID,.remote_pid=1};
	/* No value: the remote has not published the entry, as on a cold boot. */
	l->entry=(smp2p_entry){.smp2p=&l->smp2p,.inbound=true};
	memcpy(l->entry.name,"master-kernel",sizeof("master-kernel"));
	spinlock_init(&l->entry.lock);
	l->entry.irqchip=(irq_chip){
		.name="pas-ready-test",.data=&l->entry,.enable=smp2p_irq_enable,.disable=smp2p_irq_disable,
		.set_type=smp2p_irq_set_type,.get_state=smp2p_irq_get_irqchip_state,
	};
	l->smp2p.entries=&l->entry;
	l->smp2p.inbound_count=1;
	l->domain=irq_domain_create("pas-ready-test",l->tree,node,32,&l->entry.irqchip,&smp2p_irq_domain_ops,&l->entry,NULL,0);
	if(!l->domain)return errno?:ENOMEM;
	if((node=irq_domain_create_mapping(l->domain,READY_BIT,IRQ_TYPE_EDGE_RISING,&l->irq))!=0)return node;
	l->mapped=true;
	return 0;
}

/* The remote started: its entry is published with these bits. */
static void ready_line_publish(struct ready_line*l,uint32_t value){
	l->entry.value=l->inbound+SMP2P_ENTRY_VALUE_OFFSET(0);
	smp2p_write_le32(l->entry.value,value);
}

static int ready_line_cleanup(struct ready_line*l){
	int r=0;
	if(l->domain&&l->mapped)r=irq_domain_dispose_mappings(l->domain);
	l->mapped=false;
	if(!r&&l->domain)r=irq_domain_remove(l->domain);
	l->domain=NULL;
	return r;
}

static int chain_left_running(qcom_pas*pas,bool*running){
	return qcom_q6v5_left_running(&pas->q6v5,running);
}

static const qcom_pas_previous_ops chain_ops={
	.left_running=chain_left_running,
	.stop=fake_stop,
	.shutdown=fake_shutdown,
	.release_smem=fake_release_smem,
};

static int failing_gpio_get(gpio_chip*chip,unsigned offset){
	(void)chip;
	(void)offset;
	return -EIO;
}

static int failing_gpio_input(gpio_chip*chip,unsigned offset){
	(void)chip;
	(void)offset;
	return 0;
}

static int failing_gpio_set(gpio_chip*chip,unsigned offset,bool value){
	(void)chip;
	(void)offset;
	(void)value;
	return 0;
}

static const gpio_ops failing_gpio_ops={
	.get=failing_gpio_get,.set=failing_gpio_set,
	.direction_input=failing_gpio_input,.direction_output=failing_gpio_set,
};

static void legacy_ready_cases(struct previous_fixture*f){
	device dev={.status=DEVICE_STARTED};
	gpio_chip chip={.label="pas-legacy-ready-test",.dev=&dev,.ops=&failing_gpio_ops,.ngpio=1,.base=-1};
	gpio_desc*ready;
	bool running=true;
	int r;
	strlcpy(dev.id,"pas-legacy-ready-test",sizeof(dev.id));
	r=gpiochip_add(&chip);
	check(!r,"register a legacy ready GPIO that fails reads");
	if(r)return;
	ready=gpio_to_desc(&chip,0,0);
	check(ready!=NULL,"acquire the failing legacy ready GPIO");
	if(ready){
		fixture_init(f,&plain_desc,false);
		f->pas.q6v5.legacy_gpio=true;
		f->pas.q6v5.gpio[READY_INDEX]=ready;
		r=qcom_q6v5_left_running(&f->pas.q6v5,&running);
		check(r==EIO&&!running,"a failed legacy ready GPIO read returns an error, not running");
		gpiod_put(ready);
	}
	check(!gpiochip_remove(&chip),"remove the failing legacy ready GPIO");
}

static void chain_init(struct previous_fixture*f,struct ready_line*l,bool registered){
	fixture_init(f,&plain_desc,false);
	f->pas.previous_ops=&chain_ops;
	f->pas.q6v5.irq[READY_INDEX]=l->irq;
	f->pas.q6v5.irq_registered[READY_INDEX]=registered;
}

/* r5: a cold boot's remote has published nothing; a warm one is stopped; no SMP2P device refuses. */
static void ready_line_cases(struct previous_fixture*f){
	struct ready_line*l=zalloc(sizeof(*l));
	bool running=true;
	int r;
	if(!l||(r=ready_line_init(l))!=0){
		if(l)log_error("ready line: %s",strerror(r));
		check(false,"build a private SMP2P ready line");
		if(l)(void)ready_line_cleanup(l);
		free(l);
		return;
	}
	chain_init(f,l,true);
	r=qcom_q6v5_left_running(&f->pas.q6v5,&running);
	check(!r&&!running,"cold boot: a remote that has not published its SMP2P entry is not running");
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!f->count&&!f->assigns,"cold boot: with no SMP2P entry published the load goes on and nothing is stopped");

	ready_line_publish(l,0);
	chain_init(f,l,true);
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!f->count,"a published entry with ready low is a remote that is not running");

	ready_line_publish(l,BIT(READY_BIT));
	chain_init(f,l,true);
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!strcmp(f->steps,"SMLD"),"warm start: a published entry with ready set is stopped and shut down first");

	/* No SMP2P device: its interrupt was never mapped, so the q6v5 core has no ready line. */
	chain_init(f,l,false);
	r=qcom_pas_stop_previous(&f->pas);
	check(r==ENODEV&&!f->count,"without an SMP2P device the ready line cannot be read: the load is refused");

	/* An SMP2P device that went away: the line is gone, not unpublished. */
	check(!ready_line_cleanup(l),"remove the SMP2P ready line");
	chain_init(f,l,true);
	r=qcom_pas_stop_previous(&f->pas);
	check(r!=0&&!f->count,"a ready line whose SMP2P domain is gone refuses the load");
	free(l);
}

/* Whether what the previous system started may still run, as asked before its memory is used. */
static void previous_running_cases(struct previous_fixture*f){
	static const qcom_pas_data silent_desc={.pas_id=1,.no_q6v5=true};
	static const remoteproc_ops asked={.previous_running=qcom_pas_previous_running},silent={0};
	int r;
	fixture_init(f,&plain_desc,true);
	check(qcom_pas_previous_running(&f->pas.rproc),"a remote whose ready is up may still run the old image");
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!qcom_pas_previous_running(&f->pas.rproc),"once shut down it does not, though its ready stays up");
	fixture_init(f,&plain_desc,false);
	check(!qcom_pas_previous_running(&f->pas.rproc),"a remote whose ready is low runs nothing");
	fixture_init(f,&plain_desc,false);
	f->running_error=ENODEV;
	check(qcom_pas_previous_running(&f->pas.rproc),"a ready line that cannot be read counts as running");
	fixture_init(f,&plain_desc,true);
	f->main_errors[0]=EIO;
	r=qcom_pas_stop_previous(&f->pas);
	f->running=false;
	check(r==EIO&&qcom_pas_previous_running(&f->pas.rproc),"a refused shutdown counts as running, even with ready low");
	fixture_init(f,&plain_desc,true);
	f->pas.started_here=true;
	check(!qcom_pas_previous_running(&f->pas.rproc),"a remote started again here runs our image");
	fixture_init(f,&silent_desc,false);
	check(qcom_pas_previous_running(&f->pas.rproc),"a remote without a ready signal counts as running");
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&qcom_pas_previous_running(&f->pas.rproc),"until it was started here");

	fixture_init(f,&plain_desc,false);
	f->pas.rproc.ops=&asked;
	mutex_init(&f->pas.rproc.operation_lock,"pas-previous-test");
	check(!remoteproc_previous_running(&f->pas.rproc),"the core passes the driver's answer on");
	check(!mutex_trylock(&f->pas.rproc.operation_lock)&&remoteproc_previous_running(&f->pas.rproc),
		"a remote being started or stopped counts as running");
	mutex_unlock(&f->pas.rproc.operation_lock);
	f->pas.rproc.ops=&silent;
	check(remoteproc_previous_running(&f->pas.rproc),"a driver that cannot tell counts as running");
}

static int qcom_pas_previous_selftest(void){
	static const firmware image={0};
	struct previous_fixture*f=zalloc(sizeof(*f));
	const uint64_t mss=UINT64_C(1)<<QCOM_SCM_VMID_MSS_MSA,hlos=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	int r;
	if(!f)return ENOMEM;
	passed=failed=0;

	fixture_init(f,&plain_desc,false);
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!f->count&&!f->assigns,"a remote whose ready is low (a cold boot) is left alone");

	fixture_init(f,&plain_desc,true);
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!strcmp(f->steps,"SMLD"),
		"a running remote is asked to stop, its main PAS shut down and its lock released, then its DTB PAS");

	fixture_init(f,&plain_desc,true);
	f->pas.started_here=true;
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!f->count,"ready left up by a remote this system stopped itself is not a previous system's image");

	fixture_init(f,&plain_desc,true);
	f->stop_error=ETIMEDOUT;
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!strcmp(f->steps,"SMLD"),
		"a stop handshake that times out still shuts the remote down, as a subsystem restart does");

	/* Review 1: a ready level that cannot be read is not a cold boot. */
	fixture_init(f,&plain_desc,true);
	f->running_error=ENODEV;
	r=qcom_pas_stop_previous(&f->pas);
	check(r==ENODEV&&!f->count&&f->pas.previous_main_pending&&f->pas.previous_dtb_pending&&
		qcom_pas_holds_resources(&f->pas.rproc),
		"a ready line that cannot be read refuses the load and retains uncertain previous state");
	r=qcom_pas_stop(&f->pas.rproc);
	check(!r&&!strcmp(f->steps,"MLD")&&!f->pas.previous_main_pending&&!f->pas.previous_dtb_pending,
		"failed-handoff cleanup shuts down the uncertain previous remote");
	fixture_init(f,&plain_desc,true);
	f->running_error=ENODEV;
	r=qcom_pas_load(&f->pas.rproc,&image);
	check(r==ENODEV&&!f->pas.firmware&&!f->pas.boot_lock_held,
		"loading while the ready line cannot be read fails before any image is taken");

	fixture_init(f,&plain_desc,true);
	f->main_errors[0]=EIO;
	r=qcom_pas_stop_previous(&f->pas);
	check(r==EIO&&!strcmp(f->steps,"SM")&&f->pas.previous_main_pending,
		"a remote that cannot be shut down fails, without a DTB shutdown or a lock release");
	f->running=false;
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!strcmp(f->steps,"SMMLD")&&!f->pas.previous_main_pending&&!f->pas.previous_dtb_pending,
		"the next load finishes the pending shutdown even though ready has gone low");

	fixture_init(f,&plain_desc,true);
	f->main_errors[0]=EIO;
	r=qcom_pas_load(&f->pas.rproc,&image);
	check(r==EIO&&!f->pas.firmware&&!f->pas.boot_lock_held&&!strcmp(f->steps,"SM"),
		"loading over a remote that cannot be shut down fails before any image is taken");

	/* Review 3: the decrypt retry of the normal stop path. */
	fixture_init(f,&decrypt_desc,true);
	f->main_errors[0]=EINVAL,f->main_errors[1]=EINVAL;
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&f->main_calls==3&&!strcmp(f->steps,"SMMMLD"),
		"a remote still decrypting is retried on EINVAL as a normal stop does");
	fixture_init(f,&plain_desc,true);
	f->main_errors[0]=EINVAL;
	r=qcom_pas_stop_previous(&f->pas);
	check(r==EINVAL&&f->main_calls==1,"without decrypt_shutdown an EINVAL is not retried");

	/* Review 4: a DTB PAS left running stays pending until it is shut down. */
	fixture_init(f,&plain_desc,true);
	f->dtb_errors[0]=EBUSY,f->dtb_errors[1]=EBUSY;
	r=qcom_pas_stop_previous(&f->pas);
	check(r==EBUSY&&!strcmp(f->steps,"SMLD")&&!f->pas.previous_main_pending&&f->pas.previous_dtb_pending,
		"a DTB PAS that cannot be shut down refuses the load and stays pending");
	f->running=false;
	r=qcom_pas_load(&f->pas.rproc,&image);
	check(r==EBUSY&&!f->pas.firmware&&!strcmp(f->steps,"SMLDD"),
		"a retried load with ready low still refuses while the DTB PAS cannot be shut down");
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!strcmp(f->steps,"SMLDDD")&&!f->pas.previous_dtb_pending,
		"the pending DTB shutdown is finished before the next load proceeds");

	fixture_init(f,&plain_desc,true);
	f->smem_error=ENOENT;
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!strcmp(f->steps,"SMLD"),"a SMEM lock that cannot be released does not stop the load");

	/* Review 2: regions a previous system handed to the remote's VM come back. */
	fixture_init(f,&owned_desc,true);
	f->assign_errors[1]=EINVAL;
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!strcmp(f->steps,"SMLD")&&f->assigns==2&&f->pas.previous_reclaimed,
		"after the shutdown each non-shared region is offered back from the remote's VM");
	check(f->assign_source[0]==mss&&f->assign_dest[0]==hlos&&f->assign_phys[0]==UINT64_C(0x80200000)&&
		f->assign_source[1]==mss&&f->assign_phys[1]==UINT64_C(0x80300000),
		"a region is taken back from MSS-MSA to HLOS alone; one TZ refuses is already HLOS's");
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&f->assigns==2,"regions are taken back once, not on every load");
	r=qcom_pas_assign_memory(&f->pas);
	check(!r&&f->assigns==4&&f->assign_source[2]==hlos&&f->assign_dest[2]==mss&&f->pas.assigned_count==2,
		"the load then assigns the regions from HLOS as usual");
	r=qcom_pas_unassign_memory(&f->pas);
	check(!r&&f->assigns==6&&f->assign_source[4]==mss&&f->assign_dest[4]==hlos&&!f->pas.assigned_count,
		"and a stop hands them back to HLOS");

	fixture_init(f,&owned_desc,false);
	f->assign_errors[0]=EINVAL,f->assign_errors[1]=EINVAL;
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!f->count&&f->assigns==2,"after a cold boot TZ refuses both offers and the load goes on");

	fixture_init(f,&owned_desc,false);
	f->assign_errors[0]=EIO;
	r=qcom_pas_load(&f->pas.rproc,&image);
	check(r==EIO&&!f->pas.firmware&&!f->pas.previous_reclaimed,
		"a region that cannot be taken back refuses the load");

	fixture_init(f,&shared_desc,true);
	r=qcom_pas_stop_previous(&f->pas);
	check(!r&&!f->assigns,"a shared region, whose owners are not known, is not offered back");

	/* A shared region a previous system shared with owners only it knew is kept as it is. */
	fixture_init(f,&shared_desc,false);
	f->assign_errors[0]=EINVAL;
	r=qcom_pas_assign_memory(&f->pas);
	check(!r&&f->assigns==1&&f->assign_source[0]==hlos&&
		f->assign_dest[0]==(hlos|(UINT64_C(1)<<QCOM_SCM_VMID_CDSP))&&
		f->pas.assigned_count==1&&!f->pas.region_assign_owners[0],
		"TZ refusing a shared region from HLOS keeps the previous sharing");
	r=qcom_pas_unassign_memory(&f->pas);
	check(!r&&f->assigns==2&&f->assign_source[1]==(hlos|(UINT64_C(1)<<QCOM_SCM_VMID_CDSP))&&f->assign_dest[1]==hlos&&
		!f->pas.region_assign_kept[0]&&!f->pas.assigned_count,
		"a shared region the previous OS assigned is returned to HLOS on handoff");
	fixture_init(f,&shared_desc,false);
	f->assign_errors[0]=EINVAL,f->assign_errors[1]=EINVAL;
	r=qcom_pas_assign_memory(&f->pas);
	if(!r)r=qcom_pas_unassign_memory(&f->pas);
	check(r==EINVAL&&f->assigns==2&&f->pas.region_assign_kept[0]&&f->pas.assigned_count==1,
		"a refused return keeps the previous sharing and stays tracked");
	fixture_init(f,&shared_desc,false);
	f->assign_errors[0]=EINVAL;
	r=qcom_pas_assign_memory(&f->pas);
	f->pas.main_started=true;
	if(!r)r=qcom_pas_unassign_memory(&f->pas);
	check(r==EBUSY&&f->assigns==1&&f->pas.region_assign_kept[0]&&f->pas.assigned_count==1,
		"a kept region is not returned while the remote runs and stays tracked");
	f->pas.main_started=false,f->pas.dtb_started=true;
	r=qcom_pas_unassign_memory(&f->pas);
	check(r==EBUSY&&f->assigns==1&&f->pas.assigned_count==1,"nor while its DTB image runs");
	f->pas.dtb_started=false;
	r=qcom_pas_unassign_memory(&f->pas);
	check(!r&&f->assigns==2&&f->assign_source[1]==(hlos|(UINT64_C(1)<<QCOM_SCM_VMID_CDSP))&&f->assign_dest[1]==hlos&&
		!f->pas.region_assign_kept[0]&&!f->pas.assigned_count,
		"once the remote has stopped, the kept region is returned exactly once");
	r=qcom_pas_unassign_memory(&f->pas);
	check(!r&&f->assigns==2,"and is not returned again");
	fixture_init(f,&shared_desc,false);
	f->assign_errors[0]=EIO;
	r=qcom_pas_assign_memory(&f->pas);
	check(r==EIO&&!f->pas.assigned_count,"any other refusal of a shared region still fails the load");
	fixture_init(f,&owned_desc,false);
	f->pas.previous_reclaimed=true;
	f->assign_errors[0]=EINVAL;
	r=qcom_pas_assign_memory(&f->pas);
	check(r==EINVAL&&!f->pas.assigned_count,"a non-shared region TZ refuses is not kept");
	fixture_init(f,&owned_desc,false);
	f->assign_errors[1]=EIO,f->assign_errors[2]=EIO;
	r=qcom_pas_assign_memory(&f->pas);
	check(r==EIO&&f->assigns==3U&&f->pas.assigned_count==1U,
		"a failed rollback keeps the assigned prefix tracked");
	f->assign_errors[3]=0;
	r=qcom_pas_assign_memory(&f->pas);
	check(!r&&f->assigns==4U&&f->pas.assigned_count==2U&&
		f->assign_source[3]==hlos,
		"a retry assigns only the missing region after a partial rollback");

	previous_running_cases(f);
	legacy_ready_cases(f);
	ready_line_cases(f);

	free(f);
	current=NULL;
	log_info("Qualcomm PAS previous-system stop: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pas_previous,"qcom-pas-previous","Qualcomm PAS stop of a remote a previous system left running",
	qcom_pas_previous_selftest,SELFTEST_DEFAULT);
