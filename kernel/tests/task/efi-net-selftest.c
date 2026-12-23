/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-net-test"
#include"../../uefi/providers/network/network-private.h"
#include"../../uefi/providers/console/console-private.h"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/providers/call-private.h"
#include"../../uefi/protocols/protocol-private.h"
#include"../../network/link/link-private.h"
#include<kernel/core/driver.h>
#include<kernel/net/ipv4.h>
#include<stdint.h>
#include<netinet/in.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task.h>
#include<stdio.h>

static unsigned passed,failed;
static const efi_guid removal_borrowed_guid = {0x8237a004, 1, 2, {3}};
static const efi_guid backing_alias_guid = {0x8237a006, 1, 2, {3}};
static const efi_guid backing_cross_alias_guid = {0x8237a007, 1, 2, {3}};
static const efi_guid parent_backing_alias_guid = {0x8237a00a, 1, 2, {3}};
static const efi_guid provider_parent_alias_guid = {0x8237a012, 1, 2, {3}};
static const efi_guid provider_child_alias_guid = {0x8237a013, 1, 2, {3}};
static const efi_guid provider_refresh_alias_guid = {0x8237a014, 1, 2, {3}};

static int test_nic_xmit(net_device*,const void*,size_t);

typedef struct child_removal_test{
	efi_domain*domain;
	efi_net_state*state;
	efi_net_nic*nic;
	uintn_t handle;
	uintn_t backing;
	bool entered,removal_complete;
	efi_status invoke_status,remove_status,retained_status;
}child_removal_test;

static child_removal_test child_removal;

static efi_status invoke_protocol_stub(
	efi_domain*domain,uintn_t function,const uint64_t*args
){
	efi_provider_type type;
	unsigned method;
	bool background;
	efi_provider_instance*instance=efi_provider_stub_call_get(
		domain,function,&type,&method,&background
	);
	if(!instance)return EFI_UNSUPPORTED;
	efi_status status=instance->ops->invoke?
		instance->ops->invoke(domain,instance->state,method,args):EFI_UNSUPPORTED;
	efi_provider_stub_call_put(domain,instance,background);
	return status;
}

typedef struct nic_removal_gate{
	efi_net_nic*nic;
	bool entered,release;
}nic_removal_gate;

static void nic_removal_gate_hook(void*data,efi_net_nic*nic){
	nic_removal_gate*gate=data;
	if(!gate||nic!=gate->nic)return;
	__atomic_store_n(&gate->entered,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&gate->release,__ATOMIC_ACQUIRE))task_msleep(1);
}

static efi_status capture_child_interface(uintn_t interface,void*context){
	*(uintn_t*)context=interface;
	return EFI_SUCCESS;
}

static void child_removal_hook(void*data){
	child_removal_test*test=data;
	__atomic_store_n(&test->entered,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&test->removal_complete,__ATOMIC_ACQUIRE))task_msleep(1);
	test->retained_status=efi_domain_protect_owned(
		test->domain,test->backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
}

static int child_removal_thread(void*context){
	child_removal_test*test=context;
	while(!__atomic_load_n(&test->entered,__ATOMIC_ACQUIRE))task_msleep(1);
	mutex_lock_uninterruptible(&test->state->lock);
	test->remove_status=efi_net_destroy_child(
		test->domain,test->nic,test->handle
	);
	mutex_unlock(&test->state->lock);
	__atomic_store_n(&test->removal_complete,true,__ATOMIC_RELEASE);
	return 0;
}

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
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
	selftest_wait_loop("EFI network provider publishes its NIC list"){
		efi_net_state*state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
		if(state&&state->nics)return true;
		task_msleep(1);
	}
}

static void destroy_domain(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_destroy(domain),"destroy the network Runtime address space");
	efi_domain_info info;
	check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"network protocols return every owned physical page"
	);
	selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)
		task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,
		"network discovery leaves no Runtime lifetime pin");
	efi_domain_unref(domain);
}

