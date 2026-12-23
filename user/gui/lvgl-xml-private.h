/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_LVGL_XML_PRIVATE_H
#define AUXILIARYOS_GUI_LVGL_XML_PRIVATE_H

#include<gui/lvgl-xml.h>
#include<mxml.h>

typedef struct xml_object{
	struct aux_lv_xml_doc*doc;
	lv_obj_t*obj;
	char*name;
	/* The enum xml_widget_kind it was made as. */
	int kind;
	/* The first object of the template instance this is part of. */
	struct xml_object*scope;
	struct xml_object*next;
}xml_object;

/* The node is part of doc->tree. */
typedef struct xml_template{
	char*name;
	mxml_node_t*node;
	struct xml_template*next;
}xml_template;

typedef struct xml_const{
	char*name,*value;
	struct xml_const*next;
}xml_const;

typedef struct xml_style{
	char*name;
	lv_style_t style;
	bool initialized;
	struct xml_style*next;
}xml_style;

typedef struct xml_subject{
	char*name;
	lv_subject_t subject;
	char*buffer,*previous,*fallback;
	size_t size;
	enum xml_subject_type{XML_SUBJECT_INT,XML_SUBJECT_STRING}type;
	int32_t fallback_int;
	unsigned text_bindings,write_bindings;
	bool display_attached;
	bool initialized;
	struct xml_subject*next;
}xml_subject;

typedef struct xml_event{
	xml_object*target;
	char*callback,*trigger,*user_data;
	lv_event_code_t code;
	bool busy;
	struct xml_event*next;
}xml_event;

typedef struct xml_binding{
	char*format;
	xml_subject*subject;
	xml_object*target;
	bool write;
	struct xml_binding*next;
}xml_binding;

typedef struct xml_style_op{
	lv_style_prop_t prop;
	lv_style_value_t value;
}xml_style_op;

struct aux_lv_xml_doc{
	lv_obj_t*parent,*root;
	xml_object*root_record;
	xml_object*objects;
	xml_const*consts;
	xml_style*styles;
	xml_subject*subjects;
	xml_event*events;
	xml_binding*bindings;
	xml_template*templates;
	/* Kept after loading only for the templates. */
	mxml_node_t*tree;
	aux_lv_xml_event_fn event;
	void*event_opaque;
	aux_lv_xml_closing_fn closing;
	void*closing_opaque;
	aux_lv_xml_finalized_fn finalized;
	void*finalized_opaque;
	aux_lv_xml_diag*diag;
	unsigned callback_depth;
	bool is_closing,finalizing;
};

extern int xml_fail(aux_lv_xml_doc*doc,const char*path,unsigned line,int error,
	const char*format,...);
extern const char*xml_attr(const char*name,const char**attrs);
extern const char*xml_value(const aux_lv_xml_doc*doc,const char*value);
extern int xml_parse_int(const char*text,int32_t*value);
extern int xml_parse_size(const char*text,int32_t*value);
extern int xml_parse_bool(const char*text,bool*value);
extern int xml_parse_opa(const char*text,lv_opa_t*value);
extern int xml_parse_color(const char*text,lv_color_t*color);
extern int xml_parse_align(const char*text,lv_align_t*value);
extern int xml_parse_text_align(const char*text,lv_text_align_t*value);
extern int xml_parse_border_side(const char*text,lv_border_side_t*value);
extern int xml_parse_flex_flow(const char*text,lv_flex_flow_t*value);
extern int xml_parse_flex_align(const char*text,lv_flex_align_t*value);
extern int xml_parse_layout(const char*text,uint32_t*value);
extern lv_state_t xml_parse_state(const char*text);
extern lv_part_t xml_parse_part(const char*text);
extern lv_event_code_t xml_event_code(const char*text);
extern xml_style*xml_style_find(const aux_lv_xml_doc*doc,const char*name);
extern xml_subject*xml_subject_find(const aux_lv_xml_doc*doc,const char*name);
extern int xml_style_set(lv_style_t*style,const char*name,const char*text);
extern int xml_style_attr(aux_lv_xml_doc*doc,lv_obj_t*obj,const char*attribute,
	const char*text);
extern int xml_style_selector(const char*text,lv_style_selector_t*selector);

#endif
