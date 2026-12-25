/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"uefi-dxe-load-private.h"
#include<gui/i18n.h>
#include<gui/file-chooser.h>
#include<gui/lvgl-app-host.h>
#include<errno.h>
#include<ipcbus.h>
#include<linux/input-event-codes.h>
#include<pthread.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/wait.h>

static const char *uefi_dxe_find_shell_image(uefi_dxe_ui *ui)
{
	static const char *const candidates[] = {
		"/efi/Shell.efi",
		"/efi/BOOT/Shell.efi",
		"/kifs/efi/Shell.efi",
		"/boot/efi/Shell.efi",
	};

	if (ui && ui->path) {
		const char *typed = lv_textarea_get_text(ui->path);

		if (typed && typed[0] && access(typed, R_OK) == 0)
			return typed;
	}
	for (size_t i = 0; i < sizeof(candidates) / sizeof(*candidates); i++) {
		if (access(candidates[i], R_OK) == 0)
			return candidates[i];
	}
	return NULL;
}

static void uefi_dxe_set_status(uefi_dxe_ui *ui, const char *text, bool error);

static void uefi_dxe_shell_clicked(lv_event_t *event)
{
	uefi_dxe_ui *ui = lv_event_get_user_data(event);
	const char *image;
	pid_t child;

	if (ui->shell_pid > 0)
		return;
	image = uefi_dxe_find_shell_image(ui);
	if (!image) {
		uefi_dxe_set_status(
			ui,
			_("UEFI Shell image not found (/efi/Shell.efi). Mount ESP or select an image."),
			true
		);
		return;
	}
	child = fork();
	if (!child) {
		char *arguments[] = {
			"/kifs/bin/uefi-dxe-load", "--shell", (char *)image, NULL
		};

		execv(arguments[0], arguments);
		_exit(127);
	}
	if (child > 0) {
		ui->shell_pid = child;
		if (ui->jobs)
			lv_timer_resume(ui->jobs);
	}
}

static void uefi_dxe_set_status(uefi_dxe_ui*ui,const char*text,bool error){
	if(!ui->status)return;
	lv_label_set_text(ui->status,text);
	lv_obj_set_style_text_color(ui->status,
		error?aux_m3_scheme_current()->error:aux_m3_scheme_current()->on_surface,0);
}

/* What a started job reports until it finishes, also after a rebuild. */
static void uefi_dxe_report_load_pending(
	uefi_dxe_ui*ui,const uefi_dxe_config*config
){
	char text[UEFI_DXE_TEXT_MAX];
	snprintf(text,sizeof(text),_("Loading %s..."),config->path);
	uefi_dxe_set_status(ui,text,false);
}

static void uefi_dxe_report_unload_pending(
	uefi_dxe_ui*ui,const uefi_dxe_config*config
){
	char text[UEFI_DXE_LINE_MAX];
	snprintf(text,sizeof(text),_("Unloading runtime %llu..."),
		(unsigned long long)config->runtime);
	uefi_dxe_set_status(ui,text,false);
}

static void uefi_dxe_dialog_close(uefi_dxe_ui*ui){
	if(!ui->dialog)return;
	aux_m3_dialog_close(ui->dialog);
	ui->dialog=NULL,ui->dialog_error=NULL,ui->dialog_unload=false;
}

static void uefi_dxe_dialog_cancel(lv_event_t*event){
	uefi_dxe_dialog_close(lv_event_get_user_data(event));
}

/*
 * The dialog goes with the screen's children, so the host's rebuild frees it
 * with lv_obj_clean(); dropping the handles here leaves no stale pointer behind.
 */
static void uefi_dxe_dialog_deleted(lv_event_t*event){
	uefi_dxe_ui*ui=lv_event_get_user_data(event);
	ui->dialog=NULL,ui->dialog_error=NULL,ui->dialog_unload=false;
}

