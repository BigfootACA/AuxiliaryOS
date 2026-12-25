/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include"model.h"
#include<gui/file-chooser.h>
#include<gui/i18n.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/un.h>
#include<unistd.h>

typedef enum confmgr_dialog_kind{
	CONFMGR_DIALOG_NONE,
	CONFMGR_DIALOG_MENU,
	CONFMGR_DIALOG_LOAD,
	CONFMGR_DIALOG_FLUSH,
	CONFMGR_DIALOG_EDIT,
	CONFMGR_DIALOG_ADD,
	CONFMGR_DIALOG_DELETE,
	CONFMGR_DIALOG_SAVE,
	CONFMGR_DIALOG_IMPORT,
	CONFMGR_DIALOG_INSPECT,
}confmgr_dialog_kind;

typedef struct confmgr_ui_state{
	confmgr_model model;
	lv_obj_t*screen;
	lv_obj_t*list;
	lv_obj_t*search;
	lv_obj_t*dialog;
	lv_obj_t*dialog_help;
	lv_obj_t*dialog_name;
	lv_obj_t*dialog_value;
	lv_obj_t*dialog_type;
	lv_timer_t*poll_timer;
	gui_file_chooser_call*chooser;
	int chooser_fd;
	int chooser_dirfd;
	char current_dir[CONF_PATH_MAX];
	char selected[CONF_PATH_MAX];
	char socket_path[UNIX_PATH_MAX];
	char status[192];
	char dialog_path[CONF_PATH_MAX];
	char dialog_parent[CONF_PATH_MAX];
	char file_path[GUI_FILE_CHOOSER_PATH_MAX];
	char chooser_name[CONFMGR_FILE_NAME_MAX];
	confmgr_kind dialog_value_kind;
	confmgr_dialog_kind dialog_kind;
	int bus;
	uint32_t window_id;
	unsigned output;
	bool focused;
	bool ime_visible;
	bool render_pending;
	bool dirty;
}confmgr_ui_state;

#define CONFMGR_STORE "/data/auxiliaryos/config.json"

static confmgr_ui_state confmgr;

static bool test_logging;
static unsigned test_revision;
static bool test_refresh_pending;
static bool test_refresh_registered;
static uint64_t test_frame;

static bool confmgr_editing_enabled(void){return false;}

static void test_render(void);
static void test_notify_error(const char*operation,int error);

static void test_notify(const char*event){
	if(!test_logging)return;
	fprintf(stderr,"confmgr-test: %s\n",event);
	fflush(stderr);
}

static void test_notify_path(const char*event,const char*path){
	if(!test_logging)return;
	fprintf(stderr,"confmgr-test: %s path=%s\n",event,path?path:"");
	fflush(stderr);
}

static void test_render(void){
	if(!test_logging)return;
	test_revision++;
	test_refresh_pending=true;
	if(confmgr.screen)lv_obj_invalidate(confmgr.screen);
	if(test_frame)fprintf(stderr,"confmgr-test: render revision=%u frame=%llu\n",
		test_revision,(unsigned long long)test_frame);
	else fprintf(stderr,"confmgr-test: render revision=%u frame=unavailable\n",
		test_revision);
	fflush(stderr);
}

static void test_refresh_ready(lv_event_t*event){
	(void)event;
	if(!test_logging||!test_refresh_pending)return;
	test_refresh_pending=false;
	fprintf(stderr,"confmgr-test: drawn revision=%u\n",test_revision);
	fflush(stderr);
}

void confmgr_presented(uint64_t frame,void*opaque){
	(void)opaque;
	if(!test_logging)return;
	test_frame=frame;
	fprintf(stderr,"confmgr-test: presented revision=%u frame=%llu\n",
		test_revision,(unsigned long long)frame);
	fflush(stderr);
}

static size_t test_text_length(const lv_obj_t*object){
	const char*text;
	if(!object)return 0;
	text=lv_textarea_get_text((lv_obj_t*)object);
	return text?strlen(text):0;
}

static void test_state(void){
	lv_group_t*group=lv_group_get_default();
	int type=-1;
	if(!test_logging)return;
	if(confmgr.dialog_type)type=lv_dropdown_get_selected(confmgr.dialog_type);
	fprintf(stderr,"confmgr-test: state dialog=%d search_len=%zu rows=%zu "
		"selected_len=%zu name_len=%zu value_len=%zu type=%d status_len=%zu "
		"search_focused=%d secret_error=%d\n",
		(int)confmgr.dialog_kind,confmgr.search?strlen(lv_textarea_get_text(confmgr.search)):0U,
		confmgr.model.row_count,strlen(confmgr.selected),test_text_length(confmgr.dialog_name),
		test_text_length(confmgr.dialog_value),type,strlen(confmgr.status),
		confmgr.search&&group&&lv_group_get_focused(group)==confmgr.search,
		confmgr.model.secret_error);
	test_notify_path("state status",confmgr.status);
	test_notify_path("state selected",confmgr.selected);
	fflush(stderr);
}

static void render_async(void*opaque);
static void poll_bus(lv_timer_t*timer);
static void changed(int bus,int sub,const ipcbus_message*message,void*userdata);
static void save_open(void);
static void import_open(void);
static void file_open(bool load);
static void add_open(void);
static void delete_open(void);
static void menu_open(void);
static void load_chooser_done(void*opaque,int error,const gui_file_chooser_result*result);
static void save_chooser_done(void*opaque,int error,const gui_file_chooser_result*result);

static void chooser_cancel(void){
	gui_file_chooser_call*call=confmgr.chooser;
	if(!call)return;
	confmgr.chooser=NULL;
	(void)gui_file_chooser_cancel(call);
}

static void file_close(void){
	if(confmgr.chooser_fd>=0)close(confmgr.chooser_fd);
	confmgr.chooser_fd=-1;
	if(confmgr.chooser_dirfd>=0)close(confmgr.chooser_dirfd);
	confmgr.chooser_dirfd=-1;
	confmgr.chooser_name[0]=0;
	confmgr.file_path[0]=0;
}

static void schedule_render(void){
	if(confmgr.render_pending)return;
	confmgr.render_pending=true;
	lv_async_call(render_async,NULL);
}

static void set_status(const char*operation,int error){
	if(!operation)confmgr.status[0]=0;
	else if(error)snprintf(confmgr.status,sizeof(confmgr.status),"%s: %s",operation,strerror(error));
	else snprintf(confmgr.status,sizeof(confmgr.status),"%s",operation);
}

static void copy_text(char*to,size_t size,const char*from){
	if(size)snprintf(to,size,"%s",from);
}

static int connect_bus(void){
	int bus;
	if(confmgr.bus>=0)return 0;
	if((bus=ipcbus_create())<0){
		set_status(_("Configuration service unavailable"),errno);
		return -1;
	}
	confmgr.bus=bus;
	if(conf_watch(bus,CONF_NAMESPACE_SYSTEM,changed,&confmgr)<0&&!confmgr.status[0])
		set_status(_("Live updates unavailable"),errno);
	return 0;
}

static void disconnect_bus(void){
	if(confmgr.bus>=0)(void)ipcbus_destroy(confmgr.bus);
	confmgr.bus=-1;
}

static const char*node_icon(confmgr_kind kind){
	switch(kind){
	case CONFMGR_DIRECTORY:return LV_SYMBOL_DIRECTORY;
	case CONFMGR_LIST:return LV_SYMBOL_LIST;
	case CONFMGR_SECRET:return LV_SYMBOL_EYE_CLOSE;
	case CONFMGR_BOOL:return LV_SYMBOL_OK;
	case CONFMGR_INVALID:return LV_SYMBOL_WARNING;
	default:return LV_SYMBOL_FILE;
	}
}

