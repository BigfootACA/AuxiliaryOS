/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/window-configuration.h>
#include <ipcbus.h>
#include <linux/posix_acl_xattr.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static gui_window_configuration sample(uint64_t revision){
	return (gui_window_configuration){
		.revision=revision,
		.output_generation=1,
		.x=4,
		.y=8,
		.width=840,
		.height=900,
		.content_width=840,
		.content_height=900,
		.width_dp=840,
		.height_dp=900,
		.width_class=GUI_SIZE_CLASS_EXPANDED,
		.height_class=GUI_SIZE_CLASS_EXPANDED,
		.desktop_type="desktop",
		.orientation="portrait",
		.posture="flat",
		.input="keyboard",
		.dpi=160,
		.rotation=0,
	};
}

struct watch_state{
	unsigned events;
	unsigned lost;
	gui_window_configuration configuration;
};

static void on_configuration(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	struct watch_state*state=userdata;
	gui_window_configuration configuration;
	(void)bus;
	(void)subscription;
	if(message->type==IPCBUS_MSG_LOST){
		state->lost++;
		return;
	}
	if(message->type==IPCBUS_MSG_EVENT&&
		gui_window_configuration_parse(message->value,&configuration)==0){
		state->configuration=configuration;
		state->events++;
	}
}

static int configuration_other_app_denied(const char*path){
	pid_t child=fork();
	int status;
	if(child<0)return -1;
	if(!child){
		gui_window_configuration configuration;
		int bus,watch;
		if(setgroups(0,NULL)<0||setresgid(4243,4243,4243)<0||
			setresuid(4243,4243,4243)<0)_exit(2);
		bus=ipcbus_create();
		if(bus<0)_exit(3);
		errno=0;
		if(gui_window_configuration_read(bus,path,&configuration)>=0||
			errno!=EACCES)_exit(4);
		errno=0;
		watch=gui_window_configuration_watch(bus,path,on_configuration,NULL);
		if(watch>=0||errno!=EACCES){
			if(watch>=0)ipcbus_close(watch);
			_exit(5);
		}
		ipcbus_destroy(bus);
		_exit(0);
	}
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status)?-1:0;
}

static void test_layout(void){
	gui_layout_metrics metrics;
	gui_window_configuration invalid={
		.revision=1,.output_generation=1,.width=840,.height=900,
		.content_width=840,.content_height=900,
		.width_dp=840,.height_dp=900,
		.width_class=GUI_SIZE_CLASS_EXPANDED,.height_class=GUI_SIZE_CLASS_EXPANDED,
		.desktop_type="desktop",.orientation="landscape",.posture="flat",
		.input="keyboard",.dpi=160,
	};
	gui_window_configuration tiny=sample(2);
	check(gui_layout_measure(599,479,160,&metrics)==0&&
		metrics.width_class==GUI_SIZE_CLASS_COMPACT&&
		metrics.height_class==GUI_SIZE_CLASS_COMPACT,
		"size classes stay compact below both boundaries");
	check(gui_layout_measure(600,480,160,&metrics)==0&&
		metrics.width_class==GUI_SIZE_CLASS_MEDIUM&&
		metrics.height_class==GUI_SIZE_CLASS_MEDIUM,
		"size classes include medium lower boundaries");
	check(gui_layout_measure(840,900,160,&metrics)==0&&
		metrics.width_class==GUI_SIZE_CLASS_EXPANDED&&
		metrics.height_class==GUI_SIZE_CLASS_EXPANDED,
		"size classes include expanded lower boundaries");
	tiny.width=tiny.height=tiny.content_width=tiny.content_height=1;
	tiny.width_dp=tiny.height_dp=0;
	tiny.width_class=tiny.height_class=GUI_SIZE_CLASS_COMPACT;
	strcpy(tiny.orientation,"square");
	tiny.dpi=480;
	check(gui_window_configuration_validate(&tiny)==0,
		"a one-pixel high-DPI window may legitimately measure as zero dp");
	errno=0;
	check(gui_layout_measure(0,480,160,&metrics)<0&&errno==EINVAL,
		"zero window dimensions are rejected");
	check(gui_size_class_parse("invalid",&metrics.width_class)<0&&errno==EINVAL,
		"unknown size classes are rejected");
	invalid.width_dp=839;
	errno=0;
	check(gui_window_configuration_validate(&invalid)<0&&errno==EINVAL,
		"inconsistent density and size metadata are rejected");
	invalid=sample(3);
	invalid.content_height=901;
	errno=0;
	check(gui_window_configuration_validate(&invalid)<0&&errno==EINVAL,
		"content bounds cannot exceed the window bounds");
	check(gui_window_configuration_path("/desktop/wm/0",7,(char[32]){0},32)==0,
		"window paths include the manager output and window id");
	errno=0;
	check(gui_window_configuration_path("/desktop/wm/0",0,(char[32]){0},32)<0&&
		errno==EINVAL,"zero window ids are rejected");
}

