/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virt-bus-test"
#define RECV_BATCH 16U
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/virt/bus.h>
#include<kernel/virt/platform.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/capable.h>
#include "../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

static unsigned passed,failed,skipped;
static uint64_t request_words[64];
static uint64_t reply_words[64];
static uint64_t value_words[1024];
static uint64_t list_words[64];

typedef struct provider_create_call{
	ipcbus_kconn*conn;
	const void*data;
	size_t len,reply_len;
	int status,result;
	completion done;
}provider_create_call;

static provider_create_call lost_provider_create;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static int build_create(ipcbus_writer*w,int64_t version,const char*name,int64_t generation){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"version");ipcbus_write_int(w,version);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"platform-generation");ipcbus_write_int(w,generation);
	ipcbus_write_map_end(w);
	return 0;
}

static int call_create(ipcbus_kconn*c,const void*data,size_t len,void*reply,size_t cap,size_t*reply_len,int*status){
	return selftest_wait_call(c,VIRT_BUS_ROOT,"Create",data,len,reply,cap,reply_len,status,0);
}

static int provider_create_worker(void*context){
	provider_create_call*call=context;
	call->result=call_create(call->conn,call->data,call->len,reply_words,
		sizeof(reply_words),&call->reply_len,&call->status);
	complete(&call->done);
	return 0;
}

#define VALUE_CAP sizeof(value_words)

static bool get_property(const char*path,const char*name,void*buf,size_t cap,size_t*len){
	uint64_t version;
	return !ipcbus_kproperty_get(path,name,buf,cap,len,&version);
}

static int count_events_all(ipcbus_kconn*conn,const char*kind);

static bool vm_absent(const char*path){
	size_t len;
	return !get_property(path,"State",value_words,VALUE_CAP,&len);
}

/* Every name under the VM prefix, published VMs and leaked objects alike. */
static size_t vm_name_count(ipcbus_kconn*conn){
	ipcbus_writer w;
	const void*data;
	size_t len=0,reply_len=0;
	int status=0;
	ipcbus_writer_init(&w,list_words,sizeof(list_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,VIRT_BUS_VMS);
	ipcbus_write_map_end(&w);
	if(ipcbus_writer_finish(&w,&data,&len)||
		selftest_wait_call(conn,"/bus","List",data,len,value_words,
			VALUE_CAP,&reply_len,&status,0)||status)len=SIZE_MAX;
	else len=ipcbus_view_count(ipcbus_view_root(value_words,reply_len,NULL));
	ipcbus_writer_fini(&w);
	return len;
}

/*
 * Every step before Create's commit fails without leaving a VM or a name
 * behind, and the next Create still works.
 */
static void create_failure_test(ipcbus_kconn*conn){
	static const struct{
		virt_bus_test_failure failure;
		int error;
	}cases[]={
		{VIRT_BUS_TEST_FAIL_OBJECTS,-ENOMEM},
		{VIRT_BUS_TEST_FAIL_WATCH,-EIO},
		{VIRT_BUS_TEST_FAIL_CAPABILITY,-ENOMEM},
		{VIRT_BUS_TEST_FAIL_PERMISSIONS,-EIO},
		{VIRT_BUS_TEST_FAIL_REPLY,-EIO},
		{VIRT_BUS_TEST_FAIL_COMMIT,-EIO},
	};
	ipcbus_writer w;
	const void*data;
	size_t len,reply_len;
	unsigned vms=virt_bus_test_vm_count();
	unsigned caps=virt_bus_test_cap_count();
	size_t names=vm_name_count(conn);
	int created=count_events_all(conn,"created");
	int status;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,"failure",1);
	check(!ipcbus_writer_finish(&w,&data,&len),"build an injected Create");
	ipcbus_writer_fini(&w);
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		virt_bus_test_fail_create(cases[i].failure);
		check(!call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&
			status==cases[i].error,"Create reports an injected failure");
		check(ipcbus_view_type(ipcbus_view_root(reply_words,reply_len,NULL))!=IPCBUS_TYPE_MAP,
			"an injected failure answers no VM");
		check(virt_bus_test_vm_count()==vms,"an injected failure leaves no VM");
		check(vm_name_count(conn)==names,"an injected failure leaves no name");
		check(virt_bus_test_cap_count()==caps,
			"an injected failure leaves no capability");
		check(count_events_all(conn,"created")==created,
			"an injected failure announces nothing");
	}
	virt_bus_test_fail_create(VIRT_BUS_TEST_FAIL_NONE);
	/*
	 * A creator bus lost while the answer is being prepared never sees a
	 * VM: the reply cannot be installed, so nothing is announced and the
	 * name goes with it.
	 */
	{
		ipcbus_kconn*doomed=NULL;
		if(check(!ipcbus_kconn_create(64*1024,&doomed),"create a doomed connection")){
			virt_bus_test_fail_create(VIRT_BUS_TEST_FAIL_REPLY);
			check(!call_create(doomed,data,len,reply_words,sizeof(reply_words),
				&reply_len,&status)&&status==-EIO,
				"a lost creator bus cannot take a VM answer");
			virt_bus_test_fail_create(VIRT_BUS_TEST_FAIL_NONE);
			ipcbus_kconn_destroy(doomed);
			virt_bus_test_flush();
			check(virt_bus_test_vm_count()==vms,"a lost creator bus leaves no VM");
			check(vm_name_count(conn)==names,"a lost creator bus leaves no name");
			check(virt_bus_test_cap_count()==caps,
				"a lost creator bus leaves no capability");
			check(count_events_all(conn,"created")==created,
				"a lost creator bus announces nothing");
		}
	}
	check(!call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&!status,
		"Create works again after the injected failures");
	{
		file*cap;
		char path[48]="";
		const char*name=ipcbus_view_string(
			ipcbus_view_get(ipcbus_view_root(reply_words,reply_len,NULL),"path"),NULL);
		if(check(name!=NULL,"the recovered Create answers a path"))
			strlcpy(path,name,sizeof(path));
		check(virt_bus_test_vm_count()==vms+1,"only the recovered VM is published");
		if(path[0]&&check((cap=virt_bus_test_capability(path))!=NULL,
			"the recovered VM's capability opens")){
			check(virt_bus_test_cap_count()==caps+1,
				"a committed Create holds exactly one capability");
			file_unref(cap);
			virt_bus_test_flush();
			check(vm_absent(path),"the recovered VM is torn down with its capability");
			check(virt_bus_test_cap_count()==caps,
				"closing the recovered capability releases it once");
		}
	}
}