static lv_obj_t*uefi_dxe_dialog_open(
	uefi_dxe_ui*ui,const char*title,const char*text
){
	lv_obj_t*dialog=aux_m3_dialog(ui->screen,title,text);
	if(!dialog)return NULL;
	lv_obj_add_event_cb(dialog,uefi_dxe_dialog_deleted,LV_EVENT_DELETE,ui);
	ui->dialog=dialog;
	return dialog;
}

static void uefi_dxe_clear_rows(uefi_dxe_ui*ui){
	if(ui->list)lv_obj_clean(ui->list);
	free(ui->items);
	ui->items=NULL,ui->item_count=0,ui->item_capacity=0;
	ui->selected=UEFI_DXE_SELECTED_NONE;
}

static void uefi_dxe_row_clicked(lv_event_t*event);

static void uefi_dxe_chooser_done(
	void*opaque,int error,const gui_file_chooser_result*result
){
	uefi_dxe_ui*ui=opaque;
	char text[UEFI_DXE_TEXT_MAX];
	ui->chooser=NULL;
	if(error){uefi_dxe_set_status(ui,error==ECANCELED?_("File selection canceled"):strerror(error),error!=ECANCELED);return;}
	if(!result||result->count!=1){uefi_dxe_set_status(ui,_("Select one EFI image"),true);return;}
	snprintf(text,sizeof(text),"%s",result->files[0].path);
	if(lv_textarea_get_text(ui->path))lv_textarea_set_text(ui->path,text);
	if(result->files[0].fd>=0)close(result->files[0].fd);
	uefi_dxe_set_status(ui,_("Selected an EFI image"),false);
}

static void uefi_dxe_browse_clicked(lv_event_t*event){
	uefi_dxe_ui*ui=lv_event_get_user_data(event);
	static const char*const filters[]={"*.efi"};
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,
		.title=_("Choose an EFI image"),
		.current_folder="/efi",
		.filters=filters,
		.filter_count=sizeof(filters)/sizeof(*filters),
	};
	if(ui->chooser)return;
	ui->chooser=gui_file_chooser_request(ui->bus,&options,uefi_dxe_chooser_done,ui);
	if(!ui->chooser)uefi_dxe_set_status(ui,strerror(errno),true);
}

static int uefi_dxe_collect(uefi_dxe_ui*ui,uefi_dxe_config*config,char*error,size_t length){
	uint64_t id=UEFI_DXE_DEFAULT_RUNTIME,generation=0;
	if(ui->selected<ui->count){
		id=ui->runtimes[ui->selected].id;
		generation=ui->runtimes[ui->selected].generation;
	}
	uefi_dxe_config_init(config);
	if(uefi_dxe_set_runtime(config,id,generation,error,length)<0)return -1;
	return uefi_dxe_set_path(config,lv_textarea_get_text(ui->path),error,length);
}

