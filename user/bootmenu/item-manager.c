#include "item-manager.h"
#include "boot-item-form.h"
#include "boot-item-list.h"
#include "bootmenu-private.h"
#include <gui/i18n.h>
#include <gui/lvgl-material.h>
#include <gui/lvgl-window.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum item_field {
	FIELD_ID, FIELD_NAME, FIELD_DESCRIPTION, FIELD_ICON, FIELD_PARENT,
	FIELD_EFI_PATH, FIELD_EFI_GUID, FIELD_EFI_OPTIONS,
	FIELD_IMAGE, FIELD_KERNEL, FIELD_INITRD, FIELD_DTBO, FIELD_DTB, FIELD_CMDLINE,
	FIELD_FRAMEBUFFER_BASE, FIELD_FRAMEBUFFER_SIZE, FIELD_FRAMEBUFFER_END,
	FIELD_MEMORY_BASE, FIELD_MEMORY_SIZE, FIELD_MEMORY_END,
	FIELD_LOAD_BASE, FIELD_LOAD_SIZE, FIELD_LOAD_END,
	FIELD_KERNEL_BASE, FIELD_KERNEL_SIZE, FIELD_KERNEL_END,
	FIELD_INITRD_BASE, FIELD_INITRD_SIZE, FIELD_INITRD_END,
	FIELD_DTB_BASE, FIELD_DTB_SIZE, FIELD_DTB_END,
	FIELD_OPTION, FIELD_COUNT,
};

static const struct { const char *label; size_t offset; } linux_flags[] = {
	{ N_("Use EFI"), offsetof(boot_config_linux_data, use_efi) },
	{ N_("Skip device tree"), offsetof(boot_config_linux_data, skip_dtb) },
	{ N_("Skip overlays"), offsetof(boot_config_linux_data, skip_dtbo) },
	{ N_("Skip initramfs"), offsetof(boot_config_linux_data, skip_initrd) },
	{ N_("Skip EFI memory map"), offsetof(boot_config_linux_data, skip_efi_memory_map) },
	{ N_("Skip kernel memory update"), offsetof(boot_config_linux_data, skip_kernel_fdt_memory) },
	{ N_("Skip kernel command line update"), offsetof(boot_config_linux_data, skip_kernel_fdt_cmdline) },
	{ N_("Match device tree model"), offsetof(boot_config_linux_data, match_kernel_fdt_model) },
	{ N_("Ignore overlay errors"), offsetof(boot_config_linux_data, ignore_dtbo_error) },
	{ N_("Update framebuffer"), offsetof(boot_config_linux_data, update_framebuffer) },
	{ N_("Use custom load addresses"), offsetof(boot_config_linux_data, load_custom_addresses) },
};

typedef struct item_manager {
	int bus;
	lv_obj_t *dialog, *list_view, *status, *editor, *error, *mode;
	lv_obj_t *edit_btn, *delete_btn;
	lv_obj_t *efi_group, *linux_group, *uefi_group;
	lv_obj_t *field[FIELD_COUNT];
	lv_obj_t *enabled, *shown, *persist, *widechar;
	lv_obj_t *options;
	uint16_t option_numbers[128];
	size_t option_count;
	lv_obj_t *flags[sizeof(linux_flags) / sizeof(*linux_flags)];
	boot_item_list list;
	size_t selected;
	boot_item *draft, *original;
	int (*load)(int, boot_item_list *);
	int (*update)(int, const boot_item *, const boot_item *);
	bool editing;
} item_manager;

static const char *item_mode_name(boot_item_mode mode)
{
	switch (mode) {
	case BOOT_ITEM_FOLDER: return _("Folder");
	case BOOT_ITEM_EFI: return _("EFI");
	case BOOT_ITEM_LINUX: return _("Linux");
	case BOOT_ITEM_UEFI_OPTION: return _("UEFI option");
	default: return _("Unknown");
	}
}

static lv_obj_t *item_input(lv_obj_t *parent, const char *label, const char *initial)
{
	lv_obj_t *field = aux_m3_text_field(parent, label, NULL);
	lv_obj_t *input = aux_m3_text_field_input(field);

	lv_obj_set_width(field, LV_PCT(100));
	if (initial)
		lv_textarea_set_text(input, initial);
	return input;
}

static lv_obj_t *item_check(lv_obj_t *parent, const char *label, bool checked)
{
	lv_obj_t *check = lv_checkbox_create(parent);

	lv_checkbox_set_text(check, label);
	aux_lv_set_accessible_name(check, label);
	if (checked)
		lv_obj_add_state(check, LV_STATE_CHECKED);
	return check;
}

static lv_obj_t *item_section_box(lv_obj_t *parent)
{
	lv_obj_t *box = lv_obj_create(parent);

	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(box, aux_m3_dp(8), 0);
	return box;
}

