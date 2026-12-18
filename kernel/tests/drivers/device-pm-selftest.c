/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "devpm-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/boot.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/device-snapshot.h>
#include<kernel/core/device-pm.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/mfd.h>
#include<kernel/core/of-tree.h>
#include<kernel/power/suspend.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/base/bus-private.h"
#include"../../drivers/base/pm-private.h"
#include"../../drivers/base/observation-private.h"
#include<stdio.h>

#define LOG_MAX 64
#define MADE_MAX 32

typedef struct pm_fake{
	int probe_error,suspend_error,resume_error;
	unsigned suspends,resumes,sleep_ms;
	completion*probe_entered,*probe_release;
	bool saw_current,domains_at_suspend;
	uint32_t reg;
}pm_fake;

typedef struct pm_entry{device*dev;char op;}pm_entry;

static unsigned passed,failed;
static spinlock log_lock=spinlock_initiator;
static pm_entry entries[LOG_MAX];
static size_t entry_count;
static device*made[MADE_MAX];
static size_t made_count;
static uint64_t tree_storage[1024];
static fdt tree=tree_storage;
static unsigned cancel_after;
static char hw_parent[64];

REGISTER_CMDLINE(devpm_hw_parent){
	.key="devpm_hw_parent=",.type=cmd_cb_str,
	.target.ptr=hw_parent,.val_len=sizeof(hw_parent),
};

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else{failed++;log_error("FAIL: %s",what);}
	return ok;
}

static void record(device*dev,char op){
	spinlock_lock(&log_lock);
	if(entry_count<LOG_MAX)entries[entry_count++]=(pm_entry){dev,op};
	spinlock_unlock(&log_lock);
}

static void pm_log_reset(void){
	spinlock_lock(&log_lock);
	entry_count=0;
	spinlock_unlock(&log_lock);
}

static int position(device*dev,char op){
	for(size_t i=0;i<entry_count;i++)if(entries[i].dev==dev&&entries[i].op==op)return (int)i;
	return -1;
}

static bool before(device*first,device*second,char op){
	int a=position(first,op),b=position(second,op);
	return a>=0&&b>=0&&a<b;
}

static size_t count_op(char op){
	size_t n=0;
	for(size_t i=0;i<entry_count;i++)n+=entries[i].op==op;
	return n;
}

/* Resume runs the suspended set in exactly the reverse order. */
static bool reversed(void){
	size_t s=0,r=0;
	device*suspended[LOG_MAX];
	for(size_t i=0;i<entry_count;i++){
		if(entries[i].op=='S')suspended[s++]=entries[i].dev;
		else if(entries[i].op=='R'&&(r>=s||entries[i].dev!=suspended[s-1-r++]))return false;
	}
	return r==s;
}

static int fake_probe(device*dev){
	pm_fake*fake=dev->data;
	if(fake->probe_entered)complete(fake->probe_entered);
	if(fake->probe_release)while(wait_for_completion(fake->probe_release))task_yield();
	return fake->probe_error;
}

static int fake_remove(device*dev){
	(void)dev;
	return 0;
}

static int fake_suspend(device*dev){
	pm_fake*fake=dev->data;
	char id[64];
	fake->saw_current=device_pm_current(id,sizeof(id))&&!strcmp(id,dev->id);
	fake->domains_at_suspend=dev->domains_deferred;
	record(dev,'S');
	if(fake->sleep_ms)task_msleep(fake->sleep_ms);
	if(fake->suspend_error)return fake->suspend_error;
	fake->suspends++;
	return 0;
}

static int fake_resume(device*dev){
	pm_fake*fake=dev->data;
	record(dev,'R');
	fake->resumes++;
	return fake->resume_error;
}

static int one_suspend(device*dev){(void)dev;return 0;}

static const driver fake_driver={
	.id="devpm-selftest",.name="Device suspend fixture",.type=DRIVER_GENERIC,
	.data_size=sizeof(pm_fake),.probe=fake_probe,.remove=fake_remove,
	.features={.manual_power=true},.suspend=fake_suspend,.resume=fake_resume,
};

static const driver plain_driver={
	.id="devpm-selftest-plain",.name="Device without suspend callbacks",.type=DRIVER_GENERIC,
	.data_size=sizeof(pm_fake),.probe=fake_probe,.remove=fake_remove,
	.features={.manual_power=true},
};

static const driver suspend_only_driver={
	.id="devpm-selftest-suspend-only",.type=DRIVER_GENERIC,.suspend=one_suspend,
};

static const driver resume_only_driver={
	.id="devpm-selftest-resume-only",.type=DRIVER_GENERIC,.resume=one_suspend,
};

/* The cell an MFD parent creates below itself; it never matches firmware. */
static const driver cell_driver={
	.id="devpm-selftest-mfd-cell",.name="Device suspend MFD cell fixture",.type=DRIVER_GENERIC,
	.data_size=sizeof(pm_fake),.probe=fake_probe,.remove=fake_remove,
	.features={.manual_power=true},.suspend=fake_suspend,.resume=fake_resume,
};
REGISTER_DRIVER(cell_driver);

/* A cell without callbacks, which can be an MFD parent of its own. */
static const driver plain_cell_driver={
	.id="devpm-selftest-mfd-plain-cell",.name="Device suspend MFD cell without callbacks",.type=DRIVER_GENERIC,
	.data_size=sizeof(pm_fake),.probe=fake_probe,.remove=fake_remove,
	.features={.manual_power=true},
};
REGISTER_DRIVER(plain_cell_driver);

static of_node node_at(const char*path){
	return (of_node){.fdt=&tree,.node=fdt_path_offset(tree,path)};
}

static device*make(const driver*drv,device*parent,const char*id,const char*path){
	device*dev=device_create_by_driver(drv);
	if(!dev)return NULL;
	strlcpy(dev->id,id,sizeof(dev->id));
	if(path)dev->of=node_at(path);
	if(device_register(parent?:drv_system,dev)){
		free(dev->data);free(dev);
		return NULL;
	}
	if(made_count<MADE_MAX)made[made_count++]=dev;
	return dev;
}

static device*started(const driver*drv,device*parent,const char*id,const char*path){
	device*dev=make(drv,parent,id,path);
	if(dev&&driver_call_probe(dev)){
		log_error("devpm: cannot start %s",id);
		return NULL;
	}
	return dev;
}

static pm_fake*fake(device*dev){
	return dev?dev->data:NULL;
}

/* Zero every reference in place, so a cycle no longer pins its members and
 * no device's node offset moves. */