static void uefi_dxe_reload(uefi_dxe_ui*ui,bool report){
	char error[UEFI_DXE_ERROR_MAX]="";
	char headline[64];
	size_t count=0;
	uint64_t keep=ui->selected<ui->count?ui->runtimes[ui->selected].id:0;
	uefi_dxe_clear_rows(ui);
	ui->count=0;
	if(ui->bus<0){
		uefi_dxe_set_status(ui,_("The EFI service is unavailable"),true);
		aux_m3_list_item(ui->list,LV_SYMBOL_LIST,
			_("The EFI service is unavailable"),NULL);
		return;
	}
	if(uefi_dxe_scan(ui->bus,ui->runtimes,UEFI_DXE_RUNTIMES_MAX,&count,
		error,sizeof(error))<0){
		uefi_dxe_set_status(ui,error,true);
		aux_m3_list_item(ui->list,LV_SYMBOL_LIST,error,NULL);
		return;
	}
	ui->count=count;
	if(!count){
		uefi_dxe_set_status(ui,_("No EFI runtime is registered"),false);
		aux_m3_list_item(ui->list,LV_SYMBOL_LIST,
			_("No EFI runtime is registered"),NULL);
		return;
	}
	if(count>ui->item_capacity){
		lv_obj_t**items=realloc(ui->items,count*sizeof(*items));
		if(!items){
			uefi_dxe_set_status(ui,strerror(ENOMEM),true);
			return;
		}
		ui->items=items,ui->item_capacity=count;
	}
	for(size_t index=0;index<count;index++){
		const aux_efi_domain_info*info=&ui->runtimes[index];
		char supporting[UEFI_DXE_LINE_MAX];
		lv_obj_t*item;
		if(info->id<=UEFI_DXE_DEFAULT_RUNTIME)
			snprintf(headline,sizeof(headline),_("Runtime %llu (default)"),
				(unsigned long long)info->id);
		else snprintf(headline,sizeof(headline),_("Runtime %llu"),
			(unsigned long long)info->id);
		uefi_dxe_format_runtime(info,supporting,sizeof(supporting));
		item=aux_m3_list_item(ui->list,LV_SYMBOL_CHARGE,headline,supporting);
		if(!item)continue;
		lv_obj_set_user_data(item,(void*)(uintptr_t)(index+1U));
		lv_obj_add_event_cb(item,uefi_dxe_row_clicked,LV_EVENT_CLICKED,ui);
		if(keep==info->id){
			ui->selected=index;
			aux_m3_list_item_set_selected(item,true);
		}
		ui->items[ui->item_count++]=item;
	}
	if(report){
		char summary[64];
		snprintf(summary,sizeof(summary),_("%zu runtimes"),count);
		uefi_dxe_set_status(ui,summary,false);
	}
}

static void uefi_dxe_row_clicked(lv_event_t*event){
	uefi_dxe_ui*ui=lv_event_get_user_data(event);
	uintptr_t encoded=(uintptr_t)lv_obj_get_user_data(lv_event_get_target(event));
	if(!encoded||(size_t)(encoded-1U)>=ui->count)return;
	ui->selected=(size_t)(encoded-1U);
	for(size_t index=0;index<ui->item_count;index++)
		aux_m3_list_item_set_selected(ui->items[index],index==ui->selected);
}

static void uefi_dxe_refresh_clicked(lv_event_t*event){
	uefi_dxe_reload(lv_event_get_user_data(event),true);
}

/*
 * A load only returns when its image exits, which an image may never do, so
 * loads and unloads run on worker threads with their own bus connections and
 * a timer reports the results back; Unload stays usable to stop a stuck image.
 */
struct uefi_dxe_job{
	uefi_dxe_config config;
	pthread_mutex_t lock;
	uefi_dxe_result result;
	char error[UEFI_DXE_ERROR_MAX];
	bool unload;
	bool finished;
	bool abandoned;
	/* UI thread only: an unload took over, so this load reports nothing. */
	bool quiet;
	int rc;
};

static void*uefi_dxe_job_thread(void*opaque){
	uefi_dxe_job*job=opaque;
	uefi_dxe_result result;
	char error[UEFI_DXE_ERROR_MAX]="";
	int bus=ipcbus_create();
	int rc;
	if(bus<0){
		rc=-1;
		snprintf(error,sizeof(error),"The EFI service is unavailable: %s",
			strerror(errno));
	}else{
		if(job->unload)rc=uefi_dxe_unload(bus,job->config.runtime,
			job->config.generation,error,sizeof(error));
		else rc=uefi_dxe_load(bus,&job->config,&result,error,sizeof(error));
		ipcbus_destroy(bus);
	}
	pthread_mutex_lock(&job->lock);
	if(job->abandoned){
		pthread_mutex_unlock(&job->lock);
		pthread_mutex_destroy(&job->lock);
		free(job);
		return NULL;
	}
	job->rc=rc;
	if(rc<0)snprintf(job->error,sizeof(job->error),"%s",error);
	else if(!job->unload)job->result=result;
	job->finished=true;
	pthread_mutex_unlock(&job->lock);
	return NULL;
}

#ifdef UEFI_DXE_LOAD_TEST
/*
 * A start refused after it allocated would leak the job, as nothing is left
 * to reap and free it; counting the allocations makes that visible.
 */
