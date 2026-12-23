/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "usb-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<linux/usbdevice_fs.h>
#include<kernel/core/log.h>
#include<kernel/mm/numa.h>
#include<kernel/task/handoff.h>
#include<kernel/task/context.h>
#include<kernel/task/task-api.h>
#include<kernel/task/task.h>
#include<kernel/task/perm.h>
#include<kernel/task/sync.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/storage/scsi.h>
#include<kernel/usb/usb.h>
#include<kernel/storage/block-registry.h>
#include"../../../drivers/usb/core/usb-internal.h"
#include"usb-selftest-private.h"
#include"../../../drivers/usb/core/usb-internal.h"

#ifdef CONFIG_FULL_SELFTEST
static void usbdev_close_reader_hook(usb_device*udev,void*private){
	bool*observed=private;
	if(observed)*observed=udev&&udev->configuration_readers!=0;
}

struct usbdev_claim_race{
	file*fo;
	mm_struct*mm;
	uintn_t base;
	completion claim_entered;
	completion claim_release;
	completion claim_done;
	completion probe_done;
	completion release_done;
	completion release_lock_attempted;
	completion disconnect_done;
	completion disconnect_entered;
	completion disconnect_probe_done;
	task*claim_task;
	task*probe_task;
	task*release_task;
	task*disconnect_task;
	int claim_result;
	int probe_result;
	int release_result;
	int disconnect_result;
	char path[64];
	bool global_lock_available;
	bool close_lock_available;
	bool close_retry_seen;
	bool disconnect_lock_held;
	bool disconnect_can_block;
	bool release_started;
	bool release_finished;
	bool disconnect_release_blocked;
};

static void usbdev_close_retry_probe(usb_device*udev,void*private){
	struct usbdev_claim_race*race=private;
	race->close_retry_seen=true;
	race->close_lock_available=usbdev_test_claim_lock_available(race->fo);
	udev->configuring=false;
}

static void usbdev_close_force_unregistered(usb_device*udev,void*private){
	bool*forced=private;
	if(udev){
		udev->unregistering=true;
		udev->registered=false;
	}
	if(forced)*forced=true;
}

static void test_usbdev_close_releases_claim(
	usb_device*udev,mm_struct*mm,uintn_t base
){
	file*probe=NULL;
	char path[64];
	unsigned int number=0;
	intn_t result=-1;
	bool forced=false;
	snprintf(path,sizeof(path),"/dev/bus/usb/%03d/%03u",
		udev->bus->busnum,udev->address);
	check(
		!file_open(NULL,&probe,path,FILE_RW)&&probe,
		"open a usbfs fd for ENODEV claim cleanup"
	);
	if(!probe)return;
	check(
		!mm_write_user(mm,base,&number,sizeof(number))&&
		!file_ioctl(probe,USBDEVFS_CLAIMINTERFACE,base,mm,&result),
		"claim an interface before forcing usbfs close ENODEV"
	);
	usbdev_set_close_before_read_test_hook(
		usbdev_close_force_unregistered,&forced
	);
	file_unref(probe);
	usbdev_set_close_before_read_test_hook(NULL,NULL);
	check(
		forced&&udev->interfaces[0].claim_owner==NULL,
		"release usbfs claims when close configuration read returns ENODEV"
	);
	udev->registered=true;
	udev->unregistering=false;
}

static void test_usbdev_close_retry_lock(file*fo,usb_device*udev){
	struct usbdev_claim_race race = {.fo=fo};
	file*probe=NULL;
	char path[64];
	snprintf(path,sizeof(path),"/dev/bus/usb/%03d/%03u",
		udev->bus->busnum,udev->address);
	check(
		!file_open(NULL,&probe,path,FILE_RW)&&probe,
		"open a usbfs fd for close retry lock testing"
	);
	if(!probe)return;
	udev->configuring=true;
	race.fo=probe;
	usbdev_set_close_retry_test_hook(usbdev_close_retry_probe,&race);
	file_unref(probe);
	usbdev_set_close_retry_test_hook(NULL,NULL);
	check(
		race.close_retry_seen&&race.close_lock_available,
		"close retries without holding the claims mutex"
	);
	udev->configuring=false;
}

static void usbdev_claim_pause(usb_device*udev,void*private){
	struct usbdev_claim_race*race=private;
	(void)udev;
	if(__atomic_load_n(&race->release_started,__ATOMIC_ACQUIRE)){
		complete(&race->release_lock_attempted);
		return;
	}
	complete(&race->claim_entered);
	(void)wait_for_completion_timeout(&race->claim_release,1000);
}

static void usbdev_disconnect_pause(usb_device*udev,void*private){
	struct usbdev_claim_race*race=private;
	(void)udev;
	race->disconnect_lock_held=!usbdev_test_claim_lock_available(race->fo);
	race->disconnect_can_block=sched_can_block();
	complete(&race->disconnect_entered);
	(void)wait_for_completion(&race->release_lock_attempted);
	race->disconnect_release_blocked=
		__atomic_load_n(&race->release_started,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&race->release_finished,__ATOMIC_ACQUIRE);
	complete(&race->disconnect_probe_done);
}

static int usbdev_claim_worker(void*private){
	struct usbdev_claim_race*race=private;
	unsigned int number=0;
	intn_t result=-1;
	mm_write_user(race->mm,race->base,&number,sizeof(number));
	race->claim_result=file_ioctl(
		race->fo,USBDEVFS_CLAIMINTERFACE,race->base,race->mm,&result
	);
	complete(&race->claim_done);
	return 0;
}

static int usbdev_lock_probe_worker(void*private){
	struct usbdev_claim_race*race=private;
	file*probe=NULL;
	if(!wait_for_completion_timeout(&race->claim_entered,1000)){
		race->global_lock_available=usbdev_test_global_lock_available();
		race->probe_result=file_open(NULL,&probe,race->path,FILE_RW);
		if(probe)file_unref(probe);
	}
	complete(&race->probe_done);
	return 0;
}

