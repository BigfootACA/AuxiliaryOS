/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../notification-store.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;
static desktop_shell_notification_store store;
static notification_summary initial[2];
static notification_summary update[2];
static notification_summary full[NOTIFICATION_SNAPSHOT_MAX];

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
	strlcpy(initial[0].icon,"terminal",sizeof(initial[0].icon));
	strlcpy(initial[0].app_icon,"utilities-terminal",sizeof(initial[0].app_icon));
	initial[0].importance=NOTIFICATION_IMPORTANCE_HIGH;
	initial[0].heads_up=true;
	initial[0].action_count=1;
	strlcpy(initial[0].actions[0].name,"open",sizeof(initial[0].actions[0].name));
	strlcpy(initial[0].actions[0].label,"Open",sizeof(initial[0].actions[0].label));
	initial[1].action_count=1;
	strlcpy(initial[1].actions[0].name,"archive",sizeof(initial[1].actions[0].name));
	strlcpy(initial[1].actions[0].label,"Archive",sizeof(initial[1].actions[0].label));
	desktop_shell_notification_store_init(&store);
	check(desktop_shell_notification_store_merge(
		&store,initial,2,&changed
	)==0&&changed&&store.count==2&&store.items[0].id==2&&store.items[1].id==1&&
		store.items[0].action_count==1&&
		!strcmp(store.items[0].actions[0].name,"open")&&
		!strcmp(store.items[0].icon,"terminal")&&
		!strcmp(store.items[0].app_icon,"utilities-terminal")&&
		store.items[0].importance==NOTIFICATION_IMPORTANCE_HIGH&&store.items[0].heads_up,
		"initial daemon snapshot preserves newest-first order");
	check(desktop_shell_notification_store_merge(
		&store,initial,2,&changed
	)==0&&!changed,"an identical daemon snapshot does not redraw the shade");
	strlcpy(initial[0].actions[0].label,"Open now",sizeof(initial[0].actions[0].label));
	check(desktop_shell_notification_store_merge(
		&store,initial,2,&changed
	)==0&&changed&&!strcmp(store.items[0].actions[0].label,"Open now"),
		"changed action labels update the stored notification");
	strlcpy(initial[0].icon,"settings",sizeof(initial[0].icon));
	check(desktop_shell_notification_store_merge(
		&store,initial,2,&changed
	)==0&&changed&&!strcmp(store.items[0].icon,"settings"),
		"changed icon metadata updates the stored notification");
	initial[0].importance=NOTIFICATION_IMPORTANCE_NORMAL,initial[0].heads_up=false;
	check(desktop_shell_notification_store_merge(
		&store,initial,2,&changed
	)==0&&changed&&store.items[0].importance==NOTIFICATION_IMPORTANCE_NORMAL&&
		!store.items[0].heads_up,"changed channel presentation updates the stored notification");
	update[0].action_count=NOTIFICATION_ACTION_MAX+1U;
	errno=0;
	check(desktop_shell_notification_store_merge(
		&store,update,2,&changed
	)<0&&errno==EINVAL&&store.count==2&&store.items[0].id==2,
		"out-of-range action metadata is rejected without changing the store");
	update[0].action_count=0;
	check(desktop_shell_notification_store_merge(
		&store,update,2,&changed
	)==0&&changed&&store.count==3&&store.items[0].id==3&&
		store.items[1].id==2&&!strcmp(store.items[1].title,"Updated")&&
		store.items[2].id==1&&!store.items[2].action_count,
		"new notifications merge ahead of history and expired actions are removed");
	check(desktop_shell_notification_store_dismiss(&store,2)==1&&
		store.count==2&&store.items[0].id==3&&store.items[1].id==1,
		"dismissal compacts notification history without changing its order");
	errno=0;
	check(desktop_shell_notification_store_dismiss(&store,2)<0&&errno==ENOENT,
		"dismissing an absent notification reports ENOENT");
	for(size_t index=0;index<NOTIFICATION_SNAPSHOT_MAX;index++)
		full[index]=summary((uint32_t)index+100U,1000U-index,"Snapshot");
	check(desktop_shell_notification_store_merge(
		&store,full,NOTIFICATION_SNAPSHOT_MAX,&changed
	)==0&&changed&&store.count==NOTIFICATION_SNAPSHOT_MAX&&
		store.items[0].id==100U&&
		store.items[NOTIFICATION_SNAPSHOT_MAX-1U].id==115U,
		"the shell retains the daemon's complete protocol snapshot");
	desktop_shell_notification_store_clear(&store);
	check(!store.count,"clearing notification history resets the store");
	if(failures){
		printf("desktop shell notification store selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("desktop shell notification store selftest: all checks passed\n");
	return 0;
}
