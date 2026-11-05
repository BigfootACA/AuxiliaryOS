/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-net-test"
#include"../../uefi/providers/network/network-private.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>
#include<stdio.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void destroy_domain(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_destroy(domain),"destroy the network Runtime address space");
	efi_domain_info info;
	check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"network protocols return every owned physical page"
	);
	uint64_t deadline=timer_read_milliseconds()+3000;
	while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"network discovery leaves no Runtime lifetime pin");
	efi_domain_unref(domain);
}

static bool network_device_present(void){
	size_t written=0,total=0;
	if(netdev_snapshot(NULL,0,&written,&total)||!total)return false;
	net_device_info*info=calloc(total,sizeof(*info));
	if(!info)return false;
	bool present=false;
	if(!netdev_snapshot(info,total,&written,&total)){
		for(size_t i=0;i<written;i++){
			if(info[i].type!=ARPHRD_ETHER||has_bit(info[i].flags,NETDEV_F_LOOPBACK))continue;
			present=true;
			break;
		}
	}
	free(info);
	return present;
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static bool network_ports(char udp[8],char tcp[8]){
	file*f=NULL;
	char text[64];
	size_t got=0;
	if(file_open(NULL,&f,"/efi/net-ports",FILE_READ))return false;
	int r=file_read(f,text,sizeof(text)-1,&got);
	file_unref(f);
	if(r)return false;
	text[got]=0;
	char*end=NULL;
	unsigned long udp_port=strtoul(text,&end,10);
	if(end==text)return false;
	char*p=end;
	unsigned long tcp_port=strtoul(p,&end,10);
	if(end==p||udp_port>65535||tcp_port>65535)return false;
	snprintf(udp,8,"%lu",udp_port);
	snprintf(tcp,8,"%lu",tcp_port);
	return true;
}

static bool wait_for_nics(efi_domain*domain){
	uint64_t deadline=timer_read_milliseconds()+3000;
	for(;;){
		efi_net_state*state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
		if(state&&state->nics)return true;
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
}

static bool wait_for_owner(efi_net_state*state){
	uint64_t deadline=timer_read_milliseconds()+3000;
	while(!state->owner&&timer_read_milliseconds()<deadline)task_msleep(1);
	return state->owner!=NULL;
}

static int test_nic_xmit(net_device*,const void*,size_t){
	return 0;
}

static void test_nic_removal(void){
	static const net_device_ops ops={
		.start_xmit=test_nic_xmit,
	};
	net_device*dev=netdev_alloc(0,"efirm0",&ops);
	if(!check(dev!=NULL,"create a removable EFI network test NIC"))return;
	dev->type=ARPHRD_ETHER;
	dev->addr_len=6;
	if(!check(netdev_register(dev)==0,"register the removable EFI network test NIC")){
		netdev_put(dev);
		return;
	}
	efi_net_state state={0};
	if(check(efi_net_test_remove_nic(NULL,&state)==EFI_SUCCESS&&state.removed,
		"EFI NIC removal aborts pending provider state"))state.removed=true;
	check(netdev_unregister(dev)==0,"unregister the removable EFI network test NIC");
	netdev_put(dev);
}

static void native_test(bool restricted){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain!=NULL,"create an actual EFI network execution domain"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare the network protocol tables"))goto done;
	if(!check(wait_for_nics(domain),"publish a SimpleNetwork NIC for a kernel netdevice"))goto done;
	efi_net_state*state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	log_info("EFI network native execution: %s",domain->execution==EFI_EXECUTION_EL1?"el1":"el0");
	char udp_port[8],tcp_port[8];
	if(!check(network_ports(udp_port,tcp_port),"read the network echo ports"))goto done;
	char*argv[]={"/efi/net-probe.efi",udp_port,tcp_port,restricted?"restricted":NULL,NULL};
	task*child=user_task_create_format_args("efi-net-probe",argv[0],argv,NULL,
		"efi-arm64",efi_domain_ref(domain),release_context);
	if(check(child!=NULL,"prepare the native network protocol fixture")){
		task*pin=task_get(child);
		int code=-1;
		uint64_t capabilities=0;
		if(task_start(child)){
			check(false,"start the native network protocol fixture");
			user_task_discard(child);
		}else{
			if(restricted&&check(wait_for_owner(state),"the EFI image records its owning task")){
				capabilities=state->owner->cap_effective;
				state->owner->cap_effective=0;
			}
			check(
				!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
				restricted?"actual unprivileged EFI code is denied configuration and still exchanges traffic":
					"actual EFI code completes SNP, Ip4Config2, IP4, UDP4, TCP4, ARP and VLAN"
			);
			if(restricted&&state->owner)state->owner->cap_effective=capabilities;
		}
		task_put(pin);
	}
done:
	destroy_domain(domain);
}

static int net_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/net-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	if(!network_device_present()){
		log_info("EFI network self test skipped: no network device");
		return ENODEV;
	}
	passed=failed=0;
	test_nic_removal();
	native_test(false);
	native_test(true);
	log_info("EFI network self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_net,"efi-net",
	"SNP, AdapterInformation, Ip4Config2, IP4, UDP4, TCP4, ARP and VLAN",
	net_selftest,SELFTEST_ALLOW_ENODEV);