static unsigned test_job_allocations;
unsigned uefi_dxe_test_job_allocations(void){return test_job_allocations;}
void uefi_dxe_test_job_allocations_reset(void){test_job_allocations=0;}
#endif

static void uefi_dxe_job_free(uefi_dxe_job*job){
	pthread_mutex_destroy(&job->lock);
	free(job);
}

/* Lets a running job go; whichever side finds it finished frees it. */
static void uefi_dxe_job_abandon(uefi_dxe_job**slot){
	uefi_dxe_job*job=*slot;
	if(!job)return;
	*slot=NULL;
	pthread_mutex_lock(&job->lock);
	if(job->finished){
		pthread_mutex_unlock(&job->lock);
		uefi_dxe_job_free(job);
		return;
	}
	job->abandoned=true;
	pthread_mutex_unlock(&job->lock);
}

static uefi_dxe_job*uefi_dxe_job_take(uefi_dxe_job**slot){
	uefi_dxe_job*job=*slot;
	bool finished=false;
	if(!job)return NULL;
	pthread_mutex_lock(&job->lock);
	finished=job->finished;
	pthread_mutex_unlock(&job->lock);
	if(!finished)return NULL;
	*slot=NULL;
	return job;
}

static void uefi_dxe_apply_load(uefi_dxe_ui*ui,const uefi_dxe_job*job){
	char outcome[UEFI_DXE_RESULT_MAX];
	char text[UEFI_DXE_TEXT_MAX];
	if(job->quiet)return;
	if(job->rc<0){
		uefi_dxe_set_status(ui,job->error,true);
		return;
	}
	uefi_dxe_format_result(&job->result,outcome,sizeof(outcome));
	snprintf(text,sizeof(text),_("Loaded %s: %s"),job->config.path,outcome);
	uefi_dxe_set_status(ui,text,false);
}

static void uefi_dxe_apply_unload(uefi_dxe_ui*ui,const uefi_dxe_job*job){
	char text[UEFI_DXE_LINE_MAX];
	if(job->rc<0){
		uefi_dxe_set_status(ui,job->error,true);
		return;
	}
	snprintf(text,sizeof(text),_("Runtime %llu unloaded"),
		(unsigned long long)job->config.runtime);
	uefi_dxe_set_status(ui,text,false);
}

static void uefi_dxe_sync_busy(uefi_dxe_ui*ui){
	if(!ui->load_button)return;
	if(ui->load_job)lv_obj_add_state(ui->load_button,LV_STATE_DISABLED);
	else lv_obj_remove_state(ui->load_button,LV_STATE_DISABLED);
}

static void uefi_dxe_jobs_poll(lv_timer_t*timer){
	uefi_dxe_ui*ui=lv_timer_get_user_data(timer);
	uefi_dxe_job*job;
	bool done=false;
	if(ui->shell_pid>0&&waitpid(ui->shell_pid,NULL,WNOHANG)==ui->shell_pid)ui->shell_pid=0;
	if((job=uefi_dxe_job_take(&ui->load_job))){
		uefi_dxe_apply_load(ui,job);
		uefi_dxe_job_free(job);
		done=true;
	}
	if((job=uefi_dxe_job_take(&ui->unload_job))){
		uefi_dxe_apply_unload(ui,job);
		uefi_dxe_job_free(job);
		done=true;
	}
	if(done)uefi_dxe_reload(ui,false);
	uefi_dxe_sync_busy(ui);
	/* Only a worker or the shell child is looked for; without one the timer rests. */
	if(!ui->load_job&&!ui->unload_job&&ui->shell_pid<=0)lv_timer_pause(timer);
}

