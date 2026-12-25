/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../task/sched/sched-private.h"
#undef TAG
#define TAG "acpi-interpreter-test"
#include"../../firmware/acpi/acpi-private.h"
#include"../../firmware/acpi/input/private.h"
#include"../../drivers/base/bus-private.h"
#include<acpi.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

#define FIXTURE_PHYSICAL UINT64_C(0x14000000)
#define FIXTURE_RSDP     0U
#define FIXTURE_XSDT     64U
#define FIXTURE_FADT     128U
#define FIXTURE_DSDT     384U
#define FIXTURE_SIZE     2048U

extern const uint8_t acpi_aml_fixture[],acpi_aml_fixture_end[];
#define acpi_aml_fixture_size ((size_t)(acpi_aml_fixture_end-acpi_aml_fixture))
extern int selftest_acpi_namespace_clear(void);
extern bool boot_interpreter_ready(void) __asm__("acpi_interpreter_ready");
extern int boot_interpreter_initialize(acpi_snapshot*snapshot)
	__asm__("acpi_interpreter_initialize_snapshot");
extern int boot_interpreter_terminate(void) __asm__("acpi_interpreter_terminate");
extern int boot_interpreter_evaluate(const char*path,uint64_t*value)
	__asm__("acpi_interpreter_evaluate_integer");
extern ACPI_PHYSICAL_ADDRESS boot_root_pointer(void) __asm__("AcpiOsGetRootPointer");
extern ACPI_STATUS boot_get_handle(ACPI_HANDLE parent,ACPI_STRING path,ACPI_HANDLE*handle)
	__asm__("AcpiGetHandle");

struct fixture{
	uint8_t bytes[FIXTURE_SIZE];
};

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void header(uint8_t*base,const char*signature,size_t length){
	acpi_header*header=(void*)base;
	memcpy(header->signature,signature,4);
	header->length=length;
	header->revision=2;
	memcpy(header->oem_id,"AUXOS ",6);
	header->checksum=0;
	header->checksum=0-acpi_checksum(header,length);
}

static int fixture_build(struct fixture*fixture,uint64_t region){
	uint32_t region32;
	bool patched=false;
	memset(fixture,0,sizeof(*fixture));
	acpi_rsdp*rsdp=(void*)fixture->bytes;
	memcpy(rsdp->signature,"RSD PTR ",8);
	rsdp->revision=2;
	rsdp->length=sizeof(*rsdp);
	rsdp->xsdt=FIXTURE_PHYSICAL+FIXTURE_XSDT;
	rsdp->checksum=0-acpi_checksum(rsdp,offsetof(acpi_rsdp,length));
	rsdp->extended_checksum=0-acpi_checksum(rsdp,sizeof(*rsdp));

	header(fixture->bytes+FIXTURE_XSDT,"XSDT",sizeof(acpi_header)+sizeof(uint64_t));
	uint64_t fadt_address=FIXTURE_PHYSICAL+FIXTURE_FADT;
	memcpy(fixture->bytes+FIXTURE_XSDT+sizeof(acpi_header),&fadt_address,sizeof(fadt_address));
	header(fixture->bytes+FIXTURE_XSDT,"XSDT",sizeof(acpi_header)+sizeof(uint64_t));

	header(fixture->bytes+FIXTURE_FADT,"FACP",sizeof(acpi_fadt_links));
	acpi_fadt_links*fadt=(void*)(fixture->bytes+FIXTURE_FADT);
	fadt->dsdt=fadt->x_dsdt=FIXTURE_PHYSICAL+FIXTURE_DSDT;
	uint32_t reduced=1U<<20;
	memcpy((uint8_t*)fadt+112,&reduced,sizeof(reduced));
	memcpy(fixture->bytes+FIXTURE_DSDT,acpi_aml_fixture,acpi_aml_fixture_size);
	region32=(uint32_t)region;
	if((uint64_t)region32!=region)return EOVERFLOW;
	for(size_t i=0;i+5<acpi_aml_fixture_size;i++){
		if(fixture->bytes[FIXTURE_DSDT+i]!=0x0c||
			fixture->bytes[FIXTURE_DSDT+i+1]!=0x00||
			fixture->bytes[FIXTURE_DSDT+i+2]!=0x00||
			fixture->bytes[FIXTURE_DSDT+i+3]!=0x00||
			fixture->bytes[FIXTURE_DSDT+i+4]!=0x10)continue;
		memcpy(fixture->bytes+FIXTURE_DSDT+i+1,&region32,sizeof(region32));
		patched=true;
		break;
	}
	if(!patched)return ENOENT;
	acpi_header*dsdt=(void*)(fixture->bytes+FIXTURE_DSDT);
	dsdt->checksum=0;
	dsdt->checksum=0-acpi_checksum(dsdt,dsdt->length);
	header((uint8_t*)fadt,"FACP",sizeof(*fadt));
	return 0;
}

