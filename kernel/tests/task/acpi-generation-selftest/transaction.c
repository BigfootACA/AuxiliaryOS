/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test-private.h"
#include"../../../firmware/acpi/description-private.h"

static const uint8_t first_payload[]={0x10,0x11,0x12,0x13};
static const uint8_t second_payload[]={0x20,0x21,0x22,0x23};

static acpi_object_description aml_object(const void*data,size_t size){
	acpi_object_description object={.kind=ACPI_OBJECT_AML,.uid=1};
	object.aml.data=data;
	object.aml.size=size;
	return object;
}

static acpi_description_builder*aml_builder(void){
	acpi_description_context context={
		.view=ACPI_RESOURCE_VIEW_PHYSICAL,
		.generation=1,
		.major=6,
		.minor=6,
	};
	return acpi_description_create(&context);
}

/* A replacement the journal cannot keep breaks the builder. */
static bool break_builder(acpi_description_builder*builder,acpi_object_token token){
	acpi_object_description object=aml_object(second_payload,sizeof(second_payload));
	for(unsigned i=0;i<=ACPI_OBJECT_LIMIT;i++){
		int failure=acpi_description_put(builder,token,&object);
		if(failure)return failure==ENOSPC;
	}
	return false;
}

/* A committed description owns the new object and releases the old one. */
static void committed_replacement_tests(void){
	size_t before=acpi_description_payload_count();
	acpi_description_builder*builder=aml_builder();
	acpi_generation_check(builder!=NULL,"create a builder for a committed replacement");
	if(!builder)return;
	acpi_object_token token=0;
	acpi_object_description object=aml_object(first_payload,sizeof(first_payload));
	acpi_generation_check(!acpi_description_add(builder,&object,&token),"add an object with a payload");
	acpi_generation_check(!acpi_description_transaction_begin(builder),"start the description of a replacement");
	object=aml_object(second_payload,sizeof(second_payload));
	acpi_generation_check(!acpi_description_put(builder,token,&object),"replace the object with a new payload");
	acpi_generation_check(!acpi_description_transaction_commit(builder),"commit the description of a replacement");
	acpi_description_destroy(builder);
	acpi_generation_check(
		acpi_description_payload_count()==before,
		"a committed replacement releases the payload it replaced"
	);
}

/* A failed description leaves the object it replaced untouched. */
static void failed_replacement_tests(void){
	size_t before=acpi_description_payload_count();
	acpi_description_builder*builder=aml_builder();
	acpi_generation_check(builder!=NULL,"create a builder for a failed replacement");
	if(!builder)return;
	acpi_object_token token=0;
	acpi_object_description object=aml_object(first_payload,sizeof(first_payload));
	acpi_generation_check(!acpi_description_add(builder,&object,&token),"add an object with a payload");
	acpi_generation_check(!acpi_description_transaction_begin(builder),"start the description of a failed replacement");
	object=aml_object(second_payload,sizeof(second_payload));
	acpi_generation_check(!acpi_description_put(builder,token,&object),"replace the object inside the failed description");
	acpi_generation_check(!acpi_description_transaction_rollback(builder),"undo the failed description");
	acpi_object_description restored={0};
	acpi_generation_check(
		!acpi_description_get(builder,token,&restored)&&restored.aml.size==sizeof(first_payload)&&
		!memcmp(restored.aml.data,first_payload,sizeof(first_payload)),
		"a failed description restores the payload it replaced"
	);
	acpi_description_destroy(builder);
	acpi_generation_check(
		acpi_description_payload_count()==before,
		"an undone replacement releases the payload of the failed description"
	);
}

/* The journal keeps every replaced object of a description. */
static void growing_journal_tests(void){
	size_t before=acpi_description_payload_count();
	acpi_description_builder*builder=aml_builder();
	acpi_generation_check(builder!=NULL,"create a builder for many replacements");
	if(!builder)return;
	acpi_object_token token=0;
	acpi_object_description object=aml_object(first_payload,sizeof(first_payload));
	acpi_generation_check(!acpi_description_add(builder,&object,&token),"add an object with a payload");
	acpi_generation_check(!acpi_description_transaction_begin(builder),"start a description with many replacements");
	bool replaced=true;
	for(unsigned i=0;i<12&&replaced;i++){
		object=aml_object(second_payload,sizeof(second_payload));
		replaced=!acpi_description_put(builder,token,&object);
	}
	acpi_generation_check(replaced,"a description can replace more objects than the journal first held");
	acpi_generation_check(!acpi_description_transaction_commit(builder),"commit a description with many replacements");
	acpi_description_destroy(builder);
	acpi_generation_check(
		acpi_description_payload_count()==before,
		"a committed description releases every replaced payload"
	);
}