static int usbdev_release_worker(void*private){
	struct usbdev_claim_race*race=private;
	unsigned int number=0;
	intn_t result=-1;
	mm_write_user(race->mm,race->base,&number,sizeof(number));
	__atomic_store_n(&race->release_started,true,__ATOMIC_RELEASE);
	race->release_result=file_ioctl(
		race->fo,USBDEVFS_RELEASEINTERFACE,race->base,race->mm,&result
	);
	__atomic_store_n(&race->release_finished,true,__ATOMIC_RELEASE);
	complete(&race->release_done);
	return 0;
}

static int usbdev_disconnect_worker(void*private){
	struct usbdev_claim_race*race=private;
	struct usbdevfs_disconnect_claim request = {.interface=0};
	intn_t result=-1;
	mm_write_user(race->mm,race->base,&request,sizeof(request));
	race->disconnect_result=file_ioctl(
		race->fo,USBDEVFS_DISCONNECT_CLAIM,race->base,race->mm,&result
	);
	complete(&race->disconnect_done);
	return 0;
}

static void test_usbdev_claim_lock_order(file*fo,usb_device*udev,mm_struct*mm,uintn_t base){
	struct usbdev_claim_race race={.fo=fo,.mm=mm,.base=base};
	cpumask_t online;
	unsigned int number;
	intn_t result;
	int first,second;
	completion_init(&race.claim_entered,"usbfs-claim-entered");
	completion_init(&race.claim_release,"usbfs-claim-release");
	completion_init(&race.claim_done,"usbfs-claim-done");
	completion_init(&race.probe_done,"usbfs-claim-probe-done");
	completion_init(&race.release_done,"usbfs-claim-release-done");
	completion_init(&race.release_lock_attempted,"usbfs-release-lock-attempted");
	completion_init(&race.disconnect_done,"usbfs-claim-disconnect-done");
	completion_init(&race.disconnect_entered,"usbfs-disconnect-entered");
	completion_init(&race.disconnect_probe_done,"usbfs-disconnect-probe-done");
	snprintf(race.path,sizeof(race.path),"/dev/bus/usb/%03d/%03u",
		udev->bus->busnum,udev->address);
	numa_cpu_mask(&online);
	first=cpumask_first(&online);
	second=first<0?-1:cpumask_next(&online,(unsigned int)first);
	race.claim_task=task_create_kernel_ex(
		"usbfs-claim-race",usbdev_claim_worker,&race,TASK_PRIORITY_DEFAULT,false
	);
	race.probe_task=task_create_kernel_ex(
		"usbfs-lock-probe",usbdev_lock_probe_worker,&race,TASK_PRIORITY_DEFAULT,false
	);
	if(first>=0&&second>=0&&race.claim_task&&race.probe_task){
		(void)task_bind_cpu(race.claim_task,first);
		(void)task_bind_cpu(race.probe_task,second);
	}
	usbdev_set_claim_test_hook(usbdev_claim_pause,&race);
	check(
		race.claim_task&&race.probe_task&&
		!task_start(race.claim_task)&&!task_start(race.probe_task),
		"start two concurrent usbfs claim lock-order tasks"
	);
	check(
		!wait_for_completion_timeout(&race.probe_done,1200)&&
		race.global_lock_available&&race.probe_result==0,
		"usbfs claim leaves the open-state lock free for a concurrent open"
	);
	complete_all(&race.claim_release);
	usbdev_set_claim_test_hook(NULL,NULL);
	if(race.claim_task)check(!task_join(race.claim_task,NULL),"join the usbfs claim task");
	if(race.probe_task)check(!task_join(race.probe_task,NULL),"join the usbfs lock probe task");
	check(race.claim_result==0,"complete the concurrent usbfs claim");
	if(race.claim_result==0){
		unsigned int number=0;
		intn_t result=-1;
		check(
			!mm_write_user(mm,base,&number,sizeof(number))&&
			!file_ioctl(fo,USBDEVFS_RELEASEINTERFACE,base,mm,&result),
			"release the concurrent usbfs claim"
		);
	}
	number=0;
	check(
		!mm_write_user(mm,base,&number,sizeof(number))&&
		!file_ioctl(fo,USBDEVFS_CLAIMINTERFACE,base,mm,&result),
		"claim an interface before concurrent disconnect-claim"
	);
	race.disconnect_task=task_create_kernel_ex(
		"usbfs-disconnect-race",usbdev_disconnect_worker,&race,
		TASK_PRIORITY_DEFAULT,false
	);
	race.release_task=task_create_kernel_ex(
		"usbfs-release-race",usbdev_release_worker,&race,
		TASK_PRIORITY_DEFAULT,false
	);
	if(first>=0&&second>=0&&race.disconnect_task&&race.release_task){
		(void)task_bind_cpu(race.disconnect_task,first);
		(void)task_bind_cpu(race.release_task,second);
	}
	completion_reinit(&race.disconnect_entered);
	completion_reinit(&race.disconnect_probe_done);
	usbdev_set_claim_test_hook(usbdev_claim_pause,&race);
	usbdev_set_disconnect_claim_test_hook(usbdev_disconnect_pause,&race);
	check(
		race.disconnect_task&&race.release_task&&
		!task_start(race.disconnect_task)&&
		!wait_for_completion_timeout(&race.disconnect_entered,1000)&&
		!task_start(race.release_task),
		"start concurrent usbfs disconnect-claim and release"
	);
	check(
		!wait_for_completion(&race.disconnect_probe_done),
		"observe release behavior while disconnect-claim holds the claims lock"
	);
	check(race.disconnect_lock_held,"disconnect hook observes claims lock held");
	check(race.disconnect_can_block,"disconnect hook can block under claims lock");
	check(
		race.disconnect_release_blocked,
		"release remains blocked while disconnect-claim holds the claims lock"
	);
	usbdev_set_disconnect_claim_test_hook(NULL,NULL);
	usbdev_set_claim_test_hook(NULL,NULL);
	if(race.release_task)check(
		!task_join(race.release_task,NULL),"join concurrent usbfs release"
	);
	if(race.disconnect_task)check(
		!task_join(race.disconnect_task,NULL),
		"join concurrent usbfs disconnect-claim"
	);
	check(race.release_result==0,"concurrent usbfs release returns success");
}

struct usb_admission_race{
	usb_device*udev;
	task*worker;
	completion entered;
	completion release;
	int result;
	bool armed;
};