static bool no_provider_create_test(void){
	ipcbus_kconn*conn=NULL;
	task*thread=NULL;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0,r,code=-1;
	r=ipcbus_namespace_prepare(VIRT_BUS_ROOT);
	if(r){
		skipped++;
		log_info("SKIP: Create after provider loss: provider preparation failed: %s",
			strerror(r));
		return false;
	}
	const char*provider=virt_bus_test_provider_name();
	if(!provider){
		skipped++;
		log_info("SKIP: Create after provider loss: no provider was selected");
		return false;
	}
	if(strcmp(provider,"virt-selftest")){
		skipped++;
		log_info("SKIP: Create after provider loss: selected provider is %s",provider);
		return false;
	}
	if(!check(!ipcbus_kconn_create(64*1024,&conn),
		"create a connection for the provider-loss check"))return false;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,"provider-gone",1);
	if(!check(!ipcbus_writer_finish(&w,&data,&len),
		"build a Create request for the provider-loss check"))goto out;
	lost_provider_create=(provider_create_call){.conn=conn,.data=data,.len=len};
	completion_init(&lost_provider_create.done,"virt-provider-loss-create");
	virt_bus_test_fake_engine_drop_during_create();
	thread=task_create_kernel_ex("virt-provider-loss-create",provider_create_worker,
		&lost_provider_create,TASK_PRIORITY_DEFAULT,false);
	if(!check(thread&&!task_start(thread),
		"start Create with a provider drop after method lookup"))goto out;
	r=wait_for_completion_timeout(&lost_provider_create.done,1000);
	if(r){
		check(false,"Create returns after the provider drops inside its handler");
		log_error("provider-loss Create timed out waiting for its handler");
		/* The red tree deadlocks in method revocation; do not re-enter that namespace. */
		return true;
	}
	r=task_join(thread,&code);
	if(!r)thread=NULL;
	check(!r&&!code,"the provider-loss Create worker exits");
	status=lost_provider_create.status;
	check(!lost_provider_create.result&&
		(status==-ENOTSUP||status==-ENODEV),
		"Create reports the service's honest no-provider error");
	r=ipcbus_kproperty_get(VIRT_BUS_ROOT,"Version",value_words,
		VALUE_CAP,&len,NULL);
	check(r==ENOTSUP||r==ENODEV,
		"the next namespace use re-prepares after Create loses its provider");
out:
	if(thread)task_free(thread);
	ipcbus_writer_fini(&w);
	if(conn)ipcbus_kconn_destroy(conn);
	return false;
}

static void release_all(ipcbus_kconn*conn,const struct ipcbus_recv_ent*ents,size_t n){
	uint32_t handles[RECV_BATCH];
	size_t count=0,got;
	for(size_t i=0;i<n;i++)if(ents[i].off!=IPCBUS_OFF_NONE)handles[count++]=ents[i].handle;
	if(count)ipcbus_kconn_recv(conn,handles,count,NULL,0,0,&got);
}

static int count_events(ipcbus_kconn*conn,const char*kind,const char*path){
	struct ipcbus_recv_ent ents[RECV_BATCH];
	size_t n=0;
	int found=0;
	while(!ipcbus_kconn_recv(conn,NULL,0,ents,RECV_BATCH,0,&n)){
		for(size_t i=0;i<n;i++){
			if(ents[i].type!=IPCBUS_MSG_EVENT)continue;
			ipcbus_view v=ipcbus_kconn_value(conn,&ents[i]);
			const char*k=ipcbus_view_string(ipcbus_view_get(v,"kind"),NULL);
			const char*p=ipcbus_view_string(ipcbus_view_get(v,"path"),NULL);
			if(k&&p&&!strcmp(k,kind)&&!strcmp(p,path))found++;
		}
		release_all(conn,ents,n);
	}
	return found;
}

/* Every event of that kind, whatever path it names. */
static int count_events_all(ipcbus_kconn*conn,const char*kind){
	struct ipcbus_recv_ent ents[RECV_BATCH];
	size_t n=0;
	int found=0;
	while(!ipcbus_kconn_recv(conn,NULL,0,ents,RECV_BATCH,0,&n)){
		for(size_t i=0;i<n;i++){
			ipcbus_view v;
			const char*k;
			if(ents[i].type!=IPCBUS_MSG_EVENT)continue;
			v=ipcbus_kconn_value(conn,&ents[i]);
			k=ipcbus_view_string(ipcbus_view_get(v,"kind"),NULL);
			if(k&&!strcmp(k,kind))found++;
		}
		release_all(conn,ents,n);
	}
	return found;
}