static void sync_ime(void){
	lv_obj_t*focus=lv_group_get_focused(lv_group_get_default());
	bool text=confmgr.dialog_value||confmgr.dialog_name||(confmgr.search&&focus==confmgr.search);
	bool requested=confmgr.focused&&confmgr.window_id!=WINDOW_UAPI_ID_AUTO&&text;
	if(requested==confmgr.ime_visible)return;
	if(requested)(void)gui_wm_client_ime_show(confmgr.socket_path,confmgr.window_id);
	else (void)gui_wm_client_ime_hide(confmgr.socket_path,confmgr.window_id);
	confmgr.ime_visible=requested;
}

static void focus_changed(lv_event_t*event){
	lv_obj_t*target=lv_event_get_target(event);
	if(test_logging&&target==confmgr.search)
		test_notify(lv_event_get_code(event)==LV_EVENT_FOCUSED?
			"search focused":"search unfocused");
	sync_ime();
}

static void dialog_close(void){
	chooser_cancel();
	file_close();
	if(!confmgr.dialog)return;
	aux_m3_dialog_close(confmgr.dialog);
	confmgr.dialog=NULL;
	confmgr.dialog_help=NULL;
	confmgr.dialog_name=NULL;
	confmgr.dialog_value=NULL;
	confmgr.dialog_type=NULL;
	confmgr.dialog_kind=CONFMGR_DIALOG_NONE;
	confmgr.dialog_value_kind=CONFMGR_INVALID;
	sync_ime();
	test_notify("dialog closed");
	test_render();
	if(confmgr.dirty&&confmgr.screen)schedule_render();
}

static void dialog_close_clicked(lv_event_t*event){
	(void)event;
	dialog_close();
}

static void dialog_help_text(const char*text){
	if(confmgr.dialog_help)lv_label_set_text(confmgr.dialog_help,text);
}

static void dialog_help_error(const char*operation,int error){
	char text[192];
	snprintf(text,sizeof(text),"%s: %s",operation,strerror(error));
	dialog_help_text(text);
	test_notify_error(operation,error);
}

static void test_notify_error(const char*operation,int error){
	if(!test_logging)return;
	fprintf(stderr,"confmgr-test: dialog error operation=%s errno=%d\n",operation,error);
	fflush(stderr);
	test_render();
}

static lv_obj_t*dialog_content(void){
	return confmgr.dialog?lv_msgbox_get_content(confmgr.dialog):NULL;
}

static void dialog_apply_search(void){
	const char*text=lv_textarea_get_text(confmgr.search);
	if(confmgr_model_search(&confmgr.model,text)<0)set_status(_("Search failed"),errno);
	else set_status(NULL,0);
	schedule_render();
}

static void search_ready(lv_event_t*event){
	(void)event;
	dialog_apply_search();
	test_notify("search applied");
}

static void refresh_clicked(lv_event_t*event){
	int error=0;
	(void)event;
	if(connect_bus()<0){schedule_render();return;}
	if(confmgr_model_load(&confmgr.model,confmgr.bus)<0){
		error=errno;set_status(_("Refresh failed"),error);
	}else set_status(NULL,0);
	if(test_logging){
		fprintf(stderr,"confmgr-test: refresh error=%d rows=%zu\n",error,confmgr.model.row_count);
		fflush(stderr);
	}
	schedule_render();
}

static void row_clicked(lv_event_t*event);

static void confmgr_go_dir(const char *path)
{
	if (!path || !path[0])
		path = "/";
	copy_text(confmgr.current_dir, sizeof(confmgr.current_dir), path);
	confmgr.selected[0] = 0;
	schedule_render();
}

static void confmgr_go_up(void)
{
	char parent[CONF_PATH_MAX];

	if (!confmgr.current_dir[0] || !strcmp(confmgr.current_dir, "/"))
		return;
	if (confmgr_parent_path(parent, sizeof(parent), confmgr.current_dir) < 0 || !parent[0])
		copy_text(parent, sizeof(parent), "/");
	confmgr_go_dir(parent);
}

static void confmgr_nav_up_clicked(lv_event_t *event)
{
	(void)event;
	confmgr_go_up();
}

static void confmgr_crumb_free(lv_event_t *event)
{
	free(lv_event_get_user_data(event));
}

static void confmgr_crumb_clicked(lv_event_t *event)
{
	const char *path = lv_event_get_user_data(event);

	if (path)
		confmgr_go_dir(path);
}

