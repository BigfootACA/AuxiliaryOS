/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-ui.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/wait.h>

static lv_color_t bootmenu_color(gui_color color){
	return lv_color_make(color.red,color.green,color.blue);
}

static void bootmenu_ui_set_status(bootmenu_ui*ui,const char*text){
	if(!ui->status)return;
	lv_label_set_text(ui->status,text?text:"");
	if(text&&text[0])lv_obj_remove_flag(ui->status,LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(ui->status,LV_OBJ_FLAG_HIDDEN);
}

/* Any touch or key means someone is choosing: stop counting down. */
static void bootmenu_ui_cancel_countdown(bootmenu_ui*ui){
	if(!ui->countdown)return;
	lv_timer_delete(ui->countdown);
	ui->countdown=NULL;
	if(!ui->booting)bootmenu_ui_set_status(ui,NULL);
}

static void bootmenu_ui_interaction(lv_event_t*event){
	bootmenu_ui*ui=lv_event_get_user_data(event);
	if(ui)bootmenu_ui_cancel_countdown(ui);
}

static void bootmenu_ui_mark(bootmenu_ui*ui,size_t selected){
	for(size_t index=0;index<ui->list.count;index++){
		lv_obj_t*card=ui->cards[index];
		if(!card)continue;
		if(index==selected)lv_obj_add_state(card,LV_STATE_CHECKED);
		else lv_obj_remove_state(card,LV_STATE_CHECKED);
	}
	ui->selected=selected;
	if(selected<ui->list.count&&ui->cards[selected])
		lv_obj_scroll_to_view(ui->cards[selected],LV_ANIM_OFF);
}

static void bootmenu_ui_card_clicked(lv_event_t*event){
	bootmenu_ui*ui=lv_event_get_user_data(event);
	lv_obj_t*target=lv_event_get_current_target(event);
	if(!ui||ui->booting)return;
	for(size_t index=0;index<ui->list.count;index++)
		if(ui->cards[index]==target){
			lv_indev_t*indev=lv_indev_active();
			bootmenu_ui_mark(ui,index);
			/* Enter on an entry selects it; the next Enter boots it. */
			if(ui->group&&indev&&lv_indev_get_type(indev)==LV_INDEV_TYPE_KEYPAD)
				lv_group_focus_obj(ui->boot_button);
			return;
		}
}

static void bootmenu_ui_boot_clicked(lv_event_t*event){
	bootmenu_ui*ui=lv_event_get_user_data(event);
	if(ui)ui->boot_requested=true;
}

static const char*bootmenu_ui_badge(const bootmenu_entry*entry){
	if(entry->action==BOOTMENU_ACTION_CONTINUE)return "OS";
	if(entry->badge)return entry->badge;
	return entry->backend?entry->backend:"EFI";
}

static lv_obj_t*bootmenu_ui_add_card(bootmenu_ui*ui,const bootmenu_entry*entry){
	const gui_theme*palette=&ui->palette;
	int32_t badge_size=(int32_t)shell_prefs_px(44U),pad=(int32_t)shell_prefs_px(12U);
	lv_obj_t*card,*badge,*badge_text,*text,*title,*detail;
	card=lv_obj_create(ui->page);
	lv_obj_set_size(card,ui->card_width,LV_SIZE_CONTENT);
	lv_obj_remove_flag(card,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(card,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLL_ON_FOCUS);
	lv_obj_set_style_pad_all(card,pad,0);
	lv_obj_set_style_pad_column(card,pad,0);
	lv_obj_set_style_radius(card,(int32_t)shell_prefs_px(12U),0);
	lv_obj_set_style_bg_color(card,bootmenu_color(palette->surface),0);
	lv_obj_set_style_bg_opa(card,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(card,(int32_t)shell_prefs_px(2U),0);
	lv_obj_set_style_border_color(card,bootmenu_color(palette->border),0);
	lv_obj_set_style_border_color(card,bootmenu_color(palette->accent),LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(
		card,bootmenu_color(gui_theme_blend(palette->accent,palette->surface,48)),LV_STATE_CHECKED
	);
	lv_obj_set_style_outline_width(card,(int32_t)shell_prefs_px(2U),LV_STATE_FOCUS_KEY);
	lv_obj_set_style_outline_color(card,bootmenu_color(palette->focus),LV_STATE_FOCUS_KEY);
	lv_obj_set_style_shadow_width(card,0,0);
	lv_obj_set_flex_flow(card,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(card,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);

	badge=lv_obj_create(card);
	lv_obj_set_size(badge,badge_size,badge_size);
	lv_obj_remove_flag(badge,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_radius(badge,(int32_t)shell_prefs_px(10U),0);
	lv_obj_set_style_border_width(badge,0,0);
	lv_obj_set_style_pad_all(badge,0,0);
	lv_obj_set_style_bg_color(
		badge,bootmenu_color(entry->action==BOOTMENU_ACTION_CONTINUE?palette->accent:palette->surface_alt),0
	);
	badge_text=lv_label_create(badge);
	lv_label_set_text(badge_text,bootmenu_ui_badge(entry));
	lv_obj_set_style_text_font(badge_text,aux_lv_font_small(),0);
	lv_obj_set_style_text_color(
		badge_text,bootmenu_color(entry->action==BOOTMENU_ACTION_CONTINUE?palette->accent_text:palette->foreground),0
	);
	lv_obj_center(badge_text);

	text=lv_obj_create(card);
	lv_obj_set_height(text,LV_SIZE_CONTENT);
	lv_obj_set_flex_grow(text,1);
	lv_obj_remove_flag(text,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
	lv_obj_set_style_bg_opa(text,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(text,0,0);
	lv_obj_set_style_pad_all(text,0,0);
	lv_obj_set_style_pad_row(text,(int32_t)shell_prefs_px(2U),0);
	lv_obj_set_flex_flow(text,LV_FLEX_FLOW_COLUMN);

	title=lv_label_create(text);
	lv_obj_set_width(title,lv_pct(100));
	lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
	lv_label_set_text(
		title,entry->action==BOOTMENU_ACTION_CONTINUE?gui_i18n_tr(entry->title):entry->title
	);
	lv_obj_set_style_text_font(title,aux_lv_font_normal(),0);
	lv_obj_set_style_text_color(title,bootmenu_color(palette->foreground),0);

	detail=lv_label_create(text);
	lv_obj_set_width(detail,lv_pct(100));
	lv_label_set_long_mode(detail,LV_LABEL_LONG_DOT);
	lv_label_set_text(
		detail,entry->action==BOOTMENU_ACTION_CONTINUE?gui_i18n_tr(entry->detail):entry->detail
	);
	lv_obj_set_style_text_font(detail,aux_lv_font_small(),0);
	lv_obj_set_style_text_color(detail,bootmenu_color(palette->muted),0);

	lv_obj_add_event_cb(card,bootmenu_ui_card_clicked,LV_EVENT_CLICKED,ui);
	lv_obj_add_event_cb(card,bootmenu_ui_interaction,LV_EVENT_PRESSED,ui);
	lv_obj_add_event_cb(card,bootmenu_ui_interaction,LV_EVENT_KEY,ui);
	if(ui->group)lv_group_add_obj(ui->group,card);
	return card;
}

/* Cards come after the existing ones; the button stays last in the focus order. */
static int bootmenu_ui_add_cards(bootmenu_ui*ui,size_t first){
	lv_obj_t**cards=realloc(ui->cards,(ui->list.count?ui->list.count:1U)*sizeof(*cards));
	if(!cards)return -1;
	ui->cards=cards;
	if(ui->group)lv_group_remove_obj(ui->boot_button);
	for(size_t index=first;index<ui->list.count;index++)
		ui->cards[index]=bootmenu_ui_add_card(ui,&ui->list.entries[index]);
	if(ui->group)lv_group_add_obj(ui->group,ui->boot_button);
	return 0;
}

static void bootmenu_ui_update_countdown(bootmenu_ui*ui){
	char text[160];
	const bootmenu_entry*entry=ui->selected<ui->list.count?&ui->list.entries[ui->selected]:NULL;
	if(!entry)return;
	snprintf(
		text,sizeof(text),gui_i18n_tr("Auto boot in %d seconds: %s"),ui->remaining,
		entry->action==BOOTMENU_ACTION_CONTINUE?gui_i18n_tr(entry->title):entry->title
	);
	bootmenu_ui_set_status(ui,text);
}

static void bootmenu_ui_tick(lv_timer_t*timer){
	bootmenu_ui*ui=lv_timer_get_user_data(timer);
	if(--ui->remaining<=0){
		bootmenu_ui_cancel_countdown(ui);
		ui->boot_requested=true;
		return;
	}
	bootmenu_ui_update_countdown(ui);
}

static void bootmenu_ui_start_countdown(bootmenu_ui*ui,int seconds){
	if(seconds<0)return;
	if(!seconds){
		ui->boot_requested=true;
		return;
	}
	ui->remaining=seconds;
	ui->countdown=lv_timer_create(bootmenu_ui_tick,1000,ui);
	bootmenu_ui_update_countdown(ui);
}

static void bootmenu_ui_add_builtin(bootmenu_list*list){
	bootmenu_entry*entry=bootmenu_list_add(list);
	if(!entry)return;
	strlcpy(entry->id,BOOTMENU_ID_AUXILIARYOS,sizeof(entry->id));
	strlcpy(entry->title,"Enter AuxiliaryOS",sizeof(entry->title));
	strlcpy(entry->detail,"Continue to the desktop",sizeof(entry->detail));
	entry->backend="AuxiliaryOS";
	entry->action=BOOTMENU_ACTION_CONTINUE;
}

static void bootmenu_ui_build(bootmenu_ui*ui){
	lv_obj_t*screen=ui->screen,*root,*title;
	lv_display_t*display=lv_obj_get_display(screen);
	lv_theme_t*theme;
	int32_t pad=(int32_t)shell_prefs_px(16U),content_width;
	gui_theme_select(&ui->palette,ui->theme);
	if(display){
		theme=lv_theme_default_init(
			display,bootmenu_color(ui->palette.accent),bootmenu_color(ui->palette.focus),
			ui->theme!=SHELL_PREFS_THEME_LIGHT,aux_lv_font_normal()
		);
		if(theme)lv_display_set_theme(display,theme);
		aux_lv_fonts_apply(display);
	}
	lv_obj_set_style_bg_color(screen,bootmenu_color(ui->palette.background),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_obj_set_style_text_color(screen,bootmenu_color(ui->palette.foreground),0);
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);

	root=lv_obj_create(screen);
	lv_obj_set_size(root,lv_pct(100),lv_pct(100));
	lv_obj_set_style_max_width(root,(int32_t)shell_prefs_px(1200U),0);
	lv_obj_center(root);
	lv_obj_remove_flag(root,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_bg_opa(root,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(root,0,0);
	lv_obj_set_style_pad_all(root,pad,0);
	lv_obj_set_style_pad_row(root,pad,0);
	lv_obj_set_flex_flow(root,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(root,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_add_event_cb(root,bootmenu_ui_interaction,LV_EVENT_PRESSED,ui);

	title=lv_label_create(root);
	lv_label_set_text(title,gui_i18n_tr("Boot Menu"));
	lv_obj_set_style_text_font(title,aux_lv_font_large(),0);
	lv_obj_set_style_pad_top(title,pad,0);

	ui->page=lv_obj_create(root);
	lv_obj_set_width(ui->page,lv_pct(100));
	lv_obj_set_flex_grow(ui->page,1);
	lv_obj_set_scroll_dir(ui->page,LV_DIR_VER);
	lv_obj_set_style_bg_opa(ui->page,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(ui->page,0,0);
	lv_obj_set_style_pad_all(ui->page,(int32_t)shell_prefs_px(4U),0);
	lv_obj_set_style_pad_row(ui->page,(int32_t)shell_prefs_px(12U),0);
	lv_obj_set_style_pad_column(ui->page,(int32_t)shell_prefs_px(12U),0);
	lv_obj_set_flex_flow(ui->page,LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_add_event_cb(ui->page,bootmenu_ui_interaction,LV_EVENT_PRESSED,ui);

	ui->status=lv_label_create(root);
	lv_obj_set_style_text_font(ui->status,aux_lv_font_small(),0);
	lv_obj_set_style_text_color(ui->status,bootmenu_color(ui->palette.muted),0);
	lv_obj_add_flag(ui->status,LV_OBJ_FLAG_HIDDEN);

	ui->boot_button=lv_button_create(root);
	lv_obj_set_width(ui->boot_button,lv_pct(100));
	lv_obj_set_style_max_width(ui->boot_button,(int32_t)shell_prefs_px(360U),0);
	lv_obj_set_style_pad_ver(ui->boot_button,(int32_t)shell_prefs_px(12U),0);
	lv_obj_set_style_radius(ui->boot_button,(int32_t)shell_prefs_px(10U),0);
	lv_obj_set_style_shadow_width(ui->boot_button,0,0);
	lv_obj_add_event_cb(ui->boot_button,bootmenu_ui_boot_clicked,LV_EVENT_CLICKED,ui);
	lv_obj_add_event_cb(ui->boot_button,bootmenu_ui_interaction,LV_EVENT_PRESSED,ui);
	{
		lv_obj_t*label=lv_label_create(ui->boot_button);
		lv_label_set_text(label,gui_i18n_tr("Boot"));
		lv_obj_center(label);
	}

	lv_obj_update_layout(root);
	content_width=lv_obj_get_content_width(ui->page);
	ui->columns=ui->width>ui->height?2:1;
	ui->card_width=(content_width-(ui->columns-1)*(int32_t)shell_prefs_px(12U))/ui->columns;
}

static int bootmenu_ui_select_default(bootmenu_ui*ui){
	for(size_t index=0;index<ui->list.count;index++)
		if(!strcmp(ui->list.entries[index].id,ui->default_id))return (int)index;
	return 0;
}

/* Runs the image from a child so the menu keeps drawing while it waits. */
static void bootmenu_ui_start_efi(bootmenu_ui*ui,const bootmenu_entry*entry){
	char text[BOOTMENU_TEXT_MAX+64U];
	pid_t pid;
	snprintf(text,sizeof(text),gui_i18n_tr("Starting %s..."),entry->title);
	bootmenu_ui_set_status(ui,text);
	fprintf(stderr,"bootmenu: boot %s: %s\n",entry->id,entry->path);
	if((pid=fork())<0){
		snprintf(text,sizeof(text),gui_i18n_tr("Cannot start %s: %s"),entry->title,strerror(errno));
		bootmenu_ui_set_status(ui,text);
		return;
	}
	if(!pid){
		int32_t code=0;
		uint64_t status=0;
		if(bootmenu_boot_efi(entry,&code,&status)<0){
			fprintf(stderr,"bootmenu: %s: %s\n",entry->path,strerror(errno));
			_exit(127);
		}
		fprintf(stderr,"bootmenu: %s returned EFI_STATUS 0x%016llx\n",entry->path,(unsigned long long)status);
		_exit(status?1:0);
	}
	ui->child=pid;
	ui->booting=true;
	lv_obj_add_state(ui->boot_button,LV_STATE_DISABLED);
}

static void bootmenu_ui_reap(bootmenu_ui*ui){
	char text[BOOTMENU_TEXT_MAX+64U];
	const bootmenu_entry*entry=&ui->list.entries[ui->booting_index];
	int status;
	pid_t pid=waitpid(ui->child,&status,WNOHANG);
	if(pid==0||(pid<0&&errno==EINTR))return;
	ui->child=0;
	ui->booting=false;
	lv_obj_remove_state(ui->boot_button,LV_STATE_DISABLED);
	if(pid>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0)
		snprintf(text,sizeof(text),gui_i18n_tr("%s returned"),entry->title);
	else if(pid>0&&WIFEXITED(status)&&WEXITSTATUS(status)==1)
		snprintf(text,sizeof(text),gui_i18n_tr("%s returned an error"),entry->title);
	else snprintf(text,sizeof(text),gui_i18n_tr("Cannot start %s"),entry->title);
	bootmenu_ui_set_status(ui,text);
}

static void bootmenu_ui_boot(bootmenu_ui*ui){
	const bootmenu_entry*entry;
	ui->boot_requested=false;
	if(ui->booting||ui->selected>=ui->list.count)return;
	bootmenu_ui_cancel_countdown(ui);
	entry=&ui->list.entries[ui->selected];
	if(entry->action==BOOTMENU_ACTION_CONTINUE){
		ui->running=false;
		return;
	}
	ui->booting_index=ui->selected;
	bootmenu_ui_start_efi(ui,entry);
}

int bootmenu_ui_run(bootmenu_ui*ui){
	struct aux_lv_window_create options;
	size_t first;
	if(!ui){errno=EINVAL;return -1;}
	options=(struct aux_lv_window_create){
		.output=ui->output,
		.width=ui->width,
		.height=ui->height,
		.dpi=ui->dpi,
		.title="Boot Menu",
		.partial_flush=true,
	};
	if(!(ui->window=aux_lv_window_create(&options)))return -1;
	aux_lv_window_become_default(ui->window);
	ui->group=lv_group_get_default();
	ui->screen=(lv_obj_t*)aux_lv_window_screen(ui->window);
	(void)aux_lv_fonts_init();
	bootmenu_ui_build(ui);
	bootmenu_ui_add_builtin(&ui->list);
	if(bootmenu_ui_add_cards(ui,0)<0)goto fail;
	bootmenu_ui_mark(ui,0);
	if(ui->group)lv_group_focus_obj(ui->cards[0]);
	/* Show the menu before the disks are read; the scan can take a moment. */
	if(aux_lv_window_poll(ui->window,0)<0)goto fail;
	first=ui->list.count;
	if(bootmenu_scan(&ui->list)<0)
		fprintf(stderr,"bootmenu: scan: %s\n",strerror(errno));
	if(bootmenu_ui_add_cards(ui,first)<0)goto fail;
	if(!ui->countdown&&ui->list.count){
		size_t selected=(size_t)bootmenu_ui_select_default(ui);
		bootmenu_ui_mark(ui,selected);
		if(ui->group)lv_group_focus_obj(ui->cards[selected]);
	}
	bootmenu_ui_start_countdown(ui,ui->timeout);
	ui->running=true;
	/* A bounded poll: the countdown and the buttons only raise flags handled here. */
	while(ui->running){
		if(aux_lv_window_poll(ui->window,50)<0)goto fail;
		if(ui->booting)bootmenu_ui_reap(ui);
		if(ui->boot_requested)bootmenu_ui_boot(ui);
	}
	aux_lv_window_destroy(ui->window);
	ui->window=NULL;
	return 0;
fail:
	{
		int saved=errno;
		aux_lv_window_destroy(ui->window);
		ui->window=NULL;
		errno=saved;
	}
	return -1;
}

void bootmenu_ui_destroy(bootmenu_ui*ui){
	if(!ui)return;
	if(ui->child>0){
		(void)kill(ui->child,SIGTERM);
		(void)waitpid(ui->child,NULL,0);
	}
	free(ui->cards);
	bootmenu_list_clear(&ui->list);
	memset(ui,0,sizeof(*ui));
}