static void unlink_tree(void){
	static const char*const names[]={"clocks","resets","phys","pwms"};
	for(int node=fdt_next_node(tree,-1,NULL);node>=0;node=fdt_next_node(tree,node,NULL))
		for(size_t i=0;i<ARRAY_SIZE(names);i++){
			int length;
			if(!fdt_getprop(tree,node,names[i],&length)||length<=0||length>64)continue;
			fdt32_t zero[16]={0};
			(void)fdt_setprop_inplace(tree,node,names[i],zero,length);
		}
}

/* Unregister what a case made, consumers and children before what they use. */
static void cleanup(void){
	/* A resume queued a deferred probe pass; let it finish first. */
	device_flush_deferred_probe();
	unlink_tree();
	for(unsigned pass=0;pass<MADE_MAX&&made_count;pass++){
		bool progress=false;
		for(size_t i=made_count;i-->0;){
			device*dev=made[i];
			if(device_unregister(dev))continue;
			device_mem_free_all(dev);
			free(dev->data);free(dev);
			made[i]=made[--made_count];
			progress=true;
		}
		if(!progress)break;
	}
	if(made_count)log_error("devpm: %zu fixtures left registered",made_count);
	made_count=0;
}

static bool tree_reset(void){
	return !fdt_create_empty_tree(tree,sizeof(tree_storage));
}

/* Offsets move whenever the tree grows, so every edit looks its node up by
 * path. The tree is complete before any fixture takes a node offset. */
static bool add_node(const char*parent,const char*name,uint32_t phandle){
	int at=fdt_path_offset(tree,parent);
	if(at<0)return false;
	int node=fdt_add_subnode(tree,at,name);
	return node>=0&&(!phandle||!fdt_setprop_u32(tree,node,"phandle",phandle));
}

static bool set_cells(const char*path,const char*name,uint32_t value){
	int node=fdt_path_offset(tree,path);
	return node>=0&&!fdt_setprop_u32(tree,node,name,value);
}

static bool set_refs(const char*path,const char*name,const uint32_t*cells,size_t count){
	fdt32_t value[8];
	int node=fdt_path_offset(tree,path);
	if(node<0||count>8)return false;
	for(size_t i=0;i<count;i++)value[i]=cpu_to_fdt32(cells[i]);
	return !fdt_setprop(tree,node,name,value,count*sizeof(*value));
}

static device_pm_cycle*suspend_all(device_pm_report*report){
	pm_log_reset();
	return device_pm_suspend_all(5000,NULL,NULL,report);
}

/* Case 1: parent/child and deduplicated supplier edges set the order. */
static void order_case(void){
	device_pm_report report;
	uint32_t clock[]={1,0},reset[]={1,0},phy[]={2},pwm[]={3,0};
	if(!check(add_node("/","s",1)&&add_node("/s","sub",2)&&add_node("/","nodev",3)&&add_node("/","k",0)&&
		set_cells("/s","#clock-cells",1)&&set_cells("/s","#reset-cells",1)&&set_cells("/s/sub","#phy-cells",0)&&
		set_cells("/nodev","#pwm-cells",1)&&set_refs("/k","clocks",clock,2)&&set_refs("/k","resets",reset,2)&&
		set_refs("/k","phys",phy,1)&&set_refs("/k","pwms",pwm,2),"case 1: build the supplier tree"))return;
	device*p=started(&fake_driver,NULL,"devpm-order-p",NULL);
	device*c1=started(&fake_driver,p,"devpm-order-c1",NULL);
	device*c2=started(&fake_driver,p,"devpm-order-c2",NULL);
	device*kd=make(&fake_driver,NULL,"devpm-order-k","/k");
	device*sd=started(&fake_driver,NULL,"devpm-order-s","/s");
	if(!check(p&&c1&&c2&&kd&&sd&&!driver_call_probe(kd),"case 1: start the ordered fixtures"))return;
	device_pm_cycle*cycle=suspend_all(&report);
	if(!check(cycle!=NULL,"case 1: suspend the ordered set"))return;
	check(report.suspended==5&&count_op('S')==5&&position(sd,'S')>=0,"case 1: a supplier named twice is still placed");
	check(before(c1,p,'S')&&before(c2,p,'S'),"case 1: children suspend before their parent");
	check(before(kd,sd,'S'),"case 1: a consumer registered first still suspends before its supplier");
	check(fake(p)->saw_current,"case 1: the running callback is reported as current");
	check(!device_pm_resume_all(cycle,&report)&&reversed()&&count_op('R')==5,"case 1: resume is the exact reverse");
}

/* Case 2: the third callback refuses, fails or returns a negative errno. */
static void abort_case(void){
	static const int errors[]={EBUSY,EIO,-EIO};
	for(size_t e=0;e<ARRAY_SIZE(errors);e++){
		device_pm_report report;
		device*d[4];
		char id[32];
		for(int i=0;i<4;i++){
			snprintf(id,sizeof(id),"devpm-abort-%d",i+1);
			d[i]=started(&fake_driver,NULL,id,NULL);
		}
		if(!check(d[0]&&d[1]&&d[2]&&d[3],"case 2: start four fixtures"))return;
		fake(d[1])->suspend_error=errors[e];
		device_pm_cycle*cycle=suspend_all(&report);
		check(!cycle&&report.error==(errors[e]<0?-errors[e]:errors[e])&&!strcmp(report.device,d[1]->id)&&
			report.suspended==2,"case 2: the refusal aborts and names the device");
		check(entry_count==5&&before(d[3],d[2],'S')&&before(d[2],d[1],'S')&&
			position(d[2],'R')==3&&position(d[3],'R')==4,"case 2: the suspended devices roll back in reverse");
		check(position(d[1],'R')<0,"case 2: the refusing device is not resumed");
		check(position(d[0],'S')<0,"case 2: later devices are never called");
		cleanup();
	}
}