static int fixture_read(void*context,uint64_t address,void*buffer,size_t size){
	struct fixture*fixture=context;
	if(address<FIXTURE_PHYSICAL||address-FIXTURE_PHYSICAL>=FIXTURE_SIZE||
		size>FIXTURE_SIZE-(address-FIXTURE_PHYSICAL))return EFAULT;
	memcpy(buffer,fixture->bytes+(address-FIXTURE_PHYSICAL),size);
	return 0;
}

static void semaphore_delete(void){
	ACPI_SEMAPHORE semaphore=NULL;
	bool before=sched_can_block();
	check(ACPI_SUCCESS(AcpiOsCreateSemaphore(1,1,&semaphore)),"create a semaphore");
	check(before&&ACPI_SUCCESS(AcpiOsDeleteSemaphore(semaphore))&&sched_can_block(),
		"let the task block after it deleted a semaphore");
}

static int wait_worker(void*semaphore){
	if(ACPI_FAILURE(AcpiOsWaitSemaphore(semaphore,1,ACPI_WAIT_FOREVER)))return EIO;
	return ACPI_SUCCESS(AcpiOsSignalSemaphore(semaphore,1))?0:EIO;
}

static bool worker_waits(task*worker){
	for(unsigned i=0;i<5000;i++){
		sched_lock_acquire();
		bool waits=(worker->state==TASK_SLEEP||worker->state==TASK_UNINTERRUPT)&&
			!list_queue_empty(&worker->wait_entries);
		sched_lock_release();
		if(waits)return true;
		task_msleep(1);
	}
	return false;
}

/* the waiter is bound to this CPU, so it cannot run between the signal and the delete */
static void semaphore_delete_woken(void){
	ACPI_SEMAPHORE semaphore=NULL;
	task*current=task_current(),*worker=NULL;
	cpumask_t affinity,here;
	int code=EIO;
	cpumask_zero(&here);
	if(ACPI_FAILURE(AcpiOsCreateSemaphore(1,0,&semaphore))||sched_task_get_affinity(current,&affinity)){
		check(false,"create a semaphore to wait for");
		return;
	}
	cpumask_set(&here,(unsigned)cpu_get_current()->index);
	if(sched_task_set_affinity(current,&here)||
		!(worker=task_create_kernel_ex("acpi-semaphore-wait",wait_worker,semaphore,TASK_PRIORITY_DEFAULT,false))||
		sched_task_set_affinity(worker,&here)||task_start(worker)){
		if(worker)task_free(worker);
		(void)sched_task_set_affinity(current,&affinity);
		check(false,"start a task to wait for the semaphore");
		return;
	}
	bool waits=worker_waits(worker);
	uintn_t flags=irq_save();
	bool signalled=ACPI_SUCCESS(AcpiOsSignalSemaphore(semaphore,1));
	bool kept=ACPI_FAILURE(AcpiOsDeleteSemaphore(semaphore));
	irq_restore(flags);
	check(waits&&signalled&&kept,"keep a semaphore while a woken task has yet to take it");
	selftest_task_join(worker,&code);
	check(!code&&kept&&ACPI_SUCCESS(AcpiOsDeleteSemaphore(semaphore)),
		"delete the semaphore once the task let go of it");
	(void)sched_task_set_affinity(current,&affinity);
}