static void item_status(item_manager *manager, const char *message, int error)
{
	char text[256];
	lv_obj_t *target = manager->editor ? manager->error : manager->status;

	if (!target)
		return;
	if (error)
		snprintf(text, sizeof(text), "%s: %s", message, strerror(error));
	else
		snprintf(text, sizeof(text), "%s", message);
	lv_label_set_text(target, text);
	if (text[0])
		lv_obj_remove_flag(target, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(target, LV_OBJ_FLAG_HIDDEN);
}

static void item_update_selection_ui(item_manager *manager)
{
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	bool have_selection = manager->list.count > 0 && manager->selected < manager->list.count;

	if (manager->edit_btn) {
		if (have_selection)
			lv_obj_remove_state(manager->edit_btn, LV_STATE_DISABLED);
		else
			lv_obj_add_state(manager->edit_btn, LV_STATE_DISABLED);
	}
	if (manager->delete_btn) {
		if (have_selection)
			lv_obj_remove_state(manager->delete_btn, LV_STATE_DISABLED);
		else
			lv_obj_add_state(manager->delete_btn, LV_STATE_DISABLED);
	}
	if (!manager->list_view || !scheme || !manager->list.count)
		return;
	uint32_t count = lv_obj_get_child_count(manager->list_view);

	for (uint32_t i = 0; i < count; i++) {
		lv_obj_t *row = lv_obj_get_child(manager->list_view, (int32_t)i);
		bool active = i == manager->selected;

		if (!row)
			continue;
		lv_obj_set_style_bg_color(
			row, active ? scheme->secondary_container : scheme->surface_container, 0
		);
		lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
		lv_obj_set_style_border_color(
			row, active ? scheme->primary : scheme->outline_variant, 0
		);
		lv_obj_set_style_border_width(row, aux_m3_dp(active ? 2 : 1), 0);
	}
}

static void item_row_clicked(lv_event_t *event)
{
	size_t index = (size_t)(uintptr_t)lv_event_get_user_data(event);
	item_manager *manager = lv_obj_get_user_data(lv_event_get_current_target(event));

	if (!manager || index >= manager->list.count)
		return;
	manager->selected = index;
	item_update_selection_ui(manager);
}

static int item_refresh(item_manager *manager)
{
	const aux_m3_scheme *scheme = aux_m3_scheme_current();

	if (manager->load(manager->bus, &manager->list) < 0)
		return -1;
	if (!manager->list_view)
		return 0;
	lv_obj_clean(manager->list_view);
	if (!manager->list.count) {
		lv_obj_t *empty = aux_m3_text(manager->list_view, AUX_M3_TEXT_BODY,
					      _("No configurable boot items found."));

		aux_m3_text_set_variant(empty);
		lv_obj_set_width(empty, LV_PCT(100));
		lv_obj_set_style_pad_ver(empty, aux_m3_dp(12), 0);
		manager->selected = SIZE_MAX;
		item_update_selection_ui(manager);
		return 0;
	}
	if (manager->selected >= manager->list.count)
		manager->selected = 0;
	for (size_t index = 0; index < manager->list.count; index++) {
		const boot_item *item = &manager->list.items[index];
		lv_obj_t *row = lv_button_create(manager->list_view);
		lv_obj_t *title, *sub;
		char meta[192];

		if (!row)
			continue;
		lv_obj_set_width(row, LV_PCT(100));
		lv_obj_set_height(row, LV_SIZE_CONTENT);
		lv_obj_set_style_radius(row, aux_m3_dp(12), 0);
		lv_obj_set_style_shadow_width(row, 0, 0);
		lv_obj_set_style_pad_hor(row, aux_m3_dp(12), 0);
		lv_obj_set_style_pad_ver(row, aux_m3_dp(10), 0);
		lv_obj_set_style_pad_row(row, aux_m3_dp(2), 0);
		lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
		lv_obj_set_user_data(row, manager);
		lv_obj_add_event_cb(row, item_row_clicked, LV_EVENT_CLICKED, (void *)(uintptr_t)index);

		title = aux_m3_text(row, AUX_M3_TEXT_BODY,
				    item->name[0] ? item->name : item->id);
		lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
		lv_obj_set_width(title, LV_PCT(100));
		if (scheme)
			lv_obj_set_style_text_color(title, scheme->on_surface, 0);
		lv_obj_remove_flag(title, LV_OBJ_FLAG_CLICKABLE);

		snprintf(meta, sizeof(meta), "%s · %s · %s",
			 item->id, item_mode_name(item->mode),
			 item->enabled ? _("Enabled") : _("Disabled"));
		sub = aux_m3_text(row, AUX_M3_TEXT_BODY_SMALL, meta);
		aux_m3_text_set_variant(sub);
		lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
		lv_obj_set_width(sub, LV_PCT(100));
		lv_obj_remove_flag(sub, LV_OBJ_FLAG_CLICKABLE);
	}
	item_update_selection_ui(manager);
	return 0;
}

static void item_option_selected(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);
	size_t selected = lv_dropdown_get_selected(manager->options);
	char text[5];

	if (!selected || selected > manager->option_count)
		return;
	snprintf(text, sizeof(text), "%04X", manager->option_numbers[selected - 1]);
	lv_textarea_set_text(manager->field[FIELD_OPTION], text);
}