/* Case 3: only started devices with both callbacks take part. */
static void filter_case(void){
	device_pm_report report;
	device*ok=started(&fake_driver,NULL,"devpm-filter-ok",NULL);
	device*stopped=make(&fake_driver,NULL,"devpm-filter-stopped",NULL);
	device*deferred=make(&fake_driver,NULL,"devpm-filter-deferred",NULL);
	device*failed_dev=make(&fake_driver,NULL,"devpm-filter-failed",NULL);
	device*absent=make(&fake_driver,NULL,"devpm-filter-absent",NULL);
	device*pending=started(&fake_driver,NULL,"devpm-filter-pending",NULL);
	device*plain=started(&plain_driver,NULL,"devpm-filter-plain",NULL);
	if(!check(ok&&stopped&&deferred&&failed_dev&&absent&&pending&&plain,"case 3: register the filter fixtures"))return;
	fake(deferred)->probe_error=EPROBE_DEFER;
	fake(failed_dev)->probe_error=EIO;
	fake(absent)->probe_error=ENODEV;
	check(driver_call_probe(deferred)==EPROBE_DEFER&&driver_call_probe(failed_dev)==EIO&&
		driver_call_probe(absent)==ENODEV&&absent->absent,"case 3: reach deferred, failed and absent states");
	spinlock_lock(&pending->lock);
	pending->remove_pending=true;
	spinlock_unlock(&pending->lock);
	device_pm_cycle*cycle=suspend_all(&report);
	check(cycle&&report.suspended==1&&entry_count==1&&position(ok,'S')==0,"case 3: only the started device is suspended");
	if(cycle)check(!device_pm_resume_all(cycle,&report)&&position(ok,'R')==1,"case 3: and resumed");
	spinlock_lock(&pending->lock);
	pending->remove_pending=false;
	spinlock_unlock(&pending->lock);
	device*one=device_create_by_driver(&suspend_only_driver),*other=device_create_by_driver(&resume_only_driver);
	if(one&&other){
		strlcpy(one->id,"devpm-suspend-only",sizeof(one->id));
		strlcpy(other->id,"devpm-resume-only",sizeof(other->id));
		check(device_register(drv_system,one)==EINVAL&&device_register(drv_system,other)==EINVAL,
			"case 3: a driver with one callback cannot register a device");
	}
	if(one){free(one->data);free(one);}
	if(other){free(other->data);free(other);}
}

/* Case 4: a running consumer without callbacks keeps its suppliers up. */
static void closure_case(void){
	device_pm_report report;
	uint32_t from_t[]={1,0},from_s[]={2,0};
	if(!check(add_node("/","t",1)&&add_node("/","s",2)&&add_node("/","k",0)&&set_cells("/t","#clock-cells",1)&&
		set_cells("/s","#clock-cells",1)&&set_refs("/s","clocks",from_t,2)&&set_refs("/k","clocks",from_s,2),
		"case 4: build the closure tree"))return;
	device*td=started(&fake_driver,NULL,"devpm-closure-t","/t");
	device*sd=started(&fake_driver,NULL,"devpm-closure-s","/s");
	device*kd=started(&plain_driver,NULL,"devpm-closure-k","/k");
	device*u=started(&fake_driver,NULL,"devpm-closure-u",NULL);
	device*p=started(&fake_driver,NULL,"devpm-closure-p",NULL);
	device*q=started(&plain_driver,p,"devpm-closure-q",NULL);
	if(!check(td&&sd&&kd&&u&&p&&q,"case 4: start the closure fixtures"))return;
	device_pm_cycle*cycle=suspend_all(&report);
	check(cycle&&position(u,'S')>=0&&report.suspended==1,"case 4: an unrelated participant is suspended");
	check(position(sd,'S')<0&&position(td,'S')<0,"case 4: a running consumer without callbacks keeps S and T up");
	check(position(p,'S')<0,"case 4: a running child without callbacks keeps its parent up");
	check(report.skipped==3,"case 4: the skipped participants are counted");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
	fake(kd)->probe_error=EPROBE_DEFER;
	check(!driver_call_remove(kd)&&driver_call_probe(kd)==EPROBE_DEFER&&kd->status==DEVICE_DEFERRED,
		"case 4: turn the consumer into a deferred one");
	cycle=suspend_all(&report);
	check(cycle&&before(sd,td,'S')&&position(u,'S')>=0,"case 4: a deferred consumer does not keep S and T up");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
}

/* Case 5: between the passes, only the suspended devices are pinned. */
static void window_case(void){
	static const mfd_cell cells[]={{.driver_id="devpm-selftest-mfd-cell",.of_compatible="aux,devpm-selftest-cell"}};
	device_pm_report report;
	uint32_t from_a[]={1,0};
	if(!check(add_node("/","a",1)&&add_node("/a","cell",0)&&add_node("/","b",0)&&set_cells("/a","#clock-cells",1)&&
		set_refs("/b","clocks",from_a,2)&&
		!fdt_setprop_string(tree,fdt_path_offset(tree,"/a/cell"),"compatible","aux,devpm-selftest-cell"),
		"case 5: build the window tree"))return;
	device*ad=started(&fake_driver,NULL,"devpm-window-a","/a");
	device*bd=make(&fake_driver,NULL,"devpm-window-b","/b");
	if(!check(ad&&bd&&!mfd_add_devices(ad,cells,1),"case 5: start A with a stopped MFD cell"))return;
	spinlock_lock(&ad->lock);
	list_ext*first=list_first_ext(ad->children);
	device*mfd_cell=first?first->data:NULL;
	spinlock_unlock(&ad->lock);
	char cell_id[64]="";
	if(mfd_cell)strlcpy(cell_id,mfd_cell->id,sizeof(cell_id));
	spinlock_lock(&ad->lock);
	ad->clocks_deferred=ad->domains_deferred=true;
	spinlock_unlock(&ad->lock);
	device_pm_cycle*cycle=suspend_all(&report);
	if(!check(cycle&&position(ad,'S')==0&&report.suspended==1,"case 5: suspend A"))return;
	check(driver_call_remove(ad)==EBUSY&&ad->status==DEVICE_STARTED,"case 5: a suspended device cannot be removed");
	check(device_unregister(ad)==EBUSY&&ad->bus_registered,"case 5: a suspended device cannot be unregistered");
	check(mfd_cell&&device_find_by_id(cell_id)==mfd_cell,"case 5: a refused unregister keeps the MFD cells");
	check(driver_call_probe(bd)==EPROBE_DEFER&&bd->status==DEVICE_DEFERRED,"case 5: a new consumer defers");
	device*child=make(&fake_driver,ad,"devpm-window-child",NULL);
	check(child&&driver_call_probe(child)==EPROBE_DEFER,"case 5: a new child registers and defers");
	device*d=make(&fake_driver,NULL,"devpm-window-d",NULL);
	check(d&&!driver_call_probe(d)&&!device_unregister(d),"case 5: unrelated lifecycle proceeds");
	if(d&&!d->parent){
		for(size_t i=0;i<made_count;i++)if(made[i]==d)made[i]=made[--made_count];
		free(d->data);free(d);
	}
	errno=0;
	device_handoff_plan*plan=device_handoff_prepare();
	check(!plan&&errno==EBUSY,"case 5: no handoff can capture while devices stay suspended");
	if(plan)(void)device_handoff_destroy(plan);
	device_schedule_deferred_probe();
	device_flush_deferred_probe();
	check(ad->domains_deferred,"case 5: a deferred probe pass leaves a suspended device's domains alone");
	check(ad->clocks_deferred,"case 5: a deferred probe pass leaves a suspended device's clocks alone");
	check(!device_pm_resume_all(cycle,&report)&&position(ad,'R')==1,"case 5: resume A");
	device_flush_deferred_probe();
	check(bd->status==DEVICE_STARTED&&child&&child->status==DEVICE_STARTED,"case 5: deferred consumers start after resume");
	check(!ad->domains_deferred&&!ad->clocks_deferred,"case 5: the deferred work reaches A after resume");
	if(child){
		check(!device_unregister(child),"case 5: unregister the new child");
		for(size_t i=0;i<made_count;i++)if(made[i]==child)made[i]=made[--made_count];
		free(child->data);free(child);
	}
	check(!mfd_remove_devices(ad),"case 5: remove the MFD cell");
}

