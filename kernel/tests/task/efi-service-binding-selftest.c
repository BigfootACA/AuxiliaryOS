/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-binding-test"
#include"../../uefi/protocols/protocol-private.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;
static const efi_guid parent_guid={0x8237a001,1,2,{3}};
static const efi_guid child_guid={0x8237a002,1,2,{3}};
static const efi_guid other_guid={0x8237a003,1,2,{3}};

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static efi_status capture(uintn_t value,void*context){
	*(uintn_t*)context=value;
	return EFI_SUCCESS;
}

static efi_status reject(uintn_t value,void*context){
	(void)value;
	(void)context;
	return EFI_INVALID_PARAMETER;
}

static void binding_tests(efi_domain*domain,uintn_t memory){
	uintn_t parent=0,agent=0,borrowed=0,child=0;
	efi_protocol_binding parent_pair={parent_guid,memory},other_pair={other_guid,memory+16},child_pair={child_guid,memory+32};
	if(!check(
		!efi_protocol_install_many(domain,&parent,&parent_pair,1,true,false,NULL,NULL)&&
		!efi_protocol_install_many(domain,&agent,&other_pair,1,true,false,NULL,NULL)&&
		!efi_protocol_install_many(domain,&borrowed,&other_pair,1,true,false,NULL,NULL),
		"create parent, independent agent and existing child handle"
	))goto done;
	size_t protocols=domain->protocol_count,opens=domain->protocol_open_count;
	efi_domain_info before,after;
	(void)efi_domain_query(domain,&before);
	check(
		efi_protocol_install_child(domain,parent,&parent_guid,agent,&child,&child_guid,memory+32,reject,NULL)==EFI_INVALID_PARAMETER&&!child,
		"failed output prevents both child and parent-open publication"
	);
	(void)efi_domain_query(domain,&after);
	check(
		domain->protocol_count==protocols&&domain->protocol_open_count==opens&&before.free_pages==after.free_pages,
		"copyout rollback returns the provisional handle page"
	);
	check(
		efi_protocol_install_child(domain,parent,&other_guid,agent,&child,&child_guid,memory+32,NULL,NULL)==EFI_UNSUPPORTED,
		"parent must expose the requested service binding protocol"
	);
	check(
		efi_protocol_install_child(domain,parent,&parent_guid,0,&child,&child_guid,memory+32,NULL,NULL)==EFI_INVALID_PARAMETER,
		"child publication rejects an invalid driver agent"
	);
	domain->protocol_open_count=EFI_PROTOCOL_OPEN_LIMIT;
	check(
		efi_protocol_install_child(domain,parent,&parent_guid,agent,&child,&child_guid,memory+32,NULL,NULL)==EFI_OUT_OF_RESOURCES&&!child,
		"open-record quota failure cannot leave a published child"
	);
	domain->protocol_open_count=opens;
	domain->protocol_count=EFI_PROTOCOL_LIMIT;
	check(
		efi_protocol_install_child(domain,parent,&parent_guid,agent,&child,&child_guid,memory+32,NULL,NULL)==EFI_OUT_OF_RESOURCES&&!child,
		"protocol quota failure rolls back both resources"
	);
	domain->protocol_count=protocols;
	uintn_t emitted=0;
	if(!check(
		!efi_protocol_install_child(domain,parent,&parent_guid,agent,&child,&child_guid,memory+32,capture,&emitted)&&child&&emitted==child,
		"atomically create a child interface and return its exact handle"
	))goto done;
	efi_open_proto_info info[2];
	size_t count=0;
	check(
		!efi_protocol_open_information(domain,parent,&parent_guid,info,ARRAY_SIZE(info),&count)&&count==1&&
		(uintn_t)info[0].agent==agent&&(uintn_t)info[0].controller==child&&info[0].count==1&&info[0].attrs==EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,
		"parent exposes the matching BY_CHILD_CONTROLLER relation"
	);
	check(efi_protocol_uninstall_many(domain,parent,&parent_pair,1)==EFI_ACCESS_DENIED,"live child tracking protects its parent service");
	check(
		efi_protocol_install_child(domain,parent,&parent_guid,agent,&child,&child_guid,memory+32,NULL,NULL)==EFI_INVALID_PARAMETER&&
		domain->protocol_open_count==opens+1,
		"duplicate child installation leaves existing relationships unchanged"
	);
	check(!efi_protocol_uninstall_many(domain,child,&child_pair,1),"remove the final protocol from an owned child");
	child=0;
	check(
		!efi_protocol_open_information(domain,parent,&parent_guid,info,ARRAY_SIZE(info),&count)&&!count,
		"removing the last child interface closes its parent relation"
	);
	child=parent;
	check(
		efi_protocol_install_child(domain,parent,&parent_guid,agent,&child,&child_guid,memory+32,NULL,NULL)==EFI_INVALID_PARAMETER,
		"a service cannot become its own child"
	);
	child=borrowed;
	check(!efi_protocol_install_child(domain,parent,&parent_guid,agent,&child,&child_guid,memory+32,NULL,NULL),"install a child protocol on an existing handle");
	check(!efi_protocol_uninstall_many(domain,child,&child_pair,1),"remove only the borrowed child protocol");
	check(
		!efi_protocol_open(domain,borrowed,&other_guid,0,0,EFI_OPEN_PROTOCOL_GET_PROTOCOL,capture,&emitted)&&emitted==memory+16,
		"borrowed handle retains its unrelated protocol"
	);
	check(!efi_protocol_close(domain,parent,&parent_guid,agent,borrowed),"explicitly close the retained borrowed-handle relationship");
	child=0;
done:
	if(child&&child!=parent&&child!=borrowed)efi_protocol_remove_handle(domain,child);
	if(borrowed)efi_protocol_remove_handle(domain,borrowed);
	if(agent)efi_protocol_remove_handle(domain,agent);
	if(parent)efi_protocol_remove_handle(domain,parent);
}

static int binding_selftest(void){
	passed=failed=0;
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0);
	uintn_t memory=0;
	if(check(domain!=NULL,"create a private service-binding Runtime")){
		if(check(!efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&memory),"allocate actual child interface memory"))
			binding_tests(domain,memory);
		check(!domain->protocol_count&&!domain->protocol_open_count,"all publication and rollback paths leave an empty protocol database");
		check(!efi_domain_destroy(domain),"destroy the service-binding test Runtime");
		efi_domain_info info;
		check(!efi_domain_query(domain,&info)&&info.free_pages==info.pages,"child lifetime and failure paths return every owned physical page");
		efi_domain_unref(domain);
	}
	log_info("EFI service binding self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_service_binding,"efi-service-binding","atomic protocol child publication and rollback",binding_selftest,SELFTEST_DEFAULT);