static void item_options_set(item_manager *manager, ipcbus_view reply,
			     uint16_t current, bool have_current)
{
	ipcbus_view variables = ipcbus_view_get(reply, "Variables");

	manager->option_count = 0;
	lv_dropdown_clear_options(manager->options);
	lv_dropdown_add_option(manager->options, _("Manual entry"), 0);
	if (ipcbus_view_type(variables) != IPCBUS_TYPE_ARRAY)
		return;
	for (size_t index = 0; index < ipcbus_view_count(variables) &&
	     manager->option_count < sizeof(manager->option_numbers) / sizeof(*manager->option_numbers);
	     index++) {
		ipcbus_view item = ipcbus_view_at(variables, index);
		size_t length;
		const char *name = ipcbus_view_string(ipcbus_view_get(item, "Name"), &length);
		uint16_t number;
		bool duplicate = false;

		if (!name || length != 8 || memcmp(name, "Boot", 4) ||
		    boot_item_parse_option(name + 4, &number) < 0)
			continue;
		for (size_t previous = 0; previous < manager->option_count; previous++)
			if (manager->option_numbers[previous] == number) {
				duplicate = true;
				break;
			}
		if (duplicate)
			continue;
		manager->option_numbers[manager->option_count++] = number;
		lv_dropdown_add_option(manager->options, name, (uint32_t)manager->option_count);
		if (have_current && number == current)
			lv_dropdown_set_selected(manager->options, (uint32_t)manager->option_count);
	}
}

static void item_options_load(item_manager *manager, const boot_item *item)
{
	ipcbus_result result = { .timeout_ms = 1000 };

	item_options_set(manager, (ipcbus_view){ 0 }, 0, false);
	if (ipcbus_call_method(manager->bus, BOOTMGR_BUS_PATH, "EfiVariables", NULL, &result) < 0)
		return;
	if (!result.status)
		item_options_set(manager, result.value,
				 item->mode == BOOT_ITEM_UEFI_OPTION ? item->extra.uefi_option : 0,
				 item->mode == BOOT_ITEM_UEFI_OPTION);
	ipcbus_result_release(manager->bus, &result);
}

static void item_rescan(item_manager *manager)
{
	ipcbus_result reply = { .timeout_ms = 10000 };

	if (ipcbus_call_method(manager->bus, BOOTMGR_BUS_PATH, "Rescan", NULL, &reply) == 0)
		ipcbus_result_release(manager->bus, &reply);
}

static void item_manager_delete(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);

	if (manager->editor)
		aux_m3_dialog_close(manager->editor);
	boot_item_list_clear(&manager->list);
	free(manager->draft);
	free(manager->original);
	free(manager);
}

static void item_close(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);

	aux_m3_dialog_close(manager->dialog);
}

static void item_reload(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);

	if (item_refresh(manager) < 0)
		item_status(manager, _("Cannot load boot items"), errno);
	else
		lv_label_set_text(manager->status, "");
}

static void item_remove(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);

	if (manager->selected >= manager->list.count) {
		item_status(manager, _("Select a boot item"), 0);
		return;
	}
	const boot_item *item = &manager->list.items[manager->selected];

	if (manager->update(manager->bus, item, NULL) < 0) {
		item_status(manager, _("Cannot delete boot item"), errno);
		return;
	}
	if (item_refresh(manager) < 0)
		item_status(manager, _("Cannot reload boot items"), errno);
	else
		lv_label_set_text(manager->status, "");
	item_rescan(manager);
}

static int item_copy_field(char *dest, size_t capacity, lv_obj_t *field)
{
	const char *text = lv_textarea_get_text(field);

	if (!text || strlen(text) >= capacity)
		return -(errno = ENAMETOOLONG);
	strlcpy(dest, text, capacity);
	return 0;
}

static int item_copy_parent(char *dest, size_t capacity, lv_obj_t *field)
{
	if (!lv_dropdown_get_selected(field)) {
		dest[0] = 0;
		return 0;
	}
	lv_dropdown_get_selected_str(field, dest, (uint32_t)capacity);
	return dest[0] ? 0 : -(errno = EINVAL);
}