static int release_worker(void*mutex){
	AcpiOsReleaseMutex((ACPI_MUTEX)mutex);
	return 0;
}

static void mutex_release(void){
	ACPI_MUTEX mutex=NULL;
	task*worker;
	if(ACPI_FAILURE(AcpiOsCreateMutex(&mutex))){
		check(false,"create a mutex");
		return;
	}
	check(ACPI_SUCCESS(AcpiOsAcquireMutex(mutex,ACPI_DO_NOT_WAIT))&&
		AcpiOsAcquireMutex(mutex,ACPI_DO_NOT_WAIT)==AE_TIME,"take a mutex once");
	worker=task_create_kernel_ex("acpi-mutex-release",release_worker,mutex,TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		if(worker)task_free(worker);
		check(false,"start a task to release the mutex");
		return;
	}
	selftest_task_join(worker,NULL);
	check(ACPI_SUCCESS(AcpiOsAcquireMutex(mutex,ACPI_DO_NOT_WAIT)),
		"release a mutex another task took, as the last reader does");
	AcpiOsReleaseMutex(mutex);
	AcpiOsDeleteMutex(mutex);
}

static void pci_routes(device*root){
	acpi_device*acpi=root?root->acpi:NULL;
	unsigned irq=0;
	check(!acpi_pci_route_irq(acpi,0x10000,0,&irq)&&irq==40,
		"route a PCI pin to the interrupt its _PRT entry names");
	check(!acpi_pci_route_irq(acpi,0x10003,1,&irq)&&irq==41,
		"route a PCI pin through a referenced link device");
	check(!acpi_pci_route_irq(acpi,0x10000,2,&irq)&&irq==42,
		"route a PCI pin to a later interrupt of its link device");
	check(acpi_pci_route_irq(acpi,0x10000,3,&irq)==ENOENT,
		"report an interrupt index the link device does not have");
	check(acpi_pci_route_irq(acpi,0x20000,0,&irq)==ENOENT,
		"report a link device without an interrupt");
	check(acpi_pci_route_irq(acpi,0x30000,0,&irq)==ENOENT,
		"report a PCI device absent from _PRT");
	check(irq==42,"leave the interrupt alone when no route is found");
}