typedef struct capture_helper{
	device*dev;
	completion entered,release;
	uint64_t delay_ms;
	int result;
}capture_helper;

static int capture_probe_task(void*arg){
	capture_helper*h=arg;
	h->result=driver_call_probe(h->dev);
	return 0;
}

static int capture_release_task(void*arg){
	capture_helper*h=arg;
	task_msleep(h->delay_ms);
	complete(&h->release);
	return 0;
}

static task*spawn(const char*name,int(*fn)(void*),void*arg){
	task*t=task_create_kernel_ex(name,fn,arg,TASK_PRIORITY_DEFAULT,false);
	if(t&&task_start(t)){task_free(t);return NULL;}
	return t;
}

/* Case 6: the capture waits for an in-flight probe, bounded. */
static void capture_case(void){
	static capture_helper h;
	device_pm_report report;
	for(int never=0;never<2;never++){
		h=(capture_helper){.delay_ms=100};
		completion_init(&h.entered,"devpm-capture-entered");
		completion_init(&h.release,"devpm-capture-release");
		h.dev=make(&fake_driver,NULL,never?"devpm-capture-never":"devpm-capture",NULL);
		if(!check(h.dev!=NULL,"case 6: register the blocking fixture"))return;
		fake(h.dev)->probe_entered=&h.entered;
		fake(h.dev)->probe_release=&h.release;
		task*prober=spawn("devpm-prober",capture_probe_task,&h);
		if(!check(prober&&!selftest_wait_completion(&h.entered),"case 6: a probe is in flight"))return;
		task*releaser=never?NULL:spawn("devpm-release",capture_release_task,&h);
		if(never)device_pm_test_timing(300,0);
		uint64_t start=timer_read_milliseconds();
		device_pm_cycle*cycle=suspend_all(&report);
		uint64_t elapsed=timer_read_milliseconds()-start;
		if(never){
			device_pm_test_timing(0,0);
			check(!cycle&&report.error==EBUSY&&!entry_count&&elapsed>=300,
				"case 6: a probe that never ends gives EBUSY with nothing called");
			if(cycle)(void)device_pm_resume_all(cycle,&report);
			complete(&h.release);
		}else{
			check(cycle&&position(h.dev,'S')>=0&&elapsed<600,
				"case 6: the capture proceeds as soon as the probe ends and includes the device");
			if(cycle)(void)device_pm_resume_all(cycle,&report);
			if(releaser)(void)selftest_task_join(releaser,NULL);
		}
		(void)selftest_task_join(prober,NULL);
		check(!h.result,"case 6: the blocked probe completes");
		fake(h.dev)->probe_entered=fake(h.dev)->probe_release=NULL;
		cleanup();
	}
}

/* Case 7: a resume error, in rollback and after a full pass. */
static void resume_error_case(void){
	for(int rollback=1;rollback>=0;rollback--){
		device_pm_report report;
		device*d[3];
		char id[32];
		for(int i=0;i<3;i++){
			snprintf(id,sizeof(id),"devpm-resume-%d",i+1);
			d[i]=started(&fake_driver,NULL,id,NULL);
		}
		if(!check(d[0]&&d[1]&&d[2],"case 7: start three fixtures"))return;
		fake(d[1])->resume_error=EIO;
		if(rollback){
			fake(d[0])->suspend_error=EBUSY;
			device_pm_cycle*cycle=suspend_all(&report);
			check(!cycle&&report.error==EBUSY&&report.resume_errors==1&&!strcmp(report.resume_device,d[1]->id),
				"case 7: a rollback resume error is counted and named");
			check(position(d[2],'R')>=0&&position(d[1],'R')>=0,"case 7: rollback continues past the error");
		}else{
			device_pm_cycle*cycle=suspend_all(&report);
			if(!check(cycle!=NULL,"case 7: suspend three fixtures"))return;
			check(device_pm_resume_all(cycle,&report)==EIO&&report.resume_errors==1,
				"case 7: resume returns the first error");
			check(count_op('R')==3&&reversed(),"case 7: every device resumes despite the error");
		}
		cleanup();
	}
}

static bool cancel_check(void*arg){
	(void)arg;
	return count_op('S')>=cancel_after;
}

/* Case 8: cancellation after the second callback rolls back. */
static void cancel_case(void){
	device_pm_report report;
	device*d[3];
	char id[32];
	for(int i=0;i<3;i++){
		snprintf(id,sizeof(id),"devpm-cancel-%d",i+1);
		d[i]=started(&fake_driver,NULL,id,NULL);
	}
	if(!check(d[0]&&d[1]&&d[2],"case 8: start three fixtures"))return;
	pm_log_reset();
	cancel_after=2;
	device_pm_cycle*cycle=device_pm_suspend_all(5000,cancel_check,NULL,&report);
	check(!cycle&&report.error==ECANCELED&&report.suspended==2,"case 8: cancellation aborts with ECANCELED");
	check(position(d[0],'S')<0&&position(d[1],'R')==2&&position(d[2],'R')==3,"case 8: and rolls back in reverse");
}