static void usb_admission_pause(usb_device*udev,void*private){
	struct usb_admission_race*race=private;
	(void)udev;
	if(!__atomic_exchange_n(&race->armed,false,__ATOMIC_ACQ_REL))return;
	complete(&race->entered);
	(void)wait_for_completion_timeout(&race->release,1000);
}

static int usb_admission_worker(void*private){
	struct usb_admission_race*race=private;
	race->result=usb_set_authorized(race->udev,false);
	return 0;
}

static void test_usb_admission_race(usb_device*udev){
	struct usb_admission_race race={.udev=udev,.result=-1,.armed=true};
	unsigned saved_probes[2]={probes[0],probes[1]};
	unsigned saved_disconnects[2]={disconnects[0],disconnects[1]};
	completion_init(&race.entered,"usb-admission-entered");
	completion_init(&race.release,"usb-admission-release");
	check(!usb_set_authorized(udev,true),"authorize the device before the admission race");
	race.worker=task_create_kernel_ex("usb-admission-race",usb_admission_worker,&race,TASK_PRIORITY_DEFAULT,false);
	check(race.worker!=NULL,"create the USB admission race worker");
	if(race.worker){
		usb_set_configuration_test_hook(usb_admission_pause,&race);
		bool started=!task_start(race.worker);
		check(started,"start the USB admission race worker");
		if(started){
			bool entered=!wait_for_completion_timeout(&race.entered,1000);
			check(entered,"the admission race worker reaches the configuration guard");
			if(entered)check(!usb_set_authorized(udev,false),"block the device while a duplicate block is pending");
			usb_set_configuration_test_hook(NULL,NULL);
			complete(&race.release);
			check(!task_join(race.worker,NULL),"join the USB admission race worker");
			check(race.result==0,"a duplicate block completes without reconfiguring");
			check(udev->admission_blocked,"a concurrent block leaves the device blocked");
			check(!usb_set_authorized(udev,true)&&!udev->admission_blocked,"authorization clears the admission block");
		}else usb_set_configuration_test_hook(NULL,NULL);
	}
	probes[0]=saved_probes[0];probes[1]=saved_probes[1];
	disconnects[0]=saved_disconnects[0];disconnects[1]=saved_disconnects[1];
}
#endif

static __attribute__((noinline)) void test_usb_strings(usb_test_state*state,usb_device*udev){
	blk_disk_identity*identity=zalloc(sizeof(*identity));
	gendisk*disk=NULL;
	char value[FILE_PATH_MAX],target[FILE_PATH_MAX],text[32];
	size_t used=0;
	bool linked=false;
	unsigned requests=state->language_requests;
	if(!identity){
		check(false,"allocate USB string identity storage");
		return;
	}
	state->string_langid=0x0411U;
	check(usb_string(udev,1,identity->usb_vendor,sizeof(identity->usb_vendor))==0&&
		usb_string(udev,2,identity->usb_product,sizeof(identity->usb_product))==0&&
		usb_string(udev,3,identity->usb_serial,sizeof(identity->usb_serial))==0&&
		!strcmp(identity->usb_serial,"NONENGLISH")&&state->language_requests==requests+1U,
		"read and cache a device's non-English string language before its identity strings");
	strlcpy(identity->bus,"scsi",sizeof(identity->bus));
	identity->scsi_valid=true;
	if(ramdisk_create("usb-lang-test",makedev(243,32),16U*BLOCK_SECTOR_SIZE,&disk)==0){
		spinlock_lock(&disk->lifetime_lock);
		disk->identity=identity;
		spinlock_unlock(&disk->lifetime_lock);
		identity=NULL;
		check(!scsi_disk_device(disk),
			"synthetic SCSI identity does not expose SCSI pass-through");
		blk_disk_notify_policy_change(disk);
		snprintf(target,sizeof(target),"/dev/%s",disk->name);
		selftest_wait_loop_state("USB by-id symlink matches its disk","target=%s matches=0",target){
			if(!devfs_readlink("disk/by-id/usb-Vendor_Storage_NONENGLISH-0:0",
				value,sizeof(value),&used)&&used<sizeof(value)){
				value[used]=0;
				if(!strcmp(value,target)){
					linked=true;
					break;
				}
			}
			task_msleep(50);
		}
	}
	check(linked,"publish the full USB by-id from non-English language descriptor replies");
	if(disk)check(del_disk(disk)==0,"remove the USB language-test disk after its metadata readers drain");
	free(identity);
	state->string_langid=0x0409U,state->malformed_language=true;
	__atomic_store_n(&udev->string_langid,0,__ATOMIC_RELEASE);
	check(usb_string(udev,3,text,sizeof(text))==0&&!strcmp(text,"NONENGLISH"),
		"fall back to English for a malformed positive language-table reply");
	state->string_error=EPIPE,state->malformed_language=false;
	__atomic_store_n(&udev->string_langid,0,__ATOMIC_RELEASE);
	requests=state->language_requests;
	check(usb_string(udev,3,text,sizeof(text))==EPIPE&&!text[0]&&
		usb_string(udev,2,text,sizeof(text))==EPIPE&&state->language_requests==requests+1U,
		"cache unsupported string tables without forcing English after a transfer error");
	state->string_error=0,state->empty_language=true;
	__atomic_store_n(&udev->string_langid,0,__ATOMIC_RELEASE);
	requests=state->language_requests;
	check(usb_string(udev,3,text,sizeof(text))==EPIPE&&!text[0]&&
		usb_string(udev,2,text,sizeof(text))==EPIPE&&state->language_requests==requests+1U,
		"cache an empty language transfer as unsupported instead of forcing English");
	state->empty_language=false;
	state->string_error=0,state->string_langid=0;
	__atomic_store_n(&udev->string_langid,0,__ATOMIC_RELEASE);
}