static void test_child_method_removal_lifetime(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain!=NULL,"create a child-lifetime EFI domain"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare child-lifetime EFI tables")){
		efi_domain_unref(domain);
		return;
	}
	if(!check(wait_for_nics(domain),"publish a child-lifetime network device")){
		destroy_domain(domain);
		return;
	}
	efi_net_state*state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	efi_net_nic*nic=state&&state->nics?
		container_of(list_first(state->nics),efi_net_nic,node):NULL;
	uintn_t token=0;
	if(!nic||efi_domain_allocate_pool(domain,efi_bs_data,
		sizeof(uintn_t),&token)!=EFI_SUCCESS){
		destroy_domain(domain);
		return;
	}
	memset((void*)mm_phys_to_virt(token),0,sizeof(uintn_t));
	uint64_t create_args[2]={
		nic->backing+offsetof(efi_net_nic_pool,udp4_binding),token
	};
	if(!check(efi_provider_invoke(domain,EFI_PROVIDER_NETWORK,
			EFI_NET_BINDING_CREATE_CHILD,create_args)==EFI_SUCCESS,
		"create a child for the removal-lifetime test")){
		(void)efi_domain_free_pool(domain,token);
		destroy_domain(domain);
		return;
	}
	uintn_t handle=*(uintn_t*)mm_phys_to_virt(token);
	uintn_t interface=0;
	if(!check(handle&&efi_protocol_lookup(
			domain,handle,&gEfiUdp4ProtocolGuid,&interface)==EFI_SUCCESS&&interface,
		"lookup the child protocol interface")){
		if(handle)(void)efi_net_destroy_child(domain,nic,handle);
		(void)efi_domain_free_pool(domain,token);
		destroy_domain(domain);
		return;
	}
	efi_net_child*child=NULL;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(nic->children);l;l=list_next(l)){
		container_val(candidate,l,efi_net_child,node);
		if(candidate->handle==handle)child=candidate;
	}
	mutex_unlock(&state->lock);
	uintn_t backing=child?child->backing:0;
	check(efi_net_destroy_child(domain,nic,0)==EFI_INVALID_PARAMETER,
		"Network DestroyChild rejects an invalid handle");
	check(efi_net_destroy_child(domain,nic,nic->handle)==EFI_UNSUPPORTED,
		"Network DestroyChild rejects a valid unrelated handle");
	uintn_t opened=0;
	efi_status open_status=efi_protocol_open(
		domain,handle,&gEfiUdp4ProtocolGuid,nic->handle,handle,
		EFI_PROTOCOL_OPEN_DRIVER,capture_child_interface,&opened
	);
	check(open_status==EFI_SUCCESS&&opened==interface,
		"open a Network child before testing its in-use status");
	if(open_status==EFI_SUCCESS){
		check(efi_net_destroy_child(domain,nic,handle)==EFI_ACCESS_DENIED,
			"Network DestroyChild reports an in-use child");
		check(efi_protocol_close(
			domain,handle,&gEfiUdp4ProtocolGuid,nic->handle,handle
		)==EFI_SUCCESS,"close the Network child test open");
	}
	child_removal=(child_removal_test){
		.domain=domain,.state=state,.nic=nic,.handle=handle,.backing=backing,
	};
	task*remover=task_create_kernel_ex(
		"efi-net-child-remove",child_removal_thread,&child_removal,
		TASK_PRIORITY_DEFAULT,false
	);
	if(!check(remover!=NULL,"create the child-removal test task")){
		(void)efi_net_destroy_child(domain,nic,handle);
		(void)efi_domain_free_pool(domain,token);
		destroy_domain(domain);
		return;
	}
	if(task_start(remover)){
		check(false,"start the child-removal test task");
		task_put(remover);
		(void)efi_net_destroy_child(domain,nic,handle);
		(void)efi_domain_free_pool(domain,token);
		destroy_domain(domain);
		return;
	}
	efi_net_test_set_child_call_hook(child_removal_hook,&child_removal);
	uint64_t invoke_args[EFI_NET_UDP4_GET_MODE_DATA+1]={interface};
	child_removal.invoke_status=efi_provider_invoke(
		domain,EFI_PROVIDER_NETWORK,EFI_NET_UDP4_GET_MODE_DATA,invoke_args
	);
	efi_status freed=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	uint64_t stale_args[EFI_NET_UDP4_GET_MODE_DATA+1]={interface};
	efi_status stale=efi_provider_invoke(
		domain,EFI_PROVIDER_NETWORK,EFI_NET_UDP4_GET_MODE_DATA,stale_args
	);
	efi_net_test_set_child_call_hook(NULL,NULL);
	int remover_code=0;
	bool remover_joined=!task_join(remover,&remover_code)&&!remover_code;
	if(child_removal.remove_status!=EFI_SUCCESS)
		(void)efi_net_destroy_child(domain,nic,handle);
	check(remover_joined&&child_removal.entered&&child_removal.remove_status==EFI_SUCCESS&&
		child_removal.invoke_status==EFI_SUCCESS&&
		child_removal.retained_status==EFI_SUCCESS&&
		freed==EFI_NOT_FOUND&&
		stale==EFI_INVALID_PARAMETER,
		"held child removal defers backing free and rejects later calls");
	(void)efi_domain_free_pool(domain,token);
	destroy_domain(domain);
}

static bool test_child_backing_aliases(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	efi_net_state*state=NULL;
	efi_net_nic*nic=NULL;
	uintn_t token=0,handle=0,cross=0,interface=0,backing=0;
	bool same_installed=false,cross_installed=false,result=false;
	if(!domain||efi_execution_tables_create(domain)||
		!wait_for_nics(domain))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	nic=state&&state->nics?
		container_of(list_first(state->nics),efi_net_nic,node):NULL;
	if(!nic||efi_domain_allocate_pool(domain,efi_bs_data,sizeof(token),&token))goto done;
	*(uintn_t*)mm_phys_to_virt(token)=0;
	uint64_t create_args[]={
		nic->backing+offsetof(efi_net_nic_pool,udp4_binding),token
	};
	if(efi_provider_invoke(domain,EFI_PROVIDER_NETWORK,
		EFI_NET_BINDING_CREATE_CHILD,create_args)!=EFI_SUCCESS)goto done;
	handle=*(uintn_t*)mm_phys_to_virt(token);
	if(!handle||efi_protocol_lookup(domain,handle,&gEfiUdp4ProtocolGuid,&interface))goto done;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(nic->children);l;l=list_next(l)){
		container_val(child,l,efi_net_child,node);
		if(child->handle==handle){backing=child->backing;break;}
	}
	mutex_unlock(&state->lock);
	if(!backing)goto done;
	efi_protocol_binding same={backing_alias_guid,backing+8};
	if(efi_protocol_install_many(domain,&handle,&same,1,false,false,NULL,NULL)!=EFI_SUCCESS)goto done;
	same_installed=true;
	efi_protocol_binding cross_pair={backing_cross_alias_guid,backing};
	if(efi_protocol_install_many(domain,&cross,&cross_pair,1,true,false,NULL,NULL)!=EFI_SUCCESS)goto done;
	cross_installed=true;
	efi_status blocked=efi_net_destroy_child(domain,nic,handle);
	efi_status retained=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	uintn_t observed=0,observed_cross=0;
	bool aliases=efi_protocol_lookup(domain,handle,&backing_alias_guid,&observed)==EFI_SUCCESS&&
		observed==backing+8&&efi_protocol_lookup(domain,cross,
		&backing_cross_alias_guid,&observed_cross)==EFI_SUCCESS&&observed_cross==backing;
	(void)efi_protocol_uninstall_many(domain,handle,&same,1);
	same_installed=false;
	(void)efi_protocol_uninstall_many(domain,cross,&cross_pair,1);
	cross_installed=false;
	efi_status destroyed=efi_net_destroy_child(domain,nic,handle);
	efi_status freed=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	result=blocked==EFI_ACCESS_DENIED&&retained==EFI_SUCCESS&&aliases&&
		destroyed==EFI_SUCCESS&&freed==EFI_NOT_FOUND;
