/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-protocol-capacity-test"
#include"../../uefi/protocols/protocol-private.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

typedef enum capacity_geometry{
	CAPACITY_HANDLES=131,
	CAPACITY_INTERFACES=6,
	CAPACITY_BASE_ENTRIES=CAPACITY_HANDLES*CAPACITY_INTERFACES,
}capacity_geometry;

static_assert(CAPACITY_BASE_ENTRIES>774,"capacity probe exceeds a disk with 128 EFI partition handles");
static_assert(EFI_PROTOCOL_LIMIT>CAPACITY_BASE_ENTRIES,"registry supports the full partition-style capacity fixture");
static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static efi_guid capacity_guid(unsigned index){
	return (efi_guid){0xBDA20000+index,0x9E34,0x4B80,{0x8A,0x8D,0x52,0xAC,0x9D,0x76,0x10,0xE1}};
}

static efi_status count_emission(uintn_t handle,void*context){
	(void)handle;
	(*(unsigned*)context)++;
	return EFI_SUCCESS;
}

static efi_status ignore_interface(uintn_t interface,void*context){
	(void)interface;
	(void)context;
	return EFI_SUCCESS;
}

static void controller_snapshots(efi_domain*domain,const uintn_t*handles,const efi_protocol_binding*pairs){
	uintn_t target=handles[0],agent=handles[1],short_buffer[3]={UINTN_MAX,UINTN_MAX,UINTN_MAX};
	size_t count=0;
	bool installed=true;
	for(size_t i=1;i<CAPACITY_HANDLES;i++)for(size_t j=0;j<2;j++){
		efi_status status=efi_protocol_open(
			domain,target,&pairs[j].guid,agent,handles[i],EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER,ignore_interface,NULL
		);
		if(status!=EFI_SUCCESS)installed=false;
	}
	check(installed,"record more than 128 children across multiple controller interfaces");
	check(
		efi_protocol_controller_handles(domain,target,agent,EFI_CONTROLLER_CHILDREN,short_buffer,2,&count)==EFI_BUFFER_TOO_SMALL&&
		count==CAPACITY_HANDLES-1&&short_buffer[0]==UINTN_MAX&&short_buffer[1]==UINTN_MAX&&short_buffer[2]==UINTN_MAX,
		"short controller snapshots report unique required count without partial output"
	);
	uintn_t*children=malloc((CAPACITY_HANDLES-1)*sizeof(*children));
	check(children!=NULL,"allocate the exact controller snapshot capacity");
	if(children){
		check(
			!efi_protocol_controller_handles(domain,target,agent,EFI_CONTROLLER_CHILDREN,children,CAPACITY_HANDLES-1,&count)&&
			count==CAPACITY_HANDLES-1,
			"full controller snapshots deduplicate children shared by different interfaces"
		);
		free(children);
	}
	bool closed=true;
	for(size_t i=1;i<CAPACITY_HANDLES;i++)for(size_t j=0;j<2;j++)
		if(efi_protocol_close(domain,target,&pairs[j].guid,agent,handles[i])!=EFI_SUCCESS)closed=false;
	check(closed,"release every capacity-test child reference");
	bool opened=true;
	for(size_t j=0;j<2;j++){
		if(efi_protocol_open(domain,target,&pairs[j].guid,agent,target,EFI_OPEN_PROTOCOL_BY_DRIVER,ignore_interface,NULL))opened=false;
	}
	check(opened,"one driver may consume multiple controller interfaces");
	count=0;
	check(
		efi_protocol_mutation_drivers(domain,target,pairs,2,short_buffer,0,&count)==EFI_BUFFER_TOO_SMALL&&count==1&&short_buffer[0]==UINTN_MAX,
		"mutation snapshots count the unique driver without changing a short output"
	);
	count=0;
	check(
		efi_protocol_exclusive_drivers(domain,target,&pairs[0].guid,short_buffer,0,&count)==EFI_BUFFER_TOO_SMALL&&count==1,
		"exclusive driver snapshots preserve sizing behavior with heap scratch storage"
	);
	for(size_t j=0;j<2;j++)check(!efi_protocol_close(domain,target,&pairs[j].guid,agent,target),"release the capacity-test driver reference");
}

