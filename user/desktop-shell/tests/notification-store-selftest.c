/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../notification-store.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;
static desktop_shell_notification_store store;
static notification_summary initial[2];
static notification_summary update[2];

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static notification_summary summary(uint32_t id,uint64_t created,const char*title){
	notification_summary item={
		.created_ms=created,
		.id=id,
		.urgency=NOTIFICATION_URGENCY_NORMAL,
		.output=0,
	};
	strlcpy(item.title,title,sizeof(item.title));
	strlcpy(item.body,"Body",sizeof(item.body));
	strlcpy(item.app,"selftest",sizeof(item.app));
	return item;
}

int main(void){
	bool changed=false;
	initial[0]=summary(2,200,"Newer"),initial[1]=summary(1,100,"Older");
	update[0]=summary(3,300,"Newest"),update[1]=summary(2,250,"Updated");
	desktop_shell_notification_store_init(&store);
	check(desktop_shell_notification_store_merge(
		&store,initial,2,&changed
	)==0&&changed&&store.count==2&&store.items[0].id==2&&store.items[1].id==1,
		"initial daemon snapshot preserves newest-first order");
	check(desktop_shell_notification_store_merge(
		&store,initial,2,&changed
	)==0&&!changed,"an identical daemon snapshot does not redraw the shade");
	check(desktop_shell_notification_store_merge(
		&store,update,2,&changed
	)==0&&changed&&store.count==3&&store.items[0].id==3&&
		store.items[1].id==2&&!strcmp(store.items[1].title,"Updated")&&
		store.items[2].id==1,
		"new and replaced notifications merge ahead of expired local history");
	check(desktop_shell_notification_store_dismiss(&store,2)==1&&
		store.count==2&&store.items[0].id==3&&store.items[1].id==1,
		"dismissal compacts notification history without changing its order");
	errno=0;
	check(desktop_shell_notification_store_dismiss(&store,2)<0&&errno==ENOENT,
		"dismissing an absent notification reports ENOENT");
	desktop_shell_notification_store_clear(&store);
	check(!store.count,"clearing notification history resets the store");
	if(failures){
		printf("desktop shell notification store selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("desktop shell notification store selftest: all checks passed\n");
	return 0;
}
