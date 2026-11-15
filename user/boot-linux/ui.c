/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-linux-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static void boot_linux_set_status(boot_linux_ui*ui,const char*text,bool error){
	if(!ui->status)return;
	lv_label_set_text(ui->status,text);
	lv_obj_set_style_text_color(ui->status,
		error?aux_m3_scheme_current()->error:aux_m3_scheme_current()->on_surface,0);
}

static void boot_linux_dialog_close(boot_linux_ui*ui){
	if(!ui->dialog)return;
	aux_m3_dialog_close(ui->dialog);
	ui->dialog=NULL,ui->dialog_error=NULL;
}

static void boot_linux_dialog_cancel(lv_event_t*event){
	boot_linux_dialog_close(lv_event_get_user_data(event));
}

static int boot_linux_collect(boot_linux_ui*ui,char*error,size_t length){
	const char*kernel=lv_textarea_get_text(ui->kernel);
	const char*initrd=lv_textarea_get_text(ui->initrd);
	const char*dtb=lv_textarea_get_text(ui->dtb);
	const char*cmdline=lv_textarea_get_text(ui->cmdline);
	linux_boot_config_init(&ui->config);
	if(linux_boot_set_paths(&ui->config,kernel,initrd,error,length)<0)return -1;
	ui->config.use_initrd=lv_obj_has_state(ui->use_initrd,LV_STATE_CHECKED);
	if(linux_boot_set_dtb(&ui->config,dtb,error,length)<0)return -1;
	ui->config.use_dtb=lv_obj_has_state(ui->use_dtb,LV_STATE_CHECKED);
	if(linux_boot_set_commandline(&ui->config,cmdline,error,length)<0)return -1;
	return linux_boot_validate(&ui->config,error,length);
}

static void boot_linux_do_boot(lv_event_t*event){
	boot_linux_ui*ui=lv_event_get_user_data(event);
	char error[LINUX_BOOT_ERROR_MAX]="";
	if(linux_boot_privilege(error,sizeof(error))<0||
	   boot_linux_collect(ui,error,sizeof(error))<0){
		boot_linux_dialog_close(ui);
		boot_linux_set_status(ui,error,true);
		return;
	}
	boot_linux_dialog_close(ui);
	boot_linux_set_status(ui,_("Loading the kernel..."),false);
	if(linux_boot_run(&ui->config,error,sizeof(error))<0){
		char text[LINUX_BOOT_ERROR_MAX+64U];
		snprintf(text,sizeof(text),"%s: %s",error,strerror(errno));
		boot_linux_set_status(ui,text,true);
		return;
	}
}

static void boot_linux_boot_clicked(lv_event_t*event){
	boot_linux_ui*ui=lv_event_get_user_data(event);
	char error[LINUX_BOOT_ERROR_MAX]="";
	char text[LINUX_BOOT_PATH_MAX+96U];
	lv_obj_t*button;
	if(ui->dialog)return;
	if(linux_boot_privilege(error,sizeof(error))<0||
	   boot_linux_collect(ui,error,sizeof(error))<0){
		boot_linux_set_status(ui,error,true);
		return;
	}
	snprintf(text,sizeof(text),
		_("Boot %s? The machine will restart."),ui->config.kernel);
	ui->dialog=aux_m3_dialog(ui->screen,_("Boot Linux"),text);
	if(ui->config.use_dtb){
		char note[LINUX_BOOT_PATH_MAX+96U];
		snprintf(note,sizeof(note),
			_("The device tree %s replaces the running tree."),ui->config.dtb);
		ui->dialog_error=aux_m3_text(ui->dialog,AUX_M3_TEXT_BODY_SMALL,note);
	}else ui->dialog_error=aux_m3_text(ui->dialog,AUX_M3_TEXT_BODY_SMALL,
		_("The running device tree is used."));
	button=aux_m3_dialog_action(ui->dialog,_("Cancel"));
	lv_obj_add_event_cb(button,boot_linux_dialog_cancel,LV_EVENT_CLICKED,ui);
	button=aux_m3_dialog_action(ui->dialog,_("Boot"));
	lv_obj_add_event_cb(button,boot_linux_do_boot,LV_EVENT_CLICKED,ui);
}