static void test_bus(void){
	char path[96];
	char bad_path[96];
	gui_window_configuration first = sample(1), next = sample(2),
		failed = sample(3), readback;
	gui_window_configuration_bus publisher={0};
	struct watch_state state={0};
	int owner=-1,reader=-1,watch=-1;
	uint8_t acl[ posix_acl_xattr_size(8) ];
	size_t acl_length=sizeof(acl);
	uid_t object_uid;
	gid_t object_gid;
	mode_t object_mode;
	ipcbus_writer writer;
	int result;

	snprintf(path,sizeof(path),"/test/window-configuration-%ld",(long)getpid());
	snprintf(bad_path,sizeof(bad_path),"/test/window-configuration-bad-%ld",(long)getpid());
	owner=ipcbus_create();
	reader=ipcbus_create();
	check(owner>=0&&reader>=0,"open owner and reader buses");
	if(owner<0||reader<0)goto out;
	check(gui_window_configuration_publish_init(&publisher,owner,path,&first)==0,
		"publish the initial configuration property and channel");
	if(!publisher.initialized)goto out;
	errno=0;
	check(gui_window_configuration_set_access(&publisher,4242,4242)==0&&
		ipcbus_get_perm(publisher.property,&object_uid,&object_gid,&object_mode,
			acl,&acl_length)==0&&object_mode==0440&&acl_length==posix_acl_xattr_size(6),
		"window configuration objects use owner and shell-role ACL entries");
	check(configuration_other_app_denied(path)==0,
		"another app cannot read or subscribe to a window configuration");
	check(gui_window_configuration_set_access(
		&publisher,(uint32_t)geteuid(),(uint32_t)getegid()
	)==0,"restore the owning app and shell ACL for the window configuration");
	check(gui_window_configuration_read(reader,path,&readback)==0&&
		readback.revision==1&&readback.width_class==GUI_SIZE_CLASS_EXPANDED&&
		!strcmp(readback.desktop_type,"desktop"),
		"read the complete configuration snapshot from its property");
	errno=0;
	check(ipcbus_write_property(reader,path,"Configuration",NULL)<0&&errno==EACCES,
		"read-only configuration properties reject client writes");
	watch=gui_window_configuration_watch(reader,path,on_configuration,&state);
	check(watch>=0,"subscribe to configuration changes");
	check(gui_window_configuration_publish(&publisher,&next)==0,
		"publish an updated configuration atomically");
	check(ipcbus_poll(reader,0)>=1&&state.events==1&&state.configuration.revision==2,
		"configuration channel delivers the new revision");
	check(gui_window_configuration_publish(&publisher,&next)==0&&state.events==1,
		"repeating the current configuration does not emit a duplicate event");
	{
		int channel = publisher.channel;

		publisher.channel = -1;
		errno = 0;
		check(gui_window_configuration_publish(&publisher,&failed)<0&&
			errno == EBADF,
			"an injected channel failure is reported");
		publisher.channel = channel;
		check(gui_window_configuration_read(reader, path, &readback) == 0 &&
			readback.revision == 3 && publisher.current.revision == 3,
			"a failed channel send keeps the property and cache aligned");
		check(gui_window_configuration_publish(&publisher,&failed)==0,
			"the failed configuration event can be retried");
		check(ipcbus_poll(reader, 0) >= 1 && state.events == 2 &&
			state.configuration.revision == 3,
			"the next publish retries the failed configuration event");
	}
	errno=0;
	check(gui_window_configuration_publish(&publisher,&first)<0&&errno==ESTALE,
		"a stale configuration revision is rejected");
	gui_window_configuration_close(&publisher);

	/* A malformed property must fail closed rather than fabricate defaults. */
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,3);
	ipcbus_write_map_end(&writer);
	result=ipcbus_create_property_writer(
		owner,bad_path,"Configuration",IPCBUS_PROP_READONLY,&writer,NULL,NULL
	);
	ipcbus_writer_fini(&writer);
	check(result>=0,"publish a malformed property for the negative case");
	if(result>=0){
		check(gui_window_configuration_read(reader,bad_path,&readback)<0&&errno==EPROTO,
			"malformed configuration data is rejected by readers");
		ipcbus_close(result);
	}
out:
	if(watch>=0)ipcbus_close(watch);
	gui_window_configuration_close(&publisher);
	if(reader>=0)ipcbus_destroy(reader);
	if(owner>=0)ipcbus_destroy(owner);
}

int main(void){
	test_layout();
	test_bus();
	if(failures){
		printf("window configuration selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("window configuration selftest: all checks passed");
	return 0;
}