static int interpreter_fixture(void){
	uint8_t region[16]={0};
	uint64_t value,array[3]={0};
	enum acpi_property_type kind;
	uint32_t property;
	size_t count=0;
	char string[32];
	const char*dependency=NULL;
	struct fixture*fixture;
	acpi_snapshot*snapshot;
	device*tst0,*tst4,*tst5;
	uint8_t*mapped;
	if(acpi_interpreter_ready()){
		check(false,"the isolated interpreter is available");
		return EBUSY;
	}
	if(!(fixture=malloc(sizeof(*fixture)))){
		check(false,"allocate interpreter fixture");
		return ENOMEM;
	}
	region[0]=0x5a;
	mapped=AcpiOsMapMemory(mm_virt_to_phys((uintn_t)region),sizeof(region));
	check(mapped&&!memcmp(mapped,region,sizeof(region)),
		"read managed RAM through the ACPI mapping consistently");
	if(mapped)mapped[1]=0xa5;
	check(!mapped||region[1]==0xa5,
		"write managed RAM through the ACPI mapping consistently");
	AcpiOsUnmapMemory(mapped,sizeof(region));
	check(!fixture_build(fixture,mm_virt_to_phys((uintn_t)region)),
		"build a valid AML fixture");
	snapshot=acpi_snapshot_capture(FIXTURE_PHYSICAL,fixture_read,fixture);
	check(snapshot!=NULL,"capture a controlled DSDT fixture");
	if(snapshot){
		int error=acpi_interpreter_initialize_snapshot(snapshot);
		check(!error,
			"initialize ACPICA from the validated snapshot");
		if(error)goto done;
		check(acpi_interpreter_ready(),"publish interpreter readiness after object initialization");
		check(!acpi_interpreter_evaluate_integer("\\TST0.VAL0",&value)&&value==0x1234,
			"evaluate an integer AML method");
		check(!acpi_interpreter_evaluate_integer("\\TST0._STA",&value)&&value==0x0f,
			"evaluate device _STA");
		check(!acpi_interpreter_evaluate_integer("\\TST0.INCT",&value)&&value==1,
			"execute _INI exactly once during object initialization");
		check(!acpi_interpreter_evaluate_integer("\\TST0.VALU",&value)&&value==0x5a,
			"read a SystemMemory OperationRegion through the OSL");
		check(!acpi_interpreter_evaluate_integer("\\TST0.MUTX",&value)&&value==0x55,
			"acquire and release an AML mutex");
		check(!acpi_interpreter_evaluate_integer("\\TST0.SLP0",&value)&&value==0x66,
			"honor an AML Stall without entering a scheduler sleep");
		check(!acpi_interpreter_evaluate_string("\\TST0.STR0",string,sizeof(string))&&
			!strcmp(string,"auxos"),"marshal a returned AML string with bounds");
		check(acpi_interpreter_evaluate_string("\\TST0.STR0",string,5)==ERANGE,
			"report a string that does not fit its destination");
		check(acpi_interpreter_evaluate_string("\\TST0.BADT",string,sizeof(string))==EPROTO,
			"reject a non-string AML result without using freed storage");
		check(acpi_interpreter_evaluate_integer("\\TST0.BADT",&value)==EPROTO,
			"reject an integer request for a package result");
		check(acpi_interpreter_evaluate_integer("\\TST0.NONE",&value)==ENOENT,
			"distinguish an absent method from a type error");
		check(!acpi_namespace_scan(),"enumerate the controlled ACPI namespace");
		tst0=device_find_by_id("acpi:\\TST0");
		check(tst0&&tst0->acpi&&!strcmp(tst0->acpi->hid,"AUX0001"),
			"bind a present ACPI device through its _HID");
		check(tst0&&tst0->acpi&&!strcmp(tst0->acpi->cid,"AUX0002")&&
			tst0->acpi->uid==42,"decode ACPI _CID and integer _UID");
		check(!acpi_device_resource_memory(tst0?tst0->acpi:NULL,0,&value,&array[0])&&
			value==0x20000000&&array[0]==0x1000,
			"decode an ACPI memory _CRS resource");
		check(!acpi_device_property_u32(tst0?tst0->acpi:NULL,"test-u32",&property)&&
			property==0x12345678,"decode an ACPI _DSD scalar property");
		check(!acpi_device_property_u64_array(tst0?tst0->acpi:NULL,"test-array",
			array,3,&count)&&count==3&&array[0]==1&&array[1]==2&&array[2]==3,
			"decode an ACPI _DSD array property");
		check(!acpi_device_property_string(tst0?tst0->acpi:NULL,"test-string",
			string,sizeof(string))&&!strcmp(string,"auxos-property"),
			"decode an ACPI _DSD string property");
		check(!acpi_device_property_type(tst0?tst0->acpi:NULL,"test-reference",&kind)&&
			kind==ACPI_PROPERTY_REFERENCE,"preserve an ACPI _DSD reference property");
		check(!device_find_by_id("acpi:\\TST1")&&!device_find_by_id("acpi:\\TST2")&&
			!device_find_by_id("acpi:\\TST3"),
			"skip disabled, invalid _STA and invalid _CRS namespace objects");
		tst4=device_find_by_id("acpi:\\TST4");
		check(tst4&&tst4->driver&&!strcmp(tst4->driver->id,"ns16550"),
			"match PRP0001 through its _DSD compatible property");
		tst5=device_find_by_id("acpi:\\TST5");
		check(tst5&&tst5->acpi&&tst5->acpi->uid_string&&
			!strcmp(tst5->acpi->uid_string,"dependency-user"),
			"decode a string ACPI _UID");
		check(!acpi_device_depends(tst5?tst5->acpi:NULL,0,&dependency)&&dependency&&
			!strcmp(dependency,"\\TST0"),"decode an ACPI _DEP reference");
		pci_routes(device_find_by_id("acpi:\\TST6"));
		check(!acpi_interpreter_evaluate_integer("\\TST0.INCT",&value)&&value==1,
			"keep _INI side effects single across namespace enumeration");
	}
done:
	device_bus_flush();
	check(!selftest_acpi_namespace_clear(),"remove fixture namespace devices");
	if(acpi_interpreter_ready())
		check(!acpi_interpreter_terminate(),"release the isolated interpreter");
	acpi_snapshot_unref(snapshot);
	free(fixture);
	return failed?EIO:0;
}