static int item_region(item_manager *manager, enum item_field field,
		       boot_config_memory_region *region)
{
	const char *base = lv_textarea_get_text(manager->field[field]);
	const char *size = lv_textarea_get_text(manager->field[field + 1]);
	const char *end = lv_textarea_get_text(manager->field[field + 2]);
	boot_config_memory_region from_end, parsed;

	if (!base[0] && !size[0] && !end[0]) {
		*region = (boot_config_memory_region){ 0 };
		return 0;
	}
	if (size[0]) {
		if (boot_item_parse_region(base, size, &parsed) < 0)
			return -1;
		if (end[0] && (boot_item_parse_region_end(base, end, &from_end) < 0 ||
			       parsed.size != from_end.size))
			return -(errno = EINVAL);
	} else if (boot_item_parse_region_end(base, end, &parsed) < 0) {
		return -1;
	}
	*region = parsed;
	return 0;
}

static void item_region_changed(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);
	lv_obj_t *target = lv_event_get_target(event);
	static const enum item_field fields[] = {
		FIELD_FRAMEBUFFER_BASE, FIELD_MEMORY_BASE,
		FIELD_LOAD_BASE, FIELD_KERNEL_BASE, FIELD_INITRD_BASE, FIELD_DTB_BASE
	};
	boot_config_memory_region region;
	char text[24];

	for (size_t index = 0; index < sizeof(fields) / sizeof(*fields); index++) {
		enum item_field field = fields[index];

		if (target != manager->field[field] &&
		    target != manager->field[field + 1] &&
		    target != manager->field[field + 2])
			continue;
		if (target == manager->field[field + 2]) {
			if (boot_item_parse_region_end(
				    lv_textarea_get_text(manager->field[field]),
				    lv_textarea_get_text(target), &region) < 0)
				return;
			snprintf(text, sizeof(text), "%llx", (unsigned long long)region.size);
			lv_textarea_set_text(manager->field[field + 1], text);
		} else {
			if (boot_item_parse_region(
				    lv_textarea_get_text(manager->field[field]),
				    lv_textarea_get_text(manager->field[field + 1]),
				    &region) < 0)
				return;
			snprintf(text, sizeof(text), "%llx",
				 (unsigned long long)(region.base + region.size));
			lv_textarea_set_text(manager->field[field + 2], text);
		}
		return;
	}
}

static int item_read_linux(item_manager *manager, boot_config_linux_data *data)
{
	if (item_copy_field(data->abootimg, sizeof(data->abootimg), manager->field[FIELD_IMAGE]) < 0 ||
	    item_copy_field(data->kernel, sizeof(data->kernel), manager->field[FIELD_KERNEL]) < 0 ||
	    item_copy_field(data->dtb, sizeof(data->dtb), manager->field[FIELD_DTB]) < 0 ||
	    item_copy_field(data->cmdline, sizeof(data->cmdline), manager->field[FIELD_CMDLINE]) < 0 ||
	    boot_item_parse_paths(lv_textarea_get_text(manager->field[FIELD_INITRD]),
				  data->initrd, &data->initrd_count) < 0 ||
	    boot_item_parse_paths(lv_textarea_get_text(manager->field[FIELD_DTBO]),
				  data->dtbo, &data->dtbo_count) < 0 ||
	    item_region(manager, FIELD_FRAMEBUFFER_BASE, &data->framebuffer) < 0 ||
	    item_region(manager, FIELD_MEMORY_BASE, &data->memory) < 0 ||
	    item_region(manager, FIELD_LOAD_BASE, &data->load_address) < 0 ||
	    item_region(manager, FIELD_KERNEL_BASE, &data->kernel_address) < 0 ||
	    item_region(manager, FIELD_INITRD_BASE, &data->initrd_address) < 0 ||
	    item_region(manager, FIELD_DTB_BASE, &data->dtb_address) < 0)
		return -1;
	for (size_t index = 0; index < sizeof(linux_flags) / sizeof(*linux_flags); index++)
		*(bool *)((char *)data + linux_flags[index].offset) =
			lv_obj_has_state(manager->flags[index], LV_STATE_CHECKED);
	return 0;
}

static void item_editor_deleted(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);

	manager->editor = NULL;
	manager->error = NULL;
	manager->efi_group = NULL;
	manager->linux_group = NULL;
	manager->uefi_group = NULL;
}

static void item_editor_cancel(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);

	if (manager->editor)
		aux_m3_dialog_close(manager->editor);
}

