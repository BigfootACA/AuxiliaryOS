/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * Window level coverage of the states the app has to survive: a resident
 * image that never returns, the reported result of every operation, a path
 * at the client limit, the host rebuild of a theme or language change and the
 * double destroy of a normal exit.
 */

#include"../uefi-dxe-load-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<stdbool.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

/* Four 240 byte directories plus a 40 byte name: a path near the limit. */
#define LONG_PATH_DEPTH 4U
#define LONG_PATH_PART 240U
/* How many theme or language changes the leak counts have to survive. */
#define REBUILD_ROUNDS 4U

static unsigned*ui_passed;
static unsigned*ui_failed;
static window_fake window_mock;

static void check(bool good,const char*message){
	if(good)(*ui_passed)++;
	else{(*ui_failed)++;printf("FAIL: %s (errno=%d)\n",message,errno);}
}

static const struct window_accessibility_node*find_button(const char*name){
	return window_fake_accessibility_find(&window_mock,name,
		WINDOW_ACCESSIBILITY_ROLE_BUTTON);
}

static bool activate(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node;
	if(aux_lv_window_poll(window,250)<0)return false;
	/* A long path scrolls its field; the tree is published once that ended. */
	for(unsigned round=0;round<10U&&lv_anim_count_running()>0;round++)
		if(aux_lv_window_poll(window,250)<0)return false;
	if(aux_lv_window_poll(window,250)<0)return false;
	node=find_button(name);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0&&
		aux_lv_window_poll(window,250)==0;
}

/* Clicks the dialog's action button: Cancel is footer child 0, action 1. */
static bool confirm_dialog(aux_lv_window*window,const uefi_dxe_ui*ui){
	lv_obj_t*footer=ui->dialog?lv_msgbox_get_footer(ui->dialog):NULL;
	lv_obj_t*button=footer?lv_obj_get_child(footer,1):NULL;
	if(!button)return false;
	lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	return aux_lv_window_poll(window,250)==0;
}

static bool pump_until(aux_lv_window*window,const uefi_dxe_ui*ui,
	const char*needle,unsigned rounds
){
	for(unsigned round=0;round<rounds;round++){
		const char*text;
		if(aux_lv_window_poll(window,100)<0)return false;
		text=ui->status?lv_label_get_text(ui->status):NULL;
		if(text&&strstr(text,needle))return true;
	}
	return false;
}

static const char*status_text(const uefi_dxe_ui*ui){
	return ui->status?lv_label_get_text(ui->status):"";
}

/* dup() takes the lowest free descriptor, so it counts descriptor leaks. */
static int lowest_free_descriptor(void){
	int probe=dup(0);
	if(probe>=0)close(probe);
	return probe;
}

/*
 * What the host does on a theme or language change: free every child of the
 * screen, the open dialog among them, and build into the screen again.
 */
static void rebuild_screen(aux_lv_window*window,uefi_dxe_ui*ui){
	lv_obj_t*screen=aux_lv_window_screen(window);
	lv_obj_clean(screen);
	uefi_dxe_ui_build(screen,ui);
}

static int press_escape(uefi_dxe_ui*ui){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=KEY_ESC,.input_value=1},
	};
	return uefi_dxe_ui_event(&event,ui);
}

/* The path field starts empty, its hint being only a placeholder. */
static bool open_load_dialog(aux_lv_window*window,uefi_dxe_ui*ui){
	lv_textarea_set_text(ui->path,"/efi/args.efi");
	return activate(window,"Load")&&ui->dialog;
}