static void draw_breadcrumbs(lv_obj_t *page)
{
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	const char *dir = confmgr.current_dir[0] ? confmgr.current_dir : "/";
	lv_obj_t *bar = lv_obj_create(page);
	lv_obj_t *btn;
	char prefix[CONF_PATH_MAX] = "";
	const char *p;

	lv_obj_remove_style_all(bar);
	lv_obj_set_size(bar, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(bar, aux_m3_dp(4), 0);
	lv_obj_set_style_pad_ver(bar, aux_m3_dp(4), 0);
	lv_obj_set_scroll_dir(bar, LV_DIR_HOR);
	lv_obj_set_scrollbar_mode(bar, LV_SCROLLBAR_MODE_OFF);

	btn = aux_m3_button(bar, !strcmp(dir, "/") ? AUX_M3_BUTTON_TONAL : AUX_M3_BUTTON_TEXT,
			    LV_SYMBOL_HOME, "/");
	lv_obj_set_height(btn, aux_m3_dp(34));
	{
		char *target = strdup("/");

		if (target) {
			lv_obj_add_event_cb(btn, confmgr_crumb_clicked, LV_EVENT_CLICKED, target);
			lv_obj_add_event_cb(btn, confmgr_crumb_free, LV_EVENT_DELETE, target);
		}
	}
	p = dir;
	while (*p == '/')
		p++;
	while (*p) {
		const char *slash = strchr(p, '/');
		size_t len = slash ? (size_t)(slash - p) : strlen(p);
		char seg[128];
		bool last = !slash || !slash[1];
		lv_obj_t *sep;

		if (len >= sizeof(seg))
			len = sizeof(seg) - 1U;
		memcpy(seg, p, len);
		seg[len] = 0;
		strlcat(prefix, "/", sizeof(prefix));
		strlcat(prefix, seg, sizeof(prefix));

		sep = aux_m3_text(bar, AUX_M3_TEXT_BODY_SMALL, LV_SYMBOL_RIGHT);
		if (scheme)
			lv_obj_set_style_text_color(sep, scheme->on_surface_variant, 0);

		btn = aux_m3_button(bar, last ? AUX_M3_BUTTON_TONAL : AUX_M3_BUTTON_TEXT, NULL, seg);
		lv_obj_set_height(btn, aux_m3_dp(34));
		{
			char *target = strdup(prefix);

			if (target) {
				lv_obj_add_event_cb(btn, confmgr_crumb_clicked, LV_EVENT_CLICKED, target);
				lv_obj_add_event_cb(btn, confmgr_crumb_free, LV_EVENT_DELETE, target);
			}
		}
		if (!slash)
			break;
		p = slash + 1;
		while (*p == '/')
			p++;
	}
}

static lv_obj_t *add_row(lv_obj_t *list, confmgr_node *node, bool searching)
{
	char value[160], supporting[256];
	lv_obj_t *item, *trailing, *control;

	(void)confmgr_node_text(node, value, sizeof(value));
	if (node->kind == CONFMGR_DIRECTORY)
		snprintf(supporting, sizeof(supporting), "%s · %s",
			 _(node->unavailable ? "Unavailable" : "Folder"), value);
	else if (node->secret)
		snprintf(supporting, sizeof(supporting), "%s · %s", _("Secret"), _("Masked"));
	else if (searching && node->path)
		snprintf(supporting, sizeof(supporting), "%s · %s", node->path, value);
	else
		snprintf(supporting, sizeof(supporting), "%s · %s",
			 _(confmgr_kind_name(node->kind)), value);
	item = aux_m3_list_item(list, node_icon(node->kind), node->name, supporting);
	lv_obj_set_user_data(item, node);
	lv_obj_add_event_cb(item, row_clicked, LV_EVENT_CLICKED, NULL);
	aux_m3_list_item_set_selected(item, !strcmp(confmgr.selected, node->path));
	trailing = aux_m3_list_item_trailing(item);
	if (node->kind == CONFMGR_DIRECTORY) {
		control = aux_m3_text(trailing, AUX_M3_TEXT_BODY, LV_SYMBOL_RIGHT);
		aux_m3_text_set_variant(control);
	} else if (node->kind == CONFMGR_BOOL && confmgr_editing_enabled() &&
		   confmgr_node_editable(node)) {
		bool checked = false;

		(void)ipcbus_value_as_bool(node->value, &checked);
		control = lv_switch_create(trailing);
		lv_obj_remove_flag(control, LV_OBJ_FLAG_CLICKABLE);
		if (checked)
			lv_obj_add_state(control, LV_STATE_CHECKED);
	} else if (node->secret) {
		control = aux_m3_text(trailing, AUX_M3_TEXT_BODY, LV_SYMBOL_EYE_CLOSE);
		aux_m3_text_set_variant(control);
	} else if (confmgr_editing_enabled() && confmgr_node_editable(node)) {
		control = aux_m3_text(trailing, AUX_M3_TEXT_BODY, LV_SYMBOL_RIGHT);
		aux_m3_text_set_variant(control);
	}
	if (node->unavailable)
		lv_obj_set_style_text_color(item, aux_m3_scheme_current()->error, 0);
	return item;
}

static void draw_rows(lv_obj_t *page)
{
	confmgr.list = aux_m3_list(page);
	if (confmgr.model.search[0]) {
		if (!confmgr.model.row_count) {
			lv_obj_t *text = aux_m3_text(confmgr.list, AUX_M3_TEXT_BODY,
						     _("No matching keys"));

			aux_m3_text_set_variant(text);
			lv_obj_set_style_pad_all(text, aux_m3_dp(24), 0);
			return;
		}
		for (size_t i = 0; i < confmgr.model.row_count; i++)
			add_row(confmgr.list, confmgr.model.rows[i], true);
		return;
	}
	confmgr_node *dir = confmgr_model_node(
		&confmgr.model, confmgr.current_dir[0] ? confmgr.current_dir : "/"
	);
	if (!dir || dir->kind != CONFMGR_DIRECTORY) {
		copy_text(confmgr.current_dir, sizeof(confmgr.current_dir), "/");
		dir = confmgr.model.root;
	}
	if (!dir || !dir->count) {
		lv_obj_t *text = aux_m3_text(confmgr.list, AUX_M3_TEXT_BODY,
					     _("Empty folder"));

		aux_m3_text_set_variant(text);
		lv_obj_set_style_pad_all(text, aux_m3_dp(24), 0);
		return;
	}
	/* Show folders first, then leaf keys, like File Manager. */
	for (size_t i = 0; i < dir->count; i++)
		if (dir->children[i]->kind == CONFMGR_DIRECTORY)
			add_row(confmgr.list, dir->children[i], false);
	for (size_t i = 0; i < dir->count; i++)
		if (dir->children[i]->kind != CONFMGR_DIRECTORY)
			add_row(confmgr.list, dir->children[i], false);
}

static void action_add(lv_event_t*event){
	(void)event;
	add_open();
}

static void action_menu(lv_event_t*event){
	(void)event;
	menu_open();
}

static void page_begin(lv_obj_t*screen){
	bool can_up = confmgr.current_dir[0] && strcmp(confmgr.current_dir, "/") != 0;
	confmgr.screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	lv_obj_t *bar = aux_m3_app_bar(screen, can_up ? LV_SYMBOL_LEFT : NULL,
				       _("Configuration"));
	if (can_up) {
		lv_obj_t *nav = aux_m3_app_bar_navigation(bar);

		if (nav)
			lv_obj_add_event_cb(nav, confmgr_nav_up_clicked,
					    LV_EVENT_CLICKED, NULL);
	}
	lv_obj_t *action = aux_m3_app_bar_action(bar, LV_SYMBOL_REFRESH, NULL);

	(void)aux_lv_set_accessible_name(action, _("Refresh"));
	lv_obj_add_event_cb(action, refresh_clicked, LV_EVENT_CLICKED, NULL);
	if (confmgr_editing_enabled()) {
		action = aux_m3_app_bar_action(bar, LV_SYMBOL_PLUS, NULL);
		(void)aux_lv_set_accessible_name(action, _("Add key"));
		lv_obj_add_event_cb(action, action_add, LV_EVENT_CLICKED, NULL);
	}
	action = aux_m3_app_bar_action(bar, LV_SYMBOL_LIST, NULL);
	(void)aux_lv_set_accessible_name(action, _("More actions"));
	lv_obj_add_event_cb(action, action_menu, LV_EVENT_CLICKED, NULL);
	lv_obj_t*page=aux_m3_page(screen);
	lv_obj_set_style_pad_top(page,aux_m3_dp(8),0);
	if(confmgr.model.secret_error){
		char text[192];
		const aux_m3_scheme*scheme=aux_m3_scheme_current();
		lv_obj_t*card=aux_m3_card(page,AUX_M3_CARD_FILLED);
		lv_obj_set_style_bg_color(card,scheme->error_container,0);
		lv_obj_set_style_text_color(card,scheme->on_error_container,0);
		lv_obj_add_event_cb(card,refresh_clicked,LV_EVENT_CLICKED,NULL);
		snprintf(text,sizeof(text),"%s: %s",_("Secret list unavailable"),
			strerror(confmgr.model.secret_error));
		lv_obj_t*notice=aux_m3_text(card,AUX_M3_TEXT_BODY_SMALL,text);
		lv_obj_set_width(notice,LV_PCT(100));
	}
	if(confmgr.status[0]){
		const aux_m3_scheme*scheme=aux_m3_scheme_current();
		lv_obj_t*card=aux_m3_card(page,AUX_M3_CARD_FILLED);
		lv_obj_t*text;
		lv_obj_set_style_bg_color(card,scheme->error_container,0);
		lv_obj_set_style_text_color(card,scheme->on_error_container,0);
		lv_obj_add_event_cb(card,refresh_clicked,LV_EVENT_CLICKED,NULL);
		text=aux_m3_text(card,AUX_M3_TEXT_BODY_SMALL,confmgr.status);
		lv_obj_set_width(text,LV_PCT(100));
	}
	{
		const aux_m3_scheme *scheme = aux_m3_scheme_current();
		lv_obj_t *pill = lv_obj_create(page), *icon;

		lv_obj_set_size(pill, LV_PCT(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
				      LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_bg_color(pill, scheme->surface_container_high, 0);
		lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
		lv_obj_set_style_border_width(pill, 0, 0);
		lv_obj_set_style_pad_hor(pill, aux_m3_dp(16), 0);
		lv_obj_set_style_pad_ver(pill, aux_m3_dp(2), 0);
		lv_obj_set_style_pad_column(pill, aux_m3_dp(10), 0);
		lv_obj_remove_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
		lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
		icon = aux_m3_text(pill, AUX_M3_TEXT_BODY, "\xEF\x80\x82");
		aux_m3_text_set_variant(icon);
		confmgr.search = lv_textarea_create(pill);
		lv_textarea_set_one_line(confmgr.search, true);
		lv_textarea_set_placeholder_text(confmgr.search, _("Path or value, then Enter"));
		lv_textarea_set_text(confmgr.search, confmgr.model.search);
		lv_obj_set_flex_grow(confmgr.search, 1);
		lv_obj_set_style_bg_opa(confmgr.search, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(confmgr.search, 0, 0);
		lv_obj_set_style_border_width(confmgr.search, 0, LV_STATE_FOCUSED);
		lv_obj_set_style_outline_width(confmgr.search, 0, LV_STATE_FOCUSED);
		lv_obj_set_style_outline_width(confmgr.search, 0, LV_STATE_FOCUS_KEY);
		lv_obj_set_style_pad_hor(confmgr.search, 0, 0);
		lv_obj_set_style_pad_ver(confmgr.search, aux_m3_dp(8), 0);
		(void)aux_lv_set_accessible_name(confmgr.search, _("Search"));
	}
	lv_obj_add_event_cb(confmgr.search, search_ready, LV_EVENT_READY, NULL);
	lv_obj_add_event_cb(confmgr.search, focus_changed, LV_EVENT_FOCUSED, NULL);
	lv_obj_add_event_cb(confmgr.search, focus_changed, LV_EVENT_DEFOCUSED, NULL);
	if (!confmgr.model.search[0])
		draw_breadcrumbs(page);
	draw_rows(page);
}

static void render_async(void*opaque){
	lv_group_t*group=lv_group_get_default();
	bool search_focused=confmgr.search&&group&&
		lv_group_get_focused(group)==confmgr.search;
	int32_t scroll=0;
	(void)opaque;
	confmgr.render_pending=false;
	if(!confmgr.screen||confmgr.dialog)return;
	if(confmgr.dirty){
		confmgr.dirty=false;
		if(confmgr.bus<0)set_status(_("Configuration service unavailable"),0);
		else if(confmgr_model_load(&confmgr.model,confmgr.bus)<0)
			set_status(_("Refresh failed"),errno);
		else test_notify("live refresh");
	}
	if(confmgr.selected[0]&&!confmgr_model_node(&confmgr.model,confmgr.selected)){
		confmgr.selected[0]=0;
		errno=0;
	}
	if(confmgr.list)scroll=lv_obj_get_scroll_y(confmgr.list);
	lv_obj_clean(confmgr.screen);
	page_begin(confmgr.screen);
	if(search_focused)lv_group_focus_obj(confmgr.search);
	if(scroll>0){
		lv_obj_update_layout(confmgr.screen);
		lv_obj_scroll_to_y(confmgr.list,scroll,LV_ANIM_OFF);
	}
	sync_ime();
	test_render();
}

static void edit_save(lv_event_t*event){
	char text[32];
	const char*value;
	confmgr_kind kind=confmgr.dialog_value_kind;
	(void)event;
	if(kind==CONFMGR_BOOL){
		bool checked=lv_dropdown_get_selected(confmgr.dialog_value)==0;
		snprintf(text,sizeof(text),"%s",checked?"true":"false");
		value=text;
	}else value=lv_textarea_get_text(confmgr.dialog_value);
	if(connect_bus()<0){
		dialog_help_error(_("Save failed"),errno);
		return;
	}
	if(confmgr_model_set_value(&confmgr.model,confmgr.bus,confmgr.dialog_path,kind,value)<0){
		dialog_help_error(_("Invalid value"),errno);
		return;
	}
	test_notify_path("edit saved",confmgr.dialog_path);
	dialog_close();
	set_status(NULL,0);
	schedule_render();
}

static void edit_open(confmgr_node*node){
	char title[128],stack[512];
	const char*value=stack;
	char*owned=NULL;
	char path[CONF_PATH_MAX];
	confmgr_kind kind=node->kind;
	if(!confmgr_editing_enabled()||!confmgr_node_editable(node)){
		set_status(_("This key is read-only"),0);
		schedule_render();
		return;
	}
	copy_text(path,sizeof(path),node->path);
	if(kind==CONFMGR_LIST){
		if(confmgr_value_json(node->value,&owned)<0){
			set_status(_("Load failed"),errno);
			schedule_render();
			return;
		}
		value=owned;
	}else if(kind==CONFMGR_STRING){
		size_t length;
		const char*string=ipcbus_value_as_string(node->value,&length);
		if(!string||!(owned=malloc(length+1U))){
			set_status(_("Load failed"),errno?:ENOMEM);
			schedule_render();
			return;
		}
		memcpy(owned,string,length);owned[length]=0;value=owned;
	}else (void)confmgr_node_text(node,stack,sizeof(stack));
	dialog_close();
	confmgr.dialog_kind=CONFMGR_DIALOG_EDIT;
	confmgr.dialog_value_kind=kind;
	copy_text(confmgr.dialog_path,sizeof(confmgr.dialog_path),path);
	snprintf(title,sizeof(title),"%s %s",_("Edit"),node->name);
	confmgr.dialog=aux_m3_dialog(NULL,title,NULL);
	lv_obj_t*content=dialog_content();
	confmgr.dialog_help=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,path);
	aux_m3_text_set_variant(confmgr.dialog_help);
	if(kind==CONFMGR_BOOL){
		bool checked=false;
		(void)ipcbus_value_as_bool(node->value,&checked);
		confmgr.dialog_value=lv_dropdown_create(content);
		lv_dropdown_set_options(confmgr.dialog_value,"True\nFalse");
		lv_dropdown_set_selected(confmgr.dialog_value,checked?0:1);
		lv_obj_set_width(confmgr.dialog_value,LV_PCT(100));
		lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_FOCUSED,NULL);
	}else{
		confmgr.dialog_value=lv_textarea_create(content);
		lv_obj_set_width(confmgr.dialog_value,LV_PCT(100));
		lv_textarea_set_one_line(confmgr.dialog_value,kind!=CONFMGR_LIST&&kind!=CONFMGR_STRING);
		if(kind==CONFMGR_LIST)lv_obj_set_height(confmgr.dialog_value,aux_m3_dp(150));
		lv_textarea_set_text(confmgr.dialog_value,value?:"");free(owned);
		lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_FOCUSED,NULL);
		lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_DEFOCUSED,NULL);
	}
	lv_group_focus_obj(confmgr.dialog_value);
	lv_obj_t*button=aux_m3_dialog_action(confmgr.dialog,_("Cancel"));
	lv_obj_add_event_cb(button,dialog_close_clicked,LV_EVENT_CLICKED,NULL);
	button=aux_m3_dialog_action(confmgr.dialog,_("Save"));
	lv_obj_add_event_cb(button,edit_save,LV_EVENT_CLICKED,NULL);
	sync_ime();
	test_notify_path("dialog edit",path);
	test_render();
}