static void item_sync_mode_groups(item_manager *manager)
{
	boot_item_mode mode;

	if (!manager || !manager->mode)
		return;
	mode = (boot_item_mode)lv_dropdown_get_selected(manager->mode);
	if (manager->efi_group) {
		if (mode == BOOT_ITEM_EFI)
			lv_obj_remove_flag(manager->efi_group, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(manager->efi_group, LV_OBJ_FLAG_HIDDEN);
	}
	if (manager->linux_group) {
		if (mode == BOOT_ITEM_LINUX)
			lv_obj_remove_flag(manager->linux_group, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(manager->linux_group, LV_OBJ_FLAG_HIDDEN);
	}
	if (manager->uefi_group) {
		if (mode == BOOT_ITEM_UEFI_OPTION)
			lv_obj_remove_flag(manager->uefi_group, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(manager->uefi_group, LV_OBJ_FLAG_HIDDEN);
	}
}

static void item_mode_changed(lv_event_t *event)
{
	item_sync_mode_groups(lv_event_get_user_data(event));
}

static void item_editor_save(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);
	boot_item *item = manager->draft;
	boot_item_mode mode = (boot_item_mode)lv_dropdown_get_selected(manager->mode);

	if (item_copy_field(item->id, sizeof(item->id), manager->field[FIELD_ID]) < 0 ||
	    item_copy_field(item->name, sizeof(item->name), manager->field[FIELD_NAME]) < 0 ||
	    item_copy_field(item->description, sizeof(item->description),
			    manager->field[FIELD_DESCRIPTION]) < 0 ||
	    item_copy_field(item->icon, sizeof(item->icon), manager->field[FIELD_ICON]) < 0 ||
	    item_copy_parent(item->parent, sizeof(item->parent), manager->field[FIELD_PARENT]) < 0)
		goto fail;
	if (!item->id[0]) {
		errno = EINVAL;
		goto fail;
	}
	if (mode != item->mode)
		memset(&item->extra, 0, sizeof(item->extra));
	item->mode = mode;
	item->enabled = lv_obj_has_state(manager->enabled, LV_STATE_CHECKED);
	item->shown = lv_obj_has_state(manager->shown, LV_STATE_CHECKED);
	item->persist = lv_obj_has_state(manager->persist, LV_STATE_CHECKED);
	if (mode == BOOT_ITEM_EFI) {
		if (item_copy_field(item->extra.efi.path, sizeof(item->extra.efi.path),
				    manager->field[FIELD_EFI_PATH]) < 0 ||
		    item_copy_field(item->extra.efi.firmware_volume_guid,
				    sizeof(item->extra.efi.firmware_volume_guid),
				    manager->field[FIELD_EFI_GUID]) < 0 ||
		    item_copy_field(item->extra.efi.options, sizeof(item->extra.efi.options),
				    manager->field[FIELD_EFI_OPTIONS]) < 0)
			goto fail;
		item->extra.efi.options_widechar =
			lv_obj_has_state(manager->widechar, LV_STATE_CHECKED);
	} else if (mode == BOOT_ITEM_LINUX) {
		if (item_read_linux(manager, &item->extra.linux_data) < 0)
			goto fail;
	} else if (mode == BOOT_ITEM_UEFI_OPTION) {
		if (boot_item_parse_option(lv_textarea_get_text(manager->field[FIELD_OPTION]),
					   &item->extra.uefi_option) < 0)
			goto fail;
	} else if (mode != BOOT_ITEM_FOLDER) {
		errno = EINVAL;
		goto fail;
	}
	if (manager->update(manager->bus, manager->editing ? manager->original : NULL, item) < 0)
		goto fail;
	aux_m3_dialog_close(manager->editor);
	if (item_refresh(manager) < 0)
		item_status(manager, _("Cannot reload boot items"), errno);
	else
		lv_label_set_text(manager->status, "");
	item_rescan(manager);
	return;
fail:
	item_status(manager, _("Cannot save boot item"), errno);
}

static int item_load_paths(lv_obj_t *field,
			   const char paths[BOOT_CONFIG_PATH_COUNT_MAX][BOOT_CONFIG_PATH_MAX],
			   size_t count)
{
	char *text = calloc(BOOT_CONFIG_PATH_COUNT_MAX, BOOT_CONFIG_PATH_MAX + 1U);

	if (!text)
		return -1;
	for (size_t index = 0; index < count; index++) {
		if (index)
			strlcat(text, "\n", BOOT_CONFIG_PATH_COUNT_MAX * (BOOT_CONFIG_PATH_MAX + 1U));
		strlcat(text, paths[index],
			BOOT_CONFIG_PATH_COUNT_MAX * (BOOT_CONFIG_PATH_MAX + 1U));
	}
	lv_textarea_set_one_line(field, false);
	lv_textarea_set_text(field, text);
	free(text);
	return 0;
}

static void item_load_region(item_manager *manager, enum item_field field,
			     const boot_config_memory_region *region)
{
	char text[24];

	if (!region->size)
		return;
	snprintf(text, sizeof(text), "%llx", (unsigned long long)region->base);
	lv_textarea_set_text(manager->field[field], text);
	snprintf(text, sizeof(text), "%llx", (unsigned long long)region->size);
	lv_textarea_set_text(manager->field[field + 1], text);
	snprintf(text, sizeof(text), "%llx", (unsigned long long)(region->base + region->size));
	lv_textarea_set_text(manager->field[field + 2], text);
}

static void item_editor_open(item_manager *manager, const boot_item *item)
{
	static const boot_config_efi_data empty_efi;
	static const boot_config_linux_data empty_linux;
	static const char *const names[] = {
		N_("Folder"), N_("EFI"), N_("Linux"), N_("UEFI option")
	};
	static const struct { enum item_field field; const char *label; } efi_fields[] = {
		{ FIELD_EFI_PATH, N_("EFI path") },
		{ FIELD_EFI_GUID, N_("Firmware volume GUID") },
		{ FIELD_EFI_OPTIONS, N_("EFI options") },
	};
	static const struct { enum item_field field; const char *label; } linux_fields[] = {
		{ FIELD_IMAGE, N_("Android boot image") },
		{ FIELD_KERNEL, N_("Kernel") },
		{ FIELD_INITRD, N_("Initramfs paths, one per line") },
		{ FIELD_DTBO, N_("Overlay paths, one per line") },
		{ FIELD_DTB, N_("Device tree") },
		{ FIELD_CMDLINE, N_("Command line") },
		{ FIELD_FRAMEBUFFER_BASE, N_("Framebuffer base") },
		{ FIELD_FRAMEBUFFER_SIZE, N_("Framebuffer size") },
		{ FIELD_FRAMEBUFFER_END, N_("Framebuffer end") },
		{ FIELD_MEMORY_BASE, N_("Memory base") },
		{ FIELD_MEMORY_SIZE, N_("Memory size") },
		{ FIELD_MEMORY_END, N_("Memory end") },
		{ FIELD_LOAD_BASE, N_("Load base") },
		{ FIELD_LOAD_SIZE, N_("Load size") },
		{ FIELD_LOAD_END, N_("Load end") },
		{ FIELD_KERNEL_BASE, N_("Kernel load base") },
		{ FIELD_KERNEL_SIZE, N_("Kernel load size") },
		{ FIELD_KERNEL_END, N_("Kernel load end") },
		{ FIELD_INITRD_BASE, N_("Initramfs load base") },
		{ FIELD_INITRD_SIZE, N_("Initramfs load size") },
		{ FIELD_INITRD_END, N_("Initramfs load end") },
		{ FIELD_DTB_BASE, N_("Device tree load base") },
		{ FIELD_DTB_SIZE, N_("Device tree load size") },
		{ FIELD_DTB_END, N_("Device tree load end") },
	};
	const boot_config_efi_data *efi = item->mode == BOOT_ITEM_EFI ? &item->extra.efi : &empty_efi;
	const boot_config_linux_data *linux_data =
		item->mode == BOOT_ITEM_LINUX ? &item->extra.linux_data : &empty_linux;
	lv_obj_t *content;
	lv_display_t *disp;
	int32_t max_h;
	char option[5];

	if (manager->editor)
		return;
	*manager->draft = *item;
	*manager->original = *item;
	manager->editor = aux_m3_dialog(
		manager->dialog, manager->editing ? _("Edit boot item") : _("Add boot item"), NULL
	);
	lv_obj_add_event_cb(manager->editor, item_editor_deleted, LV_EVENT_DELETE, manager);
	content = lv_msgbox_get_content(manager->editor);
	disp = lv_obj_get_display(manager->editor);
	max_h = disp ? lv_display_get_vertical_resolution(disp) * 58 / 100 : aux_m3_dp(420);
	lv_obj_set_style_max_height(content, max_h, 0);
	lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);

	manager->error = aux_m3_text(content, AUX_M3_TEXT_BODY_SMALL, "");
	lv_obj_set_width(manager->error, LV_PCT(100));
	lv_obj_set_style_text_color(manager->error, aux_m3_scheme_current()->error, 0);
	lv_obj_add_flag(manager->error, LV_OBJ_FLAG_HIDDEN);
	manager->field[FIELD_ID] = item_input(content, _("ID"), item->id);
	manager->field[FIELD_NAME] = item_input(content, _("Name"), item->name);
	manager->field[FIELD_DESCRIPTION] = item_input(content, _("Description"), item->description);
	manager->field[FIELD_ICON] = item_input(content, _("Icon"), item->icon);

	(void)aux_m3_text(content, AUX_M3_TEXT_BODY_SMALL, _("Parent folder"));
	manager->field[FIELD_PARENT] = lv_dropdown_create(content);
	lv_obj_set_width(manager->field[FIELD_PARENT], LV_PCT(100));
	aux_lv_set_accessible_name(manager->field[FIELD_PARENT], _("Parent folder"));
	lv_dropdown_clear_options(manager->field[FIELD_PARENT]);
	lv_dropdown_add_option(manager->field[FIELD_PARENT], _("(none)"), 0);
	for (size_t index = 0, opt = 1; index < manager->list.count; index++) {
		const boot_item *folder = &manager->list.items[index];

		if (folder->mode != BOOT_ITEM_FOLDER || !strcmp(folder->id, item->id))
			continue;
		lv_dropdown_add_option(manager->field[FIELD_PARENT], folder->id, (uint32_t)opt);
		if (!strcmp(folder->id, item->parent))
			lv_dropdown_set_selected(manager->field[FIELD_PARENT], (uint32_t)opt);
		opt++;
	}

	(void)aux_m3_text(content, AUX_M3_TEXT_BODY_SMALL, _("Mode"));
	manager->mode = lv_dropdown_create(content);
	lv_obj_set_width(manager->mode, LV_PCT(100));
	lv_dropdown_clear_options(manager->mode);
	for (size_t index = 0; index < sizeof(names) / sizeof(*names); index++)
		lv_dropdown_add_option(manager->mode, _(names[index]), (uint32_t)index);
	lv_dropdown_set_selected(manager->mode, item->mode);
	lv_obj_add_event_cb(manager->mode, item_mode_changed, LV_EVENT_VALUE_CHANGED, manager);

	manager->enabled = item_check(content, _("Enabled"), item->enabled);
	manager->shown = item_check(content, _("Show"), item->shown);
	manager->persist = item_check(content, _("Persist"), item->persist);

	manager->efi_group = item_section_box(content);
	for (size_t index = 0; index < sizeof(efi_fields) / sizeof(*efi_fields); index++)
		manager->field[efi_fields[index].field] =
			item_input(manager->efi_group, _(efi_fields[index].label), NULL);
	manager->widechar = item_check(manager->efi_group, _("Wide-character EFI options"),
				       efi->options_widechar);

	manager->linux_group = item_section_box(content);
	for (size_t index = 0; index < sizeof(linux_fields) / sizeof(*linux_fields); index++)
		manager->field[linux_fields[index].field] =
			item_input(manager->linux_group, _(linux_fields[index].label), NULL);
	for (size_t index = FIELD_FRAMEBUFFER_BASE; index <= FIELD_DTB_END; index++)
		lv_obj_add_event_cb(manager->field[index], item_region_changed,
				    LV_EVENT_DEFOCUSED, manager);
	for (size_t index = 0; index < sizeof(linux_flags) / sizeof(*linux_flags); index++)
		manager->flags[index] = item_check(
			manager->linux_group, _(linux_flags[index].label),
			*(const bool *)((const char *)linux_data + linux_flags[index].offset)
		);

	manager->uefi_group = item_section_box(content);
	manager->field[FIELD_OPTION] =
		item_input(manager->uefi_group, _("UEFI option (four hex digits)"), NULL);
	(void)aux_m3_text(manager->uefi_group, AUX_M3_TEXT_BODY_SMALL, _("Discovered UEFI options"));
	manager->options = lv_dropdown_create(manager->uefi_group);
	lv_obj_set_width(manager->options, LV_PCT(100));
	aux_lv_set_accessible_name(manager->options, _("Discovered UEFI options"));
	lv_obj_add_event_cb(manager->options, item_option_selected, LV_EVENT_VALUE_CHANGED, manager);

	lv_textarea_set_text(manager->field[FIELD_EFI_PATH], efi->path);
	lv_textarea_set_text(manager->field[FIELD_EFI_GUID], efi->firmware_volume_guid);
	lv_textarea_set_text(manager->field[FIELD_EFI_OPTIONS], efi->options);
	lv_textarea_set_text(manager->field[FIELD_IMAGE], linux_data->abootimg);
	lv_textarea_set_text(manager->field[FIELD_KERNEL], linux_data->kernel);
	if (item_load_paths(manager->field[FIELD_INITRD], linux_data->initrd,
			    linux_data->initrd_count) < 0 ||
	    item_load_paths(manager->field[FIELD_DTBO], linux_data->dtbo,
			    linux_data->dtbo_count) < 0) {
		int saved = errno;

		aux_m3_dialog_close(manager->editor);
		item_status(manager, _("Cannot open boot item"), saved);
		return;
	}
	lv_textarea_set_text(manager->field[FIELD_DTB], linux_data->dtb);
	lv_textarea_set_text(manager->field[FIELD_CMDLINE], linux_data->cmdline);
	item_load_region(manager, FIELD_FRAMEBUFFER_BASE, &linux_data->framebuffer);
	item_load_region(manager, FIELD_MEMORY_BASE, &linux_data->memory);
	item_load_region(manager, FIELD_LOAD_BASE, &linux_data->load_address);
	item_load_region(manager, FIELD_KERNEL_BASE, &linux_data->kernel_address);
	item_load_region(manager, FIELD_INITRD_BASE, &linux_data->initrd_address);
	item_load_region(manager, FIELD_DTB_BASE, &linux_data->dtb_address);
	if (item->mode == BOOT_ITEM_UEFI_OPTION) {
		snprintf(option, sizeof(option), "%04x", item->extra.uefi_option);
		lv_textarea_set_text(manager->field[FIELD_OPTION], option);
	}
	item_options_load(manager, item);
	item_sync_mode_groups(manager);
	lv_obj_add_event_cb(aux_m3_dialog_action(manager->editor, _("Cancel")),
			    item_editor_cancel, LV_EVENT_CLICKED, manager);
	lv_obj_add_event_cb(aux_m3_dialog_action(manager->editor, _("Save")),
			    item_editor_save, LV_EVENT_CLICKED, manager);
}

static void item_add(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);
	static const boot_item blank = { .enabled = true, .shown = true, .persist = true };

	manager->editing = false;
	item_editor_open(manager, &blank);
}