static int uefi_dxe_job_start(uefi_dxe_ui*ui,const uefi_dxe_config*config,bool unload){
	pthread_t thread;
	uefi_dxe_job*job;
	int created;
	/* Without a reaper a job could never report, so allocate none. */
	if(!ui->jobs){errno=ENOMEM;return -1;}
	if(!(job=calloc(1,sizeof(*job))))return -1;
#ifdef UEFI_DXE_LOAD_TEST
	test_job_allocations++;
#endif
	job->config=*config;
	job->unload=unload;
	if(pthread_mutex_init(&job->lock,NULL)){
		free(job);
		return -1;
	}
	created=pthread_create(&thread,NULL,uefi_dxe_job_thread,job);
	if(created){
		pthread_mutex_destroy(&job->lock);
		free(job);
		errno=created;
		return -1;
	}
	pthread_detach(thread);
	if(unload)ui->unload_job=job;
	else ui->load_job=job;
	lv_timer_resume(ui->jobs);
	uefi_dxe_sync_busy(ui);
	return 0;
}

static void uefi_dxe_confirm(lv_event_t*event){
	uefi_dxe_ui*ui=lv_event_get_user_data(event);
	bool unload=ui->dialog_unload;
	uefi_dxe_dialog_close(ui);
	if(unload){
		if(ui->unload_job){
			uefi_dxe_set_status(ui,_("An unload is already running"),true);
			return;
		}
		uefi_dxe_report_unload_pending(ui,&ui->pending);
		if(uefi_dxe_job_start(ui,&ui->pending,true)<0)
			uefi_dxe_set_status(ui,strerror(errno),true);
		else if(ui->load_job)ui->load_job->quiet=true;
		return;
	}
	if(ui->load_job){
		uefi_dxe_set_status(ui,_("A load is already running"),true);
		return;
	}
	uefi_dxe_report_load_pending(ui,&ui->pending);
	if(uefi_dxe_job_start(ui,&ui->pending,false)<0)
		uefi_dxe_set_status(ui,strerror(errno),true);
}

static void uefi_dxe_load_clicked(lv_event_t*event){
	uefi_dxe_ui*ui=lv_event_get_user_data(event);
	char error[UEFI_DXE_ERROR_MAX]="";
	char text[UEFI_DXE_TEXT_MAX];
	lv_obj_t*button;
	if(ui->dialog)return;
	if(uefi_dxe_collect(ui,&ui->pending,error,sizeof(error))<0){
		uefi_dxe_set_status(ui,error,true);
		return;
	}
	snprintf(text,sizeof(text),_("Load UEFI Driver (DXE) '%s'?"),ui->pending.path);
	if(!uefi_dxe_dialog_open(ui,_("Load DXE"),text))return;
	ui->dialog_error=aux_m3_text(ui->dialog,AUX_M3_TEXT_BODY_SMALL,
		_("The image runs isolated in the selected EFI runtime."));
	button=aux_m3_dialog_action(ui->dialog,_("Cancel"));
	lv_obj_add_event_cb(button,uefi_dxe_dialog_cancel,LV_EVENT_CLICKED,ui);
	button=aux_m3_dialog_action(ui->dialog,_("Load"));
	lv_obj_add_event_cb(button,uefi_dxe_confirm,LV_EVENT_CLICKED,ui);
}

static void uefi_dxe_unload_clicked(lv_event_t*event){
	uefi_dxe_ui*ui=lv_event_get_user_data(event);
	uint64_t id=UEFI_DXE_DEFAULT_RUNTIME,generation=0;
	char text[UEFI_DXE_LINE_MAX];
	lv_obj_t*button;
	if(ui->dialog)return;
	if(ui->selected<ui->count){
		id=ui->runtimes[ui->selected].id;
		generation=ui->runtimes[ui->selected].generation;
	}
	uefi_dxe_config_init(&ui->pending);
	ui->pending.runtime=id,ui->pending.generation=generation;
	snprintf(text,sizeof(text),_("Unload runtime %llu?"),(unsigned long long)id);
	if(!uefi_dxe_dialog_open(ui,_("Unload"),text))return;
	ui->dialog_unload=true;
	ui->dialog_error=aux_m3_text(ui->dialog,AUX_M3_TEXT_BODY_SMALL,
		_("Every EFI application in it stops; an idle runtime is released."));
	button=aux_m3_dialog_action(ui->dialog,_("Cancel"));
	lv_obj_add_event_cb(button,uefi_dxe_dialog_cancel,LV_EVENT_CLICKED,ui);
	button=aux_m3_dialog_action(ui->dialog,_("Unload"));
	lv_obj_add_event_cb(button,uefi_dxe_confirm,LV_EVENT_CLICKED,ui);
}