static void inspect_open(confmgr_node *node)
{
	char stack[512];
	const char *value = stack;
	char *owned = NULL;
	lv_obj_t *content, *card, *label, *button;

	if (node->kind == CONFMGR_LIST) {
		if (confmgr_value_json(node->value, &owned) == 0 && owned)
			value = owned;
		else
			(void)confmgr_node_text(node, stack, sizeof(stack));
	} else if (node->kind == CONFMGR_STRING) {
		size_t length = 0;
		const char *string = ipcbus_value_as_string(node->value, &length);

		if (string)
			owned = malloc(length + 1U);
		if (owned) {
			memcpy(owned, string, length);
			owned[length] = 0;
			value = owned;
		} else {
			(void)confmgr_node_text(node, stack, sizeof(stack));
		}
	} else {
		(void)confmgr_node_text(node, stack, sizeof(stack));
	}
	dialog_close();
	confmgr.dialog_kind = CONFMGR_DIALOG_INSPECT;
	confmgr.dialog = aux_m3_dialog(NULL, node->name, NULL);
	content = dialog_content();
	label = aux_m3_text(content, AUX_M3_TEXT_BODY_SMALL, node->path);
	aux_m3_text_set_variant(label);
	lv_obj_set_width(label, LV_PCT(100));
	lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
	card = aux_m3_card(content, AUX_M3_CARD_FILLED);
	lv_obj_set_width(card, LV_PCT(100));
	label = aux_m3_text(card, AUX_M3_TEXT_LABEL, _(confmgr_kind_name(node->kind)));
	aux_m3_text_set_variant(label);
	label = aux_m3_text(card, AUX_M3_TEXT_BODY, value && value[0] ? value : _("(empty)"));
	lv_obj_set_width(label, LV_PCT(100));
	lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
	free(owned);
	button = aux_m3_dialog_action(confmgr.dialog, _("Close"));
	lv_obj_add_event_cb(button, dialog_close_clicked, LV_EVENT_CLICKED, NULL);
	test_notify("row readonly");
	test_render();
}