done:
	if(same_installed)(void)efi_protocol_uninstall_many(domain,handle,
		&(efi_protocol_binding){backing_alias_guid,backing+8},1);
	if(cross_installed){
		(void)efi_protocol_uninstall_many(domain,cross,
			&(efi_protocol_binding){backing_cross_alias_guid,backing},1);
		efi_protocol_remove_handle(domain,cross);
	}
	if(domain&&handle&&efi_protocol_handle_valid(domain,handle)&&state&&nic)
		(void)efi_net_destroy_child(domain,nic,handle);
	if(token)(void)efi_domain_free_pool(domain,token);
	if(domain){
		if(!result)log_error("network backing alias test failed");
		destroy_domain(domain);
	}
	return result;
}

static bool test_parent_backing_alias(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	efi_net_state*state=NULL;
	efi_net_nic*nic=NULL;
	uintn_t token=0,child_handle=0,parent=0,backing=0;
	bool alias_installed=false,nic_detached=false;
	bool nic_destroyed=false,result=false;
	bool alias_valid=false;
	efi_status blocked=EFI_NOT_READY,retained=EFI_NOT_READY;
	efi_status freed=EFI_NOT_READY,final=EFI_NOT_READY;
	if(!domain||efi_execution_tables_create(domain)||!wait_for_nics(domain))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	nic=state&&state->nics?
		container_of(list_first(state->nics),efi_net_nic,node):NULL;
	if(!nic||efi_domain_allocate_pool(domain,efi_bs_data,sizeof(token),&token))goto done;
	*(uintn_t*)mm_phys_to_virt(token)=0;
	uint64_t create_args[]={
		nic->backing+offsetof(efi_net_nic_pool,udp4_binding),token
	};
	if(efi_provider_invoke(domain,EFI_PROVIDER_NETWORK,
		EFI_NET_BINDING_CREATE_CHILD,create_args)!=EFI_SUCCESS)goto done;
	child_handle=*(uintn_t*)mm_phys_to_virt(token);
	parent=nic->handle;
	backing=nic->backing;
	if(!child_handle||!parent||!backing)goto done;
	efi_protocol_binding alias={parent_backing_alias_guid,parent};
	if(efi_protocol_install_many(domain,&child_handle,&alias,1,false,false,NULL,NULL)!=EFI_SUCCESS)
		goto done;
	alias_installed=true;
	mutex_lock_uninterruptible(&state->lock);
	list_obj_strip(&state->nics,&nic->node);
	mutex_unlock(&state->lock);
	nic_detached=true;
	efi_net_nic_destroy(domain,state,nic);
	nic_destroyed=true;
	uintn_t observed=0;
	blocked=efi_protocol_remove_handle(domain,parent);
	retained=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	alias_valid=efi_protocol_lookup(
		domain,child_handle,&parent_backing_alias_guid,&observed
	)==EFI_SUCCESS&&observed==parent;
	efi_simple_network_protocol snp={0};
	uintn_t snp_interface=0;
	bool parent_valid=efi_protocol_lookup(
		domain,parent,&gEfiSimpleNetworkProtocolGuid,&snp_interface
	)==EFI_SUCCESS&&snp_interface;
	if(parent_valid)memcpy(&snp,(void*)mm_phys_to_virt(snp_interface),sizeof(snp));
	parent_valid=parent_valid&&
		snp.revision==EFI_SIMPLE_NETWORK_PROTOCOL_REVISION&&snp.mode;
	uint64_t status_args[]={snp_interface,0,0};
	efi_status stub_call=parent_valid?invoke_protocol_stub(
		domain,(uintn_t)snp.getstatus,status_args
	):EFI_UNSUPPORTED;
	parent_valid=parent_valid&&stub_call==EFI_INVALID_PARAMETER;
	(void)efi_protocol_uninstall_many(domain,child_handle,&alias,1);
	alias_installed=false;
	(void)efi_protocol_remove_handle(domain,child_handle);
	freed=efi_protocol_remove_handle(domain,parent);
	(void)efi_protocol_free_owned_guarded(domain,backing,1);
	if(freed==EFI_SUCCESS){
		efi_status free_status=efi_protocol_free_owned_guarded(domain,backing,1);
		if(free_status!=EFI_SUCCESS&&free_status!=EFI_NOT_FOUND)freed=free_status;
	}
	final=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	);
	result=blocked==EFI_ACCESS_DENIED&&retained==EFI_SUCCESS&&alias_valid&&
		parent_valid&&
		freed==EFI_SUCCESS&&final==EFI_NOT_FOUND;