file*test_usbfs_abi(usb_test_state*state,usb_device*udev){
	const uintn_t base=0x12000000;
	struct usbdevfs_connectinfo connect;
	struct usbdevfs_conninfo_ex connex;
	struct usbdevfs_getdriver getdriver={.interface=0};
	struct usbdevfs_disconnect_claim disconnect_claim;
	struct usbdevfs_ioctl driver_ioctl={.ifno=0,.ioctl_code=USBDEVFS_CONNECT};
	struct usbdevfs_ctrltransfer control;
	struct usbdevfs_bulktransfer bulk;
	mm_struct*mm=NULL;
	file*fo=NULL;
	char path[64];
	uint8_t descriptors[sizeof(test_device_descriptor)+sizeof(test_config_descriptor)+
		sizeof(test_second_config_descriptor)];
	uint8_t data[8]={0},tx[]={0x91,0x82,0x73,0x64};
	uint32_t capabilities=0;
	unsigned number=0;
	bool descriptors_match;
	perm_cred cred = {.uid = 1000, .gid = 1000};
	file_perm perm;
	bool private_node;
	int configuration;
	size_t done=0;
	intn_t result=-1;
	int r;
	if(snprintf(path,sizeof(path),"/dev/bus/usb/%03d/%03u",udev->bus->busnum,udev->address)<=0)return NULL;
	r=file_open(NULL,&fo,path,FILE_RW);
	check(
		r==0&&fo&&fo->type==FILE_CHAR&&major(fo->rdev)==189&&
		minor(fo->rdev)==(unsigned)(udev->bus->busnum-1)*128+udev->address-1,
		"publish a Linux usbfs device node"
	);
	if(r||!fo)return NULL;
	private_node = file_get_perm(fo, &perm) == 0;
	if (private_node) {
		private_node = perm.uid == 0 && perm.gid == 0 && (perm.mode & 0777) == 0600;
		file_perm_fini(&perm);
	}
	security_subject_capture(NULL, &cred.security);
	check(private_node && file_permission_cred(fo, &cred, PERM_READ) == EACCES &&
		file_permission_cred(fo, &cred, PERM_WRITE) == EACCES,
		"deny unprivileged access to a synthetic raw USB node");
	memzero(descriptors,sizeof(descriptors));
	r=file_read(fo,descriptors,sizeof(descriptors),&done);
	descriptors_match=!memcmp(descriptors,test_device_descriptor,sizeof(test_device_descriptor));
	descriptors_match&=!memcmp(descriptors+sizeof(test_device_descriptor),test_config_descriptor,sizeof(test_config_descriptor));
	descriptors_match&=!memcmp(
		descriptors+sizeof(test_device_descriptor)+sizeof(test_config_descriptor),
		test_second_config_descriptor,sizeof(test_second_config_descriptor)
	);
	check(
		r==0&&done==sizeof(descriptors)&&descriptors_match,
		"read every configuration in the Linux usbfs descriptor stream"
	);
	check(
		file_set_pos(fo,sizeof(test_device_descriptor))==0&&
		file_read(fo,data,sizeof(data),&done)==0&&done==sizeof(data)&&
		!memcmp(data,test_config_descriptor,sizeof(data)),
		"seek within the usbfs descriptor stream"
	);
	if(unlikely(!(mm=mm_new())||mm_map_area(mm,base,2*PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0)){
		check(false,"allocate a usbfs ioctl address space");
		if(mm)mm_unref(mm);
		return fo;
	}
	check(file_ioctl(fo,USBDEVFS_GET_SPEED,0,mm,&result)==0&&result==USB_SPEED_FULL,"return Linux USB speed enum values");
	result=-1;
	check(
		file_ioctl(fo,USBDEVFS_CONNECTINFO,base,mm,&result)==0&&
		mm_copy_from_user(mm,&connect,base,sizeof(connect))==0&&
		connect.devnum==udev->address&&!connect.slow,
		"return the legacy usbfs connection information"
	);
	check(
		file_ioctl(fo,USBDEVFS_CONNINFO_EX(sizeof(connex)),base,mm,&result)==0&&
		mm_copy_from_user(mm,&connex,base,sizeof(connex))==0&&
		connex.size==sizeof(connex)&&connex.busnum==(unsigned)udev->bus->busnum&&
		connex.devnum==udev->address&&connex.speed==USB_SPEED_FULL&&
		connex.num_ports==1&&connex.ports[0]==1,
		"return variable-length usbfs connection information"
	);
	check(
		file_ioctl(fo,USBDEVFS_GET_CAPABILITIES,base,mm,&result)==0&&
		mm_copy_from_user(mm,&capabilities,base,sizeof(capabilities))==0&&
		capabilities==USBDEVFS_CAP_CONNINFO_EX,
		"advertise only implemented usbfs capabilities"
	);
	check(
		mm_write_user(mm,base,&getdriver,sizeof(getdriver))==0&&
		file_ioctl(fo,USBDEVFS_GETDRIVER,base,mm,&result)==0&&
		mm_copy_from_user(mm,&getdriver,base,sizeof(getdriver))==0&&
		!strcmp(getdriver.driver,vendor_driver.name),
		"report the bound interface driver through usbfs"
	);
	r=usb_device_begin_configuration_read(udev);
	if(!r){
		configuration=usb_device_begin_configuration(udev,NULL);
		if(!configuration)usb_device_end_configuration(udev);
		usb_device_end_configuration_read(udev);
	}else configuration=r;
	check(!r&&configuration==EBUSY,"pin the active configuration during usbfs interface lookup");
	getdriver.interface=99;
	check(
		mm_write_user(mm,base,&getdriver,sizeof(getdriver))==0&&
		file_ioctl(fo,USBDEVFS_GETDRIVER,base,mm,&result)==ENODATA,
		"return Linux ENODATA for an absent usbfs interface driver"
	);
	check(
		mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_CLAIMINTERFACE,base,mm,&result)==EBUSY,
		"refuse a usbfs claim while a kernel driver owns the interface"
	);
	disconnect_claim=(struct usbdevfs_disconnect_claim){.interface=0,.flags=USBDEVFS_DISCONNECT_CLAIM_IF_DRIVER};
	strlcpy(disconnect_claim.driver,"another-driver",sizeof(disconnect_claim.driver));
	check(
		mm_write_user(mm,base,&disconnect_claim,sizeof(disconnect_claim))==0&&
		file_ioctl(fo,USBDEVFS_DISCONNECT_CLAIM,base,mm,&result)==EBUSY&&
		udev->interfaces[0].driver==&vendor_driver&&!disconnects[0],
		"honor the usbfs disconnect-claim driver match condition"
	);
	disconnect_claim.flags=USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER;
	strlcpy(disconnect_claim.driver,vendor_driver.name,sizeof(disconnect_claim.driver));
	check(
		mm_write_user(mm,base,&disconnect_claim,sizeof(disconnect_claim))==0&&
		file_ioctl(fo,USBDEVFS_DISCONNECT_CLAIM,base,mm,&result)==EBUSY&&
		udev->interfaces[0].driver==&vendor_driver&&!disconnects[0],
		"honor the usbfs disconnect-claim driver exclusion"
	);
	disconnect_claim.flags=USBDEVFS_DISCONNECT_CLAIM_IF_DRIVER;
	check(
		mm_write_user(mm,base,&disconnect_claim,sizeof(disconnect_claim))==0&&
		file_ioctl(fo,USBDEVFS_DISCONNECT_CLAIM,base,mm,&result)==0&&
		udev->interfaces[0].driver==NULL&&udev->interfaces[0].claim_owner&&disconnects[0]==1,
		"atomically disconnect and claim a kernel-owned interface"
	);
	check(
		mm_write_user(mm,base,&driver_ioctl,sizeof(driver_ioctl))==0&&
		file_ioctl(fo,USBDEVFS_IOCTL,base,mm,&result)==EBUSY,
		"refuse to reconnect a usbfs-claimed interface"
	);
	check(
		mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_RELEASEINTERFACE,base,mm,&result)==0&&
		udev->interfaces[0].driver==NULL,
		"release a disconnected usbfs interface without an implicit rebind"
	);
	result=-1;
	check(
		mm_write_user(mm,base,&driver_ioctl,sizeof(driver_ioctl))==0&&
		file_ioctl(fo,USBDEVFS_IOCTL,base,mm,&result)==0&&result==1&&
		udev->interfaces[0].driver==&vendor_driver&&probes[0]==2,
		"reconnect a detached interface through the Linux usbfs ioctl wrapper"
	);
	driver_ioctl.ioctl_code=USBDEVFS_DISCONNECT;
	check(
		mm_write_user(mm,base,&driver_ioctl,sizeof(driver_ioctl))==0&&
		file_ioctl(fo,USBDEVFS_IOCTL,base,mm,&result)==0&&
		udev->interfaces[0].driver==NULL&&disconnects[0]==2,
		"disconnect a driver through the Linux usbfs ioctl wrapper"
	);
	check(file_ioctl(fo,USBDEVFS_IOCTL,base,mm,&result)==ENODATA,"return Linux ENODATA when no interface driver is connected");
	control=(struct usbdevfs_ctrltransfer){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_DESCRIPTOR,
		.wValue=(uint16_t)USB_DT_DEVICE<<8,
		.wLength=sizeof(test_device_descriptor),
		.timeout=1000,
		.data=(void*)(uintptr_t)(base+512),
	};
	check(
		mm_write_user(mm,base,&control,sizeof(control))==0&&
		file_ioctl(fo,USBDEVFS_CONTROL,base,mm,&result)==0&&
		result==sizeof(test_device_descriptor)&&
		mm_copy_from_user(mm,data,base+512,sizeof(data))==0&&
		!memcmp(data,test_device_descriptor,sizeof(data)),
		"execute a nested-pointer USBDEVFS_CONTROL transfer"
	);
	check(
		mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_CLAIMINTERFACE,base,mm,&result)==0,
		"claim an unbound interface through usbfs"
	);
	bulk=(struct usbdevfs_bulktransfer){.ep=0x01,.len=sizeof(tx),.timeout=1000,.data=(void*)(uintptr_t)(base+512)};
	check(
		mm_write_user(mm,base+512,tx,sizeof(tx))==0&&
		mm_write_user(mm,base,&bulk,sizeof(bulk))==0&&
		file_ioctl(fo,USBDEVFS_BULK,base,mm,&result)==0&&result==sizeof(tx),
		"send a nested-pointer USBDEVFS_BULK transfer"
	);
	bulk.ep=0x81,bulk.len=sizeof(data),bulk.data=(void*)(uintptr_t)(base+768);
	memzero(data,sizeof(data));
	check(
		mm_write_user(mm,base,&bulk,sizeof(bulk))==0&&
		file_ioctl(fo,USBDEVFS_BULK,base,mm,&result)==0&&result==sizeof(tx)&&
		mm_copy_from_user(mm,data,base+768,sizeof(tx))==0&&
		!memcmp(data,tx,sizeof(tx)),
		"receive a short USBDEVFS_BULK transfer"
	);
	bulk.ep=0x01,bulk.len=(unsigned)(INT_MAX-sizeof(usb_urb));
	bulk.data=(void*)(uintptr_t)(base+512);
	check(
		mm_write_user(mm,base,&bulk,sizeof(bulk))==0&&
		file_ioctl(fo,USBDEVFS_BULK,base,mm,&result)==EINVAL,
		"reject the Linux usbfs bulk length overflow boundary"
	);
	number=0x01;
	check(
		mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_RESETEP,base,mm,&result)==0,
		"reset a claimed usbfs endpoint"
	);
	check(file_ioctl(fo,USBDEVFS_CLEAR_HALT,base,mm,&result)==0&&state->clear_halts==1,"clear a claimed usbfs endpoint halt");
	configuration=0;
	check(
		mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==EBUSY,
		"refuse configuration changes while usbfs owns an interface"
	);
	number=0;
	check(
		mm_write_user(mm,base,&number,sizeof(number))==0&&
		file_ioctl(fo,USBDEVFS_RELEASEINTERFACE,base,mm,&result)==0,
		"release a usbfs interface claim"
	);
	check(usb_unregister_driver(&vendor_driver)==0,"unregister a detached interface driver before configuration changes");
	check(
		mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==EBUSY,
		"refuse configuration changes while a kernel driver owns an interface"
	);
	check(
		usb_unregister_driver(&hid_driver)==0&&
		udev->interfaces[1].driver==NULL&&disconnects[1]==1,
		"unbind kernel interfaces before a usbfs configuration change"
	);
