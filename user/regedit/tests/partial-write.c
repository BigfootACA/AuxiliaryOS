/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../regedit.h"
#include"../../gui/tests/hive-fixture.h"
#include"../../../libs/libbcdedit/bcd-internal.h"
#include"../../../libs/hivex/lib/hivex-internal.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static unsigned failures;
static void*allocation;

extern void*__real_realloc(void*pointer,size_t length);

void*__wrap_realloc(void*pointer,size_t length){
	if(allocation&&pointer==allocation){allocation=NULL;errno=ENOMEM;return NULL;}
	return __real_realloc(pointer,length);
}

static void check(bool success,const char*message){
	if(success)return;
	fprintf(stderr,"FAIL: %s\n",message),failures++;
}

static void fail_next_page(hive_h*hive){
	hive->endblocks=hive->endpages;
	allocation=hive->addr;
}

static void registry_failure(bool deletion,bool pending){
	const char*path=TEST_DIRECTORY "/partial-registry.hive";
	regedit_hive hive;
	regedit_data value={0};
	check(gui_test_make_hive(path)==0&&regedit_open(&hive,path,false)==0,
		"open registry allocation fixture");
	check(regedit_set_text(&hive,"Victim","Original",hive_t_REG_SZ,"keep")==0&&
		regedit_set_text(&hive,"Victim","Other",hive_t_REG_SZ,"other")==0&&
		regedit_commit(&hive)==0,"commit original values");
	if(pending)check(regedit_set_text(&hive,"Pending","Name",hive_t_REG_SZ,"pending")==0,
		"prepare uncommitted registry changes");
	fail_next_page(hive.hive);
	if(deletion){
		int result=regedit_delete_value(&hive,"Victim","Other");
		check(result==0&&allocation,
			"deleting a value needs no block allocation");
		allocation=NULL;
		check(regedit_get_value(&hive,"Victim","Original",&value)==0&&
			value.length==10&&!memcmp(value.data,"k\0e\0e\0p\0\0",10),
			"deleting one value retains the other value");
		regedit_data_free(&value);
		check(regedit_commit(&hive)==0,"a deletion commits without spare blocks");
		regedit_close(&hive);
		check(regedit_open(&hive,path,false)==0&&
			!hivex_node_get_value(hive.hive,
				regedit_node(&hive,"Victim",false),"Other")&&
			regedit_get_value(&hive,"Victim","Original",&value)==0&&
			value.length==10&&!memcmp(value.data,"k\0e\0e\0p\0\0",10)&&
			(regedit_node(&hive,"Pending",false)!=0)==pending,
			"the committed deletion preserves unrelated values and pending edits");
		regedit_data_free(&value);
		regedit_close(&hive),unlink(path);
		return;
	}
	int result=regedit_set_text(&hive,"Victim","Original",hive_t_REG_SZ,"replacement");
	check(result<0&&!allocation,"real hivex fails allocating the replacement value list");
	check(!hivex_node_get_value(hive.hive,regedit_node(&hive,"Victim",false),"Original"),
		"fault occurs after hivex has removed the old values");
	check(regedit_set_text(&hive,"Later","Name",hive_t_REG_SZ,"unrelated")==0&&
		regedit_commit(&hive)<0&&errno==EIO,"later registry save rejects a partially modified model");
	regedit_close(&hive);
	check(regedit_open(&hive,path,false)==0&&
		regedit_get_value(&hive,"Victim","Original",&value)==0&&value.length==10&&
		!memcmp(value.data,"k\0e\0e\0p\0\0",10),"reopened registry retains the original bytes");
	regedit_data_free(&value);
	check(!regedit_node(&hive,"Pending",false)&&!regedit_node(&hive,"Later",false),
		"rejected save publishes neither earlier nor later pending changes");
	regedit_close(&hive),unlink(path);
}

static void bcd_failure(bool integer,bool pending){
	const char*path=TEST_DIRECTORY "/partial-bcd.hive";
	bcd_guid guid;
	check(gui_test_prepare_bcd(path)==0&&bcd_guid_parse(
		"{9dea862c-5cdd-4e70-acc1-f32b344d4795}",&guid),"prepare BCD allocation fixture");
	bcd_store*store=bcd_store_open(path,true);
	bcd_object*object=bcd_store_create_object(store,&guid,0x10100002,"Original");
	check(object&&bcd_store_set_timeout(store,9)==0&&bcd_store_commit(store)==0,
		"commit original description and integer");
	if(pending)check(bcd_object_set_device_text(object,0x11000001,"boot")==0,
		"prepare uncommitted BCD changes");
	bcd_element*element=bcd_object_element_by_type(object,integer?0x25000004:0x12000004);
	fail_next_page(store->hive);
	int result=integer?bcd_element_set_number(element,12):bcd_object_set_description(object,"Replacement");
	check(result<0&&!allocation&&!hivex_node_get_value(store->hive,element->node,"Element"),
		"real hivex fails after removing an existing BCD element payload");
	check(bcd_object_set_device_text(object,0x11000001,"boot")==0&&
		bcd_store_commit(store)<0&&errno==EIO,"later BCD save rejects a partially modified model");
	bcd_store_close(store);
	store=bcd_store_open(path,false),object=bcd_store_object(store,"{bootmgr}");
	char*description=bcd_object_description(object);
	uint32_t timeout=0;
	check(description&&!strcmp(description,"Original")&&bcd_store_timeout(store,&timeout)==0&&timeout==9&&
		!bcd_object_element_by_type(object,0x11000001),"reopened BCD retains both original values and no pending edits");
	free(description),bcd_store_close(store),unlink(path);
}

int main(void){
	for(unsigned pending=0;pending<2;pending++){
		registry_failure(false,pending),registry_failure(true,pending);
		bcd_failure(false,pending),bcd_failure(true,pending);
	}
	printf("winreg partial-write tests: %u failure(s)\n",failures);
	return failures?1:0;
}