/* Case 9a: a supplier outside a cycle stays after every cycle member. */
static void scc_outside_case(void){
	device_pm_report report;
	uint32_t a_refs[]={2,0,3,0},b_refs[]={1,0};
	if(!check(add_node("/","a",1)&&add_node("/","b",2)&&add_node("/","x",0)&&add_node("/x","y",0)&&
		add_node("/x/y","s",3)&&set_cells("/a","#clock-cells",1)&&set_cells("/b","#clock-cells",1)&&
		set_cells("/x/y/s","#clock-cells",1)&&set_refs("/a","clocks",a_refs,4)&&set_refs("/b","clocks",b_refs,2),
		"case 9a: build the cycle tree"))return;
	device*xd=started(&plain_driver,NULL,"devpm-scc-x","/x");
	device*yd=started(&plain_driver,xd,"devpm-scc-y","/x/y");
	device*sd=started(&fake_driver,yd,"devpm-scc-s","/x/y/s");
	device*ad=started(&fake_driver,NULL,"devpm-scc-a","/a");
	device*bd=started(&fake_driver,NULL,"devpm-scc-b","/b");
	if(!check(sd&&ad&&bd,"case 9a: start the cycle fixtures"))return;
	device_pm_cycle*cycle=suspend_all(&report);
	check(cycle&&before(ad,sd,'S')&&before(bd,sd,'S'),"case 9a: a deeper supplier outside the cycle stays after it");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
}

/* Case 9b: inside a cycle the deeper device goes first, not the later one. */
static void scc_depth_case(void){
	device_pm_report report;
	uint32_t to_x[]={1,0},to_y[]={2,0};
	if(!check(add_node("/","y0",0)&&add_node("/y0","y1",0)&&add_node("/y0/y1","y",2)&&add_node("/","x",1)&&
		set_cells("/x","#clock-cells",1)&&set_cells("/y0/y1/y","#clock-cells",1)&&
		set_refs("/x","clocks",to_y,2)&&set_refs("/y0/y1/y","clocks",to_x,2),"case 9b: build the depth tree"))return;
	device*y0d=started(&plain_driver,NULL,"devpm-depth-y0","/y0");
	device*y1d=started(&plain_driver,y0d,"devpm-depth-y1","/y0/y1");
	device*yd=started(&fake_driver,y1d,"devpm-depth-y","/y0/y1/y");
	device*xd=started(&fake_driver,NULL,"devpm-depth-x","/x");
	if(!check(yd&&xd,"case 9b: start the depth fixtures"))return;
	device_pm_cycle*cycle=suspend_all(&report);
	check(cycle&&before(yd,xd,'S'),"case 9b: the deep device registered first goes before the shallow one");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
}

/* Case 9c: a parent using its child's clock still suspends after the child. */
static void scc_parent_case(void){
	device_pm_report report;
	uint32_t to_c[]={1,0};
	if(!check(add_node("/","p",0)&&add_node("/p","c",1)&&set_cells("/p/c","#clock-cells",1)&&
		set_refs("/p","clocks",to_c,2),"case 9c: build the parent tree"))return;
	device*pd=started(&fake_driver,NULL,"devpm-parent-p","/p");
	device*cd=started(&fake_driver,pd,"devpm-parent-c","/p/c");
	if(!check(pd&&cd,"case 9c: start the parent fixtures"))return;
	device_pm_cycle*cycle=suspend_all(&report);
	check(cycle&&before(cd,pd,'S'),"case 9c: the child goes first");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
}

/* Case 9d: two devices on one node form one group. */
static void scc_shared_case(void){
	device_pm_report report;
	uint32_t to_m[]={1,0};
	if(!check(add_node("/","m",1)&&add_node("/","k",0)&&set_cells("/m","#clock-cells",1)&&
		set_refs("/k","clocks",to_m,2),"case 9d: build the shared tree"))return;
	device*m1=started(&fake_driver,NULL,"devpm-shared-m1","/m");
	device*kd=started(&fake_driver,NULL,"devpm-shared-k","/k");
	device*m2=started(&fake_driver,NULL,"devpm-shared-m2","/m");
	if(!check(m1&&kd&&m2,"case 9d: start the shared fixtures"))return;
	device_pm_cycle*cycle=suspend_all(&report);
	check(cycle&&report.suspended==3&&position(m1,'S')>=0&&position(m2,'S')>=0,"case 9d: both devices on the node are walked");
	check(before(kd,m1,'S')&&before(kd,m2,'S'),"case 9d: their consumer goes before both");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
}

typedef struct attach_race{
	completion entered,release;
	device_pm_report report;
	bool suspended;
}attach_race;

static int attach_race_task(void*arg){
	attach_race*a=arg;
	device_pm_cycle*cycle=device_pm_suspend_all(5000,NULL,NULL,&a->report);
	a->suspended=cycle!=NULL;
	if(cycle)(void)device_pm_resume_all(cycle,&a->report);
	return 0;
}

/* A deferred domain attach in flight keeps a suspend pass out until it ends. */
static void attach_case(void){
	static attach_race a;
	device*ad=started(&fake_driver,NULL,"devpm-attach",NULL);
	if(!check(ad!=NULL,"attach: start a device with deferred domains"))return;
	a=(attach_race){0};
	completion_init(&a.entered,"devpm-attach-entered");
	completion_init(&a.release,"devpm-attach-release");
	spinlock_lock(&ad->lock);
	ad->domains_deferred=true;
	spinlock_unlock(&ad->lock);
	device_test_attach_hold(ad,&a.entered,&a.release);
	device_schedule_deferred_probe();
	if(!check(!wait_for_completion_timeout(&a.entered,5000),"attach: a deferred pass reaches the attach")){
		device_test_attach_hold(NULL,NULL,NULL);
		return;
	}
	pm_log_reset();
	task*t=spawn("devpm-attach",attach_race_task,&a);
	task_msleep(100);
	complete(&a.release);
	if(t)(void)selftest_task_join(t,NULL);
	device_flush_deferred_probe();
	check(t&&a.suspended&&fake(ad)->suspends==1&&!fake(ad)->domains_at_suspend&&!ad->domains_deferred,
		"attach: the domain attach completes before the suspend callback runs");
}

static device*kick_dev;

static void kick_observed(void){
	fake(kick_dev)->probe_error=0;
	device_schedule_deferred_probe();
	device_flush_deferred_probe();
}