/* Opens the window on the fake display and builds the app UI into it. */
static aux_lv_window*open_ui(uefi_dxe_ui*ui){
	struct aux_lv_window_create options={
		.width=760,
		.height=600,
		.title="UEFI DXE Load",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	window_fake_init(&window_mock,1024,768);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open the DXE load window");
	if(!window){
		window_fake_fini(&window_mock);
		return NULL;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	uefi_dxe_ui_init(ui);
	ui->title=options.title;
	uefi_dxe_ui_build(screen,ui);
	check(aux_lv_window_poll(window,250)==0,"the built window presents");
	return window;
}

static void close_ui(aux_lv_window*window){
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
}

static bool select_runtime(uefi_dxe_ui*ui,uint64_t id){
	for(size_t index=0;index<ui->count;index++)
		if(ui->runtimes[index].id==id){ui->selected=index;return true;}
	return false;
}

/* Drives Load, its dialog and the worker report for one image path. */
static bool load_path(aux_lv_window*window,uefi_dxe_ui*ui,const char*path,
	const char*needle
){
	lv_textarea_set_text(ui->path,path);
	if(!activate(window,"Load")||!ui->dialog)return false;
	if(!confirm_dialog(window,ui))return false;
	if(pump_until(window,ui,needle,100))return true;
	printf("load of %s: status='%s'\n",path,status_text(ui));
	return false;
}

static bool unload_selected(aux_lv_window*window,uefi_dxe_ui*ui){
	if(!activate(window,"Unload")||!ui->dialog)return false;
	if(!confirm_dialog(window,ui))return false;
	if(pump_until(window,ui,"unloaded",100))return true;
	printf("unload: status='%s'\n",status_text(ui));
	return false;
}

static void test_resident_image(int bus){
	aux_efi_domain_request domain={
		.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL0};
	const struct window_accessibility_node*node;
	char error[UEFI_DXE_ERROR_MAX];
	static uefi_dxe_ui ui;
	aux_lv_window*window;
	unsigned presents;
	check(bus>=0&&!aux_efi_create(bus,&domain)&&domain.id>1,
		"create a runtime for the resident image");
	if(bus<0||domain.id<=1)return;
	window=open_ui(&ui);
	if(!window)return;
	check(select_runtime(&ui,domain.id),"the window lists the created runtime");
	lv_textarea_set_text(ui.path,"/efi/hold.efi");
	check(activate(window,"Load")&&ui.dialog,
		"Load asks for confirmation before starting the image");
	puts("resident image: confirming the load of /efi/hold.efi");
	check(confirm_dialog(window,&ui),
		"the window keeps polling after the resident image starts");
	presents=window_mock.presents;
	lv_obj_invalidate(ui.status);
	check(aux_lv_window_poll(window,300)==0&&window_mock.presents>presents,
		"the window keeps drawing while the resident image runs");
	printf("resident image: running; status='%s' presents=%u->%u load_job=%p\n",
		status_text(&ui),presents,window_mock.presents,(void*)ui.load_job);
	check(!!strstr(status_text(&ui),"Loading"),
		"the status keeps reporting the running load");
	node=find_button("Unload");
	check(node&&!(node->state&WINDOW_ACCESSIBILITY_STATE_DISABLED),
		"Unload stays enabled while the image runs");
	node=find_button("Load");
	check(node&&!!(node->state&WINDOW_ACCESSIBILITY_STATE_DISABLED),
		"Load is marked busy while another load runs");
	check(activate(window,"Unload")&&ui.dialog,
		"Unload asks for confirmation while the image runs");
	check(confirm_dialog(window,&ui),
		"the window keeps polling after the unload starts");
	check(pump_until(window,&ui,"unloaded",100),
		"the unload stops the resident image and reports success");
	if(!strstr(status_text(&ui),"unloaded"))
		printf("resident image: stuck; status='%s' load_job=%p unload_job=%p\n",
			status_text(&ui),(void*)ui.load_job,(void*)ui.unload_job);
	check(activate(window,"Refresh")&&!!strstr(status_text(&ui),"runtime"),
		"the window still takes actions after the rescue");
	uefi_dxe_ui_destroy(&ui);
	close_ui(window);
	/* Frees the runtime, and a load stuck above, on the broken paths. */
	(void)uefi_dxe_unload(bus,domain.id,domain.generation,error,sizeof(error));
}

/* A result is the point of the status line: the refresh must not hide it. */
static void test_reported_results(int bus){
	aux_efi_domain_request domain={
		.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL0};
	char error[UEFI_DXE_ERROR_MAX];
	char runtime[40];
	static uefi_dxe_ui ui;
	aux_lv_window*window;
	check(bus>=0&&!aux_efi_create(bus,&domain)&&domain.id>1,
		"create a runtime for the reported results");
	if(bus<0||domain.id<=1)return;
	window=open_ui(&ui);
	if(!window)return;
	check(select_runtime(&ui,domain.id),"the window lists the reported runtime");
	check(load_path(window,&ui,"/efi/error.efi","EFI_STATUS"),
		"a failing image reports its EFI status");
	check(!!strstr(status_text(&ui),"OUT_OF_RESOURCES"),
		"the failure names the EFI status");
	check(!strstr(status_text(&ui),"runtimes"),
		"the runtime summary does not replace the failure");
	check(load_path(window,&ui,"/efi/args.efi","Loaded"),
		"a clean image reports its load");
	check(!!strstr(status_text(&ui),"/efi/args.efi:"),
		"the load names the image and its result");
	check(!strstr(status_text(&ui),"runtimes"),
		"the runtime summary does not replace the load result");
	snprintf(runtime,sizeof(runtime),"Runtime %llu",
		(unsigned long long)domain.id);
	check(unload_selected(window,&ui),"the unload reports the runtime it stopped");
	check(!!strstr(status_text(&ui),runtime),"the unload names its runtime");
	check(!strstr(status_text(&ui),"runtimes"),
		"the runtime summary does not replace the unload result");
	uefi_dxe_ui_destroy(&ui);
	close_ui(window);
	(void)uefi_dxe_unload(bus,domain.id,domain.generation,error,sizeof(error));
}

/* Points the success fixture at a path as long as the client accepts. */
static bool stage_long_path(char*out,size_t length){
	char part[LONG_PATH_PART+8U];
	char path[UEFI_DXE_PATH_MAX];
	size_t used;
	if(snprintf(path,sizeof(path),"/efi")>=(int)sizeof(path))return false;
	used=strlen(path);
	memset(part,'a',sizeof(part));
	part[LONG_PATH_PART]=0;
	for(unsigned depth=0;depth<LONG_PATH_DEPTH;depth++){
		if(used+1+LONG_PATH_PART+1>=sizeof(path))return false;
		path[used++]='/';
		memcpy(path+used,part,LONG_PATH_PART);
		used+=LONG_PATH_PART;
		path[used]=0;
		if(mkdir(path,0755)<0&&errno!=EEXIST)return false;
	}
	memset(part,'b',sizeof(part));
	part[36]=0;
	if(used+1+40+1>=sizeof(path))return false;
	path[used++]='/';
	memcpy(path+used,part,36);
	used+=36;
	memcpy(path+used,".efi",5);
	int source=open("/efi/args.efi",O_RDONLY|O_CLOEXEC);
	int destination=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0755);
	if(source<0||destination<0){
		if(source>=0)close(source);
		if(destination>=0)close(destination);
		return false;
	}
	for(;;){
		char buffer[512];
		ssize_t got=read(source,buffer,sizeof(buffer));
		if(got<0){close(source);close(destination);return false;}
		if(!got)break;
		ssize_t at=0;
		while(at<got){
			ssize_t written=write(destination,buffer+at,(size_t)(got-at));
			if(written<=0){close(source);close(destination);return false;}
			at+=written;
		}
	}
	close(source);
	close(destination);
	return snprintf(out,length,"%s",path)<(int)length;
}

static void test_path_limit(void){
	static uefi_dxe_ui ui;
	static char path[UEFI_DXE_PATH_MAX];
	aux_lv_window*window;
	*path=0;
	check(stage_long_path(path,sizeof(path)),
		"stage the success fixture under a path at the limit");
	if(!*path)return;
	window=open_ui(&ui);
	if(!window)return;
	check(load_path(window,&ui,path,"Loaded"),"a path at the limit still loads");
	check(!!strstr(status_text(&ui),path)&&
		!!strstr(status_text(&ui),"exit code"),
		"the status keeps the whole path and the whole result");
	uefi_dxe_ui_destroy(&ui);
	close_ui(window);
}

/*
 * A reaper that could not be made has to refuse the work: a job allocated
 * without one is never reported, and nothing is left that could free it.
 */
static void test_job_start_without_reaper(void){
	static uefi_dxe_ui ui;
	aux_lv_window*window=open_ui(&ui);
	if(!window)return;
	check(ui.jobs!=NULL,"the first build makes the reaper the test removes");
	if(!ui.jobs){
		uefi_dxe_ui_destroy(&ui);
		close_ui(window);
		return;
	}
	lv_timer_delete(ui.jobs),ui.jobs=NULL;
	check(open_load_dialog(window,&ui),
		"Load still opens its dialog without a reaper");
	uefi_dxe_test_job_allocations_reset();
	check(confirm_dialog(window,&ui),
		"the dialog still confirms without a reaper");
	check(!ui.load_job&&!ui.unload_job,"a refused load starts no worker");
	check(!!strstr(status_text(&ui),strerror(ENOMEM)),
		"the window reports the reaper it is missing");
	check(uefi_dxe_test_job_allocations()==0,
		"refusing a load allocates no job to leak");
	/* The reaper belongs to a build, so a rebuild is what puts it back. */
	rebuild_screen(window,&ui);
	check(ui.jobs!=NULL,"a rebuild makes the missing reaper again");
	uefi_dxe_test_job_allocations_reset();
	check(load_path(window,&ui,"/efi/args.efi","Loaded"),
		"load works again once a reaper exists");
	check(uefi_dxe_test_job_allocations()==1,
		"the recovered load pays for exactly one job");
	uefi_dxe_ui_destroy(&ui);
	close_ui(window);
}

/* A job started before a rebuild must still report into the rebuilt window. */
static void test_rebuild_inflight(int bus){
	aux_efi_domain_request domain={
		.reserve_order=10,.execution=AUX_EFI_EXECUTION_EL0};
	static uefi_dxe_ui ui;
	const struct window_accessibility_node*node;
	char error[UEFI_DXE_ERROR_MAX];
	aux_lv_window*window;
	lv_timer_t*reaper;
	check(bus>=0&&!aux_efi_create(bus,&domain)&&domain.id>1,
		"create a runtime for the rebuild in flight");
	if(bus<0||domain.id<=1)return;
	window=open_ui(&ui);
	if(!window)return;
	reaper=ui.jobs;
	check(select_runtime(&ui,domain.id),"the window lists the created runtime");
	lv_textarea_set_text(ui.path,"/efi/hold.efi");
	check(activate(window,"Load")&&ui.dialog,
		"Load confirms the image that never returns");
	check(confirm_dialog(window,&ui)&&ui.load_job,
		"the resident image starts its worker");
	check(!!strstr(status_text(&ui),"Loading"),
		"the window reports the load it started");
	rebuild_screen(window,&ui);
	check(ui.load_job&&ui.jobs==reaper,
		"a rebuild keeps the job and the one reaper that reports it");
	check(!!strstr(status_text(&ui),"Loading"),
		"the rebuilt window keeps reporting the running load");
	node=find_button("Load");
	check(node&&(node->state&WINDOW_ACCESSIBILITY_STATE_DISABLED),
		"the rebuilt window still marks Load busy");
	node=find_button("Unload");
	check(node&&!(node->state&WINDOW_ACCESSIBILITY_STATE_DISABLED),
		"the rebuilt window still offers Unload");
	check(unload_selected(window,&ui),
		"the rebuilt window stops the resident image");
	check(!!strstr(status_text(&ui),"unloaded"),
		"the rescue reports into the rebuilt status");
	check(activate(window,"Refresh")&&!!strstr(status_text(&ui),"runtime"),
		"the window still takes actions after the rebuilt rescue");
	uefi_dxe_ui_destroy(&ui);
	close_ui(window);
	/* Frees the runtime, and a load stuck above, on the broken paths. */
	(void)uefi_dxe_unload(bus,domain.id,domain.generation,error,sizeof(error));
}

/* A theme or language change rebuilds in place: nothing dangles or leaks. */
static void test_rebuild(void){
	static uefi_dxe_ui ui;
	const struct window_accessibility_node*node;
	aux_lv_window*window=open_ui(&ui);
	lv_obj_t*screen;
	lv_timer_t*reaper;
	unsigned children;
	int descriptors,bus;
	if(!window)return;
	screen=aux_lv_window_screen(window);
	reaper=ui.jobs,bus=ui.bus,descriptors=lowest_free_descriptor();
	children=lv_obj_get_child_count(screen);
	check(reaper&&bus>=0,"the first build makes one reaper and one bus");
	check(open_load_dialog(window,&ui),
		"Load opens its dialog before the rebuild");
	/* The host frees the msgbox with the screen; the handle has to follow. */
	lv_obj_clean(screen);
	check(!ui.dialog&&!ui.dialog_error&&!ui.dialog_unload,
		"deleting the screen drops the dialog handle");
	uefi_dxe_ui_build(screen,&ui);
	check(press_escape(&ui)==AUX_LV_APP_EVENT_QUIT,
		"Esc after a rebuild quits instead of closing a freed dialog");
	check(open_load_dialog(window,&ui),
		"Load still opens its dialog after a rebuild");
	check(press_escape(&ui)==AUX_LV_APP_EVENT_NONE&&!ui.dialog,
		"Esc still closes the dialog of the rebuilt window");
	for(unsigned round=0;round<REBUILD_ROUNDS;round++)
		rebuild_screen(window,&ui);
	check(ui.jobs==reaper,"rebuilding reuses the one job reaper");
	check(ui.bus==bus,"rebuilding reuses the one bus connection");
	check(lowest_free_descriptor()==descriptors,
		"rebuilding leaks no descriptor");
	check(lv_obj_get_child_count(screen)==children,
		"rebuilding leaves no widget behind");
	check(ui.status&&ui.list&&ui.path&&ui.load_button,
		"rebuilding makes every widget again");
	node=find_button("Load");
	check(node&&!(node->state&WINDOW_ACCESSIBILITY_STATE_DISABLED),
		"Load is usable again after the rebuilds");
	check(activate(window,"Refresh")&&!!strstr(status_text(&ui),"runtime"),
		"the rebuilt window still reports its runtimes");
	uefi_dxe_ui_destroy(&ui);
	close_ui(window);
}

/* The app host cleans up before the window dies; main() cleans up after. */
static void test_destroy_twice(void){
	static uefi_dxe_ui ui;
	aux_lv_window*window=open_ui(&ui);
	if(!window)return;
	uefi_dxe_ui_destroy(&ui);
	check(!ui.screen&&!ui.status&&!ui.list&&!ui.path&&!ui.load_button,
		"destroy drops every widget reference");
	check(!ui.dialog&&!ui.items&&!ui.item_count&&ui.bus<0,
		"destroy drops the dialog, the rows and the bus");
	close_ui(window);
	uefi_dxe_ui_destroy(&ui);
	check(!ui.list&&!ui.screen&&!ui.items&&ui.bus<0,
		"a second destroy after the window is gone touches nothing");
}

void uefi_dxe_ui_tests(int bus,unsigned*passed,unsigned*failed){
	ui_passed=passed,ui_failed=failed;
	test_resident_image(bus);
	test_reported_results(bus);
	test_path_limit();
	test_job_start_without_reaper();
	test_rebuild_inflight(bus);
	test_rebuild();
	test_destroy_twice();
	ui_passed=NULL,ui_failed=NULL;
}