static void row_clicked(lv_event_t*event){
	confmgr_node*node=lv_obj_get_user_data(lv_event_get_target(event));
	if(!node)return;
	copy_text(confmgr.selected,sizeof(confmgr.selected),node->path);
	test_notify_path("row selected",node->path);
	if(node->kind==CONFMGR_DIRECTORY){
		if(node->unavailable){
			set_status(_("This key is unavailable"),0);
			test_notify("row unavailable");schedule_render();return;
		}
		if (confmgr.model.search[0])
			(void)confmgr_model_search(&confmgr.model, "");
		confmgr_go_dir(node->path);
		test_notify_path("row expand", node->path);
	}else if(node->kind==CONFMGR_SECRET){
		set_status(_("Secrets are read-only"),0);
		test_notify("row secret readonly");
		schedule_render();
	}else if(node->unavailable){
		set_status(_("This key is unavailable"),0);
		test_notify("row unavailable");
		schedule_render();
	} else if (!confmgr_editing_enabled()) {
		set_status(NULL, 0);
		inspect_open(node);
	}else if(node->kind==CONFMGR_BOOL){
		bool value=false,next;
		char path[CONF_PATH_MAX],text[8];
		copy_text(path,sizeof(path),node->path);
		if(connect_bus()<0){schedule_render();return;}
		(void)ipcbus_value_as_bool(node->value,&value);next=!value;
		snprintf(text,sizeof(text),"%s",next?"true":"false");
		if(confmgr_model_set_value(&confmgr.model,confmgr.bus,path,CONFMGR_BOOL,text)<0){
			set_status(_("Save failed"),errno);
			if(test_logging){
				fprintf(stderr,"confmgr-test: row error errno=%d\n",errno);
				fflush(stderr);
			}
		}else{
			set_status(NULL,0);
			test_notify_path("row toggle",path);
		}
		schedule_render();
	}else if(confmgr_node_editable(node))edit_open(node);
	else{
		set_status(_("This key is read-only"),0);
		test_notify("row readonly");
		schedule_render();
	}
}

static confmgr_kind add_kind(void){
	static const confmgr_kind kinds[]={
		CONFMGR_BOOL,CONFMGR_INTEGER,CONFMGR_NUMBER,CONFMGR_STRING,CONFMGR_LIST,
	};
	uint16_t selected=(uint16_t)lv_dropdown_get_selected(confmgr.dialog_type);
	return selected<sizeof(kinds)/sizeof(kinds[0])?kinds[selected]:CONFMGR_INVALID;
}

static void add_default_value(void){
	confmgr_kind kind=add_kind();
	const char*value="";
	switch(kind){
	case CONFMGR_BOOL:value="false";break;
	case CONFMGR_INTEGER:case CONFMGR_NUMBER:value="0";break;
	case CONFMGR_LIST:value="[]";break;
	default:break;
	}
	lv_textarea_set_text(confmgr.dialog_value,value);
}

static void add_type_changed(lv_event_t*event){
	(void)event;
	add_default_value();
	test_notify("add type changed");
}

static void add_commit(void){
	const char*name=lv_textarea_get_text(confmgr.dialog_name);
	const char*value=lv_textarea_get_text(confmgr.dialog_value);
	if(connect_bus()<0){dialog_help_error(_("Add failed"),errno);return;}
	if(confmgr_model_add(&confmgr.model,confmgr.bus,confmgr.dialog_parent,name,add_kind(),value)<0)
		dialog_help_error(_("Add failed"),errno);
	else{
		char path[CONF_PATH_MAX];
		if(!confmgr_join_path(path,sizeof(path),confmgr.dialog_parent,name))
			test_notify_path("add saved",path);
		dialog_close();
		set_status(NULL,0);
		schedule_render();
	}
}

static void add_commit_clicked(lv_event_t*event){
	(void)event;
	add_commit();
}

static void add_commit_ready(lv_event_t*event){
	(void)event;
	add_commit();
}

static void add_open(void){
	char parent[CONF_PATH_MAX];
	char help[CONF_PATH_MAX+16],options[96];
	confmgr_node*node=NULL;
	if(confmgr.selected[0])node=confmgr_model_node(&confmgr.model,confmgr.selected);
	if(node&&node->kind==CONFMGR_DIRECTORY&&!node->unavailable&&!node->secret)
		copy_text(parent,sizeof(parent),node->path);
	else if(node&&confmgr_parent_path(parent,sizeof(parent),node->path)<0)memcpy(parent,"/",2);
	else if(!node)memcpy(parent,"/",2);
	dialog_close();
	confmgr.dialog_kind=CONFMGR_DIALOG_ADD;
	copy_text(confmgr.dialog_parent,sizeof(confmgr.dialog_parent),parent);
	confmgr.dialog=aux_m3_dialog(NULL,_("Add key"),NULL);
	lv_obj_t*content=dialog_content();
	snprintf(help,sizeof(help),"%s %s",_("In"),parent);
	confmgr.dialog_help=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,help);
	aux_m3_text_set_variant(confmgr.dialog_help);
	lv_obj_t*field=aux_m3_text_field(content,_("Key"),_("lowercase.name"));
	confmgr.dialog_name=aux_m3_text_field_input(field);
	lv_obj_t*label=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,_("Type"));
	aux_m3_text_set_variant(label);
	confmgr.dialog_type=lv_dropdown_create(content);
	snprintf(options,sizeof(options),"%s\n%s\n%s\n%s\n%s",
		_("Boolean"),_("Integer"),_("Number"),_("String"),_("List"));
	lv_dropdown_set_options(confmgr.dialog_type,options);
	lv_obj_set_width(confmgr.dialog_type,LV_PCT(100));
	lv_obj_add_event_cb(confmgr.dialog_type,add_type_changed,LV_EVENT_VALUE_CHANGED,NULL);
	field=aux_m3_text_field(content,_("Value"),NULL);
	confmgr.dialog_value=aux_m3_text_field_input(field);
	lv_textarea_set_text(confmgr.dialog_value,"false");
	lv_obj_add_event_cb(confmgr.dialog_value,add_commit_ready,LV_EVENT_READY,NULL);
	lv_obj_add_event_cb(confmgr.dialog_name,focus_changed,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(confmgr.dialog_name,focus_changed,LV_EVENT_DEFOCUSED,NULL);
	lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_DEFOCUSED,NULL);
	lv_group_focus_obj(confmgr.dialog_name);
	lv_obj_t*button=aux_m3_dialog_action(confmgr.dialog,_("Cancel"));
	lv_obj_add_event_cb(button,dialog_close_clicked,LV_EVENT_CLICKED,NULL);
	button=aux_m3_dialog_action(confmgr.dialog,_("Add"));
	lv_obj_add_event_cb(button,add_commit_clicked,LV_EVENT_CLICKED,NULL);
	sync_ime();
	test_notify_path("dialog add",parent);
	test_render();
}

static void delete_commit(lv_event_t*event){
	(void)event;
	if(connect_bus()<0){dialog_help_error(_("Delete failed"),errno);return;}
	if(confmgr_model_delete(&confmgr.model,confmgr.bus,confmgr.dialog_path)<0)
		dialog_help_error(_("Delete failed"),errno);
	else{
		test_notify_path("delete saved",confmgr.dialog_path);
		dialog_close();
		confmgr.selected[0]=0;
		set_status(NULL,0);
		schedule_render();
	}
}