static void boot_linux_sync_chip_icon(lv_obj_t *chip, bool checked)
{
	lv_obj_t *icon = chip ? lv_obj_get_child(chip, 0) : NULL;

	if (!icon || lv_obj_get_child_count(chip) < 2U)
		return;
	if (checked)
		lv_obj_remove_flag(icon, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(icon, LV_OBJ_FLAG_HIDDEN);
}

static void boot_linux_use_initrd_changed(lv_event_t *event)
{
	boot_linux_ui *ui = lv_event_get_user_data(event);
	bool use = lv_obj_has_state(ui->use_initrd, LV_STATE_CHECKED);

	boot_linux_sync_chip_icon(ui->use_initrd, use);
	lv_obj_set_style_opa(ui->initrd, use ? LV_OPA_COVER : LV_OPA_50, 0);
}

static void boot_linux_use_dtb_changed(lv_event_t *event)
{
	boot_linux_ui *ui = lv_event_get_user_data(event);
	bool use = lv_obj_has_state(ui->use_dtb, LV_STATE_CHECKED);

	boot_linux_sync_chip_icon(ui->use_dtb, use);
	lv_obj_set_style_opa(ui->dtb, use ? LV_OPA_COVER : LV_OPA_50, 0);
}

void boot_linux_ui_init(boot_linux_ui*ui){
	memset(ui,0,sizeof(*ui));
	linux_boot_config_init(&ui->config);
}

void boot_linux_ui_destroy(boot_linux_ui*ui){
	if(!ui)return;
	boot_linux_dialog_close(ui);
}

static lv_obj_t *boot_linux_group(lv_obj_t *page, const char *title)
{
	lv_obj_t *section = aux_m3_section(page, title);
	lv_obj_t *card;

	lv_obj_set_style_pad_left(section, 0, 0);
	card = aux_m3_card(page, AUX_M3_CARD_FILLED);
	lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(card, aux_m3_dp(14), 0);
	lv_obj_set_style_pad_row(card, aux_m3_dp(12), 0);
	return card;
}

void boot_linux_ui_build(lv_obj_t *screen, void *opaque)
{
	boot_linux_ui *ui = opaque;
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	lv_obj_t *bar, *page, *card, *footer, *button, *field;

	ui->screen = screen;
	lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
	bar = aux_m3_app_bar(screen, NULL, ui->title);
	button = aux_m3_app_bar_action(bar, LV_SYMBOL_PLAY, NULL);
	(void)aux_lv_set_accessible_name(button, _("Boot Linux"));
	lv_obj_add_event_cb(button, boot_linux_boot_clicked, LV_EVENT_CLICKED, ui);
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

	card = boot_linux_group(page, _("Kernel"));
	field = aux_m3_text_field(card, _("Kernel image"), "/boot/Image");
	ui->kernel = aux_m3_text_field_input(field);
	lv_obj_set_width(ui->kernel, LV_PCT(100));
	lv_textarea_set_text(ui->kernel, "/boot/Image");
	(void)aux_lv_set_accessible_name(ui->kernel, _("Kernel image"));
	field = aux_m3_text_field(card, _("Ramdisk"), LINUX_BOOT_DEFAULT_INITRD);
	ui->initrd = aux_m3_text_field_input(field);
	lv_obj_set_width(ui->initrd, LV_PCT(100));
	lv_textarea_set_text(ui->initrd, LINUX_BOOT_DEFAULT_INITRD);
	(void)aux_lv_set_accessible_name(ui->initrd, _("Ramdisk"));
	ui->use_initrd = aux_m3_chip(card, LV_SYMBOL_OK, _("Use ramdisk"), true);
	lv_obj_add_state(ui->use_initrd, LV_STATE_CHECKED);
	lv_obj_add_event_cb(ui->use_initrd, boot_linux_use_initrd_changed,
			    LV_EVENT_VALUE_CHANGED, ui);

	card = boot_linux_group(page, _("Device tree"));
	field = aux_m3_text_field(card, _("Device tree blob"), "/boot/devicetree.dtb");
	ui->dtb = aux_m3_text_field_input(field);
	lv_obj_set_width(ui->dtb, LV_PCT(100));
	(void)aux_lv_set_accessible_name(ui->dtb, _("Device tree blob"));
	ui->use_dtb = aux_m3_chip(card, LV_SYMBOL_OK, _("Use device tree"), true);
	boot_linux_sync_chip_icon(ui->use_dtb, false);
	lv_obj_add_event_cb(ui->use_dtb, boot_linux_use_dtb_changed,
			    LV_EVENT_VALUE_CHANGED, ui);
	lv_obj_set_style_opa(ui->dtb, LV_OPA_50, 0);

	card = boot_linux_group(page, _("Command line"));
	field = aux_m3_text_field(card, NULL, "console=ttyAMA0 root=/dev/ram0");
	ui->cmdline = aux_m3_text_field_input(field);
	lv_obj_set_width(ui->cmdline, LV_PCT(100));
	lv_textarea_set_one_line(ui->cmdline, false);
	lv_obj_set_height(ui->cmdline, aux_m3_dp(76));
	lv_obj_set_scrollbar_mode(ui->cmdline, LV_SCROLLBAR_MODE_AUTO);
	(void)aux_lv_set_accessible_name(ui->cmdline, _("Command line"));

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
	lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(footer, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
			      LV_FLEX_ALIGN_CENTER);
	button = aux_m3_button(footer, AUX_M3_BUTTON_FILLED, _("Boot"), NULL);
	lv_obj_add_event_cb(button, boot_linux_boot_clicked, LV_EVENT_CLICKED, ui);
	boot_linux_set_status(ui, _("Enter a kernel image and boot"), false);
}

int boot_linux_ui_event(const struct window_event*event,void*opaque){
	boot_linux_ui*ui=opaque;
	if(event&&event->type==WINDOW_EVENT_KEYBOARD_KEY&&
	   event->input.input_type==EV_KEY&&event->input.input_code==KEY_ESC&&
	   event->input.input_value==1){
		if(ui&&ui->dialog){boot_linux_dialog_close(ui);return AUX_LV_APP_EVENT_NONE;}
		return AUX_LV_APP_EVENT_QUIT;
	}
	return AUX_LV_APP_EVENT_NONE;
}