done:
	if(alias_installed){
		(void)efi_protocol_uninstall_many(domain,child_handle,
			&(efi_protocol_binding){parent_backing_alias_guid,parent},1);
	}
	if(child_handle) (void)efi_protocol_remove_handle(domain,child_handle);
	if(parent){
		(void)efi_protocol_remove_handle(domain,parent);
	}
	if(nic&&state){
		if(!nic_detached){
			mutex_lock_uninterruptible(&state->lock);
			list_obj_strip(&state->nics,&nic->node);
			mutex_unlock(&state->lock);
		}
		if(!nic_destroyed)efi_net_nic_destroy(domain,state,nic);
	}
	if(token)(void)efi_domain_free_pool(domain,token);
	if(domain){
		if(!result)log_error("network parent backing alias test failed");
		destroy_domain(domain);
	}
	return result;
}

static bool test_network_provider_destroy_alias(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	efi_net_state*state=NULL;
	efi_net_nic*nic=NULL;
	uintn_t parent=0,backing=0,stubs=0,alias=0,interface=0;
	bool result=false;
	if(!domain||efi_execution_tables_create(domain)||
		!wait_for_nics(domain))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	nic=state&&state->nics?
		container_of(list_first(state->nics),efi_net_nic,node):NULL;
	if(!nic||!state->stubs)goto done;
	parent=nic->handle;
	backing=nic->backing;
	stubs=state->stubs;
	efi_simple_network_protocol snp={0};
	if(!parent||!backing||efi_protocol_install(
		domain,&alias,&provider_parent_alias_guid,backing,true
	)!=EFI_SUCCESS)goto done;
	efi_providers_clear(domain);
	bool retained=efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
	)==EFI_SUCCESS;
	bool parent_live=efi_protocol_lookup(
		domain,parent,&gEfiSimpleNetworkProtocolGuid,&interface
	)==EFI_SUCCESS&&interface;
	if(parent_live)memcpy(&snp,(void*)mm_phys_to_virt(interface),sizeof(snp));
	bool methods_live=parent_live&&snp.getstatus==(
		(efi_simple_network_get_status)(stubs+
			EFI_NET_SNP_GET_STATUS*EFI_PROVIDER_STUB_SIZE)
	);
	(void)efi_protocol_remove_handle(domain,alias);
	alias=0;
	efi_status parent_removed=efi_protocol_remove_handle(domain,parent);
	result=retained&&methods_live&&parent_removed==EFI_SUCCESS&&
		efi_domain_protect_owned(
			domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
		)==EFI_NOT_FOUND&&efi_domain_protect_owned(
			domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
		)==EFI_NOT_FOUND;
	if(!result)log_error(
		"network provider teardown retained=%u parent=%u methods=%u remove=%lx",
		retained,parent_live,methods_live,parent_removed
	);
done:
	if(alias)efi_protocol_remove_handle(domain,alias);
	if(parent)efi_protocol_remove_handle(domain,parent);
	if(domain)destroy_domain(domain);
	return result;
}

static bool test_network_shared_stubs_survive_nic_removal(void){
	static const net_device_ops ops={.start_xmit=test_nic_xmit};
	static const uint8_t first_mac[]={2,0,0,0,7,1};
	static const uint8_t second_mac[]={2,0,0,0,7,2};
	net_device*first=netdev_alloc(0,"efim7a",&ops);
	net_device*second=netdev_alloc(0,"efim7b",&ops);
	efi_domain*domain=NULL;
	efi_net_state*state=NULL;
	efi_net_nic*first_nic=NULL,*second_nic=NULL;
	uintn_t alias=0;
	bool first_registered=false,second_registered=false,result=false;
	if(!first||!second)goto done;
	first->type=second->type=ARPHRD_ETHER;
	first->addr_len=second->addr_len=ETH_ALEN;
	memcpy(first->dev_addr,first_mac,sizeof(first_mac));
	memcpy(second->dev_addr,second_mac,sizeof(second_mac));
	if(netdev_register(first))goto done;
	first_registered=true;
	if(netdev_register(second))goto done;
	second_registered=true;
	domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!domain||efi_execution_tables_create(domain)||efi_providers_refresh(domain))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	if(!state)goto done;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(nic,l,efi_net_nic,node);
		if(nic->ifindex==first->ifindex)first_nic=nic;
		if(nic->ifindex==second->ifindex)second_nic=nic;
	}
	mutex_unlock(&state->lock);
	if(!first_nic||!second_nic||!second_nic->snp_interface)goto done;
	efi_simple_network_protocol second_snp={0};
	memcpy(&second_snp,(void*)mm_phys_to_virt(second_nic->snp_interface),sizeof(second_snp));
	if(!second_snp.getstatus||efi_protocol_install(
		domain,&alias,&provider_parent_alias_guid,first_nic->backing,true
	)!=EFI_SUCCESS)goto done;
	mutex_lock_uninterruptible(&state->lock);
	list_obj_strip(&state->nics,&first_nic->node);
	mutex_unlock(&state->lock);
	efi_net_nic_destroy(domain,state,first_nic);
	if(efi_protocol_remove_handle(domain,alias)!=EFI_SUCCESS)goto done;
	alias=0;
	efi_protocol_release_deferred(domain);
	uint64_t status_args[]={second_nic->snp_interface,0,0};
	efi_status call=invoke_protocol_stub(domain,(uintn_t)second_snp.getstatus,status_args);
	/* The provider answers: the interface was never started. */
	result=call==EFI_NOT_STARTED&&efi_protocol_handle_valid(domain,second_nic->handle);
	done:
	if(alias)efi_protocol_remove_handle(domain,alias);
	if(domain)destroy_domain(domain);
	if(first_registered)netdev_unregister(first);
	if(second_registered)netdev_unregister(second);
	if(first)netdev_put(first);
	if(second)netdev_put(second);
	return result;
}