static void delete_open(void){
	confmgr_node*node;
	if(!confmgr.selected[0]){set_status(_("Select a key first"),0);schedule_render();return;}
	node=confmgr_model_node(&confmgr.model,confmgr.selected);
	if(!node||node->secret){
		set_status(_("This key cannot be deleted"),0);
		test_notify("delete refused");schedule_render();return;
	}
	if(!strcmp(node->path,"/")){
		set_status(_("The root cannot be deleted"),0);
		test_notify("delete refused");schedule_render();return;
	}
	dialog_close();
	confmgr.dialog_kind=CONFMGR_DIALOG_DELETE;
	copy_text(confmgr.dialog_path,sizeof(confmgr.dialog_path),node->path);
	confmgr.dialog=aux_m3_dialog(NULL,_("Delete key"),node->path);
	lv_obj_t*content=dialog_content();
	confmgr.dialog_help=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,_("This cannot be undone."));
	aux_m3_text_set_variant(confmgr.dialog_help);
	lv_obj_t*button=aux_m3_dialog_action(confmgr.dialog,_("Cancel"));
	lv_obj_add_event_cb(button,dialog_close_clicked,LV_EVENT_CLICKED,NULL);
	button=aux_m3_dialog_action(confmgr.dialog,_("Delete"));
	lv_obj_set_style_text_color(button,aux_m3_scheme_current()->error,0);
	lv_obj_add_event_cb(button,delete_commit,LV_EVENT_CLICKED,NULL);
	test_notify_path("dialog delete",node->path);
	test_render();
}

static void menu_import_clicked(lv_event_t*event){
	(void)event;
	dialog_close();
	import_open();
}

static void menu_save_clicked(lv_event_t*event){
	(void)event;
	dialog_close();
	save_open();
}

static void menu_delete_clicked(lv_event_t*event){
	(void)event;
	dialog_close();
	delete_open();
}

static void menu_load_clicked(lv_event_t*event){
	(void)event;
	dialog_close();
	file_open(true);
}

static void menu_flush_clicked(lv_event_t*event){
	(void)event;
	dialog_close();
	file_open(false);
}

static void load_chooser_done(void*opaque,int error,const gui_file_chooser_result*result){
	char*help;
	const char*path;
	int fd;
	(void)opaque;
	confmgr.chooser=NULL;
	if(error==ECANCELED)return;
	if(error){dialog_help_error(_("Choose file failed"),error);return;}
	if(!result||result->count!=1||!(path=result->files[0].path)[0]){
		dialog_help_error(_("Choose file failed"),EPROTO);return;
	}
	fd=result->files[0].fd;
	if(!confmgr_file_path_valid(path)){
		error=errno?:EACCES;
		if(fd>=0)close(fd);
		dialog_help_error(_("Choose file failed"),error);return;
	}
	if(asprintf(&help,_("Load configuration from '%s'?"),path)<0){
		error=errno?:ENOMEM;close(fd);dialog_help_error(_("Choose file failed"),error);return;
	}
	file_close();
	confmgr.chooser_fd=fd;
	copy_text(confmgr.file_path,sizeof(confmgr.file_path),path);
	lv_textarea_set_text(confmgr.dialog_value,path);
	dialog_help_text(help);
	free(help);
	test_notify_path("load file selected",path);
	test_render();
}

static void load_browse_clicked(lv_event_t*event){
	static const char*const filters[]={"\\.json$",".*"};
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_OPEN,.title=_("Load configuration"),
		.current_folder="/run",.current_name="",.multiple=false,
		.filters=filters,.filter_count=2,
	};
	(void)event;
	if(confmgr.chooser)return;
	if(connect_bus()<0){dialog_help_error(_("Choose file failed"),errno);return;}
	confmgr.chooser=gui_file_chooser_request(confmgr.bus,&options,load_chooser_done,NULL);
	if(!confmgr.chooser)dialog_help_error(_("Choose file failed"),errno);
	else test_notify("load chooser opened");
}

static void save_chooser_done(void*opaque,int error,const gui_file_chooser_result*result){
	char*help;
	const char*path;
	int dirfd;
	(void)opaque;
	confmgr.chooser=NULL;
	if(error==ECANCELED)return;
	if(error){dialog_help_error(_("Choose file failed"),error);return;}
	if(!result||result->count!=1||!(path=result->files[0].path)[0]){
		dialog_help_error(_("Choose file failed"),EPROTO);return;
	}
	dirfd=result->files[0].dirfd;
	if(!confmgr_file_path_valid(path)||dirfd<0||!result->files[0].name[0]){
		error=errno?:EPROTO;
		if(dirfd>=0)close(dirfd);
		dialog_help_error(_("Choose file failed"),error);return;
	}
	if(asprintf(&help,_("Save configuration to '%s'?"),path)<0){
		error=errno?:ENOMEM;close(dirfd);dialog_help_error(_("Choose file failed"),error);return;
	}
	file_close();
	confmgr.chooser_dirfd=dirfd;
	copy_text(confmgr.chooser_name,sizeof(confmgr.chooser_name),result->files[0].name);
	copy_text(confmgr.file_path,sizeof(confmgr.file_path),path);
	lv_textarea_set_text(confmgr.dialog_value,path);
	dialog_help_text(help);
	free(help);
	test_notify_path("save file selected",path);
	test_render();
}

static void save_browse_clicked(lv_event_t*event){
	static const char*const filters[]={"\\.json$",".*"};
	struct gui_file_chooser_options options={
		.mode=GUI_FILE_CHOOSER_SAVE,.title=_("Save configuration"),
		.current_folder="/run",.current_name="config.json",.multiple=false,
		.filters=filters,.filter_count=2,
	};
	(void)event;
	if(confmgr.chooser)return;
	if(connect_bus()<0){dialog_help_error(_("Choose file failed"),errno);return;}
	confmgr.chooser=gui_file_chooser_request(confmgr.bus,&options,save_chooser_done,NULL);
	if(!confmgr.chooser)dialog_help_error(_("Choose file failed"),errno);
	else test_notify("save chooser opened");
}

static void save_commit(lv_event_t*event){
	const char*file=lv_textarea_get_text(confmgr.dialog_value);
	const char*target=confmgr.dialog_name?lv_textarea_get_text(confmgr.dialog_name):NULL;
	int result=0,error=0;
	(void)event;
	if(!target||!target[0]||!file[0])error=EINVAL;
	else if(!confmgr_file_path_valid(file))error=errno?:EACCES;
	else if(connect_bus()<0)error=errno?:EIO;
	else if(confmgr.chooser_dirfd>=0&&!strcmp(file,confmgr.file_path))
		result=confmgr_model_save_at(&confmgr.model,confmgr.bus,target,
			confmgr.chooser_dirfd,confmgr.chooser_name);
	else result=confmgr_model_save_file(&confmgr.model,confmgr.bus,target,file);
	if(!error&&result<0)error=errno?:EIO;
	if(error==ENOTRECOVERABLE){
		test_notify_path("file save durability unconfirmed",file);
		file_close();
		dialog_help_text(_("Configuration written, but persistence could not be confirmed"));
		test_notify_error("file save durability unconfirmed",error);
		return;
	}
	if(error){
		file_close();
		dialog_help_error(_("Save file failed"),error);
		return;
	}
	test_notify_path("file save saved",file);
	file_close();
	dialog_close();
	set_status(_("Configuration saved"),0);
	schedule_render();
}