static int efi_protocol_capacity_selftest(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	uintn_t*handles=zalloc(CAPACITY_HANDLES*sizeof(*handles));
	uintn_t*snapshot=malloc((CAPACITY_HANDLES+1)*sizeof(*snapshot));
	efi_protocol_binding*pairs=zalloc(EFI_PROTOCOL_LIMIT*sizeof(*pairs));
	efi_domain_info before={0},after={0};
	efi_guid*guids=NULL;
	passed=failed=0;
	check(domain&&handles&&snapshot&&pairs,"create the expanded-registry fixture with heap snapshots");
	if(!domain||!handles||!snapshot||!pairs)goto done;
	check(!efi_domain_query(domain,&before),"capture the empty domain's allocation quota");
	for(size_t i=0;i<CAPACITY_INTERFACES;i++)pairs[i].guid=capacity_guid(i);
	bool installed=true;
	for(size_t i=0;i<CAPACITY_HANDLES;i++){
		if(efi_protocol_install_many(domain,&handles[i],pairs,CAPACITY_INTERFACES,true,false,NULL,NULL)!=EFI_SUCCESS){
			installed=false;
			break;
		}
	}
	check(installed&&efi_protocol_count(domain,NULL)==CAPACITY_BASE_ENTRIES,"publish more than 774 partition-style protocol interfaces");
	if(!installed)goto done;
	check(efi_protocol_count(domain,&pairs[0].guid)==CAPACITY_HANDLES,"matching protocol counts preserve one instance per handle");
	snapshot[CAPACITY_HANDLES]=UINTN_MAX;
	check(
		efi_protocol_handles(domain,NULL,snapshot,CAPACITY_HANDLES)==CAPACITY_HANDLES&&snapshot[CAPACITY_HANDLES]==UINTN_MAX,
		"the full all-handle snapshot retains every partition-style handle and its guard"
	);
	bool found=true;
	for(size_t i=0;i<CAPACITY_HANDLES;i++)for(size_t j=0;j<CAPACITY_INTERFACES;j++){
		uintn_t interface=UINTN_MAX;
		if(efi_protocol_lookup(domain,handles[i],&pairs[j].guid,&interface)!=EFI_SUCCESS||interface)found=false;
	}
	check(found,"every interface remains usable after crossing the old registry capacity");
	controller_snapshots(domain,handles,pairs);
	uint64_t sequence=efi_protocol_sequence_get(domain);
	size_t fill=EFI_PROTOCOL_LIMIT-CAPACITY_BASE_ENTRIES-1;
	for(size_t i=0;i<fill;i++)pairs[i]=(efi_protocol_binding){.guid=capacity_guid(CAPACITY_INTERFACES+i),.interface=0};
	check(
		!efi_protocol_install_many(domain,&handles[0],pairs,fill,true,false,NULL,NULL)&&efi_protocol_count(domain,NULL)==EFI_PROTOCOL_LIMIT-1,
		"install a large transaction outside the kernel stack"
	);
	if(efi_protocol_count(domain,NULL)!=EFI_PROTOCOL_LIMIT-1)goto done;
	check(
		efi_protocol_handles_after(domain,sequence,snapshot,CAPACITY_HANDLES)==1&&snapshot[0]==handles[0],
		"changed-handle snapshots retain the large transaction's single handle"
	);
	efi_protocol_binding overflow[2]={
		{.guid=capacity_guid(EFI_PROTOCOL_LIMIT),.interface=0},
		{.guid=capacity_guid(EFI_PROTOCOL_LIMIT+1),.interface=0},
	};
	uintn_t rejected=0;
	unsigned emissions=0;
	efi_domain_query(domain,&after);
	size_t used_before=efi_domain_info_used_pages(&after);
	check(
		efi_protocol_install_many(domain,&rejected,overflow,2,true,false,count_emission,&emissions)==EFI_OUT_OF_RESOURCES&&!rejected&&!emissions,
		"an oversized final transaction cannot deliver or publish a partial new handle"
	);
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==used_before&&efi_protocol_count(domain,NULL)==EFI_PROTOCOL_LIMIT-1,
		"failed capacity growth restores the owned handle page and registry count"
	);
	check(!efi_protocol_install_many(domain,&handles[0],overflow,1,true,false,NULL,NULL),"fill the exact advertised 2048-interface capacity");
	check(
		efi_protocol_install_many(domain,&handles[0],overflow+1,1,true,false,NULL,NULL)==EFI_OUT_OF_RESOURCES&&
		efi_protocol_count(domain,NULL)==EFI_PROTOCOL_LIMIT,
		"reject the next interface without replacing the existing handle"
	);
	size_t count=0,wanted=CAPACITY_INTERFACES+fill+1;
	efi_guid short_guids[2]={{0},{.data1=UINT32_MAX}};
	check(
		efi_protocol_guids(domain,handles[0],short_guids,1,&count)==EFI_BUFFER_TOO_SMALL&&count==wanted&&short_guids[1].data1==UINT32_MAX,
		"short GUID snapshots report the large required capacity and preserve their guard"
	);
	guids=malloc(wanted*sizeof(*guids));
	check(guids!=NULL,"allocate the exact large GUID snapshot");
	if(guids)check(!efi_protocol_guids(domain,handles[0],guids,wanted,&count)&&count==wanted,"retrieve the complete large GUID snapshot");
	pairs[fill]=overflow[0];
	pairs[fill].interface=1;
	check(
		efi_protocol_uninstall_many(domain,handles[0],pairs,fill+1)==EFI_NOT_FOUND&&efi_protocol_count(domain,NULL)==EFI_PROTOCOL_LIMIT,
		"a bad final pair leaves a large uninstall transaction completely intact"
	);
	pairs[fill].interface=0;
	check(
		!efi_protocol_uninstall_many(domain,handles[0],pairs,fill+1)&&efi_protocol_count(domain,NULL)==CAPACITY_BASE_ENTRIES,
		"a large uninstall releases exactly its own interfaces and retains the parent handle"
	);
	efi_protocol_remove_handle(domain,0);
	check(!efi_protocol_count(domain,NULL)&&!efi_protocol_handles(domain,NULL,snapshot,CAPACITY_HANDLES),"expanded registry cleanup removes every handle");
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"expanded registry cleanup returns every owned handle page"
	);
done:
	free(guids);
	free(pairs);
	free(snapshot);
	free(handles);
	if(domain){
		efi_protocol_remove_handle(domain,0);
		check(!efi_domain_destroy(domain),"destroy the registry capacity domain without leaked references");
		efi_domain_unref(domain);
	}
	log_info("EFI protocol capacity self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_protocol_capacity,"efi-protocol-capacity","EFI protocol registry capacity self test",efi_protocol_capacity_selftest,SELFTEST_DEFAULT
);
