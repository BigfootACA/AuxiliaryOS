/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A bounded loader for LVGL Editor style XML UI descriptions.
 */

#ifndef AUXILIARYOS_GUI_LVGL_XML_H
#define AUXILIARYOS_GUI_LVGL_XML_H

#include<gui/css.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define AUX_LV_XML_PATH_MAX 256U
#define AUX_LV_XML_MESSAGE_MAX 192U
#define AUX_LV_XML_SOURCE_MAX (1024U*1024U)
#define AUX_LV_XML_OBJECT_MAX 1024U
/* Of one template instance; those are not in the count above. */
#define AUX_LV_XML_TEMPLATE_OBJECT_MAX 64U
#define AUX_LV_XML_DEPTH_MAX 32U
#define AUX_LV_XML_NAME_MAX 64U

typedef struct aux_lv_xml_doc aux_lv_xml_doc;
enum aux_lv_xml_subject_type{
	AUX_LV_XML_SUBJECT_INT,
	AUX_LV_XML_SUBJECT_STRING,
};
typedef struct aux_lv_xml_diag{
	char path[AUX_LV_XML_PATH_MAX];
	char message[AUX_LV_XML_MESSAGE_MAX];
	unsigned line,column;
	int error;
	bool preflight_failed;
}aux_lv_xml_diag;

/* Called for a supported XML event. The callback name comes from the document. */
typedef int(*aux_lv_xml_event_fn)(
	void*opaque,const char*callback,lv_obj_t*target,
	const char*trigger,const char*user_data
);
/* Called before the document removes any widget. */
typedef void(*aux_lv_xml_closing_fn)(void*opaque);
typedef void(*aux_lv_xml_finalized_fn)(void*opaque);

struct aux_lv_xml_options{
	/* Applied by name and class after the tree is built; may be NULL. */
	const aux_css_sheet*css;
	aux_lv_xml_event_fn event;
	void*event_opaque;
	aux_lv_xml_closing_fn closing;
	void*closing_opaque;
};

/*
 * Loads <component> with one <view> or a bare <view> below parent.
 * XML is parsed by the existing mxml library. Unsupported upstream metadata,
 * widgets, bindings and attributes fail with ENOTSUP instead of being guessed.
 * On failure no widget from the document remains below parent.
 * Text formats allow at most one %d/%i for integers or %s for strings, plus %%.
 * Fixed width and precision are limited to 256; dynamic fields are rejected.
 */
extern aux_lv_xml_doc*aux_lv_xml_load(
	lv_obj_t*parent,const char*text,size_t length,const char*path,
	const struct aux_lv_xml_options*options,aux_lv_xml_diag*diag
);
/* The document still owns its root; deleting it elsewhere is safe for find/handles. */
extern void aux_lv_xml_close(aux_lv_xml_doc*doc);
/* A named object, or NULL and ENOENT after deletion or close. */
extern lv_obj_t*aux_lv_xml_find(const aux_lv_xml_doc*doc,const char*name);
/* True while obj is one of the document's live widgets. */
extern bool aux_lv_xml_contains(const aux_lv_xml_doc*doc,const lv_obj_t*obj);
/* The XML name of obj, or NULL when it has none or was removed. */
extern const char*aux_lv_xml_name_of(const aux_lv_xml_doc*doc,const lv_obj_t*obj);
/*
 * The widget inside obj that has its events, focus and state: the input of an
 * m3_text_field, the navigation button of an m3_app_bar, and else obj itself.
 */
extern lv_obj_t*aux_lv_xml_control(const aux_lv_xml_doc*doc,lv_obj_t*obj);
/* The label with the text of an m3_app_bar or m3_list_item, or NULL. */
extern lv_obj_t*aux_lv_xml_label(const aux_lv_xml_doc*doc,lv_obj_t*obj);
extern lv_obj_t*aux_lv_xml_root(const aux_lv_xml_doc*doc);
/* Replaces the event hook; the bridge uses this after loading its document. */
extern int aux_lv_xml_set_event(
	aux_lv_xml_doc*doc,aux_lv_xml_event_fn event,void*opaque
);
extern int aux_lv_xml_set_closing(
	aux_lv_xml_doc*doc,aux_lv_xml_closing_fn closing,void*opaque
);
/* Called once after all XML objects and document resources are freed. */
extern int aux_lv_xml_set_finalized(
	aux_lv_xml_doc*doc,aux_lv_xml_finalized_fn finalized,void*opaque
);
/* Display subjects have bind_text readers and no write-back controls. */
extern int aux_lv_xml_subject_get_type(
	const aux_lv_xml_doc*doc,const char*name,
	enum aux_lv_xml_subject_type*type
);
extern int aux_lv_xml_subject_attach(aux_lv_xml_doc*doc,const char*name);
extern int aux_lv_xml_subject_detach(aux_lv_xml_doc*doc,const char*name);
extern int aux_lv_xml_subject_set_int(
	aux_lv_xml_doc*doc,const char*name,int64_t value
);
extern int aux_lv_xml_subject_set_string(
	aux_lv_xml_doc*doc,const char*name,const char*value,size_t length
);
extern int aux_lv_xml_subject_reset(aux_lv_xml_doc*doc,const char*name);
/* True when obj has a display-only subject binding. */
extern bool aux_lv_xml_object_display_attached(
	const aux_lv_xml_doc*doc,const lv_obj_t*obj
);

/*
 * <template name="row"> with one widget may stand anywhere in the view and
 * shows nothing there. An instance is made below parent, with css when given.
 * The names in it are its own: find does not see them, find_in does.
 */
extern lv_obj_t*aux_lv_xml_instantiate(
	aux_lv_xml_doc*doc,lv_obj_t*parent,const char*name,const aux_css_sheet*css
);
extern lv_obj_t*aux_lv_xml_find_in(
	const aux_lv_xml_doc*doc,const lv_obj_t*instance,const char*name
);
extern bool aux_lv_xml_has_template(const aux_lv_xml_doc*doc,const char*name);

/* Dynamic child creation/removal within the document's object cap. */
extern lv_obj_t *aux_lv_xml_create_child(
	aux_lv_xml_doc *doc, lv_obj_t *parent,
	const char *tag, const char *name
);
extern int aux_lv_xml_remove(aux_lv_xml_doc *doc, lv_obj_t *obj);
extern int aux_lv_xml_clear(aux_lv_xml_doc *doc, lv_obj_t *parent);
extern int aux_lv_xml_attach_event(
	aux_lv_xml_doc *doc, lv_obj_t *obj, const char *trigger,
	const char *callback, const char *user_data
);

/* Custom widget factories registered by native apphost libraries. */
typedef lv_obj_t *(*aux_lv_xml_widget_factory)(
	lv_obj_t *parent, const char *tag, void *opaque
);
extern int aux_lv_xml_register_widget(
	const char *tag, aux_lv_xml_widget_factory factory, void *opaque
);
extern void aux_lv_xml_unregister_widget(const char *tag);

#endif