static void save_open(void){
	char target[CONF_PATH_MAX];
	confmgr_node*node=NULL;
	file_close();
	if(confmgr.selected[0])node=confmgr_model_node(&confmgr.model,confmgr.selected);
	copy_text(target,sizeof(target),node?node->path:"/");
	dialog_close();
	confmgr.dialog_kind=CONFMGR_DIALOG_SAVE;
	confmgr.dialog=aux_m3_dialog(NULL,_("Save configuration file"),NULL);
	lv_obj_t*content=dialog_content();
	confmgr.dialog_help=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,
		_("Export a configuration node to a JSON file."));
	aux_m3_text_set_variant(confmgr.dialog_help);
	lv_obj_t*field=aux_m3_text_field(content,_("Destination"),"/");
	confmgr.dialog_name=aux_m3_text_field_input(field);
	lv_textarea_set_text(confmgr.dialog_name,target);
	lv_obj_add_event_cb(confmgr.dialog_name,focus_changed,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(confmgr.dialog_name,focus_changed,LV_EVENT_DEFOCUSED,NULL);
	lv_obj_t*button=aux_m3_dialog_action(confmgr.dialog,_("Choose file"));
	lv_obj_add_event_cb(button,save_browse_clicked,LV_EVENT_CLICKED,NULL);
	lv_obj_t*note=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,
		_("Secrets are never exported."));
	aux_m3_text_set_variant(note);
	field=aux_m3_text_field(content,_("File path"),NULL);
	confmgr.dialog_value=aux_m3_text_field_input(field);
	lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_DEFOCUSED,NULL);
	lv_group_focus_obj(confmgr.dialog_name);
	button=aux_m3_dialog_action(confmgr.dialog,_("Cancel"));
	lv_obj_add_event_cb(button,dialog_close_clicked,LV_EVENT_CLICKED,NULL);
	button=aux_m3_dialog_action(confmgr.dialog,_("Save"));
	lv_obj_add_event_cb(button,save_commit,LV_EVENT_CLICKED,NULL);
	sync_ime();
	test_notify_path("dialog save",target);
	test_render();
}

static void file_commit(lv_event_t*event){
	const char*path=lv_textarea_get_text(confmgr.dialog_value);
	const char*target=confmgr.dialog_name?lv_textarea_get_text(confmgr.dialog_name):NULL;
	bool load=confmgr.dialog_kind==CONFMGR_DIALOG_LOAD;
	int result=0,error=0;
	(void)event;
	if(!path[0])error=EINVAL;
	else if(!confmgr_file_path_valid(path))error=errno?:EACCES;
	else if(connect_bus()<0)error=errno?:EIO;
	else if(load&&confmgr.chooser_fd>=0&&!strcmp(path,confmgr.file_path))
		result=confmgr_model_load_file(&confmgr.model,confmgr.bus,confmgr.chooser_fd,target);
	else if(load){
		int fd=gui_file_chooser_open_path(confmgr.bus,path),saved;
		if(fd<0)result=-1;
		else{
			result=confmgr_model_load_file(&confmgr.model,confmgr.bus,fd,target);
			saved=errno;close(fd);errno=saved;
		}
	}
	else result=conf_save(confmgr.bus,CONF_NAMESPACE_SYSTEM,path,NULL);
	if(!error&&result<0)error=errno?:EIO;
	if(error){
		file_close();
		dialog_help_error(load?_("Load file failed"):_("Flush failed"),error);
		return;
	}
	test_notify_path(load?"file load saved":"file flush saved",path);
	file_close();
	dialog_close();
	confmgr.selected[0]=0;
	confmgr.dirty=false;
	if(load&&confmgr_model_load(&confmgr.model,confmgr.bus)<0){
		int refresh=errno;
		set_status(_("Refresh failed"),refresh);
		test_notify_error("refresh failed after file load",refresh);
	}else set_status(load?_("Configuration loaded"):_("Configuration flushed"),0);
	schedule_render();
}

static void file_open(bool load){
	char target[CONF_PATH_MAX];
	confmgr_node*node=NULL;
	file_close();
	if(load&&confmgr.selected[0])node=confmgr_model_node(&confmgr.model,confmgr.selected);
	if(!node||node->kind==CONFMGR_DIRECTORY)copy_text(target,sizeof(target),node?node->path:"/");
	else if(confmgr_parent_path(target,sizeof(target),node->path)<0)copy_text(target,sizeof(target),"/");
	dialog_close();
	confmgr.dialog_kind=load?CONFMGR_DIALOG_LOAD:CONFMGR_DIALOG_FLUSH;
	confmgr.dialog=aux_m3_dialog(NULL,
		load?_("Load configuration file"):_("Flush configuration"),NULL);
	lv_obj_t*content=dialog_content();
	confmgr.dialog_help=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,
		load?_("Select a JSON file and its destination."):_("Write the persistent store."));
	aux_m3_text_set_variant(confmgr.dialog_help);
	if(load){
		lv_obj_t*field=aux_m3_text_field(content,_("Destination"),"/");
		confmgr.dialog_name=aux_m3_text_field_input(field);
		lv_textarea_set_text(confmgr.dialog_name,target);
		lv_obj_add_event_cb(confmgr.dialog_name,focus_changed,LV_EVENT_FOCUSED,NULL);
		lv_obj_add_event_cb(confmgr.dialog_name,focus_changed,LV_EVENT_DEFOCUSED,NULL);
		lv_obj_t*button=aux_m3_dialog_action(confmgr.dialog,_("Choose file"));
		lv_obj_add_event_cb(button,load_browse_clicked,LV_EVENT_CLICKED,NULL);
	}
	lv_obj_t*note=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,
		_("File actions require administrator access."));
	aux_m3_text_set_variant(note);
	lv_obj_t*field=aux_m3_text_field(content,_("File path"),CONFMGR_STORE);
	confmgr.dialog_value=aux_m3_text_field_input(field);
	lv_textarea_set_text(confmgr.dialog_value,load?"":CONFMGR_STORE);
	lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_DEFOCUSED,NULL);
	if(!load){
		lv_obj_add_event_cb(confmgr.dialog_value,file_commit,LV_EVENT_READY,NULL);
		lv_group_focus_obj(confmgr.dialog_value);
	}
	lv_obj_t*button=aux_m3_dialog_action(confmgr.dialog,_("Cancel"));
	lv_obj_add_event_cb(button,dialog_close_clicked,LV_EVENT_CLICKED,NULL);
	button=aux_m3_dialog_action(confmgr.dialog,load?_("Load"):_("Flush"));
	lv_obj_add_event_cb(button,file_commit,LV_EVENT_CLICKED,NULL);
	sync_ime();
	if(load)test_notify_path("dialog load",target);
	else test_notify("dialog flush");
	test_render();
}

static void menu_item(lv_obj_t*list,const char*icon,const char*title,
	lv_event_cb_t callback){
	lv_obj_t*item=aux_m3_list_item(list,icon,title,NULL);
	lv_obj_add_event_cb(item,callback,LV_EVENT_CLICKED,NULL);
}

static void menu_open(void){
	dialog_close();
	confmgr.dialog_kind=CONFMGR_DIALOG_MENU;
	confmgr.dialog=aux_m3_dialog(NULL,_("More actions"),NULL);
	lv_obj_t*content=dialog_content();
	confmgr.dialog_help=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,
		_("Secrets are masked and never exported."));
	aux_m3_text_set_variant(confmgr.dialog_help);
	lv_obj_t*list=aux_m3_list(content);
	if(confmgr_editing_enabled()){
		menu_item(list,LV_SYMBOL_UPLOAD,_("Load file"),menu_load_clicked);
		menu_item(list,LV_SYMBOL_SAVE,_("Flush"),menu_flush_clicked);
		menu_item(list,LV_SYMBOL_DOWNLOAD,_("Import"),menu_import_clicked);
		menu_item(list,LV_SYMBOL_SAVE,_("Save file"),menu_save_clicked);
		menu_item(list,LV_SYMBOL_TRASH,_("Delete key"),menu_delete_clicked);
	}else menu_item(list,LV_SYMBOL_SAVE,_("Save file"),menu_save_clicked);
	menu_item(list,LV_SYMBOL_CLOSE,_("Close"),dialog_close_clicked);
	test_notify("dialog menu");
	test_render();
}