static void platform_test(const char*path,const char*name){
	size_t len=0;
	ipcbus_view v;
	const char*s;
	int64_t i;
	if(!check(get_property(path,name,value_words,VALUE_CAP,&len),"read the Platform property"))
		return;
	v=ipcbus_view_root(value_words,len,NULL);
	check(ipcbus_view_type(v)==IPCBUS_TYPE_MAP,"Platform is a map");
	check(ipcbus_view_int(ipcbus_view_get(v,"version"),&i)&&i==1,"Platform version is 1");
	check(ipcbus_view_int(ipcbus_view_get(v,"generation"),&i)&&i>0,"Platform reports its generation");
	check((s=ipcbus_view_string(ipcbus_view_get(v,"provider"),NULL))&&*s,"Platform names its provider");
	check((s=ipcbus_view_string(ipcbus_view_get(v,"architecture"),NULL))&&!strcmp(s,"arm64"),"Platform architecture is arm64");
	check(ipcbus_view_int(ipcbus_view_get(v,"max-vcpus"),&i)&&i>0&&i<=64,"Platform caps vCPUs at the native layout");
	check(ipcbus_view_int(ipcbus_view_get(v,"min-ipa-bits"),&i)&&i>=32,"Platform reports its minimum IPA width");
	check(ipcbus_view_int(ipcbus_view_get(v,"max-ipa-bits"),&i)&&i>=32,"Platform reports its maximum IPA width");
	check(ipcbus_view_int(ipcbus_view_get(v,"page-size"),&i)&&i==4096,"Platform page size");
	check(ipcbus_view_int(ipcbus_view_get(v,"allocation-alignment"),&i)&&i>0&&!(i&(i-1)),
		"Platform reports a power-of-two allocation alignment");
	check(ipcbus_view_int(ipcbus_view_get(v,"max-memory-size"),&i)&&i>0,"Platform bounds memory");
	check((s=ipcbus_view_string(ipcbus_view_get(v,"run-model"),NULL))&&
		(!strcmp(s,"bounded")||!strcmp(s,"proxy")),"Platform names its run model");
	check(ipcbus_view_int(ipcbus_view_get(v,"max-budget-us"),&i)&&i>=0,"Platform bounds a run budget");
	check(ipcbus_view_int(ipcbus_view_get(v,"ram-base-min"),&i)&&i>0,"Platform reports the RAM base range");
	check(ipcbus_view_int(ipcbus_view_get(v,"ram-base-max"),&i)&&i>0,"Platform reports the RAM base maximum");
	check(ipcbus_view_int(ipcbus_view_get(v,"ram-base-default"),&i)&&i>0,"Platform reports the default RAM base");
	check(ipcbus_view_int(ipcbus_view_get(v,"ram-alignment"),&i)&&i>0&&!(i&(i-1)),
		"Platform reports a power-of-two RAM alignment");
	check(ipcbus_view_int(ipcbus_view_get(v,"shared-alignment"),&i)&&i>0,"Platform reports a shared-memory alignment");
	check(ipcbus_view_int(ipcbus_view_get(v,"shared-min-size"),&i)&&i>0,"Platform reports a minimum shared size");
	check(ipcbus_view_int(ipcbus_view_get(v,"shared-max-size"),&i)&&i>0,"Platform reports a maximum shared size");
	check(ipcbus_view_type(ipcbus_view_get(v,"strict-shared-dma"))==IPCBUS_TYPE_BOOL,"Platform states its DMA policy");
	check(ipcbus_view_type(ipcbus_view_get(v,"dma-coherent"))==IPCBUS_TYPE_BOOL,"Platform states its cache policy");
	check(ipcbus_view_int(ipcbus_view_get(v,"max-devices"),&i)&&i>0&&i<=64,"Platform bounds its devices");
	check(ipcbus_view_int(ipcbus_view_get(v,"mmio-base"),&i)&&i>=0,"Platform reports its device aperture");
	check(ipcbus_view_int(ipcbus_view_get(v,"mmio-size"),&i)&&i>=0,"Platform bounds its device aperture");
	check(ipcbus_view_int(ipcbus_view_get(v,"mmio-alignment"),&i)&&i>=0,"Platform reports its aperture alignment");
	ipcbus_view gic=ipcbus_view_get(v,"irqchip");
	check(ipcbus_view_type(gic)==IPCBUS_TYPE_MAP, "Platform describes an irqchip map");
	/* Zero means the provider leaves the guest interrupt layout to the DTB. */
	if(check(ipcbus_view_int(ipcbus_view_get(gic,"version"),&i),
		"Platform reports its irqchip version")&&i)
		check(i>=2&&i<=3,"Platform describes a supported GIC version");
	check(ipcbus_view_type(ipcbus_view_get(v,"device-types"))==IPCBUS_TYPE_ARRAY,"Platform lists the device types");
	check(ipcbus_view_int(ipcbus_view_get(v,"dtb-capacity"),&i)&&i>0,"Platform bounds the DTB staging capacity");
	check(ipcbus_view_int(ipcbus_view_get(v,"counter-hz"),&i)&&i>0,"Platform reports a counter frequency");
	check((s=ipcbus_view_string(ipcbus_view_get(v,"psci-conduit"),NULL))&&!strcmp(s,"hvc"),"Platform names its PSCI conduit");
	check(ipcbus_view_int(ipcbus_view_get(v,"spi-first"),&i)&&i>=32,"Platform reports its SPI interval");
	check(ipcbus_view_int(ipcbus_view_get(v,"spi-count"),&i)&&i>0,"Platform bounds its SPI interval");
	check(ipcbus_view_type(ipcbus_view_get(v,"irq-flags"))==IPCBUS_TYPE_ARRAY,"Platform describes IRQ flags");
	check(ipcbus_view_type(ipcbus_view_get(v,"timer-ppis"))==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(ipcbus_view_get(v,"timer-ppis"))==4,"Platform describes four timer PPIs");
	check(ipcbus_view_type(ipcbus_view_get(v,"timer-flags"))==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(ipcbus_view_get(v,"timer-flags"))==4,"Platform describes four timer flags");
	check(ipcbus_view_type(ipcbus_view_get(v,"boot-formats"))==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(ipcbus_view_get(v,"boot-formats"))>0,"Platform lists its boot formats");
	check(ipcbus_view_int(ipcbus_view_get(v,"image-alignment"),&i)&&i>0,"Platform reports its image alignment");
	check(ipcbus_view_type(ipcbus_view_get(v,"memory-models"))==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(ipcbus_view_get(v,"memory-models"))>0,"Platform lists memory models");
	check((s=ipcbus_view_string(ipcbus_view_get(v,"default-memory-model"),NULL))&&*s,
		"Platform names its default memory model");
	check(ipcbus_view_type(ipcbus_view_get(v,"features"))==IPCBUS_TYPE_ARRAY,"Platform lists optional features");
}