static bool test_network_child_provider_destroy_alias(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	efi_net_state*state=NULL;
	efi_net_nic*nic=NULL;
	uintn_t token=0,child_handle=0,child_backing=0,alias=0,interface=0,stubs=0;
	bool result=false;
	if(!domain||efi_execution_tables_create(domain)||!wait_for_nics(domain))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	nic=state&&state->nics?
		container_of(list_first(state->nics),efi_net_nic,node):NULL;
	if(!nic||!state->stubs||efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_WRITE,&token
	)!=EFI_SUCCESS)goto done;
	memzero((void*)mm_phys_to_virt(token),sizeof(uintn_t));
	if(efi_net_create_child(domain,nic,EFI_NET_CHILD_UDP4,token)!=EFI_SUCCESS||
		mm_copy_from_user(domain->mm,&child_handle,token,sizeof(child_handle)))goto done;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(nic->children);l;l=list_next(l)){
		container_val(child,l,efi_net_child,node);
		if(child->handle==child_handle)child_backing=child->backing;
	}
	mutex_unlock(&state->lock);
	stubs=state->stubs;
	if(!child_handle||!child_backing||efi_protocol_install(
		domain,&alias,&provider_child_alias_guid,child_backing,true
	)!=EFI_SUCCESS)goto done;
	efi_providers_clear(domain);
	bool retained=efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
	)==EFI_SUCCESS;
	bool backing_retained=efi_domain_protect_owned(
		domain,child_backing,1,efi_bs_data,VM_READ|VM_WRITE
	)==EFI_SUCCESS;
	bool alias_live=efi_protocol_lookup(
		domain,alias,&provider_child_alias_guid,&interface
	)==EFI_SUCCESS&&interface==child_backing;
	(void)efi_protocol_remove_handle(domain,alias);
	alias=0;
	(void)efi_protocol_remove_handle(domain,child_handle);
	result=retained&&backing_retained&&alias_live&&efi_domain_protect_owned(
		domain,child_backing,1,efi_bs_data,VM_READ|VM_WRITE
	)==EFI_NOT_FOUND&&efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
	)==EFI_NOT_FOUND;
done:
	if(alias)efi_protocol_remove_handle(domain,alias);
	if(token)efi_domain_free_owned(domain,token,1);
	if(domain)destroy_domain(domain);
	return result;
}

static bool test_network_refresh_alias(void){
	static const net_device_ops ops={.start_xmit=test_nic_xmit};
	net_device*dev=netdev_alloc(0,"efir8",&ops);
	efi_domain*domain=NULL;
	efi_net_state*state=NULL;
	efi_net_nic*nic=NULL;
	uintn_t alias=0,backing=0,stubs=0,interface=0,parent=0;
	bool result=false;
	if(!dev)return false;
	dev->type=ARPHRD_ETHER;
	dev->addr_len=6;
	if(netdev_register(dev))goto out;
	domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!domain||efi_execution_tables_create(domain)||
		efi_providers_refresh(domain))goto out;
	state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	if(!state)goto out;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(candidate,l,efi_net_nic,node);
		if(candidate->ifindex==dev->ifindex){nic=candidate;break;}
	}
	mutex_unlock(&state->lock);
	if(!nic)goto out;
	backing=nic->backing;
	parent=nic->handle;
	stubs=state->stubs;
	if(efi_protocol_install(
		domain,&alias,&provider_refresh_alias_guid,backing,true
	)!=EFI_SUCCESS)goto out;
	if(netdev_unregister(dev)||efi_providers_refresh(domain))goto out;
	bool removed=true;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(candidate,l,efi_net_nic,node);
		if(candidate->ifindex==dev->ifindex){removed=false;break;}
	}
	mutex_unlock(&state->lock);
	if(!removed)goto out;
	efi_providers_clear(domain);
	bool retained=efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
	)==EFI_SUCCESS;
	bool backing_retained=efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	)==EFI_SUCCESS;
	bool alias_live=efi_protocol_lookup(
		domain,alias,&provider_refresh_alias_guid,&interface
	)==EFI_SUCCESS&&interface==backing;
	(void)efi_protocol_remove_handle(domain,alias);
	alias=0;
	bool parent_gone=!efi_protocol_handle_valid(domain,parent);
	result=retained&&backing_retained&&alias_live&&efi_domain_protect_owned(
		domain,backing,1,efi_bs_data,VM_READ|VM_WRITE
	)==EFI_NOT_FOUND&&efi_domain_protect_owned(
		domain,stubs,1,efi_bs_code,VM_READ|VM_EXEC
		)==EFI_NOT_FOUND&&parent_gone;
	if(!result)log_error(
		"network refresh details removed=%u retained=%u backing=%u alias=%u parent=%u",
		removed,retained,backing_retained,alias_live,parent_gone
	);
out:
	if(alias)efi_protocol_remove_handle(domain,alias);
	if(domain)destroy_domain(domain);
	if(dev->registered)netdev_unregister(dev);
	netdev_put(dev);
	return result;
}

static int test_nic_xmit(net_device*,const void*,size_t){
	return 0;
}