/* A replacement the journal cannot keep leaves the builder unusable. */
static void journal_overflow_tests(void){
	size_t before=acpi_description_payload_count();
	acpi_description_builder*builder=aml_builder();
	acpi_generation_check(builder!=NULL,"create a builder for an overflowing journal");
	if(!builder)return;
	acpi_object_token token=0;
	acpi_object_description object=aml_object(first_payload,sizeof(first_payload));
	acpi_generation_check(!acpi_description_add(builder,&object,&token),"add an object with a payload");
	acpi_generation_check(!acpi_description_transaction_begin(builder),"start a description with too many replacements");
	acpi_generation_check(
		break_builder(builder,token),
		"a replacement the journal cannot keep fails the description"
	);
	acpi_generation_check(
		acpi_description_transaction_rollback(builder)==ENOSPC,
		"a description that cannot be undone reports that the builder is not usable"
	);
	acpi_generation_check(
		acpi_description_seal(builder)==ENOSPC,
		"a builder that cannot be undone cannot be sealed"
	);
	acpi_description_destroy(builder);
	acpi_generation_check(
		acpi_description_payload_count()==before,
		"an unusable builder releases the payloads it still owns"
	);
}

/* A nested description does not overwrite the running transaction. */
static void nested_transaction_tests(void){
	size_t before=acpi_description_payload_count();
	acpi_description_builder*builder=aml_builder();
	acpi_generation_check(builder!=NULL,"create a builder for a nested description");
	if(!builder)return;
	acpi_object_token token=0;
	acpi_object_description object=aml_object(first_payload,sizeof(first_payload));
	acpi_generation_check(!acpi_description_add(builder,&object,&token),"add an object with a payload");
	acpi_generation_check(!acpi_description_transaction_begin(builder),"start the outer description");
	acpi_generation_check(
		acpi_description_transaction_begin(builder)==EBUSY,
		"a nested description is rejected"
	);
	object=aml_object(second_payload,sizeof(second_payload));
	acpi_generation_check(!acpi_description_put(builder,token,&object),"the outer description still owns the object");
	acpi_generation_check(!acpi_description_transaction_commit(builder),"the outer description still commits");
	acpi_description_destroy(builder);
	acpi_generation_check(
		acpi_description_payload_count()==before,
		"a rejected nested description leaves no payload behind"
	);
}

/* A description that is neither committed nor undone releases its payloads. */
static void unfinished_transaction_tests(void){
	size_t before=acpi_description_payload_count();
	acpi_description_builder*builder=aml_builder();
	acpi_generation_check(builder!=NULL,"create a builder for an unfinished description");
	if(!builder)return;
	acpi_object_token token=0;
	acpi_object_description object=aml_object(first_payload,sizeof(first_payload));
	acpi_generation_check(!acpi_description_add(builder,&object,&token),"add an object with a payload");
	acpi_generation_check(!acpi_description_transaction_begin(builder),"start a description that is never finished");
	object=aml_object(second_payload,sizeof(second_payload));
	acpi_generation_check(!acpi_description_put(builder,token,&object),"replace the object of the unfinished description");
	acpi_description_destroy(builder);
	acpi_generation_check(
		acpi_description_payload_count()==before,
		"an unfinished description releases the payload it replaced"
	);
}