/* A provider description is only published when it describes a layout that
 * does not overlap itself and stays inside the ABI. */
static void platform_validate_test(void){
	static const char*const models[]={"host"};
	static const char*const formats[]={"image"};
	static virt_platform good={
		.architecture="arm64",.provider="test",.max_vcpus=4,
		.min_ipa_bits=32,.max_ipa_bits=40,.max_memory_size=16U<<20,
		.run_model="bounded",.max_budget_us=1000,
		.page_size=4096,.allocation_alignment=4096,.image_alignment=4096,.dtb_capacity=4096,
		.ram_base_min=0x40000000,.ram_base_max=0x40000000,.ram_base_default=0x40000000,.ram_alignment=4096,
		.shared_alignment=4096,.shared_min_size=4096,.shared_max_size=16U<<20,
		.max_devices=1,.mmio_base=0x09000000,.mmio_size=0x10000,.mmio_alignment=0x10000,
		.gic={.version=3,.dist_base=0x08000000,.dist_size=0x10000,
			.redist_base=0x080a0000,.redist_size=4*0x20000,.redist_stride=0x20000},
		.spi_first=32,.spi_count=224,.psci_conduit="hvc",
		.timer_ppis={29,30,27,26},.timer_flags={4,4,4,4},.counter_hz=1000000,
		.memory_models=models,.memory_models_count=1,.default_memory_model="host",
		.boot_formats=formats,.boot_formats_count=1,
	};
	virt_platform bad;
	check(!virt_platform_validate(&good),"a consistent provider description passes");
	bad=good;bad.max_vcpus=0;check(virt_platform_validate(&bad)==EINVAL,"zero vCPUs are refused");
	bad=good;bad.min_ipa_bits=40;bad.max_ipa_bits=32;check(virt_platform_validate(&bad)==EINVAL,"an inverted IPA interval is refused");
	bad=good;bad.page_size=3000;check(virt_platform_validate(&bad)==EINVAL,"a non power-of-two page size is refused");
	bad=good;bad.ram_base_default=0x40001000;check(virt_platform_validate(&bad)==EINVAL,"a misaligned RAM base is refused");
	bad=good;bad.mmio_base=0x40000000;check(virt_platform_validate(&bad)==EINVAL,"a device aperture over guest RAM is refused");
	bad=good;bad.gic.dist_base=0x09000000;check(virt_platform_validate(&bad)==EINVAL,"an irqchip window over the device aperture is refused");
	bad=good;bad.gic.redist_size=0x20000;check(virt_platform_validate(&bad)==EINVAL,"too few redistributors for the vCPUs are refused");
	bad=good;bad.spi_first=8;check(virt_platform_validate(&bad)==EINVAL,"an SPI interval below 32 is refused");
	bad=good;bad.timer_ppis[0]=1021;check(virt_platform_validate(&bad)==EINVAL,"a timer PPI beyond the INTID range is refused");
	bad=good;bad.counter_hz=0;check(virt_platform_validate(&bad)==EINVAL,"a zero counter frequency is refused");
	bad=good;bad.default_memory_model="lent";check(virt_platform_validate(&bad)==EINVAL,"a default outside the advertised models is refused");
	bad=good;bad.run_model="proxy";check(virt_platform_validate(&bad)==EINVAL,"a proxy model without a zero budget is refused");
	bad=good;bad.provider=NULL;check(virt_platform_validate(&bad)==EINVAL,"an unnamed provider is refused");
}

/*
 * Configure, allocate and copy guest memory through the bus, and check that
 * reads answer a snapshot rather than a live alias.
 */
static int configure(ipcbus_kconn*conn,const char*path,file*cap,uint64_t ram_base,
	uint64_t ram_size,uint64_t shared_base,uint64_t shared_size,unsigned ipa_bits,
	int*status){
	ipcbus_writer w;
	file*own[1]={cap};
	const void*data;
	size_t len,reply_len;
	int r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"cpus");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"memory-model");ipcbus_write_string(&w,"host");
	ipcbus_write_key(&w,"ram-base");ipcbus_write_int(&w,(int64_t)ram_base);
	ipcbus_write_key(&w,"ram-size");ipcbus_write_int(&w,(int64_t)ram_size);
	ipcbus_write_key(&w,"shared-base");ipcbus_write_int(&w,(int64_t)shared_base);
	ipcbus_write_key(&w,"shared-size");ipcbus_write_int(&w,(int64_t)shared_size);
	ipcbus_write_key(&w,"ipa-bits");ipcbus_write_int(&w,(int64_t)ipa_bits);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_files(conn,path,"Configure",data,len,own,1,reply_words,
		sizeof(reply_words),&reply_len,status,0);
	ipcbus_writer_fini(&w);
	return r;
}