/* A deferred probe refused while the set is observed gets another pass. */
static void kick_case(void){
	device_pm_report report;
	kick_dev=make(&plain_driver,NULL,"devpm-kick",NULL);
	if(!check(kick_dev!=NULL,"kick: register a deferred device"))return;
	fake(kick_dev)->probe_error=EPROBE_DEFER;
	check(driver_call_probe(kick_dev)==EPROBE_DEFER,"kick: the device defers");
	device_pm_test_hooks(kick_observed,NULL);
	device_pm_cycle*cycle=suspend_all(&report);
	device_pm_test_hooks(NULL,NULL);
	check(cycle&&!report.suspended,"kick: a cycle with nothing to suspend");
	check(kick_dev->status==DEVICE_DEFERRED,"kick: the pass during the observation was refused");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
	device_flush_deferred_probe();
	check(kick_dev->status==DEVICE_STARTED,"kick: the refused probe runs once the observation ends");
}

static device*unpin_target;
static bool unpin_removed;

/* Stands in for another task removing the device as soon as it may. */
static void unpin_hook(device*dev){
	if(dev!=unpin_target)return;
	unpin_removed=!device_unregister(dev);
	memset(dev->id,'#',sizeof(dev->id)-1);
}

/* Case 7 bis: a failed resume names the device before it can go away. */
static void unpin_case(void){
	device_pm_report report;
	char id[64];
	device*d=started(&fake_driver,NULL,"devpm-unpin",NULL);
	if(!check(d!=NULL,"unpin: start a device whose resume fails"))return;
	fake(d)->resume_error=EIO;
	strlcpy(id,d->id,sizeof(id));
	unpin_target=d;
	unpin_removed=false;
	device_pm_test_hooks(NULL,unpin_hook);
	device_pm_cycle*cycle=suspend_all(&report);
	int r=cycle?device_pm_resume_all(cycle,&report):EINVAL;
	device_pm_test_hooks(NULL,NULL);
	unpin_target=NULL;
	check(r==EIO&&unpin_removed,"unpin: the device can be removed right after it leaves the set");
	check(!strcmp(report.resume_device,id),"unpin: the failing device was named before it could be removed");
	if(unpin_removed){
		for(size_t i=0;i<made_count;i++)if(made[i]==d)made[i]=made[--made_count];
		device_mem_free_all(d);
		free(d->data);free(d);
	}
}

/* An MFD parent without callbacks is refused while one of its cells sleeps. */
static void mfd_parent_case(void){
	static const mfd_cell cells[]={{.driver_id="devpm-selftest-mfd-cell",.of_compatible="aux,devpm-selftest-cell"}};
	static const char*const names[]={"x","y","z"};
	device_pm_report report;
	bool built=add_node("/","q",0);
	for(size_t i=0;built&&i<ARRAY_SIZE(names);i++){
		char path[8];
		snprintf(path,sizeof(path),"/q/%s",names[i]);
		built=add_node("/q",names[i],0)&&
			!fdt_setprop_string(tree,fdt_path_offset(tree,path),"compatible","aux,devpm-selftest-cell");
	}
	if(!check(built,"mfd parent: build three cells"))return;
	device*q=started(&plain_driver,NULL,"devpm-mfd-parent","/q");
	if(!check(q&&!mfd_add_devices(q,cells,1),"mfd parent: create the stopped cells"))return;
	device*y=NULL;
	size_t before=0;
	int at=fdt_path_offset(tree,"/q/y");
	spinlock_lock(&q->lock);
	for(list_ext*l=list_first_ext(q->children);l;l=list_next_ext(l)){
		device*cell=l->data;
		before++;
		if(cell->of.node==at)y=cell;
	}
	spinlock_unlock(&q->lock);
	if(!check(before==3&&y&&!driver_call_probe(y),"mfd parent: start the middle cell"))goto out;
	device_pm_cycle*cycle=suspend_all(&report);
	if(check(cycle&&position(y,'S')==0,"mfd parent: the started cell is suspended")){
		size_t after=0;
		check(device_unregister(q)==EBUSY,"mfd parent: its unregister is refused");
		spinlock_lock(&q->lock);
		for(list_ext*l=list_first_ext(q->children);l;l=list_next_ext(l))after++;
		spinlock_unlock(&q->lock);
		check(after==3,"mfd parent: no cell is removed before the refusal");
		(void)device_pm_resume_all(cycle,&report);
	}
out:
	check(!mfd_remove_devices(q),"mfd parent: remove the cells");
}

/* Make the deferred device ready and run a pass that must be refused. */
static bool refused_pass(device*dev,const char*what){
	fake(dev)->probe_error=0;
	device_schedule_deferred_probe();
	device_flush_deferred_probe();
	return check(dev->status==DEVICE_DEFERRED,what);
}

static void observer_kick_case(void){
	device*deferred=make(&plain_driver,NULL,"devpm-observer-deferred",NULL);
	device*attach=started(&fake_driver,NULL,"devpm-observer-attach",NULL);
	if(!check(deferred&&attach,"observer kick: register a deferred device and an attach"))return;
	fake(deferred)->probe_error=EPROBE_DEFER;
	check(driver_call_probe(deferred)==EPROBE_DEFER,"observer kick: the device defers");
	spinlock_lock(&attach->lock);
	attach->domains_deferred=true;
	spinlock_unlock(&attach->lock);
	device_snapshot*snapshot=device_snapshot_take();
	if(!check(snapshot!=NULL,"observer kick: take a device snapshot"))return;
	refused_pass(deferred,"observer kick: the pass during the snapshot was refused");
	check(attach->domains_deferred,"observer kick: the domain attach was refused too");
	device_snapshot_release(snapshot);
	device_flush_deferred_probe();
	check(deferred->status==DEVICE_STARTED,"observer kick: releasing the snapshot reruns the refused probe");
	check(!attach->domains_deferred,"observer kick: and the refused domain attach");
	device*held=make(&plain_driver,NULL,"devpm-reservation-deferred",NULL);
	if(!check(held!=NULL,"reservation kick: register a deferred device"))return;
	fake(held)->probe_error=EPROBE_DEFER;
	check(driver_call_probe(held)==EPROBE_DEFER,"reservation kick: the device defers");
	device_handoff_plan*plan=device_handoff_prepare();
	if(!check(plan!=NULL,"reservation kick: capture a handoff plan"))return;
	refused_pass(held,"reservation kick: the pass during the capture was refused");
	check(!device_handoff_destroy(plan),"reservation kick: roll the capture back");
	device_flush_deferred_probe();
	check(held->status==DEVICE_STARTED,"reservation kick: a rolled back capture reruns the refused probe");
}