/* A builder that cannot be undone refuses every entry point. */
static void broken_builder_tests(void){
	size_t before=acpi_description_payload_count();
	acpi_description_builder*builder=aml_builder();
	acpi_generation_check(builder!=NULL,"create a builder that cannot be undone");
	if(!builder)return;
	acpi_object_token token=0,root=0;
	acpi_object_description object=aml_object(first_payload,sizeof(first_payload));
	acpi_generation_check(!acpi_description_add(builder,&object,&token),"add an object with a payload");
	object=(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_ROOT,
		.uid=0,
		.name="PCI0",
		.pci_root={.ecam=0x4010000000ULL,.size=0x10000000,.segment=0,.first_bus=0,.last_bus=255,.coherent=true},
	};
	acpi_generation_check(!acpi_description_add(builder,&object,&root),"add the PCI host that the builder describes");
	acpi_generation_check(!acpi_description_transaction_begin(builder),"start a description that cannot be undone");
	acpi_generation_check(
		break_builder(builder,token),
		"a replacement the journal cannot keep fails the description"
	);
	acpi_generation_check(
		acpi_description_transaction_rollback(builder)==ENOSPC,
		"a description that cannot be undone reports that the builder is not usable"
	);
	acpi_generation_check(
		acpi_description_transaction_begin(builder)==ENOSPC,
		"a broken builder refuses to start a description"
	);
	acpi_generation_check(
		acpi_description_transaction_commit(builder)==ENOSPC,
		"a broken builder refuses to commit a description"
	);
	acpi_generation_check(
		acpi_description_transaction_rollback(builder)==ENOSPC,
		"a broken builder refuses to undo a description"
	);
	acpi_object_token reserved=0;
	acpi_generation_check(
		acpi_description_reserve(builder,&reserved)==ENOSPC,
		"a broken builder refuses to reserve a token"
	);
	object=aml_object(second_payload,sizeof(second_payload));
	acpi_generation_check(
		acpi_description_add(builder,&object,&reserved)==ENOSPC,
		"a broken builder refuses to add an object"
	);
	acpi_generation_check(
		acpi_description_put(builder,token,&object)==ENOSPC,
		"a broken builder refuses to replace an object"
	);
	acpi_generation_check(
		acpi_description_seal(builder)==ENOSPC,
		"a broken builder cannot be sealed"
	);
	acpi_generation_check(
		acpi_description_collect_drivers(builder)==ENOSPC,
		"a broken builder refuses the collection of the devices"
	);
	acpi_generation_check(
		acpi_description_collect_platform(builder)==ENOSPC,
		"a broken builder refuses the collection of the platform"
	);
	bool adopted=true;
	object=(acpi_object_description){
		.kind=ACPI_OBJECT_PCI_ROOT,
		.uid=0,
		.name="PCI0",
		.pci_root={.ecam=0x4010000000ULL,.size=0x10000000,.segment=0,.first_bus=0,.last_bus=255,.coherent=true},
	};
	acpi_generation_check(
		acpi_description_adopt_pci_root(builder,&object,&adopted)==ENOSPC&&!adopted,
		"a broken builder refuses to adopt a PCI host"
	);
	acpi_object_description read={0};
	acpi_generation_check(
		!acpi_description_get(builder,root,&read)&&!read.pci_root.described,
		"a broken builder does not change the PCI host it describes"
	);
	acpi_description_destroy(builder);
	acpi_generation_check(
		acpi_description_payload_count()==before,
		"a broken builder releases the payloads it still owns"
	);
}

/* A builder that cannot be undone refuses the entries that would not
 * describe anything either. */
static void broken_builder_entry_tests(void){
	size_t before=acpi_description_payload_count();
	acpi_description_context context={
		.view=ACPI_RESOURCE_VIEW_GUEST,
		.generation=1,
		.major=6,
		.minor=6,
	};
	acpi_description_builder*builder=acpi_description_create(&context);
	acpi_generation_check(builder!=NULL,"create a guest builder that cannot be undone");
	if(!builder)return;
	acpi_object_token token=0;
	acpi_object_description object=aml_object(first_payload,sizeof(first_payload));
	acpi_generation_check(!acpi_description_add(builder,&object,&token),"add an object with a payload");
	acpi_generation_check(!acpi_description_transaction_begin(builder),"start a description of a guest builder");
	acpi_generation_check(break_builder(builder,token),"a guest builder cannot be undone");
	acpi_generation_check(
		acpi_description_collect_drivers(builder)==ENOSPC,
		"a broken builder refuses the collection of the devices before it describes them"
	);
	acpi_generation_check(
		acpi_description_collect_platform(builder)==ENOSPC,
		"a broken builder refuses the collection of the platform before it describes them"
	);
	acpi_description_destroy(builder);
	acpi_generation_check(
		acpi_description_payload_count()==before,
		"a broken guest builder releases the payloads it still owns"
	);
}

void acpi_transaction_tests(void){
	committed_replacement_tests();
	failed_replacement_tests();
	growing_journal_tests();
	journal_overflow_tests();
	nested_transaction_tests();
	unfinished_transaction_tests();
	broken_builder_tests();
	broken_builder_entry_tests();
}