#ifdef CONFIG_FULL_SELFTEST
	test_usbdev_claim_lock_order(fo,udev,mm,base);
	test_usbdev_close_releases_claim(udev,mm,base);
	test_usbdev_close_retry_lock(fo,udev);
#endif
	configuration=udev->config.bConfigurationValue;
	{
		int read_guard=usb_device_begin_configuration_read(udev);
		int reconfigure=read_guard;
		if(!read_guard){
			reconfigure=usb_set_configuration_unclaimed(udev,configuration);
			usb_device_end_configuration_read(udev);
		}
		check(!read_guard&&!reconfigure,
			"allow same-task usbfs reconfiguration while its reader is held");
	}
	check(
		usb_set_interface(&udev->interfaces[1],1)==0&&state->alternate==1&&
		mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==0&&
		state->alternate==0&&
		udev->interfaces[1].cur_altsetting->desc.bAlternateSetting==0,
		"reset alternate settings when reselecting the current configuration"
	);
	configuration=2;
	check(
		mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==0&&
		udev->configuration_value==2&&udev->config.bConfigurationValue==2&&
		udev->num_interfaces==1&&usb_find_endpoint(udev,0x84)&&
		!usb_find_endpoint(udev,0x82),
		"select and publish a non-default USB configuration"
	);
	configuration=1;
	check(
		mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==0&&
		udev->configuration_value==1&&udev->config.bConfigurationValue==1&&
		udev->num_interfaces==2&&usb_find_endpoint(udev,0x82)&&
		!usb_find_endpoint(udev,0x84),
		"restore the default USB configuration"
	);
	configuration=-1;
	r=mm_write_user(mm,base,&configuration,sizeof(configuration));
	if(!r)r=file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result);
	bulk.len=sizeof(tx);
	check(
		r==0&&mm_write_user(mm,base,&bulk,sizeof(bulk))==0&&
		file_ioctl(fo,USBDEVFS_BULK,base,mm,&result)==ESRCH,
		"accept -1 and return ESRCH for bulk on an unconfigured device"
	);
	configuration=udev->config.bConfigurationValue;
	check(
		mm_write_user(mm,base,&configuration,sizeof(configuration))==0&&
		file_ioctl(fo,USBDEVFS_SETCONFIGURATION,base,mm,&result)==0,
		"restore usbfs device configuration after the error check"
	);
	check(
		usb_register_driver(&vendor_driver)==0&&
		udev->interfaces[0].driver==&vendor_driver&&probes[0]==3,
		"bind a detached interface after restoring the USB configuration"
	);
	check(
		usb_register_driver(&hid_driver)==0&&
		udev->interfaces[1].driver==&hid_driver&&probes[1]==2,
		"rebind interfaces after restoring the USB configuration"
	);
	check(file_ioctl(fo,USBDEVFS_RESET,0,mm,&result)==0&&state->resets==2,"reset a device through USBDEVFS_RESET");
	check(
		file_ioctl(fo,USBDEVFS_CONNINFO_EX(3),base,mm,&result)==EINVAL&&
		file_ioctl(fo,0,base,mm,&result)==ENOTTY,
		"reject malformed and unknown usbfs ioctl commands"
	);
	mm_unref(mm);
	return fo;
}