static int interpreter_selftest(void){
	bool ready=boot_interpreter_ready();
	uint64_t root=boot_root_pointer(),value=0;
	unsigned before;
	int error;
	passed=failed=0;
	before=passed;
	error=interpreter_fixture();
	log_debug("ACPI fixture with saved boot state: %u passed, %u failed",passed-before,failed);
	check(!error&&passed-before>=28,"run every fixture check with the saved boot state");
	check(boot_interpreter_ready()==ready&&boot_root_pointer()==root,
		"preserve the boot interpreter and root pointer");
	if(!ready){
		struct fixture*fixture=malloc(sizeof(*fixture));
		uint8_t region[16]={0x5a};
		acpi_snapshot*snapshot=NULL;
		if(fixture&&!fixture_build(fixture,mm_virt_to_phys((uintn_t)region)))
			snapshot=acpi_snapshot_capture(FIXTURE_PHYSICAL,fixture_read,fixture);
		error=snapshot?boot_interpreter_initialize(snapshot):ENOMEM;
		check(!error,"initialize the independent boot interpreter");
		if(!error){
			uint64_t active_root=boot_root_pointer();
			ACPI_HANDLE handle=NULL,restored=NULL;
			check(ACPI_SUCCESS(boot_get_handle(NULL,"\\TST0",&handle)),
				"save the active boot namespace handle");
			before=passed;
			error=interpreter_fixture();
			log_info("ACPI fixture after boot initialization: %u passed, %u failed",passed-before,failed);
			check(!error&&passed-before>=28,"run every fixture check after boot ACPI");
			check(boot_interpreter_ready()&&boot_root_pointer()==active_root,
				"preserve the active boot root pointer");
			check(!boot_interpreter_evaluate("\\TST0.INCT",&value)&&value==1,
				"preserve the boot namespace and AML side effects");
			check(ACPI_SUCCESS(boot_get_handle(NULL,"\\TST0",&restored))&&handle==restored,
				"preserve the identity of the boot namespace handle");
			check(!boot_interpreter_terminate(),"release the test-owned boot interpreter");
		}
		acpi_snapshot_unref(snapshot);
		free(fixture);
	}
	check(boot_interpreter_ready()==ready&&boot_root_pointer()==root,
		"restore the original boot interpreter state");
	semaphore_delete();
	mutex_release();
	semaphore_delete_woken();
	log_info("ACPI interpreter self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	acpi_interpreter,"acpi-interpreter",
	"ACPI interpreter and AML fixture self test",interpreter_selftest,SELFTEST_DEFAULT
);