/* A cycle that refused nothing queues no probe pass. */
static void quiet_cycle_case(void){
	device_pm_report report;
	device_flush_deferred_probe();
	unsigned before=device_test_deferred_passes();
	device_pm_cycle*cycle=suspend_all(&report);
	if(check(cycle&&!report.suspended,"quiet cycle: nothing to suspend"))(void)device_pm_resume_all(cycle,&report);
	device_flush_deferred_probe();
	check(device_test_deferred_passes()==before,"quiet cycle: no probe pass is queued for a cycle that refused nothing");
}

/* A rollback with nothing suspended still kicks a probe it refused. */
static void rollback_kick_case(void){
	device_pm_report report;
	device*refuser=started(&fake_driver,NULL,"devpm-rollback-refuser",NULL);
	kick_dev=make(&plain_driver,NULL,"devpm-rollback-deferred",NULL);
	if(!check(refuser&&kick_dev,"rollback kick: start a refusing device and a deferred one"))return;
	fake(refuser)->suspend_error=EBUSY;
	fake(kick_dev)->probe_error=EPROBE_DEFER;
	check(driver_call_probe(kick_dev)==EPROBE_DEFER,"rollback kick: the device defers");
	device_pm_test_hooks(kick_observed,NULL);
	device_pm_cycle*cycle=suspend_all(&report);
	device_pm_test_hooks(NULL,NULL);
	check(!cycle&&report.error==EBUSY&&!report.suspended,"rollback kick: the first callback refuses");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
	device_flush_deferred_probe();
	check(kick_dev->status==DEVICE_STARTED,"rollback kick: the probe refused before the rollback runs afterwards");
}

/* The suspended cell of a nested MFD parent also refuses the outer unregister. */
static void mfd_nested_case(void){
	static const mfd_cell outer[]={
		{.driver_id="devpm-selftest-mfd-plain-cell",.of_compatible="aux,devpm-selftest-plain-cell"},
		{.driver_id="devpm-selftest-mfd-cell",.of_compatible="aux,devpm-selftest-cell"},
	};
	static const mfd_cell inner[]={{.driver_id="devpm-selftest-mfd-cell",.of_compatible="aux,devpm-selftest-cell"}};
	device_pm_report report;
	bool built=add_node("/","n",0)&&add_node("/n","x",0)&&add_node("/n","a",0)&&add_node("/n","z",0)&&add_node("/n/a","g",0);
	built=built&&!fdt_setprop_string(tree,fdt_path_offset(tree,"/n/x"),"compatible","aux,devpm-selftest-cell")&&
		!fdt_setprop_string(tree,fdt_path_offset(tree,"/n/a"),"compatible","aux,devpm-selftest-plain-cell")&&
		!fdt_setprop_string(tree,fdt_path_offset(tree,"/n/z"),"compatible","aux,devpm-selftest-cell")&&
		!fdt_setprop_string(tree,fdt_path_offset(tree,"/n/a/g"),"compatible","aux,devpm-selftest-cell");
	if(!check(built,"mfd nested: build an MFD cell that is an MFD parent"))return;
	device*p=started(&plain_driver,NULL,"devpm-mfd-outer","/n");
	if(!check(p&&!mfd_add_devices(p,outer,2),"mfd nested: create the outer cells"))return;
	device*a=NULL,*g=NULL;
	int at=fdt_path_offset(tree,"/n/a");
	spinlock_lock(&p->lock);
	for(list_ext*l=list_first_ext(p->children);l;l=list_next_ext(l))
		if(((device*)l->data)->of.node==at)a=l->data;
	spinlock_unlock(&p->lock);
	if(!check(a&&!driver_call_probe(a)&&!mfd_add_devices(a,inner,1),"mfd nested: start the inner MFD parent"))goto out;
	spinlock_lock(&a->lock);
	list_ext*first=list_first_ext(a->children);
	g=first?first->data:NULL;
	spinlock_unlock(&a->lock);
	if(!check(g&&!driver_call_probe(g),"mfd nested: start the inner cell"))goto out;
	device_pm_cycle*cycle=suspend_all(&report);
	if(check(cycle&&position(g,'S')==0&&report.suspended==1,"mfd nested: only the inner cell is suspended")){
		size_t outer_cells=0;
		check(device_unregister(p)==EBUSY,"mfd nested: the outer unregister is refused");
		spinlock_lock(&p->lock);
		for(list_ext*l=list_first_ext(p->children);l;l=list_next_ext(l))outer_cells++;
		spinlock_unlock(&p->lock);
		check(outer_cells==3,"mfd nested: no outer cell is removed before the refusal");
		(void)device_pm_resume_all(cycle,&report);
	}
out:
	if(a)check(!mfd_remove_devices(a),"mfd nested: remove the inner cell");
	check(!mfd_remove_devices(p),"mfd nested: remove the outer cells");
}

static device*capture_dev;

/* Inside the reservation: run a pass that is refused, then fail the capture. */
static int capture_refuse_then_fail(void){
	refused_pass(capture_dev,"capture fail kick: the pass during the reservation was refused");
	return EIO;
}

/* A capture that fails after reserving still kicks the probes it refused. */
static void capture_fail_kick_case(void){
	capture_dev=make(&plain_driver,NULL,"devpm-capture-fail-deferred",NULL);
	if(!check(capture_dev!=NULL,"capture fail kick: register a deferred device"))return;
	fake(capture_dev)->probe_error=EPROBE_DEFER;
	check(driver_call_probe(capture_dev)==EPROBE_DEFER,"capture fail kick: the device defers");
	device_handoff_test_capture_hook(capture_refuse_then_fail);
	errno=0;
	device_handoff_plan*plan=device_handoff_prepare();
	device_handoff_test_capture_hook(NULL);
	check(!plan&&errno==EIO,"capture fail kick: the capture fails after reserving");
	if(plan)(void)device_handoff_destroy(plan);
	device_flush_deferred_probe();
	check(capture_dev->status==DEVICE_STARTED,"capture fail kick: the refused probe runs after the failed capture");
}

/* Build a chain of nested MFD parents, one cell each, levels below /d. */
static device*mfd_chain(device*top,unsigned levels,device**cells){
	static const mfd_cell cell[]={{.driver_id="devpm-selftest-mfd-plain-cell",.of_compatible="aux,devpm-selftest-plain-cell"}};
	device*parent=top;
	for(unsigned i=0;i<levels;i++){
		if(mfd_add_devices(parent,cell,1))return NULL;
		spinlock_lock(&parent->lock);
		list_ext*first=list_first_ext(parent->children);
		cells[i]=first?first->data:NULL;
		spinlock_unlock(&parent->lock);
		if(!cells[i])return NULL;
		parent=cells[i];
	}
	return parent;
}