static void test_nic_removal(bool fail_tables,bool replace_child){
	static const net_device_ops ops={
		.start_xmit=test_nic_xmit,
	};
	net_device*dev=netdev_alloc(0,"efirm0",&ops);
	efi_domain*domain=NULL;
	efi_net_state*state=NULL;
	efi_net_child*held=NULL;
	efi_net_request*request=NULL;
	uintn_t token=0,event=0,borrowed=0,replacement=0;
	bool removed=false;
	if(!check(dev!=NULL,"create a removable EFI network test NIC"))return;
	dev->type=ARPHRD_ETHER;
	dev->addr_len=6;
	if(!check(netdev_register(dev)==0,"register the removable EFI network test NIC")){
		netdev_put(dev);
		return;
	}
	domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain!=NULL,"create a removal-test EFI domain"))goto unregister;
	int tables=fail_tables?ENOMEM:efi_execution_tables_create(domain);
	if(fail_tables){
		check(tables==ENOMEM,"inject table creation failure before token allocation");
		goto unregister;
	}
	if(!check(!tables,"prepare removal-test EFI tables"))goto unregister;
	if(!check(!efi_providers_refresh(domain),"discover the removable NIC in the real provider"))goto unregister;
	state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	efi_net_nic*nic=NULL;
	mutex_lock_uninterruptible(&state->lock);
	for(list*l=list_first(state->nics);l;l=list_next(l)){
		container_val(candidate,l,efi_net_nic,node);
		if(candidate->ifindex==dev->ifindex){nic=candidate;break;}
	}
	mutex_unlock(&state->lock);
	if(!check(nic!=NULL,"real provider contains the removable NIC"))goto unregister;
	if(!check(!efi_domain_allocate_pool(domain,efi_bs_data,
		sizeof(efi_udp4_completion_token),&token),
		"allocate a removal completion token"))goto unregister;
	memset((void*)mm_phys_to_virt(token),0,sizeof(efi_udp4_completion_token));
	efi_protocol_binding unrelated = {removal_borrowed_guid, token};

	if (!check(!efi_protocol_install_many(domain, &borrowed, &unrelated, 1,
		true, false, NULL, NULL), "create a borrowed child handle"))
		goto unregister;
	*(uintn_t *)mm_phys_to_virt(token) = borrowed;
	if(!check(!efi_net_create_child(domain,nic,EFI_NET_CHILD_UDP4,token),
		"create an actual provider child for removal"))goto unregister;
	efi_net_child*child=container_of(list_first(nic->children),efi_net_child,node);
	check(child->handle == borrowed && *(uintn_t *)mm_phys_to_virt(token) == borrowed,
		"CreateChild installs its protocol on the requested borrowed handle");
	uintn_t backing=child->backing;
	if(replace_child){
		replacement=backing+8;
		check(efi_protocol_modify(
			domain,borrowed,&gEfiUdp4ProtocolGuid,backing,replacement,false
		)==EFI_SUCCESS,"replace the Network child interface before NIC removal");
	}
	held=efi_net_child_get(state,backing);
	if(!check(held!=NULL,"retain the pending child during NIC removal"))goto unregister;
	efi_udp4_completion_token*completion=NULL;
	if(!replace_child){
		if(!check(!efi_event_create(domain,0,0,0,0,&event),"create removal completion event"))goto unregister;
		completion=(void*)mm_phys_to_virt(token);
		*completion=(efi_udp4_completion_token){.event=(void*)event,.status=EFI_NOT_READY};
		mutex_lock_uninterruptible(&state->lock);
		efi_status status=efi_net_request_begin(domain,&held->rx_queue,
			EFI_NET_REQUEST_RECEIVE,token,0,0,0,&request);
		if(!status)efi_net_request_publish(request);
		bool pending=efi_net_request_pending(&held->rx_queue);
		mutex_unlock(&state->lock);
		if(!check(!status&&pending,"removal starts with a genuinely pending event token"))goto unregister;
	}
	nic_removal_gate gate={.nic=nic};
	efi_net_test_set_nic_removal_hook(nic_removal_gate_hook,&gate);
	removed=!netdev_unregister(dev);
	check(removed,"unregister the real pending NIC");
	selftest_wait_loop("background EFI NIC removal reaches the test gate"){
		if(__atomic_load_n(&gate.entered,__ATOMIC_ACQUIRE))break;
		task_yield();
	}
	check(__atomic_load_n(&gate.entered,__ATOMIC_ACQUIRE),
		"background discovery starts removing the pending NIC");
	if(!replace_child){
		check(efi_net_request_pending(&held->rx_queue)&&completion->status==EFI_NOT_READY&&
			efi_event_check(domain,event)==EFI_NOT_READY,
			"gated removal leaves its pending token incomplete");
	}
	check(!efi_providers_refresh(domain),"refresh the provider after netdev removal");
	__atomic_store_n(&gate.release,true,__ATOMIC_RELEASE);
	efi_net_test_set_nic_removal_hook(NULL,NULL);
	if(!replace_child){
		efi_status removed_status=EFI_NOT_READY;
		selftest_wait_loop("real NIC removal signals its pending token"){
			removed_status=efi_event_check(domain,event);
			if(removed_status==EFI_SUCCESS)break;
			task_yield();
		}
		check(removed_status==EFI_SUCCESS&&completion->status==EFI_ABORTED&&
			!efi_net_request_pending(&held->rx_queue),
			"real NIC removal aborts and signals its pending token");
	}
	/* The token is signaled first; the refresh holds this lock until the NIC is gone. */
	mutex_lock_uninterruptible(&state->lock);
	mutex_unlock(&state->lock);
	uintn_t unrelated_interface = 0;

	check(efi_protocol_lookup(domain, borrowed, &removal_borrowed_guid,
		&unrelated_interface) == EFI_SUCCESS && unrelated_interface == token,
		"NIC removal preserves unrelated protocols on a borrowed child");
	if(replace_child)check(efi_protocol_lookup(domain, borrowed, &gEfiUdp4ProtocolGuid,
		&unrelated_interface) == EFI_SUCCESS&&unrelated_interface==replacement&&
		efi_domain_protect_owned(domain,backing,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_SUCCESS,
		"NIC removal retains a replaced child interface and its backing");
	else check(efi_protocol_lookup(domain, borrowed, &gEfiUdp4ProtocolGuid,
		&unrelated_interface) == EFI_UNSUPPORTED,
		"NIC removal withdraws the UDP protocol from a borrowed child");
	efi_net_child*stale=efi_net_child_get(state,backing);
	check(!stale,"removed NIC child interfaces are stale");
	if(stale)efi_net_child_put(domain,state,stale);
	efi_net_child_put(domain,state,held);
	held=NULL;
	if(replace_child)check(efi_domain_protect_owned(domain,backing,1,efi_bs_data,VM_READ|VM_WRITE)==EFI_SUCCESS,
		"replaced child backing remains allocated after NIC removal");
	else check(efi_domain_protect_owned(domain,backing,1,efi_bs_data,VM_READ|VM_WRITE)!=EFI_SUCCESS,
		"removal releases child backing after its last pin");
unregister:
	if(domain){
		if(held)efi_net_child_put(domain,state,held);
		if(event)(void)efi_event_close(domain,event);
		if (borrowed)
		(void)efi_protocol_remove_handle(domain, borrowed);
		if(token)check(!efi_domain_free_pool(domain,token),
			"release the removal completion token");
		destroy_domain(domain);
	}
	if(!removed)check(!netdev_unregister(dev),"unregister the removable EFI network test NIC");
	netdev_put(dev);
}

