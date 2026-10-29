/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virt-bus-test"
#define RECV_BATCH 16U
#include<kernel/virt/bus.h>
#include<kernel/virt/platform.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

static unsigned passed,failed;
static uint64_t request_words[64];
static uint64_t reply_words[64];
static uint64_t value_words[1024];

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
	return ipcbus_kconn_call(c,VIRT_BUS_ROOT,"Create",data,len,reply,cap,reply_len,status,1000);
}

#define VALUE_CAP sizeof(value_words)

static bool get_property(const char*path,const char*name,void*buf,size_t cap,size_t*len){
	uint64_t version;
	return !ipcbus_kproperty_get(path,name,buf,cap,len,&version);
}

static bool vm_absent(const char*path){
	size_t len;
	return !get_property(path,"State",value_words,VALUE_CAP,&len);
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
	check(ipcbus_view_int(ipcbus_view_get(gic,"version"),&i)&&i==3,"Platform describes GICv3");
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

static int bus_selftest(void){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	platform_validate_test();
	ipcbus_writer w;
	ipcbus_view v;
	const void*data;
	const char*first,*second;
	char first_path[48],second_path[48],rollback_path[48],close_path[48];
	size_t len,reply_len;
	int status;
	int64_t r;
	file*cap=NULL;
	if(!check(!ipcbus_kconn_create(64*1024,&conn),"create a kernel connection"))return 0;
	check(!ipcbus_kproperty_get(VIRT_BUS_ROOT,"Version",value_words,VALUE_CAP,&len,NULL)&&
		ipcbus_view_int(ipcbus_view_root(value_words,len,NULL),&r)&&r==1,"root Version is 1");
	platform_test(VIRT_BUS_ROOT,"Platform");
	check(!ipcbus_kconn_subscribe(conn,VIRT_BUS_ROOT,"Events",7,&sub),"subscribe to root events");
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,2,"bad-version",1);
	check(!ipcbus_writer_finish(&w,&data,&len),"encode the request");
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
	check(ipcbus_kconn_call(conn,first_path,"Destroy",data,len,reply_words,sizeof(reply_words),&reply_len,&status,1000)==EINVAL,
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
			check(!ipcbus_kconn_call_files(conn,first_path,"Destroy",data,len,wrong,1,reply_words,sizeof(reply_words),&reply_len,&status,1000)&&
				status==-EACCES,"a capability for another VM is refused");
					file*own[1]={cap};
			check(!ipcbus_kconn_call_files(conn,first_path,"Destroy",data,len,own,1,reply_words,sizeof(reply_words),&reply_len,&status,1000)&&
				!status,"Destroy accepts the owning capability");
			virt_bus_test_flush();
			check(!ipcbus_kconn_call_files(conn,first_path,"Destroy",data,len,own,1,reply_words,sizeof(reply_words),&reply_len,&status,1000)&&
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
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	build_create(&w,1,"rollback",1);
	if(check(!ipcbus_writer_finish(&w,&data,&len),"build a creation request")){
		check(call_create(conn,data,len,reply_words,8,&reply_len,&status)==EMSGSIZE,
			"a reply too large for the caller fails");
		virt_bus_test_flush();
		snprintf(rollback_path,sizeof(rollback_path),VIRT_BUS_VMS "/v%016llx",3ULL);
		check(vm_absent(rollback_path),"a failed reply leaves no VM behind");
	}
	ipcbus_writer_fini(&w);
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
	ipcbus_ksub_destroy(sub);
	ipcbus_kconn_destroy(conn);
	log_info("virt bus self test done: %u passed, %u failed",passed,failed);
	return failed?1:0;
}

REGISTER_DRIVER_SELFTEST(virt_bus,"virt-bus","/kernel/virt platform, ownership and cleanup",bus_selftest,SELFTEST_ALLOW_ENODEV);