static int build_and_create(ipcbus_kconn*conn,const char*name,char*path,size_t path_size);
static int write_guest(ipcbus_kconn*conn,const char*path,file*cap,uint64_t address,
	const void*bytes,size_t size,int*status);
static int read_guest(ipcbus_kconn*conn,const char*path,file*cap,uint64_t address,
	void*bytes,size_t size,int*status);

static void memory_test(ipcbus_kconn*conn){
	ipcbus_writer w;
	const void*data;
	char vm_path[48];
	char buffer[64];
	size_t len,reply_len;
	int status;
	file*cap;
	if(!check(!build_and_create(conn,"memoryvm",vm_path,sizeof(vm_path)),"create a VM for memory"))
		return;
	if(!check((cap=virt_bus_test_capability(vm_path))!=NULL,"open its capability"))return;
	virt_bus_test_reset_event_control();
	check(!configure(conn,vm_path,cap,0x40000000,2<<20,0,0,40,&status)&&!status,
		"Configure accepts a private layout");
	check(!virt_bus_test_events_outside_control(),
		"Configure sends its event under the teardown barrier");
	check(configure(conn,vm_path,cap,0x09000000,1<<20,0,0,40,&status)==0&&status==-EINVAL,
		"a RAM base over the device aperture is refused");
	check(configure(conn,vm_path,cap,0x40000000,1<<20,0x80000000,2<<20,40,&status)==0&&
		status==-ENOTSUP,"a well-formed shared interval is not yet supported");
	check(configure(conn,vm_path,cap,0x40000000,1<<20,0x80000000,0x800,40,&status)==0&&
		status==-EINVAL,"an unaligned shared interval is refused");
	check(configure(conn,vm_path,cap,0x40000000,2<<20,0,0,40,&status)==0&&status==-EBUSY,
		"a second Configure is refused");
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	ipcbus_write_map_end(&w);
	if(check(!ipcbus_writer_finish(&w,&data,&len),"build MemoryAllocate")){
		file*own[1]={cap};
		check(!ipcbus_kconn_call_files(conn,vm_path,"MemoryAllocate",data,len,own,1,reply_words,
			sizeof(reply_words),&reply_len,&status,0)&&!status,"MemoryAllocate succeeds");
		ipcbus_view v=ipcbus_view_root(reply_words,reply_len,NULL);
		check(ipcbus_view_is_null(ipcbus_view_get(v,"shared")),
			"private memory shares no window");
		check(get_property(vm_path,"Memory",value_words,VALUE_CAP,&len)&&
			ipcbus_view_type(ipcbus_view_root(value_words,len,NULL))==IPCBUS_TYPE_MAP,
			"the Memory property describes the layout");
		memset(buffer,'Z',sizeof(buffer));
		check(!write_guest(conn,vm_path,cap,0x40000100,buffer,sizeof(buffer),&status)&&!status,
			"MemoryWrite stores the data");
		memset(buffer,0,sizeof(buffer));
		check(!read_guest(conn,vm_path,cap,0x40000100,buffer,sizeof(buffer),&status)&&!status,
			"MemoryRead returns the data");
		check(!memcmp(buffer,"ZZZZ",4),"the read-back bytes match");
		memset(buffer,'Q',sizeof(buffer));
		check(!read_guest(conn,vm_path,cap,0x40000100,buffer,sizeof(buffer),&status)&&
			!memcmp(buffer,"ZZZZ",4),"a read is a snapshot copy");
		check(write_guest(conn,vm_path,cap,0x40400000,buffer,sizeof(buffer),&status)==0&&
			status==-EINVAL,"MemoryWrite beyond RAM is refused");
		status=0;
		check(write_guest(conn,vm_path,cap,0x40000200,buffer,0,&status)||status==-EINVAL,
			"an empty MemoryWrite is refused");
	}
	ipcbus_writer_fini(&w);
	file_unref(cap);
	virt_bus_test_flush();
	check(vm_absent(vm_path),"the memory VM is torn down with its capability");
}

static int build_and_create(ipcbus_kconn*conn,const char*name,char*path,size_t path_size){
	ipcbus_writer w;
	ipcbus_view v;
	const void*data;
	const char*result;
	size_t len,reply_len;
	int status;
	int r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,name,1);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status);
	ipcbus_writer_fini(&w);
	if(r||status)return r?:status;
	v=ipcbus_view_root(reply_words,reply_len,NULL);
	if(!(result=ipcbus_view_string(ipcbus_view_get(v,"path"),NULL)))return EINVAL;
	strlcpy(path,result,path_size);
	return 0;
}