/* Nesting past the bound refuses removal, distinct from a suspended cell:
 * nothing is suspended here. */
static void mfd_depth_case(void){
	static device*cells[9];
	char path[64]="/d";
	bool built=add_node("/","d",0);
	for(unsigned i=0;built&&i<9;i++){
		built=add_node(path,"c",0);
		strlcat(path,"/c",sizeof(path));
		built=built&&!fdt_setprop_string(tree,fdt_path_offset(tree,path),"compatible","aux,devpm-selftest-plain-cell");
	}
	if(!check(built,"mfd depth: build nine nested cells"))return;
	device*top=started(&plain_driver,NULL,"devpm-mfd-depth","/d");
	memset(cells,0,sizeof(cells));
	if(!check(top&&mfd_chain(top,9,cells)!=NULL,"mfd depth: create nine levels of MFD cells"))goto out;
	unsigned warnings=mfd_test_depth_warnings();
	check(device_unregister(top)==EBUSY&&top->bus_registered&&cells[8]->bus_registered,
		"mfd depth: nine levels refuse removal although no cell is suspended");
	check(device_unregister(top)==EBUSY&&device_unregister(top)==EBUSY,"mfd depth: retried removals are refused too");
	check(mfd_test_depth_warnings()==warnings+1,"mfd depth: the too-deep tree is reported once, not per retry");
	check(!mfd_remove_devices(cells[7])&&mfd_chain(cells[7],1,&cells[8])!=NULL,"mfd depth: rebuild the ninth level");
	check(device_unregister(top)==EBUSY&&device_unregister(top)==EBUSY,"mfd depth: the rebuilt tree is refused too");
	check(mfd_test_depth_warnings()==warnings+2,"mfd depth: a rebuilt too-deep tree is reported once again");
	check(!mfd_remove_devices(cells[7]),"mfd depth: drop the ninth level");
	cells[8]=NULL;
	check(!device_unregister(top),"mfd depth: eight levels are removed in one unregister");
	if(!top->bus_registered){
		for(size_t i=0;i<made_count;i++)if(made[i]==top)made[i]=made[--made_count];
		device_mem_free_all(top);
		free(top->data);free(top);
		return;
	}
out:
	for(unsigned i=9;i-->0;)if(cells[i]&&i)(void)mfd_remove_devices(cells[i-1]);
	if(top)(void)mfd_remove_devices(top);
}

/* A callback past the watch bound is reported while it runs. */
static void watch_case(void){
	device_pm_report report;
	device*slow=started(&fake_driver,NULL,"devpm-watch",NULL);
	if(!check(slow!=NULL,"watch: start a slow fixture"))return;
	fake(slow)->sleep_ms=300;
	unsigned before_count=device_pm_test_watch_fired();
	device_pm_test_timing(0,100);
	device_pm_cycle*cycle=suspend_all(&report);
	device_pm_test_timing(0,0);
	check(cycle&&device_pm_test_watch_fired()==before_count+1,"watch: a stuck callback is reported once");
	if(cycle)(void)device_pm_resume_all(cycle,&report);
}

static void run_case(const char*name,void(*fn)(void)){
	unsigned before_failed=failed;
	if(!check(tree_reset(),"reset the fixture tree"))return;
	fn();
	cleanup();
	log_info("devpm case %s: %s",name,failed==before_failed?"ok":"FAILED");
}

static int devpm_selftest(void){
	passed=failed=0;
	suspend_inhibit();
	run_case("order",order_case);
	run_case("abort",abort_case);
	run_case("filter",filter_case);
	run_case("closure",closure_case);
	run_case("window",window_case);
	run_case("capture",capture_case);
	run_case("resume-error",resume_error_case);
	run_case("cancel",cancel_case);
	run_case("scc-outside",scc_outside_case);
	run_case("scc-depth",scc_depth_case);
	run_case("scc-parent",scc_parent_case);
	run_case("scc-shared",scc_shared_case);
	run_case("watch",watch_case);
	run_case("attach",attach_case);
	run_case("kick",kick_case);
	run_case("unpin",unpin_case);
	run_case("mfd-parent",mfd_parent_case);
	run_case("observer-kick",observer_kick_case);
	run_case("quiet-cycle",quiet_cycle_case);
	run_case("rollback-kick",rollback_kick_case);
	run_case("mfd-nested",mfd_nested_case);
	run_case("capture-fail-kick",capture_fail_kick_case);
	run_case("mfd-depth",mfd_depth_case);
	suspend_allow();
	log_info("devpm self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(devpm,"devpm","device system suspend order and lifecycle",devpm_selftest,SELFTEST_EXPLICIT);

/*
 * On hardware, after boot: a fixture becomes a child of the real device
 * named by devpm_hw_parent, the real device set suspends for 2 s, and the
 * fixture answers a register echo after resume.
 */
static int devpm_hw_selftest(void){
	device_pm_report report;
	passed=failed=0;
	device_flush_deferred_probe();
	device*parent=hw_parent[0]?device_find_by_id(hw_parent):NULL;
	if(!parent||parent->status!=DEVICE_STARTED){
		log_warn("devpm hw: devpm_hw_parent=%s is not a started device",hw_parent);
		return ENODEV;
	}
	device*dev=started(&fake_driver,parent,"devpm-hw",NULL);
	if(!check(dev!=NULL,"hw: start the fixture below the real device"))goto out;
	suspend_inhibit();
	device_pm_cycle*cycle=suspend_all(&report);
	if(check(cycle!=NULL,"hw: suspend the real device set")){
		log_info("devpm hw: suspended %u, skipped %u",report.suspended,report.skipped);
		for(size_t i=0;i<entry_count;i++)log_info("devpm hw: suspended %s",entries[i].dev->id);
		check(fake(dev)->suspends==1,"hw: the fixture is suspended");
		task_msleep(2000);
		check(!device_pm_resume_all(cycle,&report)&&!report.resume_errors&&fake(dev)->resumes==1,
			"hw: every device resumes");
	}else log_error("devpm hw: %s refused: %s",report.device,strerror(report.error));
	suspend_allow();
	fake(dev)->reg=0x5a5a0000U|fake(dev)->resumes;
	check(fake(dev)->reg==0x5a5a0001U,"hw: the fixture answers after resume");
out:
	cleanup();
	log_info("devpm hw self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(devpm_hw,"devpm-hw","device system suspend on the running device set",devpm_hw_selftest,
	SELFTEST_EXPLICIT|SELFTEST_DEFER);