static void item_edit(lv_event_t *event)
{
	item_manager *manager = lv_event_get_user_data(event);

	if (manager->selected >= manager->list.count) {
		item_status(manager, _("Select a boot item"), 0);
		return;
	}
	manager->editing = true;
	item_editor_open(manager, &manager->list.items[manager->selected]);
}

int boot_item_manager_open(lv_obj_t *parent, int bus)
{
	item_manager *manager;
	lv_obj_t *content, *toolbar, *btn;
	lv_display_t *disp;
	int32_t list_max_h;

	if (!parent || bus < 0)
		return -(errno = EINVAL);
	manager = calloc(1, sizeof(*manager));
	if (!manager)
		return -1;
	manager->load = boot_item_manage_list;
	manager->update = boot_item_manage;
	manager->selected = SIZE_MAX;
	manager->draft = calloc(1, sizeof(*manager->draft));
	if (!manager->draft) {
		free(manager);
		return -1;
	}
	manager->original = calloc(1, sizeof(*manager->original));
	if (!manager->original) {
		free(manager->draft);
		free(manager);
		return -1;
	}
	manager->bus = bus;
	manager->dialog = aux_m3_dialog(parent, _("Manage boot items"), NULL);
	lv_obj_add_event_cb(manager->dialog, item_manager_delete, LV_EVENT_DELETE, manager);
	content = lv_msgbox_get_content(manager->dialog);
	disp = lv_obj_get_display(manager->dialog);
	list_max_h = disp ? lv_display_get_vertical_resolution(disp) * 42 / 100 : aux_m3_dp(300);

	manager->status = aux_m3_text(content, AUX_M3_TEXT_BODY_SMALL, "");
	aux_m3_text_set_variant(manager->status);
	lv_obj_set_width(manager->status, LV_PCT(100));
	lv_obj_add_flag(manager->status, LV_OBJ_FLAG_HIDDEN);

	manager->list_view = lv_obj_create(content);
	lv_obj_remove_style_all(manager->list_view);
	lv_obj_set_width(manager->list_view, LV_PCT(100));
	lv_obj_set_height(manager->list_view, LV_SIZE_CONTENT);
	lv_obj_set_style_max_height(manager->list_view, list_max_h, 0);
	lv_obj_set_flex_flow(manager->list_view, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(manager->list_view, aux_m3_dp(8), 0);
	lv_obj_set_scroll_dir(manager->list_view, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(manager->list_view, LV_SCROLLBAR_MODE_AUTO);
	aux_lv_set_accessible_name(manager->list_view, _("Boot items"));

	toolbar = lv_obj_create(content);
	lv_obj_remove_style_all(toolbar);
	lv_obj_set_size(toolbar, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(toolbar, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_gap(toolbar, aux_m3_dp(8), 0);

	btn = aux_m3_button(toolbar, AUX_M3_BUTTON_TONAL, LV_SYMBOL_PLUS, _("Add"));
	lv_obj_add_event_cb(btn, item_add, LV_EVENT_CLICKED, manager);
	manager->edit_btn = aux_m3_button(toolbar, AUX_M3_BUTTON_OUTLINED, LV_SYMBOL_EDIT, _("Edit"));
	lv_obj_add_event_cb(manager->edit_btn, item_edit, LV_EVENT_CLICKED, manager);
	manager->delete_btn = aux_m3_button(toolbar, AUX_M3_BUTTON_OUTLINED, LV_SYMBOL_TRASH, _("Delete"));
	lv_obj_add_event_cb(manager->delete_btn, item_remove, LV_EVENT_CLICKED, manager);
	btn = aux_m3_button(toolbar, AUX_M3_BUTTON_TEXT, LV_SYMBOL_REFRESH, _("Reload"));
	lv_obj_add_event_cb(btn, item_reload, LV_EVENT_CLICKED, manager);

	lv_obj_add_event_cb(aux_m3_dialog_action(manager->dialog, _("Close")),
			    item_close, LV_EVENT_CLICKED, manager);
	if (item_refresh(manager) < 0)
		item_status(manager, _("Cannot load boot items"), errno);
	return 0;
}