static int write_guest(ipcbus_kconn*conn,const char*path,file*cap,uint64_t address,
	const void*bytes,size_t size,int*status){
	ipcbus_writer w;
	shmem_kmapping*mapping=NULL;
	file*memfd=NULL;
	const void*data;
	void*target;
	size_t len,reply_len,sealed=size?size:64;
	int r;
	if((r=shmem_file_create("virt-test",sealed,FILE_READ|FILE_WRITE,&memfd)))return r;
	shmem_allow_sealing(memfd);
	if((r=shmem_add_seals(memfd,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW)))goto out;
	if(size){
		if((r=shmem_kmap(memfd,0,size,true,&mapping,&target)))goto out;
		memcpy(target,bytes,size);
		shmem_kunmap(mapping);
		mapping=NULL;
	}
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,(int64_t)address);
	ipcbus_write_key(&w,"data");ipcbus_write_shm(&w,1,0,size,false);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r){
		file*own[2]={cap,memfd};
		r=ipcbus_kconn_call_files(conn,path,"MemoryWrite",data,len,own,2,reply_words,
			sizeof(reply_words),&reply_len,status,0);
	}
	ipcbus_writer_fini(&w);
out:
	file_unref(memfd);
	return r;
}

static int read_guest(ipcbus_kconn*conn,const char*path,file*cap,uint64_t address,
	void*bytes,size_t size,int*status){
	ipcbus_writer w;
	shmem_kmapping*mapping=NULL;
	file*cap_files[1]={cap};
	ipcbus_khandle handle={0};
	ipcbus_shm_ref ref;
	ipcbus_view v;
	/* A kernel caller has no descriptor numbers; the call hands back what
	 * a client's table would install. */
	int32_t reply_fds[1]={-1};
	ipcbus_fdset reply_set={.fds=reply_fds,.count=1};
	const void*data;
	size_t len,reply_len,count=0;
	unsigned seals;
	void*target;
	int r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,(int64_t)address);
	ipcbus_write_key(&w,"size");ipcbus_write_int(&w,(int64_t)size);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(conn,path,"MemoryRead",data,len,cap_files,1,
		reply_words,sizeof(reply_words),&reply_len,status,0,&handle,1,&count);
	ipcbus_writer_fini(&w);
	if(r||*status)return r?:*status;
	v=ipcbus_view_root(reply_words,reply_len,&reply_set);
	if(!ipcbus_view_shm(ipcbus_view_get(v,"data"),&ref)){
		log_error("read reply is not a shared window");
		r=EINVAL;
		goto out;
	}
	if(ref.size!=size||ref.writable){
		log_error("read window size %llu/%zu writable %d",
			(unsigned long long)ref.size,size,ref.writable);
		r=EINVAL;
		goto out;
	}
	/* The window the reply installed, not one fetched behind its back. */
	if(count!=1||!handle.shared||handle.size!=size||handle.writable){
		log_error("delivered window %zu of %zu bytes writable %d",count,
			(size_t)(count?handle.size:0),handle.writable);
		r=EINVAL;
		goto out;
	}
	if((r=shmem_get_seals(handle.file,&seals))||
		(seals&(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW))!=(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW)||
		(handle.file->flags&FILE_WRITE)){r=EACCES;goto out;}
	/* The snapshot refuses writes itself, not only in its reply flag. */
	if(file_write(handle.file,&seals,1,NULL)!=EACCES){r=EACCES;goto out;}
	if((r=shmem_kmap(handle.file,handle.offset,size,false,&mapping,&target)))goto out;
	memcpy(bytes,target,size);
	shmem_kunmap(mapping);
	mapping=NULL;
out:
	if(mapping)shmem_kunmap(mapping);
	if(handle.file)file_unref(handle.file);
	return r;
}