void uefi_dxe_ui_init(uefi_dxe_ui*ui){
	memset(ui,0,sizeof(*ui));
	ui->bus=-1;
	ui->selected=UEFI_DXE_SELECTED_NONE;
	uefi_dxe_config_init(&ui->pending);
}

void uefi_dxe_ui_destroy(uefi_dxe_ui*ui){
	if(!ui)return;
	if(ui->chooser)gui_file_chooser_cancel(ui->chooser);
	ui->chooser=NULL;
	if(ui->jobs)lv_timer_delete(ui->jobs);
	ui->jobs=NULL;
	uefi_dxe_job_abandon(&ui->load_job);
	uefi_dxe_job_abandon(&ui->unload_job);
	uefi_dxe_dialog_close(ui);
	uefi_dxe_clear_rows(ui);
	/* The window owns the widgets; a second destroy must not touch them. */
	ui->screen=NULL,ui->status=NULL,ui->list=NULL,ui->path=NULL,ui->browse_button=NULL;
	ui->load_button=NULL;
	if(ui->bus>=0)ipcbus_destroy(ui->bus);
	ui->bus=-1;
}

/*
 * The host rebuilds in place on a theme or language change: it cleans the
 * screen and calls this again, so every screen-owned pointer is stale on
 * entry. The bus and the job reaper outlive the screen, so they are made
 * once and reused, and a job in flight keeps reporting into the new widgets.
 */