static void test_route_snapshot(void){
	static const net_device_ops ops={
		.start_xmit=test_nic_xmit,
	};
	net_device*dev=netdev_alloc(0,"efirt0",&ops);
	if(!check(dev!=NULL,"create a route-snapshot EFI network device"))return;
	dev->type=ARPHRD_ETHER;
	dev->addr_len=6;
	if(!check(netdev_register(dev)==0,"register the route-snapshot EFI network device")){
		netdev_put(dev);
		return;
	}
	bool address_added=false;
	if(!check(!ipv4_address_claim(dev,htonl(0x0a000201U),htonl(0xffffff00U),
		htonl(0x0a0002ffU),123),
		"add an address owned by the route-snapshot test"))goto unregister;
	address_added=true;
	efi_ip4_route_table entry={0};
	efi_net_nic nic={
		.dev=dev,
		.ifindex=dev->ifindex,
	};
	if(check(efi_net_test_route_snapshot(&nic,&entry,1)==EFI_SUCCESS,
		"route snapshot copies the owned route")){
		uint32_t subnet=htonl(0x0a000201U&0xffffff00U);
		uint32_t mask=htonl(0xffffff00U);
		check(!memcmp(entry.subnet_address.Addr,&subnet,4)&&
			!memcmp(entry.subnet_mask.Addr,&mask,4)&&
			!memcmp(entry.gateway_address.Addr,(uint32_t[]){0},4),
			"route snapshot preserves route contents");
	}
unregister:
	if(address_added)check(!ipv4_address_delete_owned(dev,htonl(0x0a000201U),123),
		"remove the address owned by the route-snapshot test");
	check(netdev_unregister(dev)==0,"unregister the route-snapshot EFI network device");
	netdev_put(dev);
}

static void test_nonowned_vlan(void){
	static const net_device_ops ops={
		.start_xmit=test_nic_xmit,
	};
	net_device*dev=netdev_alloc(0,"efivl0",&ops);
	if(!check(dev!=NULL,"create a VLAN-test EFI network device"))return;
	dev->type=ARPHRD_ETHER;
	dev->addr_len=6;
	if(!check(netdev_register(dev)==0,"register the VLAN-test EFI network device")){
		netdev_put(dev);
		return;
	}
	if(!check(netdev_vlan_create(dev,"efivl27",27,5)==0,
		"create a non-owned VLAN interface for the ownership test")){
		netdev_unregister(dev);
		netdev_put(dev);
		return;
	}
	net_device*first=netdev_get_by_name("efivl27");
	if(check(first!=NULL,"find the first attached VLAN")){
		unsigned lower_refs=__atomic_load_n(&dev->refcnt,__ATOMIC_ACQUIRE);
		check(netdev_vlan_create(dev,"efivldup",27,1)==EEXIST&&
			__atomic_load_n(&dev->refcnt,__ATOMIC_ACQUIRE)==lower_refs,
			"duplicate VLAN attachment releases its lower device reference");
		if(check(!netdev_vlan_create(first,"efivl28",28,0),"create the second VLAN tag")){
			net_device*second=netdev_get_by_name("efivl28");
			if(check(second!=NULL,"find the second attached VLAN")){
				unsigned refs=__atomic_load_n(&second->refcnt,__ATOMIC_ACQUIRE);
				check(netdev_vlan_create(second,"efivl29",29,0)==ELOOP&&
					__atomic_load_n(&second->refcnt,__ATOMIC_ACQUIRE)==refs,
					"third VLAN tag is rejected without retaining its lower device");
				netdev_put(second);
			}
			check(!netdev_vlan_remove("efivl28"),"release the second VLAN tag");
		}
		netdev_put(first);
	}
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain!=NULL,"create a VLAN-test EFI domain")){
		netdev_unregister(dev);
		netdev_put(dev);
		return;
	}
	if(!check(!efi_execution_tables_create(domain),"prepare VLAN-test EFI tables")){
		efi_domain_unref(domain);
		netdev_unregister(dev);
		netdev_put(dev);
		return;
	}
	efi_net_state*state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	task*caller=task_current();
	if(!check(state&&caller,"find the VLAN provider and its calling task")){
		destroy_domain(domain);
		(void)netdev_vlan_remove("efivl27");
		netdev_unregister(dev);
		netdev_put(dev);
		return;
	}
	int owner_refs=__atomic_load_n(&caller->refs,__ATOMIC_ACQUIRE);
	if(state->owner==caller)owner_refs--;
	efi_console_state*console=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(console&&console->owner==caller)owner_refs--;
	if(state->owner)task_put(state->owner);
	state->owner=task_get(caller);
	uintn_t interface=0;
	if(!check(!efi_domain_allocate_pool(domain,efi_bs_data,
		sizeof(efi_net_nic_pool),&interface),
		"allocate a VLAN-test EFI interface"))goto done;
	efi_net_nic nic={
		.state=state,
		.dev=dev,
		.ifindex=dev->ifindex,
		.vlan_interface=interface+offsetof(efi_net_nic_pool,vlan),
		.vlan_id={27},
		.vlan_priority={5},
		.vlan_count=1,
	};
	uint64_t args[]={0,27,3};
	args[0]=nic.vlan_interface;
	if(check(efi_net_vlan(domain,&nic,EFI_NET_VLAN_SET,args)==EFI_SUCCESS,
		"VLAN configuration accepts a pre-existing non-owned interface")&&
		check(!efi_net_vlan_owned(&nic,27),
			"VLAN configuration does not take ownership of a non-owned interface")){
		args[0]=nic.vlan_interface;
		check(efi_net_vlan(domain,&nic,EFI_NET_VLAN_REMOVE,args)==EFI_SUCCESS,
			"VLAN removal does not destroy a non-owned interface");
		net_device*existing=netdev_get_by_name("efivl27");
		check(existing&&netdev_vlan_configured(dev,27)&&link_vlan_priority(existing)==3,
			"non-owned VLAN remains registered with the configured priority");
		if(existing)netdev_put(existing);
	}