static int bus_selftest(void){
	virt_bus_test_scope scope;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	int error=0,restore;
	passed=failed=skipped=0;
	virt_bus_test_scope_begin(&scope);
	error = ipcbus_namespace_prepare(VIRT_BUS_ROOT);
	if (error)
		goto out;
	platform_validate_test();
	{
		mm_struct*mm=mm_new();
		if(check(mm!=NULL,"allocate an address space for Create rollback")){
			int refs=mm->refcnt;
			int leaked=virt_bus_test_alloc_with_mm(mm)==ENOMEM&&mm->refcnt!=refs;
			check(!leaked,
				"a platform-copy failure does not retain the caller address space");
			mm_unref(mm);
			if(leaked)mm_unref(mm);
		}
	}
	ipcbus_writer w;
	ipcbus_view v;
	const void*data;
	const char*first,*second;
	char first_path[48],second_path[48],rollback_path[48],close_path[48];
	size_t len,reply_len;
	int status;
	int64_t r;
	file*cap=NULL;
	if(!check(!ipcbus_kconn_create(64*1024,&conn),"create a kernel connection"))goto out;
	check(!ipcbus_kproperty_get(VIRT_BUS_ROOT,"Version",value_words,VALUE_CAP,&len,NULL)&&
		ipcbus_view_int(ipcbus_view_root(value_words,len,NULL),&r)&&r==1,"root Version is 1");
	platform_test(VIRT_BUS_ROOT,"Platform");
	check(!ipcbus_kconn_subscribe(conn,VIRT_BUS_ROOT,"Events",7,&sub),"subscribe to root events");
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,2,"bad-version",1);
	check(!ipcbus_writer_finish(&w,&data,&len),"encode the request");
	{
		perm_cred cred = {.uid = 0, .caps = 1ULL<<NS_CAP_IPC_OWNER};
		ipcbus_method *method = NULL;
		int result = ipcbus_call_lookup(VIRT_BUS_ROOT, "Create", &cred, &method);

		if (!result) {
			ipcbus_kcall call = {.req = data, .req_len = len, .cred =  &cred};
			int32_t call_status = 0;

			result = ipcbus_kmethod_invoke(method, &call, &call_status);
			ipcbus_method_put(method);
			if (!result)
				result = call_status;
		}
		check(result ==  -EACCES, "VM Create requires CAP_SYS_ADMIN");
		method = NULL;
		result = ipcbus_call_lookup(VIRT_BUS_ROOT, "ConsoleOpen", &cred, &method);
		if (!result) {
			ipcbus_kcall call = {.cred =  &cred};
			int32_t call_status = 0;

			result = ipcbus_kmethod_invoke(method, &call, &call_status);
			ipcbus_method_put(method);
			if (!result)
				result = call_status;
		}
		check(result ==  -EACCES, "VM console creation requires CAP_SYS_ADMIN");
	}
	check(!call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&status==-ENOTSUP,
		"reject another protocol version");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,"bad-generation",99);
	check(!ipcbus_writer_finish(&w,&data,&len),"encode the request");
	check(!call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&status==-EAGAIN,
		"reject a stale platform generation");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,"bad/name",1);
	check(!ipcbus_writer_finish(&w,&data,&len),"encode the request");
	check(!call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&status==-EINVAL,
		"reject an invalid VM name");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,"unknown-key");
	ipcbus_write_key(&w,"platform-generation");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"extra");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len),"encode the request");
	check(!call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&status==-EINVAL,
		"reject an unknown request key");
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,"firstvm",1);
	check(!ipcbus_writer_finish(&w,&data,&len),"encode the request");
	check(!call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&!status,"create a VM");
	ipcbus_writer_fini(&w);
	v=ipcbus_view_root(reply_words,reply_len,NULL);
	first=ipcbus_view_string(ipcbus_view_get(v,"path"),NULL);
	check(first&&!strncmp(first,VIRT_BUS_VMS "/v",strlen(VIRT_BUS_VMS "/v"))&&
		strlen(first)==strlen(VIRT_BUS_VMS "/v")+16,"Create returns a 16 digit VM path");
	if(first)strlcpy(first_path,first,sizeof(first_path));
	check(ipcbus_view_type(ipcbus_view_get(v,"vm"))==IPCBUS_TYPE_FD,
		"the reply describes the capability as a descriptor");
	check(!vm_absent(first_path),"the VM is published");
	platform_test(first_path,"Platform");
	check(get_property(first_path,"Name",value_words,VALUE_CAP,&len)&&
		!strcmp(ipcbus_view_string(ipcbus_view_root(value_words,len,NULL),NULL),"firstvm"),"VM Name is the request name");
	check(get_property(first_path,"State",value_words,VALUE_CAP,&len)&&
		!strcmp(ipcbus_view_string(ipcbus_view_root(value_words,len,NULL),NULL),"configured"),"a new VM is configured");
	check(get_property(first_path,"Generation",value_words,VALUE_CAP,&len)&&
		ipcbus_view_int(ipcbus_view_root(value_words,len,NULL),&r)&&r==1,"a new VM starts at generation 1");
	check(get_property(first_path,"Memory",value_words,VALUE_CAP,&len)&&
		ipcbus_view_is_null(ipcbus_view_root(value_words,len,NULL)),"a new VM has no memory");
	check(get_property(first_path,"CPUs",value_words,VALUE_CAP,&len)&&
		ipcbus_view_int(ipcbus_view_root(value_words,len,NULL),&r)&&r==0,"a new VM has no CPUs");
	check(get_property(first_path,"Devices",value_words,VALUE_CAP,&len)&&
		ipcbus_view_type(ipcbus_view_root(value_words,len,NULL))==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(ipcbus_view_root(value_words,len,NULL))==0,"a new VM has no devices");
	check(get_property(first_path,"LastError",value_words,VALUE_CAP,&len)&&
		ipcbus_view_is_null(ipcbus_view_root(value_words,len,NULL)),"a new VM has no error");
	check(get_property(first_path,"Counters",value_words,VALUE_CAP,&len)&&
		ipcbus_view_type(ipcbus_view_root(value_words,len,NULL))==IPCBUS_TYPE_MAP,"a new VM publishes counters");
	check(count_events(conn,"created",first_path)==1,"root Events announces the created path");
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,"secondvm",1);
	check(!ipcbus_writer_finish(&w,&data,&len),"encode the request");
	check(!call_create(conn,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&!status,"create a second VM");
	ipcbus_writer_fini(&w);
	v=ipcbus_view_root(reply_words,reply_len,NULL);
	second=ipcbus_view_string(ipcbus_view_get(v,"path"),NULL);
	check(second&&strcmp(second,first_path)&&!strncmp(second,VIRT_BUS_VMS "/v",strlen(VIRT_BUS_VMS "/v")),
		"a second VM gets a different path");
	if(second)strlcpy(second_path,second,sizeof(second_path));
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	ipcbus_write_map_end(&w);
	check(!ipcbus_writer_finish(&w,&data,&len),"encode the request");
	check(selftest_wait_call(conn,first_path,"Destroy",data,len,reply_words,sizeof(reply_words),&reply_len,&status,0)==EINVAL,
		"Destroy rejects a request whose descriptor is absent");
	ipcbus_writer_fini(&w);
	if(check((cap=virt_bus_test_capability(first_path))!=NULL,"open the first VM's capability")){
		file*foreign=virt_bus_test_capability(second_path);
		ipcbus_writer_init(&w,request_words,sizeof(request_words));
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
		ipcbus_write_map_end(&w);
		if(check(!ipcbus_writer_finish(&w,&data,&len),"build a Destroy request")){
			file*wrong[1]={foreign};
			bool doorbell_foreign_ok=false,doorbell_destroyed_ok=false;
			check(!ipcbus_kconn_call_files(conn,first_path,"Destroy",data,len,wrong,1,reply_words,sizeof(reply_words),&reply_len,&status,0)&&
				status==-EACCES,"a capability for another VM is refused");
					file*own[1]={cap};
			check(!ipcbus_kconn_call_files(conn,first_path,"Destroy",data,len,own,1,reply_words,sizeof(reply_words),&reply_len,&status,0)&&
				!status,"Destroy accepts the owning capability");
			virt_bus_test_flush();
			ipcbus_writer_reset(&w);
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
			ipcbus_write_key(&w,"label");ipcbus_write_int(&w,1);
			ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,1);
			ipcbus_write_map_end(&w);
			if(check(!ipcbus_writer_finish(&w,&data,&len),"build a Doorbell request")){
				doorbell_foreign_ok=check(!ipcbus_kconn_call_files(conn,first_path,"Doorbell",data,len,wrong,1,
					reply_words,sizeof(reply_words),&reply_len,&status,0)&&
					status==-EACCES,"Doorbell rejects a foreign capability");
			}
			ipcbus_writer_reset(&w);
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
			ipcbus_write_key(&w,"label");ipcbus_write_int(&w,1);
			ipcbus_write_key(&w,"flags");ipcbus_write_int(&w,1);
			ipcbus_write_map_end(&w);
			if(check(!ipcbus_writer_finish(&w,&data,&len),"rebuild a Doorbell request")){
				doorbell_destroyed_ok=check(!ipcbus_kconn_call_files(conn,first_path,"Doorbell",data,len,own,1,
					reply_words,sizeof(reply_words),&reply_len,&status,0)&&
					status==-ESHUTDOWN,"Doorbell rejects a destroyed VM");
			}
			if(doorbell_foreign_ok&&doorbell_destroyed_ok)
				log_info("Doorbell refusal checks passed: foreign EACCES, destroyed ESHUTDOWN");
			ipcbus_writer_reset(&w);
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
			ipcbus_write_map_end(&w);
			check(!ipcbus_writer_finish(&w,&data,&len),"rebuild the Destroy request");
			check(!ipcbus_kconn_call_files(conn,first_path,"Destroy",data,len,own,1,reply_words,sizeof(reply_words),&reply_len,&status,0)&&
				!status,"Destroy is idempotent on the still-open capability");
			check(vm_absent(first_path),"Destroy unpublishes the VM");
			check(count_events(conn,"removed",first_path)==1,"root Events announces the removed path");
			file_unref(cap);
			virt_bus_test_flush();
		}
		ipcbus_writer_fini(&w);
		if(foreign)file_unref(foreign);
	}
	if(check((cap=virt_bus_test_capability(second_path))!=NULL,"open the second VM's capability")){
		file_unref(cap);
		virt_bus_test_flush();
		check(vm_absent(second_path),"closing the capability unpublishes the VM");
	}
	create_failure_test(conn);
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,"rollback",1);
	if(check(!ipcbus_writer_finish(&w,&data,&len),"build a creation request")){
		{
			/* The method reports EMSGSIZE as its status, or the call
			 * does when the answer cannot be copied out at all. */
			int r=call_create(conn,data,len,reply_words,8,&reply_len,&status);
			check(r==EMSGSIZE||(!r&&status==-EMSGSIZE),
				"a reply too large for the caller fails");
		}
		virt_bus_test_flush();
		snprintf(rollback_path,sizeof(rollback_path),VIRT_BUS_VMS "/v%016llx",3ULL);
		check(vm_absent(rollback_path),"a failed reply leaves no VM behind");
	}
	ipcbus_writer_fini(&w);
	memory_test(conn);
	{
		ipcbus_kconn*other=NULL;
		if(check(!ipcbus_kconn_create(64*1024,&other),"create a second connection")){
			ipcbus_writer_init(&w,request_words,sizeof(request_words));
			build_create(&w,1,"busclose",1);
			if(check(!ipcbus_writer_finish(&w,&data,&len)&&
				!call_create(other,data,len,reply_words,sizeof(reply_words),&reply_len,&status)&&!status,
				"create a VM on the second connection")){
				v=ipcbus_view_root(reply_words,reply_len,NULL);
				const char*path=ipcbus_view_string(ipcbus_view_get(v,"path"),NULL);
				if(path)strlcpy(close_path,path,sizeof(close_path));
				check(path&&!vm_absent(close_path),"the bus-close VM is published");
				ipcbus_kconn_destroy(other);
				virt_bus_test_flush();
				check(vm_absent(close_path),"losing the creator bus unpublishes the VM");
			}
			ipcbus_writer_fini(&w);
		}
	}
	if(sub){ipcbus_ksub_destroy(sub);sub=NULL;}
	if(conn){ipcbus_kconn_destroy(conn);conn=NULL;}
	if(no_provider_create_test()){
		log_info("virt bus self test done: %u passed, %u failed, %u skipped",
			passed,failed,skipped);
		return EIO;
	}
out:
	virt_bus_test_flush();
	if(sub)ipcbus_ksub_destroy(sub);
	if(conn)ipcbus_kconn_destroy(conn);
	restore=virt_bus_test_scope_end(&scope);
	if(restore){
		check(false,"restore the virtual bus provider and namespace");
		error=restore;
	}
	if(error==ENODEV||error==ENOTSUP)return error;
	log_info("virt bus self test done: %u passed, %u failed, %u skipped",
		passed,failed,skipped);
	return failed?1:error;
}

REGISTER_DRIVER_SELFTEST(virt_bus,"virt-bus",
	"/kernel/virt platform, ownership and cleanup",bus_selftest,
	SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
