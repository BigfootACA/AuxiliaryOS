/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../clipboard-model.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_order(void){
	clipboard_history history;
	clipboard_history_init(&history);
	check(clipboard_history_push(&history,"first",5)==0&&
		clipboard_history_push(&history,"second",6)==0,
		"two selections are stored");
	check(history.count==2&&!strcmp(clipboard_history_at(&history,0),"second")&&
		!strcmp(clipboard_history_at(&history,1),"first"),
		"the newest selection is first");
	check(clipboard_history_push(&history,"first",5)==0&&history.count==2&&
		!strcmp(clipboard_history_at(&history,0),"first"),
		"pushing a stored selection moves it to the front without a duplicate");
	clipboard_history_destroy(&history);
	check(history.count==0,"destroy empties the history");
	errno=0;
	check(clipboard_history_push(&history,"",0)<0&&errno==EINVAL,
		"an empty selection is refused");
}

static void test_limit(void){
	clipboard_history history;
	char item[32];
	char oversized[CLIPBOARD_ITEM_MAX+2U];
	clipboard_history_init(&history);
	for(unsigned index=0;index<CLIPBOARD_HISTORY_MAX+4U;index++){
		snprintf(item,sizeof(item),"item-%u",index);
		check(clipboard_history_push(&history,item,strlen(item))==0,
			"an item inside the limit is stored");
	}
	check(history.count==CLIPBOARD_HISTORY_MAX,
		"the history keeps at most its capacity");
	check(!strcmp(clipboard_history_at(&history,0),"item-19")&&
		!strcmp(clipboard_history_at(&history,history.count-1U),"item-4"),
		"the oldest entries are dropped");
	memset(oversized,'x',sizeof(oversized)-1U);
	oversized[sizeof(oversized)-1U]=0;
	check(clipboard_history_push(&history,oversized,strlen(oversized))<0&&
		errno==E2BIG&&history.count==CLIPBOARD_HISTORY_MAX&&
		!strcmp(clipboard_history_at(&history,0),"item-19"),
		"an oversized selection is rejected without changing history");
	check(clipboard_history_set(&history,0,oversized,strlen(oversized))<0&&
		errno==E2BIG&&!strcmp(clipboard_history_at(&history,0),"item-19"),
		"an oversized edit is rejected without changing history");
	clipboard_history_destroy(&history);
}

static void test_remove_and_set(void){
	clipboard_history history;
	clipboard_history_init(&history);
	check(clipboard_history_push(&history,"a",1)==0&&
		clipboard_history_push(&history,"b",1)==0&&
		clipboard_history_push(&history,"c",1)==0,
		"three entries fill the history");
	check(clipboard_history_remove(&history,1)==0&&history.count==2&&
		strcmp(clipboard_history_at(&history,1),"a")==0,
		"removing the middle keeps the rest in order");
	check(clipboard_history_set(&history,0,"edited",6)==0&&
		!strcmp(clipboard_history_at(&history,0),"edited"),
		"an entry is replaced in place");
	check(clipboard_history_set(&history,1,"edited",6)==0&&history.count==1&&
		!strcmp(clipboard_history_at(&history,0),"edited"),
		"editing into another entry removes the duplicate");
	check(clipboard_history_remove(&history,5)<0&&errno==EINVAL,
		"removing an absent entry is refused");
	clipboard_history_destroy(&history);
}

static void test_copy_and_value(void){
	clipboard_history history,loaded;
	char small[5];
	char oversized[CLIPBOARD_ITEM_MAX+2U];
	ipcbus_value*value;
	const char*long_text="0123456789";
	clipboard_history_init(&history);
	check(clipboard_text_copy(small,sizeof(small),long_text,10)==4&&
		!strcmp(small,"0123"),
		"a copy truncates to its capacity");
	(void)clipboard_history_push(&history,long_text,10);
	(void)clipboard_history_push(&history,"short",5);
	value=clipboard_history_to_value(&history);
	check(value!=NULL,"a history converts to a config array");
	clipboard_history_init(&loaded);
	check(clipboard_history_from_value(&loaded,value)==0&&loaded.count==2&&
		!strcmp(clipboard_history_at(&loaded,0),"short")&&
		!strcmp(clipboard_history_at(&loaded,1),long_text),
		"a config array converts back with order");
	ipcbus_value_free(value);
	(void)clipboard_history_push(&history,"caf\xe9",4);
	value=clipboard_history_to_value(&history);
	check(value&&clipboard_history_from_value(&loaded,value)==0&&loaded.count==3&&
		!strcmp(clipboard_history_at(&loaded,0),"caf\xe9"),
		"an entry that is not UTF-8 keeps its bytes");
	(void)clipboard_history_remove(&loaded,0);
	ipcbus_value_free(value);
	memset(oversized,'x',sizeof(oversized)-1U);
	oversized[sizeof(oversized)-1U]=0;
	value=ipcbus_value_array();
	check(value&&ipcbus_value_append(value,ipcbus_value_string(oversized))==0,
		"an oversized persisted fixture is created");
	check(clipboard_history_from_value(&loaded,value)<0&&errno==E2BIG&&
		loaded.count==2&&!strcmp(clipboard_history_at(&loaded,0),"short"),
		"an oversized persisted entry is rejected without replacing history");
	ipcbus_value_free(value);
	value=ipcbus_value_string("damaged");
	check(value&&clipboard_history_from_value(&loaded,value)<0&&errno==EINVAL&&
		loaded.count==2,
		"a persisted value that is no list leaves the history alone");
	ipcbus_value_free(value);
	clipboard_history_destroy(&history);
	clipboard_history_destroy(&loaded);
}

static int fail_history_save(const clipboard_history*history,void*opaque){
	(void)history;
	(void)opaque;
	errno=EIO;
	return -1;
}

static int pass_history_save(const clipboard_history*history,void*opaque){
	(void)opaque;
	return history->count==1&&!strcmp(history->items[0],"new")?0:-1;
}

static void test_save_failure(void){
	clipboard_history history,staged;
	clipboard_history_init(&history);
	clipboard_history_init(&staged);
	check(clipboard_history_push(&history,"old",3)==0&&
		clipboard_history_push(&staged,"new",3)==0,"history fixtures exist");
	check(clipboard_history_commit(&history,&staged,fail_history_save,NULL)<0&&
		errno==EIO&&history.count==1&&!strcmp(history.items[0],"old")&&
		staged.count==1&&!strcmp(staged.items[0],"new"),
		"a failed save preserves the old history and its error");
	check(clipboard_history_commit(&history,&staged,pass_history_save,NULL)==0&&
		history.count==1&&!strcmp(history.items[0],"new")&&!staged.count,
		"a successful save publishes the new history");
	clipboard_history_destroy(&history);
	clipboard_history_destroy(&staged);
}

int main(void){
	test_order();
	test_limit();
	test_remove_and_set();
	test_copy_and_value();
	test_save_failure();
	if(failures){
		printf("clipboard selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("clipboard selftest: all checks passed");
	return 0;
}