done:
	check(!efi_domain_destroy(domain),"destroy the VLAN-test EFI domain");
	efi_domain_unref(domain);
	int after_refs=__atomic_load_n(&caller->refs,__ATOMIC_ACQUIRE);
	if(after_refs!=owner_refs)
		log_error("VLAN provider owner refs: expected %d, got %d",owner_refs,after_refs);
	check(after_refs==owner_refs,"VLAN provider owner reference is released exactly once");
	netdev_unregister(dev);
	(void)netdev_vlan_remove("efivl27");
	netdev_put(dev);
}

static void native_test(bool restricted){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_AUTO);
	if(!check(domain!=NULL,"create an actual EFI network execution domain"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare the network protocol tables"))goto done;
	if(!check(wait_for_nics(domain),"publish a SimpleNetwork NIC for a kernel netdevice"))goto done;
	efi_net_state*state=efi_provider_state(domain,EFI_PROVIDER_NETWORK);
	if(state&&!state->owner)state->owner=task_get(task_current());
	char udp_port[8],tcp_port[8];
	if(!check(network_ports(udp_port,tcp_port),"read the network echo ports"))goto done;
	char*argv[]={"/efi/net-probe.efi",udp_port,tcp_port,restricted?"restricted":NULL,NULL};
	task*child=user_task_create_format_args("efi-net-probe",argv[0],argv,NULL,
		"efi-arm64",efi_domain_ref(domain),release_context);
	if(check(child!=NULL,"prepare the native network protocol fixture")){
		task*pin=task_get(child);
		if(state->owner)task_put(state->owner);
		state->owner=task_get(child);
		uint64_t capabilities=child->cap_effective;
		uid_t uid=child->uid,euid=child->euid;
		if(restricted){
			child->uid=child->euid=1000;
			child->cap_effective=0;
		}
		int code=-1;
		if(task_start(child)){
			check(false,"start the native network protocol fixture");
			user_task_discard(child);
		}else{
			check(
				!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
				restricted?"actual unprivileged EFI code is denied configuration and still exchanges traffic":
					"actual EFI code completes SNP, Ip4Config2, IP4, UDP4, TCP4, ARP and VLAN"
			);
		}
		if(restricted){
			child->cap_effective=capabilities;
			child->uid=uid,child->euid=euid;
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
		log_debug("EFI network self test skipped: no network device");
		return ENODEV;
	}
	passed=failed=0;
	log_debug("EFI network test phase: native fixture");
	native_test(false);
	log_debug("EFI network test phase: restricted native fixture");
	native_test(true);
	log_info("EFI network test phase: NIC removal");
	test_nic_removal(false,false);
	test_nic_removal(true,false);
	test_nic_removal(false,true);
	log_info("EFI network test phase: child method lifetime");
	check(test_child_backing_aliases(),
		"Network child backing rejects same-handle and cross-handle aliases");
	check(test_parent_backing_alias(),
		"Network removal retains parent backing while a child alias exists");
	check(test_network_provider_destroy_alias(),
		"Network provider teardown retains stubs while a NIC alias exists");
	check(test_network_shared_stubs_survive_nic_removal(),
		"removing one NIC and its alias leaves another NIC's shared stub callable");
	check(test_network_child_provider_destroy_alias(),
		"Network provider teardown retains stubs while a child alias exists");
	check(test_network_refresh_alias(),
		"Network refresh retains stubs while a removed NIC alias exists");
	test_child_method_removal_lifetime();
	log_info("EFI network test phase: route snapshot");
	test_route_snapshot();
	log_info("EFI network test phase: non-owned VLAN");
	test_nonowned_vlan();
	log_info("EFI network self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_net,"efi-net",
	"SNP, AdapterInformation, Ip4Config2, IP4, UDP4, TCP4, ARP and VLAN",
	net_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT);