void uefi_dxe_ui_build(lv_obj_t*screen,void*opaque){
	uefi_dxe_ui*ui=opaque;
	lv_obj_t*bar,*page,*footer,*button,*field;
	ui->screen=screen;
	ui->status=NULL,ui->list=NULL,ui->path=NULL,ui->browse_button=NULL,ui->load_button=NULL;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,NULL,ui->title);
	button=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	(void)aux_lv_set_accessible_name(button,_("Refresh"));
	lv_obj_add_event_cb(button,uefi_dxe_refresh_clicked,LV_EVENT_CLICKED,ui);
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	lv_obj_t *section, *card;

	ui->status = aux_m3_text(screen, AUX_M3_TEXT_BODY_SMALL, "");
	aux_m3_text_set_variant(ui->status);
	lv_obj_set_width(ui->status, LV_PCT(100));
	lv_obj_set_style_bg_color(ui->status, scheme->surface_container_low, 0);
	lv_obj_set_style_bg_opa(ui->status, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(ui->status, scheme->outline_variant, 0);
	lv_obj_set_style_border_width(ui->status, aux_m3_dp(1), 0);
	lv_obj_set_style_border_side(ui->status, LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_pad_hor(ui->status, aux_m3_dp(16), 0);
	lv_obj_set_style_pad_ver(ui->status, aux_m3_dp(8), 0);
	page = aux_m3_page(screen);
	lv_obj_set_flex_grow(page, 1);
	lv_obj_set_style_pad_bottom(page, aux_m3_dp(16), 0);
	section = aux_m3_section(page, _("Runtime"));
	lv_obj_set_style_pad_left(section, 0, 0);
	ui->list = aux_m3_list(page);
	lv_obj_set_width(ui->list, LV_PCT(100));
	section = aux_m3_section(page, _("EFI image"));
	lv_obj_set_style_pad_left(section, 0, 0);
	card = aux_m3_card(page, AUX_M3_CARD_FILLED);
	lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(card, aux_m3_dp(14), 0);
	lv_obj_set_style_pad_row(card, aux_m3_dp(12), 0);
	field = aux_m3_text_field(card, _("Image path"), "/efi/app.efi");
	ui->path = aux_m3_text_field_input(field);
	lv_obj_set_width(ui->path, LV_PCT(100));
	if (ui->initial_path[0])
		lv_textarea_set_text(ui->path, ui->initial_path);
	(void)aux_lv_set_accessible_name(ui->path, _("EFI image"));
	{
		lv_obj_t *actions = lv_obj_create(card);

		lv_obj_remove_style_all(actions);
		lv_obj_set_size(actions, LV_PCT(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(actions, LV_FLEX_FLOW_ROW_WRAP);
		lv_obj_set_style_pad_gap(actions, aux_m3_dp(8), 0);
		button = aux_m3_button(actions, AUX_M3_BUTTON_OUTLINED, _("Browse"), NULL);
		lv_obj_add_event_cb(button, uefi_dxe_browse_clicked, LV_EVENT_CLICKED, ui);
		ui->browse_button = button;
		button = aux_m3_button(actions, AUX_M3_BUTTON_OUTLINED, _("UEFI Shell"), NULL);
		lv_obj_add_event_cb(button, uefi_dxe_shell_clicked, LV_EVENT_CLICKED, ui);
	}
	{
		lv_obj_t *hint = aux_m3_text(card, AUX_M3_TEXT_BODY_SMALL,
					     _("Choose an EFI image or open the UEFI Shell."));

		aux_m3_text_set_variant(hint);
		lv_obj_set_width(hint, LV_PCT(100));
	}
	footer = lv_obj_create(screen);
	lv_obj_remove_style_all(footer);
	lv_obj_set_size(footer, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(footer, scheme->surface_container_low, 0);
	lv_obj_set_style_bg_opa(footer, LV_OPA_COVER, 0);
	lv_obj_set_style_border_color(footer, scheme->outline_variant, 0);
	lv_obj_set_style_border_width(footer, aux_m3_dp(1), 0);
	lv_obj_set_style_border_side(footer, LV_BORDER_SIDE_TOP, 0);
	lv_obj_set_style_pad_hor(footer, aux_m3_dp(16), 0);
	lv_obj_set_style_pad_ver(footer, aux_m3_dp(10), 0);
	lv_obj_set_style_pad_column(footer, aux_m3_dp(8), 0);
	lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(footer, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
			      LV_FLEX_ALIGN_CENTER);
	button=aux_m3_button(footer,AUX_M3_BUTTON_OUTLINED,_("Unload"),NULL);
	lv_obj_add_event_cb(button,uefi_dxe_unload_clicked,LV_EVENT_CLICKED,ui);
	button=aux_m3_button(footer,AUX_M3_BUTTON_FILLED,_("Load"),NULL);
	lv_obj_add_event_cb(button,uefi_dxe_load_clicked,LV_EVENT_CLICKED,ui);
	ui->load_button=button;
	if(ui->bus<0)ui->bus=ipcbus_create();
	if(!ui->jobs)ui->jobs=lv_timer_create(uefi_dxe_jobs_poll,100,ui);
	uefi_dxe_reload(ui,true);
	/* Without a reaper no job can start, so say why instead of looking idle. */
	if(!ui->jobs)uefi_dxe_set_status(ui,strerror(ENOMEM),true);
	else if(ui->load_job)uefi_dxe_report_load_pending(ui,&ui->load_job->config);
	else if(ui->unload_job)
		uefi_dxe_report_unload_pending(ui,&ui->unload_job->config);
	uefi_dxe_sync_busy(ui);
}

int uefi_dxe_ui_event(const struct window_event*event,void*opaque){
	uefi_dxe_ui*ui=opaque;
	if(event&&event->type==WINDOW_EVENT_KEYBOARD_KEY&&
	   event->input.input_type==EV_KEY&&event->input.input_code==KEY_ESC&&
	   event->input.input_value==1){
		if(ui&&ui->dialog){uefi_dxe_dialog_close(ui);return AUX_LV_APP_EVENT_NONE;}
		return AUX_LV_APP_EVENT_QUIT;
	}
	return AUX_LV_APP_EVENT_NONE;
}
