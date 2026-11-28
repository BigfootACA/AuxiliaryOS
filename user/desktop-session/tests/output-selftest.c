/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../session.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

typedef struct session_output_mock session_output_mock;

struct session_output_saved{
	char key[DESKTOP_SESSION_DISPLAY_KEY_MAX];
	shell_prefs_mode mode;
};

/* The outputs the kernel lists at /kernel/window, in the order it lists them. */
struct session_output_mock{
	const unsigned*outputs;
	size_t count;
	const desktop_session_output*snapshots;
	size_t snapshot_count;
	struct session_output_saved*saves;
	size_t save_count;
	unsigned list_count;
	int error;
	int store_error;
};

static unsigned output_failures;

static void output_check(bool condition,const char*message){
	if(condition)return;
	output_failures++;
	printf("FAIL: %s\n",message);
}

static int mock_output_list(void*opaque,unsigned*outputs,size_t capacity){
	session_output_mock*mock=opaque;
	mock->list_count++;
	if(mock->error){errno=mock->error;return -1;}
	for(size_t index=0;index<mock->count&&index<capacity;index++)outputs[index]=mock->outputs[index];
	return (int)mock->count;
}

static int mock_output_snapshot(
	void*opaque,desktop_session_output*outputs,size_t capacity
){
	session_output_mock*mock=opaque;
	if(mock->error){errno=mock->error;return -1;}
	if(mock->snapshot_count>capacity){errno=ENOSPC;return -1;}
	memcpy(outputs,mock->snapshots,
		mock->snapshot_count*sizeof(*outputs));
	return (int)mock->snapshot_count;
}

static int mock_output_load(
	void*opaque,const char*key,shell_prefs_mode*mode
){
	session_output_mock*mock=opaque;
	for(size_t index=0;index<mock->save_count;index++)
		if(!strcmp(mock->saves[index].key,key)){
			*mode=mock->saves[index].mode;
			return 0;
		}
	*mode=SHELL_PREFS_MODE_AUTO;
	return 0;
}

static int mock_output_store(
	void*opaque,const char*key,shell_prefs_mode mode
){
	session_output_mock*mock=opaque;
	if(mock->store_error){errno=mock->store_error;return -1;}
	if(mock->save_count>=2U){errno=ENOSPC;return -1;}
	snprintf(mock->saves[mock->save_count].key,
		sizeof(mock->saves[mock->save_count].key),"%s",key);
	mock->saves[mock->save_count++].mode=mode;
	return 0;
}

static const desktop_session_output_ops mock_outputs={
	.list=mock_output_list,
};

static const desktop_session_output_ops mock_snapshot_outputs={
	.snapshot=mock_output_snapshot,
	.load=mock_output_load,
	.store=mock_output_store,
};

static void reset_options(desktop_session_options*options){
	desktop_session_options_destroy(options);
	desktop_session_options_init(options);
}