static void import_commit(lv_event_t*event){
	const char*text;
	(void)event;
	text=lv_textarea_get_text(confmgr.dialog_value);
	if(connect_bus()<0||confmgr_model_import(&confmgr.model,confmgr.bus,"/","json",text)<0)
		dialog_help_error(_("Import failed"),errno?:EIO);
	else{
		test_notify("import saved");
		dialog_close();
		confmgr.selected[0]=0;
		set_status(NULL,0);
		schedule_render();
	}
}

static void import_open(void){
	dialog_close();
	confmgr.dialog_kind=CONFMGR_DIALOG_IMPORT;
	confmgr.dialog=aux_m3_dialog(NULL,_("Import configuration"),NULL);
	lv_obj_t*content=dialog_content();
	confmgr.dialog_help=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,
		_("Paste JSON. The configuration tree is replaced."));
	aux_m3_text_set_variant(confmgr.dialog_help);
	confmgr.dialog_value=lv_textarea_create(content);
	lv_obj_set_width(confmgr.dialog_value,LV_PCT(100));
	lv_obj_set_height(confmgr.dialog_value,aux_m3_dp(220));
	lv_textarea_set_one_line(confmgr.dialog_value,false);
	lv_textarea_set_placeholder_text(confmgr.dialog_value,"{}");
	lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_FOCUSED,NULL);
	lv_obj_add_event_cb(confmgr.dialog_value,focus_changed,LV_EVENT_DEFOCUSED,NULL);
	lv_group_focus_obj(confmgr.dialog_value);
	lv_obj_t*button=aux_m3_dialog_action(confmgr.dialog,_("Cancel"));
	lv_obj_add_event_cb(button,dialog_close_clicked,LV_EVENT_CLICKED,NULL);
	button=aux_m3_dialog_action(confmgr.dialog,_("Import"));
	lv_obj_add_event_cb(button,import_commit,LV_EVENT_CLICKED,NULL);
	sync_ime();
	test_notify("dialog import");
	test_render();
}

static void changed(int bus,int sub,const ipcbus_message*message,void*userdata){
	confmgr_ui_state*state=userdata;
	(void)bus;(void)sub;
	if(conf_changed(message,"/")){
		state->dirty=true;
		gui_window_interrupt();
	}
}

static void poll_bus(lv_timer_t*timer){
	int r,saved;
	(void)timer;
	if(confmgr.bus<0)return;
	r=ipcbus_poll(confmgr.bus,0);
	if(r<0&&errno!=EINTR&&errno!=EAGAIN){
		saved=errno;
		disconnect_bus();
		set_status(_("Configuration service unavailable"),saved);
		schedule_render();
		return;
	}
	if(confmgr.dirty&&!confmgr.dialog)schedule_render();
}

/* The window loop waits for the bus and reads it on the turn that follows. */
static int confmgr_turn(void*opaque,aux_lv_window*window,uint64_t now_ms,uint32_t*next_ms){
	(void)opaque;(void)now_ms;(void)next_ms;
	poll_bus(NULL);
	(void)aux_lv_window_set_wake_fd(window,confmgr.bus);
	return 0;
}

void confmgr_build(lv_obj_t*screen,void*opaque){
	lv_display_t*display=lv_obj_get_display(screen);
	(void)opaque;
	page_begin(screen);
	if(test_logging&&display&&!test_refresh_registered){
		lv_display_add_event_cb(display,test_refresh_ready,
			LV_EVENT_REFR_READY,NULL);
		test_refresh_registered=true;
	}
	aux_lv_window*window=aux_lv_window_for_display(display);
	if((!window||aux_lv_window_set_poll_observer(window,confmgr_turn,NULL)<0||
		aux_lv_window_set_wake_fd(window,confmgr.bus)<0)&&!confmgr.poll_timer)
		confmgr.poll_timer=lv_timer_create(poll_bus,250,NULL);
	test_notify("ready");
}

int confmgr_event(const struct window_event*event,void*opaque){
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->window_id!=WINDOW_UAPI_ID_AUTO)confmgr.window_id=event->window_id;
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		confmgr.focused=true;test_notify("keyboard focus");sync_ime();break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		confmgr.focused=false;test_notify("keyboard unfocus");sync_ime();break;
	case WINDOW_EVENT_DESTROYED:
		confmgr.focused=false;
		test_notify("destroyed");
		return AUX_LV_APP_EVENT_QUIT;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(event->input.input_type!=EV_KEY||event->input.input_value!=1||!confmgr.focused)break;
		if(event->input.input_code==KEY_ESC){
			if(confmgr.chooser)chooser_cancel();
			else if(confmgr.dialog)dialog_close();
			else if(confmgr.search&&lv_textarea_get_text(confmgr.search)[0]){
				lv_textarea_set_text(confmgr.search,"");
				(void)confmgr_model_search(&confmgr.model,"");
				schedule_render();
			} else if (confmgr.current_dir[0] &&
				   strcmp(confmgr.current_dir, "/") != 0) {
				confmgr_go_up();
			} else {
				return AUX_LV_APP_EVENT_QUIT;
			}
		}else if(event->input.input_code==KEY_F5)refresh_clicked(NULL);
		else if(event->input.input_code==KEY_F12)test_state();
		break;
	default:break;
	}
	return AUX_LV_APP_EVENT_NONE;
}

enum aux_lv_app_back_result confmgr_back_step(void*opaque){
	(void)opaque;
	if(confmgr.dialog){dialog_close();return AUX_LV_APP_BACK_HANDLED;}
	if(confmgr.model.search[0]){
		(void)confmgr_model_search(&confmgr.model,"");
		schedule_render();
		return AUX_LV_APP_BACK_HANDLED;
	}
	if (confmgr.current_dir[0] && strcmp(confmgr.current_dir, "/") != 0) {
		confmgr_go_up();
		return AUX_LV_APP_BACK_HANDLED;
	}
	return AUX_LV_APP_BACK_UNHANDLED;
}

int confmgr_ui_init(unsigned output){
	memset(&confmgr,0,sizeof(confmgr));
	copy_text(confmgr.current_dir, sizeof(confmgr.current_dir), "/");
	test_logging=getenv("CONFMGR_TEST_LOG")!=NULL;
	test_revision=0;
	test_frame=0;
	test_refresh_pending=false;
	test_refresh_registered=false;
	confmgr.window_id=WINDOW_UAPI_ID_AUTO;
	confmgr.output=output;
	confmgr.bus=-1;
	confmgr.chooser_fd=-1;
	confmgr.chooser_dirfd=-1;
	confmgr_model_init(&confmgr.model);
	if(gui_wm_client_path(output,confmgr.socket_path,sizeof(confmgr.socket_path))<0)return -1;
	if(connect_bus()==0&&confmgr_model_load(&confmgr.model,confmgr.bus)<0)
		set_status(_("Load failed"),errno);
	return 0;
}

void confmgr_ui_destroy(void){
	chooser_cancel();
	file_close();
	if(confmgr.ime_visible)(void)gui_wm_client_ime_hide(confmgr.socket_path,confmgr.window_id);
	confmgr.ime_visible=false;
	if(confmgr.dialog)aux_m3_dialog_close(confmgr.dialog);
	confmgr.dialog=NULL;
	if(confmgr.render_pending)(void)lv_async_call_cancel(render_async,NULL);
	confmgr.render_pending=false;
	if(confmgr.poll_timer)lv_timer_delete(confmgr.poll_timer);
	confmgr.poll_timer=NULL;
	disconnect_bus();
	confmgr_model_destroy(&confmgr.model);
	confmgr.screen=confmgr.list=confmgr.search=NULL;
}