static int usb_selftest(void){
	usb_test_state state;
	usb_device*udev=NULL,*failed_device=NULL,*found=NULL;
	usb_interface*vendor,*hid;
	usb_endpoint*endpoint;
	usb_urb*urb;
	usb_iso_packet_descriptor iso_packets[2];
	file*usbfo=NULL;
	char usbpath[64]={0};
	uint8_t tx[]={0x10,0x20,0x30,0x40},rx[8],malformed[sizeof(test_config_descriptor)];
	size_t actual,length;
	bool callback=false;
	intn_t ioctl_result=0;
	int r;
	passed=failed=0;
	memzero(&state,sizeof(state));
	memzero(probes,sizeof(probes)),memzero(disconnects,sizeof(disconnects));
	probe_lifecycle_test=true,probe_unregister_result=0;
	probe_device_remove_result=0;
	strlcpy(state.hcd.bus.name,"usb-selftest",sizeof(state.hcd.bus.name));
	state.hcd.bus.busnum=-1,state.hcd.ops=&test_hcd_ops,state.hcd.data=&state;
	log_debug("=== USB self test start ===");
	test_gadget_framework();
	test_usb_composite_functions();
	test_usb_fastboot_bridge();
	test_usb_adb_protocol();
#ifndef CONFIG_AUXINSTALL_ENFORCING
	test_usb_adb_unroot();
#endif
	test_usb_adb_auth_retry();
	test_usb_adb_halt();
	test_usb_rndis_protocol();
	test_usb_rndis_lifecycle();
	test_usb_ncm_lifecycle();
	test_usb_cdc_tx();
	test_dwc3_run_stop_preserves_speed();
	test_dwc3_restart_preserves_speed();
	test_dwc3_restart_caps_speed();
	test_dwc3_reset_setup_transfer();
	test_dwc3_qcom_glue();
	test_dwc3_usb2_lpm_create();
	test_dwc3_core_reset_clocks();
	test_dwc3_command_recovery();
	test_dwc3_ep0_zlp();
	test_dwc3_setup_watch();
	test_usb_role_binding();
	check(usb_register_hcd(&state.hcd)==0&&state.starts==1,"register and start a USB host controller");
	if(!state.hcd.bus.registered)goto done;
	check(usb_register_driver(&vendor_driver)==0,"register an interface driver before enumeration");
	state.fail_next=true;
	r=usb_enumerate_device(&state.hcd,NULL,2,USB_SPEED_FULL,&failed_device);
	check(r==EIO&&!failed_device&&state.device_allocs==1&&state.device_frees==1,"release HCD device state after failed enumeration");
	state.resets=0;
	r=usb_enumerate_device(&state.hcd,NULL,1,USB_SPEED_FULL,&udev);
	check(r==0&&udev&&udev->registered&&state.address==udev->address&&state.configuration==1,"enumerate and configure a USB device");
	if(!udev)goto cleanup;
	found=usb_find_device(&state.hcd.bus,udev->address);
	check(
		found==udev&&
		usb_get_le16(&udev->descriptor.idVendor)==0x1234&&
		usb_get_le16(&udev->descriptor.idProduct)==0x5678,
		"publish parsed device identity and address"
	);
	if(found)usb_put_device(found),found=NULL;
	vendor=usb_find_interface(udev,0),hid=usb_find_interface(udev,1);
	check(udev->num_interfaces==2&&vendor&&vendor->num_altsettings==1&&hid&&hid->num_altsettings==2,"parse interfaces and alternate settings");
	check(vendor&&vendor->driver==&vendor_driver&&probes[0]==1,"bind a driver registered before its interface");
	check(probe_unregister_result==EBUSY&&probe_device_remove_result==EBUSY,"serialize interface probe against driver and device removal");
	check(hid&&hid->driver==NULL,"leave an unmatched HID interface unbound");
	check(usb_register_driver(&hid_driver)==0&&hid&&hid->driver==&hid_driver&&probes[1]==1,"bind a driver registered after its interface");
	snprintf(usbpath,sizeof(usbpath),"/dev/bus/usb/%03d/%03u",udev->bus->busnum,udev->address);
	usbfo=test_usbfs_abi(&state,udev);
	vendor=usb_find_interface(udev,0),hid=usb_find_interface(udev,1);
	check(hid&&usb_find_extra_descriptor(hid->cur_altsetting,USB_DT_HID,0,&length)&&length==9,"expose HID class descriptors to interface drivers");
	endpoint=usb_find_endpoint(udev,0x82);
	check(
		endpoint&&usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT&&usb_endpoint_dir_in(endpoint)&&endpoint->max_packet_size==8,
		"parse endpoint direction, type and packet size"
	);
	check(usb_bulk_msg(udev,0x01,tx,sizeof(tx),&actual)==0&&actual==sizeof(tx),"send a bulk OUT transfer");
	memzero(rx,sizeof(rx));
	check(usb_bulk_msg(udev,0x81,rx,sizeof(rx),&actual)==0&&actual==sizeof(tx)&&memcmp(rx,tx,sizeof(tx))==0,"receive a short bulk IN transfer");
	memzero(rx,sizeof(rx));
	r=usb_control_msg(
		udev,USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_INTERFACE,USB_REQ_GET_DESCRIPTOR,
		(uint16_t)USB_DT_REPORT<<8,1,rx,sizeof(rx),&actual
	);
	check(
		r==0&&actual==sizeof(test_report_descriptor)&&memcmp(rx,test_report_descriptor,actual)==0,
		"fetch a HID report descriptor with a control transfer"
	);
	memzero(rx,sizeof(rx));
	check(usb_interrupt_msg(udev,0x82,rx,sizeof(rx),0,&actual)==0&&actual==3&&rx[0]==1&&rx[1]==2&&rx[2]==3,"receive an interrupt IN report");
	check(
		hid&&usb_set_interface(hid,1)==0&&state.alternate==1&&usb_find_endpoint(udev,0x83)&&!usb_find_endpoint(udev,0x82),
		"select and publish an alternate interface setting"
	);
	check(usb_set_interface(hid,0)==0&&state.alternate==0,"restore the default interface setting");
	urb=usb_alloc_urb();
	if(urb){
		usb_fill_bulk_urb(urb,udev,0x81,rx,sizeof(rx),completed,&callback);
		r=usb_submit_urb(urb);
		check(r==0&&urb->status==0&&urb->actual_length==sizeof(tx)&&callback,"submit and complete an allocated URB");
		usb_free_urb(urb);
	}else check(false,"allocate a USB request block");
	test_usb_urb_lifecycle(&state,udev);
	endpoint=usb_find_endpoint(udev,0x82);
	urb=usb_alloc_iso_urb(ARRAY_SIZE(iso_packets));
	if(urb&&endpoint){
		uint16_t saved_packet=endpoint->desc.wMaxPacketSize;
		uint8_t saved_attributes=endpoint->desc.bmAttributes;
		uint8_t saved_interval=endpoint->desc.bInterval;
		usb_speed saved_speed=udev->speed;
		endpoint->desc.bmAttributes=USB_ENDPOINT_XFER_ISOC;
		endpoint->desc.wMaxPacketSize=usb_cpu_to_le16(8);
		endpoint->desc.bInterval=1,udev->speed=USB_SPEED_FULL;
		iso_packets[0]=(usb_iso_packet_descriptor){.offset=0,.length=4};
		iso_packets[1]=(usb_iso_packet_descriptor){.offset=4,.length=4};
		callback=false;
		r=usb_fill_iso_urb(urb,udev,0x82,rx,sizeof(rx),iso_packets,ARRAY_SIZE(iso_packets),0,0,USB_ISO_ASAP,completed,&callback);
		if(!r)r=usb_submit_urb(urb);
		check(
			r==0&&callback&&urb->actual_length==sizeof(rx)&&
			urb->error_count==0&&urb->iso_frame_desc[0].status==0&&
			urb->iso_frame_desc[1].status==0&&state.isochronous==1,
			"submit and aggregate a multi-packet isochronous URB"
		);
		iso_packets[1]=(usb_iso_packet_descriptor){.offset=3,.length=4};
		r=usb_fill_iso_urb(urb,udev,0x82,rx,sizeof(rx),iso_packets,ARRAY_SIZE(iso_packets),1,0,0,NULL,NULL);
		if(!r)r=usb_submit_urb(urb);
		check(r==EMSGSIZE,"reject overlapping isochronous packets");
		iso_packets[1]=(usb_iso_packet_descriptor){.offset=7,.length=2};
		r=usb_fill_iso_urb(urb,udev,0x82,rx,sizeof(rx),iso_packets,ARRAY_SIZE(iso_packets),1,0,0,NULL,NULL);
		if(!r)r=usb_submit_urb(urb);
		check(r==EMSGSIZE,"reject an isochronous packet outside the buffer");
		iso_packets[0]=(usb_iso_packet_descriptor){.offset=0,.length=4};
		iso_packets[1]=(usb_iso_packet_descriptor){.offset=4,.length=4};
		udev->speed=USB_SPEED_HIGH;
		endpoint->desc.wMaxPacketSize=usb_cpu_to_le16((3U<<11)|8U);
		r=usb_fill_iso_urb(urb,udev,0x82,rx,sizeof(rx),iso_packets,ARRAY_SIZE(iso_packets),1,0,0,NULL,NULL);
		if(!r)r=usb_submit_urb(urb);
		check(r==EPROTO,"reject the reserved high-speed isochronous multiplier");
		endpoint->desc.wMaxPacketSize=usb_cpu_to_le16(8);
		r=usb_fill_iso_urb(urb,udev,0x82,rx,sizeof(rx),iso_packets,ARRAY_SIZE(iso_packets),17,0,0,NULL,NULL);
		if(!r)r=usb_submit_urb(urb);
		check(r==EINVAL,"reject an invalid isochronous service interval");
		udev->speed=USB_SPEED_FULL,state.iso_overflow=true,callback=false;
		r=usb_fill_iso_urb(urb,udev,0x82,rx,sizeof(rx),iso_packets,ARRAY_SIZE(iso_packets),1,0,0,completed,&callback);
		if(!r)r=usb_submit_urb(urb);
		check(
			r==0&&callback&&urb->error_count==1&&urb->actual_length==4&&
			urb->iso_frame_desc[0].status==EOVERFLOW&&
			urb->iso_frame_desc[0].actual_length==0,
			"bound per-packet completion lengths without double-counting errors"
		);
		endpoint->desc.wMaxPacketSize=saved_packet;
		endpoint->desc.bmAttributes=saved_attributes;
		endpoint->desc.bInterval=saved_interval,udev->speed=saved_speed;
		usb_free_urb(urb);
	}else{
		check(false,"allocate an isochronous USB request block");
		if(urb)usb_free_urb(urb);
	}
	check(usb_bulk_msg(udev,0x82,rx,sizeof(rx),NULL)==EINVAL,"reject a transfer helper used with the wrong endpoint type");
	check(usb_interrupt_msg(udev,0x84,rx,sizeof(rx),1,NULL)==ENOENT,"reject a transfer to an absent endpoint");
#ifdef CONFIG_FULL_SELFTEST
	{
		file*close_probe=NULL;
		bool close_reader_observed=false;
		check(!file_open(NULL,&close_probe,usbpath,FILE_RW)&&close_probe,
			"open a second usbfs fd for close lifetime testing");
		if(close_probe){
			usbdev_set_close_test_hook(usbdev_close_reader_hook,&close_reader_observed);
			file_unref(close_probe);
			usbdev_set_close_test_hook(NULL,NULL);
			check(close_reader_observed,"protect usbfs close with a configuration reader");
		}
	}
#endif
	memcpy(malformed,test_config_descriptor,sizeof(malformed));
	malformed[18]=1;
	check(usb_parse_configuration(&(usb_device){0},malformed,sizeof(malformed))==EINVAL,"reject a malformed endpoint descriptor chain");
	state.fail_next=true;
	check(usb_bulk_msg(udev,0x81,rx,sizeof(rx),NULL)==EIO&&!mutex_is_locked(&state.hcd.io_lock),"release the host lock after an injected transfer error");
	check(usb_unregister_driver(&hid_driver)==0&&hid->driver==NULL&&disconnects[1]==2,"disconnect interfaces when a driver is removed");
	check(usb_register_driver(&hid_driver)==0&&hid->driver==&hid_driver&&probes[1]==3,"rebind an interface after driver re-registration");
#ifdef CONFIG_FULL_SELFTEST
	test_usb_admission_race(udev);
#endif
	cleanup:r=usb_unregister_hcd(&state.hcd),udev=NULL;
	check(
		r==0&&!state.hcd.bus.registered&&state.stops==1&&
		disconnects[0]==3&&disconnects[1]==3&&
		state.device_allocs==2&&state.device_frees==2,
		"disconnect devices and stop the host controller"
	);
	if(usbfo){
		memzero(rx,sizeof(rx)),actual=1;
		check(
			file_read(usbfo,rx,sizeof(rx),&actual)==ENODEV&&!actual&&
			file_ioctl(usbfo,USBDEVFS_GET_SPEED,0,NULL,&ioctl_result)==ENODEV,
			"keep an unplugged usbfs fd valid until close"
		);
		file_unref(usbfo),usbfo=NULL;
		check(file_open(NULL,&usbfo,usbpath,FILE_READ)==ENOENT,"remove the usbfs node when the device disconnects");
		if(usbfo)file_unref(usbfo),usbfo=NULL;
	}
	if(vendor_driver.registered)check(usb_unregister_driver(&vendor_driver)==0,"unregister the vendor interface driver");
	if(hid_driver.registered)check(usb_unregister_driver(&hid_driver)==0,"unregister the HID interface driver");
	done:if(state.hcd.bus.registered)usb_unregister_hcd(&state.hcd);
	if(usbfo)file_unref(usbfo);
	if(vendor_driver.registered)usb_unregister_driver(&vendor_driver);
	if(hid_driver.registered)usb_unregister_driver(&hid_driver);
	log_info("=== USB self test done: %"FMT_S" passed, %"FMT_S" failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(usb,"usb","USB self test",usb_selftest,SELFTEST_DEFAULT);

static int usb_strings_selftest(void){
	usb_test_state state={0};
	usb_device*udev=NULL;
	int r;
	passed=failed=0;
	strlcpy(state.hcd.bus.name,"usb-string-test",sizeof(state.hcd.bus.name));
	state.hcd.bus.busnum=-1,state.hcd.ops=&test_hcd_ops,state.hcd.data=&state;
	r=usb_register_hcd(&state.hcd);
	check(r==0,"register the USB string-test controller");
	if(!r){
		r=usb_enumerate_device(&state.hcd,NULL,1,USB_SPEED_FULL,&udev);
		check(!r&&udev,"enumerate the non-English USB string-test device");
		if(!r&&udev){
			test_usb_strings(&state,udev);
			uint8_t descriptor[18];
			size_t actual;
			check(!usb_set_authorized(udev,false),"block the mock host device");
			check(usb_get_descriptor(udev,USB_DT_DEVICE,0,descriptor,sizeof(descriptor),&actual)==EACCES,
				"blocked devices reject even control transfers");
			check(!usb_set_authorized(udev,true)&&
			      !usb_get_descriptor(udev,USB_DT_DEVICE,0,descriptor,sizeof(descriptor),&actual),
				"authorization restores control transfers");
		}
	}
	if(state.hcd.bus.registered)
		check(usb_unregister_hcd(&state.hcd)==0,"unregister the USB string-test controller");
	log_info("=== USB string self test done: %"FMT_S" passed, %"FMT_S" failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(usb_strings,"usb-strings","USB string self test",
	usb_strings_selftest,SELFTEST_DEFAULT);