unsigned desktop_session_output_selftest(void){
	static const unsigned sparse[]={49,2,7,2,UINT32_MAX};
	static const unsigned single[]={49};
	desktop_session_options options={0};
	session_output_mock mock={.outputs=sparse,.count=sizeof(sparse)/sizeof(sparse[0])};
	output_failures=0;
	{
		char path[64];
		desktop_session_output snapshots[]={
			{.key="connector:panel/edid:1",.transport_index=0,.present=true},
		};
		mock=(session_output_mock){.snapshots=snapshots,.snapshot_count=1};
		reset_options(&options);
		output_check(desktop_session_discover_displays(
			&options,&mock_snapshot_outputs,&mock)==0&&
			options.displays[0].transport_index==0&&options.displays[0].id!=0&&
			!strcmp(options.displays[0].text,"0")&&
			desktop_session_launch_path(path,sizeof(path),0)==0&&
			!strcmp(path,"/system/desktop-session/0"),
			"connector snapshots route output zero while retaining a stable display id");
		snapshots[0].transport_index=1;
		output_check(desktop_session_refresh_displays(
			&options,&mock_snapshot_outputs,&mock)==0&&
			options.displays[0].transport_index==1&&
			!strcmp(options.displays[0].text,"1")&&options.displays[0].relayout&&
			desktop_session_launch_path(path,sizeof(path),1)==0&&
			!strcmp(path,"/system/desktop-session/1"),
			"connector replug rebuilds services and LaunchApp paths for transport one");
	}
	{
		struct{char key[DESKTOP_SESSION_DISPLAY_KEY_MAX];uint32_t canary;} guarded;
		char long_connector[DESKTOP_SESSION_DISPLAY_KEY_MAX+8];
		memset(&guarded,0xaa,sizeof(guarded));
		memset(long_connector,'/',sizeof(long_connector)-1U);
		long_connector[sizeof(long_connector)-1U]=0;
		errno=0;
		output_check(desktop_session_output_key(guarded.key,sizeof(guarded.key),long_connector,7)<0&&
			errno==ENAMETOOLONG&&guarded.canary==UINT32_C(0xaaaaaaaa),
			"connector keys with slash and excess length are rejected without overwriting the key buffer");
	}
	{
		desktop_session_output snapshots[]={
			{.key="connector-a",.transport_index=2,.geometry={.width=480,.height=800},
				.logical_dpi=160,.touch=true,.present=true},
			{.key="connector-b",.transport_index=7,.geometry={.width=1920,.height=1080},
				.logical_dpi=160,.keyboard=true,.present=true},
		};
		struct session_output_saved saved[2]={0};
		mock=(session_output_mock){
			.snapshots=snapshots,.snapshot_count=2,.saves=saved,
		};
		reset_options(&options);
		output_check(desktop_session_refresh_displays(
			&options,&mock_snapshot_outputs,&mock)==0&&options.display_count==2&&
			!strcmp(options.displays[0].mode,"mobile")&&
			!strcmp(options.displays[1].mode,"desktop"),
			"output facts select independent phone and desktop policies");
		snapshots[0].transport_index=9,snapshots[1].transport_index=1;
		output_check(desktop_session_refresh_displays(
			&options,&mock_snapshot_outputs,&mock)==0&&
			!strcmp(options.displays[0].mode,"mobile")&&
			!strcmp(options.displays[1].mode,"desktop"),
			"hotplug reindex keeps the connector policy attached to its output");
		output_check(desktop_session_set_output_mode(
			&options,&mock_snapshot_outputs,&mock,9,"desktop")==0&&
			mock.save_count==1&&!strcmp(mock.saves[0].key,"connector-a")&&
			!strcmp(options.displays[0].selection,"desktop"),
			"a typed output selection is persisted by connector key");
		snapshots[0].transport_index=4;
		mock.saves[0].mode=SHELL_PREFS_MODE_MOBILE;
		output_check(desktop_session_refresh_displays(
			&options,&mock_snapshot_outputs,&mock)==0&&
			options.displays[0].transport_index==4&&
			!strcmp(options.displays[0].mode,"mobile"),
			"a saved connector selection overrides a changed transport index");
		mock.save_count=0;
		output_check(desktop_session_set_output_mode(
			&options,&mock_snapshot_outputs,&mock,4,"auto")==0&&
			!options.displays[0].selection&&mock.save_count==1&&
			mock.saves[0].mode==SHELL_PREFS_MODE_AUTO,
			"auto removes the connector override after a successful store");
		mock.store_error=EIO;
		options.displays[0].selection="desktop";
		output_check(desktop_session_set_output_mode(
			&options,&mock_snapshot_outputs,&mock,4,"mobile")<0&&
			!strcmp(options.displays[0].selection,"desktop"),
			"a failed persistent write keeps the prior output selection");
		{
			char*argv[]={"desktop-session","--display","2:desktop",NULL};
			reset_options(&options);
			mock.store_error=0;
			mock.save_count=1;
			mock.saves[0]=(struct session_output_saved){0};
			snprintf(mock.saves[0].key,sizeof(mock.saves[0].key),"%s","connector-a");
			mock.saves[0].mode=SHELL_PREFS_MODE_MOBILE;
			snapshots[0].transport_index=2;
			mock.snapshot_count=2;
			output_check(desktop_session_options_parse(3,argv,&options)==0&&
				desktop_session_discover_displays(&options,&mock_snapshot_outputs,&mock)==0&&
				options.display_count==1&&options.displays[0].id==2&&
				!strcmp(options.displays[0].key,"connector-a")&&
				!strcmp(options.displays[0].mode,"mobile"),
				"persistent policy wins over an explicit startup mode for its connector");
		}
	}
	mock=(session_output_mock){.outputs=sparse,.count=sizeof(sparse)/sizeof(sparse[0])};
	desktop_session_options_init(&options);
	output_check(desktop_session_discover_displays(&options,&mock_outputs,&mock)==0&&
		options.display_count==3&&
		options.displays[0].id==2&&!strcmp(options.displays[0].text,"2")&&
		options.displays[1].id==7&&!strcmp(options.displays[1].text,"7")&&
		options.displays[2].id==49&&!strcmp(options.displays[2].text,"49")&&mock.list_count==1,
		"session discovery deduplicates and sorts the outputs the kernel lists, skipping reserved indices");
	mock=(session_output_mock){.outputs=(const unsigned[]){1,7,49,2,63},.count=5};
	output_check(desktop_session_refresh_displays(&options,&mock_outputs,&mock)==0&&
		options.display_count==5&&options.displays[0].id==2&&
		options.displays[1].id==7&&options.displays[2].id==49&&
		options.displays[3].id==1&&options.displays[4].id==63,
		"late discovery appends new outputs without reordering running services");
	output_check(desktop_session_refresh_displays(&options,&mock_outputs,&mock)==0&&
		options.display_count==5&&mock.list_count==2,
		"repeated output invalidations do not duplicate displays");
	mock=(session_output_mock){.outputs=single,.count=1};
	output_check(desktop_session_refresh_displays(&options,&mock_outputs,&mock)==0&&
		options.display_count==5&&!options.displays[0].present&&
		options.displays[2].present&&!options.displays[4].present,
		"removal marks absent outputs without moving existing slots");
	mock=(session_output_mock){.error=EIO};
	output_check(desktop_session_refresh_displays(&options,&mock_outputs,&mock)<0&&
		options.displays[2].present&&!options.displays[0].present,
		"a failed snapshot does not change output presence");
	reset_options(&options);
	output_check(desktop_session_display_add(&options,"023",23)==0,
		"explicit discovery bypass fixture allocates its display");
	mock=(session_output_mock){.outputs=sparse,.count=sizeof(sparse)/sizeof(sparse[0])};
	output_check(desktop_session_discover_displays(&options,&mock_outputs,&mock)==0&&
		options.display_count==1&&options.displays[0].id==23&&
		!strcmp(options.displays[0].text,"023")&&!mock.list_count,
		"explicit display selection bypasses automatic output discovery");
	reset_options(&options);
	mock=(session_output_mock){0};
	errno=0;
	output_check(desktop_session_discover_displays(&options,&mock_outputs,&mock)<0&&
		errno==ENODEV&&!options.display_count&&mock.list_count==1,
		"session discovery reports an empty output set without inventing output zero");
	reset_options(&options);
	mock=(session_output_mock){.error=ENOENT};
	errno=0;
	output_check(desktop_session_discover_displays(&options,&mock_outputs,&mock)<0&&
		errno==ENOENT&&!options.display_count,
		"session discovery passes on why the outputs could not be listed");
	{
		char*bound[]={
			(char*)"desktop-session",(char*)"--input-display",
			(char*)"49:/dev/input/event1",NULL,
		};
		reset_options(&options);
		output_check(desktop_session_options_parse(3,bound,&options)==0,
			"automatic output binding fixture parses");
		mock=(session_output_mock){.outputs=single,.count=1};
		output_check(desktop_session_discover_displays(&options,&mock_outputs,&mock)==0&&
			options.display_count==1&&options.displays[0].id==49,
			"automatic discovery accepts an input bound to a discovered output");
	}
	{
		char*bound[]={
			(char*)"desktop-session",(char*)"--input-display",
			(char*)"50:/dev/input/event1",NULL,
		};
		reset_options(&options);
		output_check(desktop_session_options_parse(3,bound,&options)==0,
			"missing automatic output binding fixture parses");
		mock=(session_output_mock){.outputs=single,.count=1};
		errno=0;
		output_check(desktop_session_discover_displays(&options,&mock_outputs,&mock)<0&&
			errno==EINVAL&&!options.display_count,
			"automatic discovery rejects an input bound to an absent output");
	}
	desktop_session_options_destroy(&options);
	return output_failures;
}
