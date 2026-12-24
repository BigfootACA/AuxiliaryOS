/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../script/script.h"
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-script-ui.h>
#include<errno.h>
#include<libintl.h>
#include<linux/input-event-codes.h>
#include<locale.h>
#include<lvgl.h>
#include<stdio.h>
#include<stdlib.h>
#include<stdint.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/window.h>
#include<unistd.h>

#define TEST_WIDTH 160
#define TEST_HEIGHT 96
#define TEST_EVENT_MAX 64U

static uint32_t pixels[TEST_WIDTH*TEST_HEIGHT];
static uint32_t before_pixels[TEST_WIDTH*TEST_HEIGHT];
static unsigned failures,checks;
static unsigned flushes;
static lv_area_t expected_flush_area;
static bool flush_hit;

static void check(bool condition,const char*message){
	checks++;
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void flush_display(lv_display_t*display,const lv_area_t*area,uint8_t*map){
	if(area){
		flushes++;
		if(area->x1<=expected_flush_area.x2&&area->x2>=expected_flush_area.x1&&
			area->y1<=expected_flush_area.y2&&area->y2>=expected_flush_area.y1)
			flush_hit=true;
	}
	(void)map;
	lv_display_flush_ready(display);
}

static uint32_t pixel(unsigned x,unsigned y){
	return pixels[y*TEST_WIDTH+x]&0xffffffU;
}

static bool color_is(lv_color_t color,uint8_t red,uint8_t green,uint8_t blue){
	return color.red==red&&color.green==green&&color.blue==blue;
}

static void report_diag(const char*kind,const char*path,const char*message,
	unsigned line,int error
){
	printf("%s: %s:%u: %s (%s)\n",kind,path,line,message,strerror(error));
}

static aux_lv_xml_doc*load_xml(
	lv_obj_t*parent,const char*text,const char*path,
	const struct aux_lv_xml_options*options,aux_lv_xml_diag*diag
){
	aux_lv_xml_doc*doc=aux_lv_xml_load(parent,text,strlen(text),path,options,diag);
	if(!doc)report_diag("xml",diag->path,diag->message,diag->line,diag->error);
	return doc;
}

static aux_lv_script_ui*load_bridge(
	script*s,lv_obj_t*parent,const char*xml,const char*css,
	aux_lv_script_ui_diag*diag
){
	aux_lv_script_ui*ui=aux_lv_script_ui_load(
		s,parent,xml,strlen(xml),"<test.xml>",css,strlen(css),"<test.css>",diag
	);
	if(ui)return ui;
	if(diag->css.error)
		report_diag("css",diag->css.path,diag->css.message,diag->css.line,
			diag->css.error);
	if(diag->xml.error)
		report_diag("xml",diag->xml.path,diag->xml.message,diag->xml.line,
			diag->xml.error);
	return NULL;
}

static bool eval_script(
	script*s,const script_engine*engine,const char*source,const char*name,
	const char*message
){
	if(engine->eval(s,source,strlen(source),name,false)<0){
		check(false,message);
		return false;
	}
	check(true,message);
	return true;
}

static void test_errors(lv_obj_t*parent){
	static const struct{
		const char*xml;
		int error;
		const char*message;
	}cases[]={
		{"<component><view name=\"root\"></component>",EINVAL,
			"malformed XML fails with its location"},
		{"<view name=\"one\"/><view name=\"two\"/>",EINVAL,
			"more than one document element is rejected"},
		{"<tool/>",ENOTSUP,"an unknown root element is unsupported"},
		{"<component><view name=\"root\" bogus=\"1\"/></component>",EINVAL,
			"an unknown attribute is rejected"},
		{"<component><view name=\"root\" width=\"8\"height=\"8\"/></component>",
			EINVAL,"attributes require separating whitespace"},
		{"<component><view name=\"root\"><lv_chart/></view></component>",ENOTSUP,
			"an unsupported widget is rejected"},
		{"<component><gradients/><view name=\"root\"/></component>",ENOTSUP,
			"unsupported metadata is rejected"},
		{"<component><view name=\"root\"><lv_label bind_x=\"value\"/></view></component>",
			ENOTSUP,"an unsupported binding is rejected"},
		{"<component><view name=\"root\"><lv_obj name=\"$value\"/></view></component>",
			ENOTSUP,"component parameters are rejected"},
		{"<component><consts><flt name=\"value\" value=\"1\"/>"
			"</consts><view name=\"root\"/></component>",
			ENOTSUP,"an unsupported constant type is rejected"},
		{"<component><subjects><float name=\"value\" value=\"1\"/>"
			"</subjects><view name=\"root\"/></component>",
			ENOTSUP,"an unsupported subject type is rejected"},
		{"<component><styles><style name=\"a\"/><style name=\"a\"/>"
			"</styles><view name=\"root\"/></component>",
			EINVAL,"duplicate style names are rejected"},
		{"<component><view name=\"root\"><lv_obj name=\"same\"/>"
			"<lv_obj name=\"same\"/></view></component>",
			EINVAL,"duplicate object names are rejected"},
		{"<component><view name=\"root\"><lv_event-click/></view></component>",
			ENOTSUP,"an unsupported event element is rejected"},
		{"<component><view name=\"root\"><lv_obj><lv_event-call_function "
			"trigger=\"single_clicked\" callback=\"activate\"/></lv_obj>"
			"</view></component>",
			EINVAL,"an unavailable event trigger is rejected"},
		{"<component><view name=\"root\"><lv_obj><lv_event-call_function "
			"callback=\"activate\" extra=\"1\"/></lv_obj></view></component>",
			EINVAL,"an event with unsupported attributes is rejected"},
		{"<component><styles><style name=\"a\"/></styles>"
			"<view name=\"root\" styles=\"a:\"/></component>",
			EINVAL,"an empty style selector is rejected"},
		{"<component><styles><style name=\"a\"/></styles>"
			"<view name=\"root\" styles=\"a:unknown\"/></component>",
			ENOTSUP,"an unknown style selector is unsupported"},
		{"<component><view name=\"root\" width=\"$width\"/></component>",ENOTSUP,
			"a parameter value is rejected instead of guessed"},
		{"<view style_width=\"$width\"/>", ENOTSUP,
			"local style parameters preserve ENOTSUP"},
		{"<component><subjects><int name=\"n\" value=\"5\"/></subjects>"
			"<view><lv_label bind_text=\"n '%d %d'\"/></view></component>",
			EINVAL, "text bindings reject more than one conversion"},
	};
	static const char nul[]={'<','c','o','m','p','o','n','e','n','t','>',0,'<'};
	aux_lv_xml_diag diag;
	unsigned before;
	for(size_t index=0;index<sizeof(cases)/sizeof(cases[0]);index++){
		aux_lv_xml_doc*doc;
		before=lv_obj_get_child_count(parent);
		doc=load_xml(parent,cases[index].xml,"<invalid.xml>",NULL,&diag);
		check(!doc&&diag.error==cases[index].error&&diag.path[0],
			cases[index].message);
		if(index==0)check(diag.line>0,"malformed XML reports its line");
		check(lv_obj_get_child_count(parent)==before,
			"a failed XML load removes every widget it created");
		aux_lv_xml_close(doc);
	}
	before=lv_obj_get_child_count(parent);
	check(!aux_lv_xml_load(parent,nul,sizeof(nul),"<nul.xml>",NULL,&diag)&&
		diag.error==EINVAL,"embedded NUL bytes are rejected");
	check(lv_obj_get_child_count(parent)==before,
		"an embedded NUL leaves no partial view");
}

static void test_text_formats(lv_obj_t *parent)
{
	static const struct {
		const char *type, *format, *text;
	} cases[] = {
		{"int", "%s", NULL},
		{"string", "%d", NULL},
		{"int", "%n", NULL},
		{"int", "%ld", NULL},
		{"int", "%f", NULL},
		{"int", "%u", NULL},
		{"int", "%*d", NULL},
		{"string", "%.*s", NULL},
		{"int", "%1$d", NULL},
		{"int", "%", NULL},
		{"int", "%0", NULL},
		{"int", "%257d", NULL},
		{"string", "%.257s", NULL},
		{"int", "%999999999999999999999d", NULL},
		{"string", "%s %s", NULL},
		{"string", "%+s", NULL},
		{"int", "%#d", NULL},
		{"int", "", NULL},
		{"int", "%d", "5"},
		{"int", "%i", "5"},
		{"int", "%+04d%%", "+005%"},
		{"int", "%.3d", "005"},
		{"int", "100%%", "100%"},
		{"string", "%s", "ready"},
		{"string", "%6.2s", "    re"},
		{"string", "%-6.2s", "re    "},
		{"string", "", "ready"},
	};
	char xml[1024];

	for (size_t index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		aux_lv_xml_diag diag;
		aux_lv_xml_doc *doc;
		unsigned int before = lv_obj_get_child_count(parent);
		const char *value = "ready";

		if (!strcmp(cases[index].type, "int"))
			value = "5";
		snprintf(xml, sizeof(xml),
			"<component><subjects><%s name=\"n\" value=\"%s\"/></subjects>"
			"<view><lv_label name=\"label\" bind_text=\"n '%s'\"/>"
			"</view></component>", cases[index].type, value, cases[index].format);
		doc = aux_lv_xml_load(parent, xml, strlen(xml), "<format.xml>", NULL, &diag);
		if (cases[index].text) {
			lv_obj_t *label = doc ? aux_lv_xml_find(doc, "label") : NULL;

			check(label && !strcmp(lv_label_get_text(label), cases[index].text),
				"a text binding renders its safe subject format");
		} else {
			check(!doc && errno == EINVAL && diag.error == EINVAL,
				"an unsafe text format fails with EINVAL");
			check(lv_obj_get_child_count(parent) == before,
				"an unsafe text format rolls back the view");
		}
		aux_lv_xml_close(doc);
		check(lv_obj_get_child_count(parent) == before,
			"text format tests leave no widgets behind");
	}
}

static void test_empty_text(lv_obj_t *parent)
{
	static const char xml[] =
		"<component><view><lv_label name=\"empty\" text=\"\"/></view></component>";
	/* One message, the empty one, whose translation is the header. */
	static const struct {
		uint32_t words[7], original[2], translation[2];
		char text[16];
	} catalog = {
		{0x950412deU, 0, 1, 28, 36, 0, 0}, {0, 44}, {13, 45}, "\0Language: zz\n",
	};
	char root[] = "/tmp/xml-selftest.XXXXXX", path[96];
	aux_lv_xml_diag diag;
	aux_lv_xml_doc *doc;
	lv_obj_t *label;
	FILE *file;

	(void)mkdir("/tmp", 0777);
	if (!mkdtemp(root)) {
		check(false, "a directory for the catalog is made");
		return;
	}
	snprintf(path, sizeof(path), "%s/zz", root);
	(void)mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/zz/LC_MESSAGES", root);
	(void)mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/zz/LC_MESSAGES/xml-selftest.mo", root);
	file = fopen(path, "w");
	check(file && fwrite(&catalog, sizeof(catalog), 1, file) == 1 && !fclose(file),
		"a catalog is written");
	(void)bindtextdomain("xml-selftest", root);
	(void)textdomain("xml-selftest");
	(void)setlocale(LC_MESSAGES, "zz");
	check(!strcmp(gettext(""), "Language: zz\n"), "the catalog has a header");
	doc = load_xml(parent, xml, "<empty.xml>", NULL, &diag);
	label = doc ? aux_lv_xml_find(doc, "empty") : NULL;
	check(label && !lv_label_get_text(label)[0], "an empty text stays empty with a catalog");
	aux_lv_xml_close(doc);
	(void)setlocale(LC_MESSAGES, "C");
	(void)textdomain("messages");
	(void)unlink(path);
	*strrchr(path, '/') = 0;
	(void)rmdir(path);
	*strrchr(path, '/') = 0;
	(void)rmdir(path);
	(void)rmdir(root);
}

static void test_subject_display_growth(lv_display_t*display,lv_obj_t*parent){
	static const char xml[]=
		"<component><subjects><string name=\"message\" value=\"\"/>"
		"</subjects><view name=\"root\">"
		"<lv_label name=\"one\" bind_text=\"message\"/>"
		"<lv_label name=\"two\" bind_text=\"message '%s'\"/>"
		"</view></component>";
	const char text[]="更新後的文字";
	aux_lv_xml_diag diag;
	aux_lv_xml_doc*doc=load_xml(parent,xml,"<growth-red.xml>",NULL,&diag);
	enum aux_lv_xml_subject_type type;
	lv_obj_t*one=doc?aux_lv_xml_find(doc,"one"):NULL;
	lv_obj_t*two=doc?aux_lv_xml_find(doc,"two"):NULL;
	lv_area_t label_area;
	check(doc&&aux_lv_xml_subject_get_type(doc,"message",&type)==0&&
		type==AUX_LV_XML_SUBJECT_STRING&&
		aux_lv_xml_subject_attach(doc,"message")==0,
		"a text subject can be attached for display updates");
	if(one){
		lv_obj_get_coords(one,&label_area);
		expected_flush_area=label_area;
		lv_refr_now(display);
		memcpy(before_pixels,pixels,sizeof(pixels));
		flushes=0;flush_hit=false;
	}
	if(doc)check(aux_lv_xml_subject_set_string(doc,"message",text,strlen(text))==0,
		"a display subject accepts an update");
	check(one&&!strcmp(lv_label_get_text(one),text)&&two&&
		!strcmp(lv_label_get_text(two),text),
		"an empty subject accepts a longer update without truncation");
	{
		if(one)lv_refr_now(display);
		bool pixels_changed=memcmp(before_pixels,pixels,sizeof(pixels))!=0;
		check(one&&flushes>0&&flush_hit&&pixels_changed,
			"a subject update invalidates and flushes the label display area");
	}
	aux_lv_xml_close(doc);
}

static void test_subject_model(lv_obj_t*parent){
	static const char int_xml[]=
		"<component><subjects><int name=\"count\" value=\"-1\"/>"
		"</subjects><view name=\"root\">"
		"<lv_label name=\"one\" bind_text=\"count 'A:%d'\"/>"
		"<lv_label name=\"two\" bind_text=\"count 'B:%d'\"/>"
		"</view></component>";
	static const char string_xml[]=
		"<component><subjects><string name=\"message\" value=\"\"/>"
		"</subjects><view name=\"root\">"
		"<lv_label name=\"one\" bind_text=\"message\"/>"
		"<lv_label name=\"two\" bind_text=\"message '%s'\"/>"
		"</view></component>";
	static const char mixed_xml[]=
		"<component><subjects><int name=\"count\" value=\"1\"/>"
		"</subjects><view name=\"root\">"
		"<lv_label name=\"label\" bind_text=\"count '%d'\"/>"
		"<lv_slider name=\"slider\" bind_value=\"count\"/>"
		"</view></component>";
	static const char no_reader_xml[]=
		"<component><subjects><int name=\"count\" value=\"1\"/>"
		"</subjects><view name=\"root\"/></component>";
	aux_lv_xml_diag diag;
	aux_lv_xml_doc*doc;
	enum aux_lv_xml_subject_type type;
	lv_obj_t*one,*two;
	char max[256],too_long[257],invalid[4]={0};
	size_t length=0;

	doc=load_xml(parent,int_xml,"<subject-int.xml>",NULL,&diag);
	one=doc?aux_lv_xml_find(doc,"one"):NULL;
	two=doc?aux_lv_xml_find(doc,"two"):NULL;
	check(doc&&aux_lv_xml_subject_get_type(doc,"count",&type)==0&&
		type==AUX_LV_XML_SUBJECT_INT,"integer subject type is discoverable");
	check(doc&&aux_lv_xml_subject_attach(doc,"count")==0&&
		one&&two&&!strcmp(lv_label_get_text(one),"A:-1")&&
		!strcmp(lv_label_get_text(two),"B:-1"),
		"attaching an integer subject keeps both formatted labels live");
	check(doc&&aux_lv_xml_subject_set_int(doc,"count",0)==0&&
		!strcmp(lv_label_get_text(one),"A:0")&&
		!strcmp(lv_label_get_text(two),"B:0"),
		"integer updates reach both labels");
	check(doc&&aux_lv_xml_subject_set_int(doc,"count",INT32_MAX)==0&&
		!strcmp(lv_label_get_text(one),"A:2147483647")&&
		!strcmp(lv_label_get_text(two),"B:2147483647"),
		"the largest int32 value is displayed exactly");
	errno=0;
	check(doc&&aux_lv_xml_subject_set_int(doc,"count",(int64_t)INT32_MAX+1)<0&&
		errno==ERANGE&&!strcmp(lv_label_get_text(one),"A:-1")&&
		!strcmp(lv_label_get_text(two),"B:-1"),
		"an integer overflow rejects the value and restores fallback");
	check(doc&&aux_lv_xml_subject_reset(doc,"count")==0&&
		!strcmp(lv_label_get_text(one),"A:-1")&&
		!strcmp(lv_label_get_text(two),"B:-1"),
		"integer reset restores the XML fallback");
	check(doc&&aux_lv_xml_subject_attach(doc,"count")<0&&errno==EEXIST,
		"a subject cannot be attached twice");
	aux_lv_xml_close(doc);

	doc=load_xml(parent,string_xml,"<subject-string.xml>",NULL,&diag);
	one=doc?aux_lv_xml_find(doc,"one"):NULL;
	two=doc?aux_lv_xml_find(doc,"two"):NULL;
	check(doc&&aux_lv_xml_subject_get_type(doc,"message",&type)==0&&
		type==AUX_LV_XML_SUBJECT_STRING,"string subject type is discoverable");
	check(doc&&aux_lv_xml_subject_attach(doc,"message")==0,
		"an empty string subject can be attached for display");
	{
		const char text[]="資料更新後的較長文字";
		check(aux_lv_xml_subject_set_string(doc,"message",text,strlen(text))==0&&
			!strcmp(lv_label_get_text(one),text)&&
			!strcmp(lv_label_get_text(two),text),
			"a longer UTF-8 string updates both labels");
	}
	check(doc&&aux_lv_xml_subject_set_string(doc,"message","",0)==0&&
		!strcmp(lv_label_get_text(one),"")&&!strcmp(lv_label_get_text(two),""),
		"an empty string update reaches every label");
	for(unsigned index=0;index<63;index++){
		max[length++]=(char)0xe4;max[length++]=(char)0xb8;max[length++]=(char)0xad;
	}
	while(length<255)max[length++]='x';
	max[length]=0;
	memset(too_long,'y',256);too_long[256]=0;
	check(length==255&&aux_lv_xml_subject_set_string(doc,"message",max,length)==0&&
		strlen(lv_label_get_text(one))==255&&
		!memcmp(lv_label_get_text(one),max,255),
		"a 255-byte UTF-8 value is displayed without truncation");
	errno=0;
	check(aux_lv_xml_subject_set_string(doc,"message",too_long,256)<0&&
		errno==E2BIG&&!strcmp(lv_label_get_text(one),"")&&
		!strcmp(lv_label_get_text(two),""),
		"a 256-byte value is rejected and restores fallback");
	invalid[0]=(char)0xc0;invalid[1]=(char)0x80;
	errno=0;
	check(aux_lv_xml_subject_set_string(doc,"message",invalid,2)<0&&
		errno==EILSEQ&&!strcmp(lv_label_get_text(one),""),
		"invalid UTF-8 is rejected without partial text");
	invalid[0]='o';invalid[1]=0;invalid[2]='k';
	errno=0;
	check(aux_lv_xml_subject_set_string(doc,"message",invalid,3)<0&&
		errno==EILSEQ&&!strcmp(lv_label_get_text(one),""),
		"an embedded NUL is rejected without partial text");
	lv_obj_delete(one);
	check(aux_lv_xml_subject_set_string(doc,"message","retained",8)==0&&
		!strcmp(lv_label_get_text(two),"retained"),
		"deleting one label leaves the other display reader active");
	aux_lv_xml_close(doc);

	doc=load_xml(parent,mixed_xml,"<subject-mixed.xml>",NULL,&diag);
	errno=0;
	check(doc&&aux_lv_xml_subject_attach(doc,"count")<0&&errno==ENOTSUP,
		"a subject with a write-back control cannot be display-attached");
	aux_lv_xml_close(doc);

	doc=load_xml(parent,int_xml,"<subject-errors.xml>",NULL,&diag);
	errno=0;
	check(doc&&aux_lv_xml_subject_get_type(doc,"missing",&type)<0&&errno==ENOENT,
		"an unknown subject type query returns ENOENT");
	errno=0;
	check(doc&&aux_lv_xml_subject_attach(doc,"missing")<0&&errno==ENOENT,
		"an unknown subject attach returns ENOENT");
	errno=0;
	check(doc&&aux_lv_xml_subject_set_int(doc,"count",12)==0&&
		aux_lv_xml_subject_set_string(doc,"count","x",1)<0&&errno==EINVAL&&
		!strcmp(lv_label_get_text(aux_lv_xml_find(doc,"one")),"A:-1"),
		"a wrong-type string update restores the integer fallback");
	errno=0;
	check(doc&&aux_lv_xml_subject_get_type(doc,"",&type)<0&&errno==EINVAL,
		"an empty subject name returns EINVAL");
	aux_lv_xml_close(doc);

	doc=load_xml(parent,string_xml,"<subject-wrong-int.xml>",NULL,&diag);
	one=doc?aux_lv_xml_find(doc,"one"):NULL;
	two=doc?aux_lv_xml_find(doc,"two"):NULL;
	check(doc&&aux_lv_xml_subject_attach(doc,"message")==0&&
		aux_lv_xml_subject_set_string(doc,"message","live",4)==0&&
		!strcmp(lv_label_get_text(one),"live"),
		"a string subject accepts a live value before a wrong-type update");
	errno=0;
	check(doc&&aux_lv_xml_subject_set_int(doc,"message",7)<0&&errno==EINVAL&&
		!strcmp(lv_label_get_text(one),"")&&!strcmp(lv_label_get_text(two),""),
		"a wrong-type integer update restores the string fallback");
	aux_lv_xml_close(doc);

	{
		static const char invalid_utf8_xml[]=
			"<component><subjects><string name=\"bad\" value=\"\xc0\x80\"/>"
			"</subjects><view name=\"root\"><lv_label name=\"label\" "
			"bind_text=\"bad\"/></view></component>";
		static const char invalid_nul_tail[]=
			"y\"/></subjects><view name=\"root\"><lv_label name=\"label\" "
			"bind_text=\"bad\"/></view></component>";
		char invalid_nul_xml[sizeof("<component><subjects><string name=\"bad\" value=\"x")+
			sizeof(invalid_nul_tail)];
		aux_lv_xml_doc*bad;
		size_t nul_prefix=strlen("<component><subjects><string name=\"bad\" value=\"x");
		memcpy(invalid_nul_xml,
			"<component><subjects><string name=\"bad\" value=\"x",nul_prefix);
		invalid_nul_xml[nul_prefix]=0;
		memcpy(invalid_nul_xml+nul_prefix+1,invalid_nul_tail,
			sizeof(invalid_nul_tail));
		bad=load_xml(parent,invalid_utf8_xml,"<invalid-fallback.xml>",NULL,&diag);
		check(!bad&&diag.error==EILSEQ,
			"invalid UTF-8 in an XML fallback is rejected at load time");
		bad=aux_lv_xml_load(parent,invalid_nul_xml,
			nul_prefix+1+strlen(invalid_nul_tail),
			"<invalid-nul-fallback.xml>",NULL,&diag);
		check(!bad&&diag.error==EINVAL,
			"an embedded NUL in an XML fallback is rejected at load time");
	}

	doc=load_xml(parent,no_reader_xml,"<subject-no-reader.xml>",NULL,&diag);
	errno=0;
	check(doc&&aux_lv_xml_subject_attach(doc,"count")<0&&errno==ENOTSUP,
		"a subject without a display reader cannot be attached");
	aux_lv_xml_close(doc);
}

static char*xml_with_objects(unsigned count){
	size_t capacity=(size_t)count*16U+128U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,
		"<component><view name=\"root\">");
	for(unsigned index=0;index<count;index++)
		used+=(size_t)snprintf(text+used,capacity-used,"<lv_obj/>");
	snprintf(text+used,capacity-used,"</view></component>");
	return text;
}

static char*xml_with_depth(unsigned depth){
	size_t capacity=(size_t)depth*24U+128U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,
		"<component><view name=\"root\">");
	for(unsigned index=0;index<depth;index++)
		used+=(size_t)snprintf(text+used,capacity-used,"<lv_obj>");
	for(unsigned index=0;index<depth;index++)
		used+=(size_t)snprintf(text+used,capacity-used,"</lv_obj>");
	snprintf(text+used,capacity-used,"</view></component>");
	return text;
}

static char*xml_with_events(unsigned count){
	size_t capacity=(size_t)count*96U+128U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,
		"<component><view name=\"root\">");
	for(unsigned index=0;index<count;index++)
		used+=(size_t)snprintf(text+used,capacity-used,
			"<lv_event-call_function trigger=\"clicked\" callback=\"activate\"/>");
	snprintf(text+used,capacity-used,"</view></component>");
	return text;
}

static char*xml_with_ignored_nodes(unsigned count){
	size_t capacity=(size_t)count*16U+128U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,
		"<component><view name=\"root\">");
	for(unsigned index=0;index<count;index++)
		used+=(size_t)snprintf(text+used,capacity-used,
			index&1?"<?x?>":"<!--x-->");
	snprintf(text+used,capacity-used,"</view></component>");
	return text;
}

static char*xml_with_declaration_depth(unsigned depth){
	size_t capacity=(size_t)depth*24U+160U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,
		"<component><!bogus><view name=\"root\">");
	for(unsigned index=0;index<depth;index++)
		used+=(size_t)snprintf(text+used,capacity-used,"<lv_obj>");
	for(unsigned index=0;index<depth;index++)
		used+=(size_t)snprintf(text+used,capacity-used,"</lv_obj>");
	snprintf(text+used,capacity-used,"</view></component>");
	return text;
}

static char*xml_with_cdata(unsigned count){
	size_t capacity=(size_t)count*20U+128U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,
		"<component><view name=\"root\">");
	for(unsigned index=0;index<count;index++)
		used+=(size_t)snprintf(text+used,capacity-used,"<![CDATA[x]]>");
	snprintf(text+used,capacity-used,"</view></component>");
	return text;
}

static char*xml_with_declarations(unsigned count){
	size_t capacity=(size_t)count*12U+160U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,"<component>");
	for(unsigned index=0;index<count;index++)
		used+=(size_t)snprintf(text+used,capacity-used,"<!x>");
	used+=(size_t)snprintf(text+used,capacity-used,
		"<view name=\"root\"/></component>");
	return text;
}

static char*xml_with_malformed_prefix(const char*prefix,unsigned count,
	bool deep){
	size_t capacity=(size_t)count*(deep?18U:9U)+192U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,
		"<component><view name=\"root\">%s",prefix);
	if(deep){
		for(unsigned index=0;index<count;index++)
			used+=(size_t)snprintf(text+used,capacity-used,"<lv_obj>");
		for(unsigned index=0;index<count;index++)
			used+=(size_t)snprintf(text+used,capacity-used,"</lv_obj>");
	}else for(unsigned index=0;index<count;index++)
		used+=(size_t)snprintf(text+used,capacity-used,"<lv_obj/>");
	snprintf(text+used,capacity-used,"</view></component>");
	return text;
}

static char*xml_with_attribute_flood(unsigned count){
	size_t capacity=(size_t)count*16U+128U;
	char*text=malloc(capacity);
	size_t used=0;
	if(!text)return NULL;
	used+=(size_t)snprintf(text+used,capacity-used,
		"<component><view name=\"root\"");
	for(unsigned index=0;index<count;index++)
		used+=(size_t)snprintf(text+used,capacity-used,
			" a%u=\"x\"",index);
	snprintf(text+used,capacity-used,"/></component>");
	return text;
}

static void test_limits(lv_obj_t*parent){
	aux_lv_xml_diag diag;
	aux_lv_xml_doc*doc;
	char*text;
	char name[AUX_LV_XML_NAME_MAX+1];
	text=xml_with_objects(AUX_LV_XML_OBJECT_MAX);
	check(text!=NULL,"the object-limit fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<objects.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,"the object limit returns E2BIG");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_depth(AUX_LV_XML_DEPTH_MAX);
	check(text!=NULL,"the depth-limit fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<depth.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,"the depth limit returns E2BIG");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_depth(AUX_LV_XML_DEPTH_MAX+16U);
	check(text!=NULL,"the adversarial depth fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<deep.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,
			"deep nesting is rejected before resource growth");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_events(AUX_LV_XML_OBJECT_MAX*2U+1U);
	check(text!=NULL,"the event-limit fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<events.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,"the event limit returns E2BIG");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_ignored_nodes(AUX_LV_XML_OBJECT_MAX*4U+1U);
	check(text!=NULL,"the ignored-node limit fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<ignored-nodes.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,
			"comments and processing instructions share the node limit");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_declaration_depth(AUX_LV_XML_DEPTH_MAX+16U);
	check(text!=NULL,"the declaration-depth fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<declaration-depth.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,
			"a declaration cannot bypass the preflight depth limit");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_cdata(AUX_LV_XML_OBJECT_MAX*4U+1U);
	check(text!=NULL,"the CDATA node-limit fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<cdata-nodes.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,
			"CDATA nodes share the preflight node limit");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_declarations(AUX_LV_XML_OBJECT_MAX*4U+1U);
	check(text!=NULL,"the declaration node-limit fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<declaration-nodes.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,
			"declaration nodes share the preflight node limit");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_malformed_prefix("<>",AUX_LV_XML_OBJECT_MAX*4U+1U,false);
	check(text!=NULL,"the empty-tag node-limit fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<empty-tag-nodes.xml>",NULL,&diag);
		check(!doc&&diag.error==EINVAL,
			"an empty tag is rejected before DOM resource growth");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_malformed_prefix("< >",AUX_LV_XML_DEPTH_MAX+16U,true);
	check(text!=NULL,"the spaced-tag depth fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<spaced-tag-depth.xml>",NULL,&diag);
		check(!doc&&diag.error==EINVAL,
			"a spaced empty tag is rejected before DOM resource growth");
		aux_lv_xml_close(doc);free(text);
	}
	text=xml_with_malformed_prefix("</>",AUX_LV_XML_OBJECT_MAX*4U+1U,false);
	check(text!=NULL,"the empty-close node-limit fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<empty-close-nodes.xml>",NULL,&diag);
		check(!doc&&diag.error==EINVAL,
			"a depth-zero close tag is rejected before DOM resource growth");
		aux_lv_xml_close(doc);free(text);
	}
	memset(name,'a',sizeof(name)-1);name[sizeof(name)-1]=0;
	{
		char xml[256];
		snprintf(xml,sizeof(xml),
			"<component><view name=\"root\"><lv_obj name=\"%s\"/></view></component>",
			name);
		doc=load_xml(parent,xml,"<name.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,"an overlong object name returns E2BIG");
		aux_lv_xml_close(doc);
	}
	text=malloc(AUX_LV_XML_SOURCE_MAX+1U);
	check(text!=NULL,"the oversized XML fixture allocates");
	if(text){
		memset(text,'x',AUX_LV_XML_SOURCE_MAX+1U);
		doc=aux_lv_xml_load(parent,text,AUX_LV_XML_SOURCE_MAX+1U,
			"<oversized.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG,
			"an oversized XML source is rejected before parsing");
		aux_lv_xml_close(doc);free(text);
	}
	doc=load_xml(parent,"<component><view name=\"root\"><lv_obj>",
		"<truncated.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL,
		"a truncated XML document is rejected without a partial view");
	aux_lv_xml_close(doc);
	{
		static const char*malformed[]={
			"<component><view name=\"root\"><lv_obj",
			"<component><view name=\"root\"><lv_obj name=\"unterminated>",
			"<component><view name=\"root\"><!-- unterminated",
			"<component><view name=\"root\"><![CDATA[unterminated",
			"<component><view name=\"root\"><?unterminated",
			"<component><!DOCTYPE root [unterminated",
		};
		for(size_t index=0;index<sizeof(malformed)/sizeof(*malformed);index++){
			doc=load_xml(parent,malformed[index],"<preflight-malformed.xml>",
				NULL,&diag);
			check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
				"malformed XML is rejected by preflight before DOM parsing");
			aux_lv_xml_close(doc);
		}
	}
	{
		static const char valid_xml[]=
			"<component><view name=\"root\"/></component>";
		size_t valid_length=strlen(valid_xml);
		char*exact=malloc(valid_length);
		check(exact!=NULL,"the exact-length XML fixture allocates");
		if(exact){
			memcpy(exact,valid_xml,valid_length);
			doc=aux_lv_xml_load(parent,exact,valid_length,
				"<exact-length.xml>",NULL,&diag);
			check(doc!=NULL&&aux_lv_xml_root(doc)!=NULL,
				"a non-NUL-terminated counted XML source loads safely");
			aux_lv_xml_close(doc);free(exact);
		}
	}
	{
		static const char truncated_prefix[]={'<','!'};
		doc=aux_lv_xml_load(parent,truncated_prefix,sizeof(truncated_prefix),
			"<truncated-prefix.xml>",NULL,&diag);
		check(!doc&&diag.error==EINVAL,
			"a counted declaration prefix is rejected without overread");
		aux_lv_xml_close(doc);
	}
	doc=load_xml(parent,
		"<component><view name=\"root\"/></component><extra/>",
		"<multiple-roots.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"multiple document roots are rejected before DOM construction");
	aux_lv_xml_close(doc);
	text=xml_with_attribute_flood(129U);
	check(text!=NULL,"the attribute-flood fixture allocates");
	if(text){
		doc=load_xml(parent,text,"<attribute-flood.xml>",NULL,&diag);
		check(!doc&&diag.error==E2BIG&&diag.preflight_failed,
			"excessive attributes are rejected before DOM construction");
		aux_lv_xml_close(doc);free(text);
	}
	doc=load_xml(parent,
		"<component><view name=\"root\"><1invalid/></view></component>",
		"<invalid-name.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"invalid element names are rejected before DOM construction");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\" name=\"duplicate\"/></component>",
		"<duplicate-attribute.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"duplicate attributes are rejected before DOM construction");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\" text=\"&unknown\"/></component>",
		"<invalid-entity.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"invalid entities are rejected before DOM construction");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\" text=\"&_x;\"/></component>",
		"<invalid-entity-underscore.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"entity names with unsupported punctuation are rejected in preflight");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\" text=\"&foo-bar;\"/></component>",
		"<invalid-entity-dash.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"entity names with dashes are rejected in preflight");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\" text=\"&#X41;\"/></component>",
		"<invalid-entity-uppercase-hex.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"uppercase hexadecimal entity prefixes are rejected in preflight");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\"><lv_label name=\"label\" "
			"text=\"&#x4A;\"/></view></component>",
		"<uppercase-hex-digits.xml>",NULL,&diag);
	check(doc&&aux_lv_xml_find(doc,"label")&&
		!strcmp(lv_label_get_text(aux_lv_xml_find(doc,"label")),"J"),
		"uppercase hexadecimal digits are accepted after lowercase x");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\"><lv_label name=\"label\" "
			"text=\"&#x20AC;\"/></view></component>",
		"<uppercase-hex-euro.xml>",NULL,&diag);
	check(doc&&aux_lv_xml_find(doc,"label")&&
		!strcmp(lv_label_get_text(aux_lv_xml_find(doc,"label")),"€"),
		"uppercase hexadecimal Unicode digits are accepted after lowercase x");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\" text=\"&#x110000;\"/></component>",
		"<invalid-entity-range.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"Unicode values above the XML range are rejected in preflight");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\" text=\"&#xD800;\"/></component>",
		"<invalid-entity-surrogate.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"UTF-16 surrogate values are rejected in preflight");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><view name=\"root\" text=\"\x01\"/></component>",
		"<invalid-attribute-control.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"control characters in attributes are rejected in preflight");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,
		"<component><!-- bad--comment --><view name=\"root\"/></component>",
		"<invalid-comment.xml>",NULL,&diag);
	check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
		"invalid comments are rejected before DOM construction");
	aux_lv_xml_close(doc);
	text=malloc(AUX_LV_XML_SOURCE_MAX);
	check(text!=NULL,"the exact-maximum malformed XML fixture allocates");
	if(text){
		memset(text,' ',AUX_LV_XML_SOURCE_MAX);
		memcpy(text,"<component><view name=\"root\"/></component>",
			strlen("<component><view name=\"root\"/></component>"));
		text[AUX_LV_XML_SOURCE_MAX-1U]='<';
		doc=aux_lv_xml_load(parent,text,AUX_LV_XML_SOURCE_MAX,
			"<exact-maximum-malformed.xml>",NULL,&diag);
		check(!doc&&diag.error==EINVAL&&diag.preflight_failed,
			"an exact-maximum malformed source is rejected by preflight");
		aux_lv_xml_close(doc);free(text);
	}
	check(lv_obj_get_child_count(parent)==0,"failed limit loads leave no widgets");
}

static void test_subject_lifecycle(lv_obj_t*parent){
	static const char xml[]=
		"<component><subjects><string name=\"message\" value=\"fallback\"/>"
		"</subjects><view name=\"root\"><lv_label name=\"label\" "
		"bind_text=\"message\"/></view></component>";
	aux_lv_xml_diag diag;
	aux_lv_xml_doc*doc;
	lv_obj_t*label,*root;
	errno=0;
	doc=load_xml(parent,xml,"<lifecycle.xml>",NULL,&diag);
	label=doc?aux_lv_xml_find(doc,"label"):NULL;
	root=doc?aux_lv_xml_root(doc):NULL;
	check(doc&&label&&root&&aux_lv_xml_subject_attach(doc,"message")==0&&
		aux_lv_xml_subject_set_string(doc,"message","live",4)==0&&
		!strcmp(lv_label_get_text(label),"live"),
		"a lifecycle subject has a live display value");
	if(label)lv_obj_delete(label);
	check(doc&&aux_lv_xml_find(doc,"label")==NULL&&errno==ENOENT&&
		aux_lv_xml_subject_set_string(doc,"message","after-last-reader",17)==0,
		"removing the last reader leaves a safe, non-dangling subject");
	errno=0;
	check(doc&&aux_lv_xml_subject_attach(doc,"message")<0&&errno==ENOTSUP,
		"the last reader disappearance detaches the display source");
	aux_lv_xml_close(doc);
	check(lv_obj_get_child_count(parent)==0,
		"closing after the last reader removes every widget");

	doc=load_xml(parent,xml,"<rebuild-old.xml>",NULL,&diag);
	root=doc?aux_lv_xml_root(doc):NULL;
	check(doc&&root&&aux_lv_xml_subject_attach(doc,"message")==0,
		"a document can be rebuilt after its predecessor closes");
	if(root)lv_obj_delete(root);
	errno=0;
	check(doc&&aux_lv_xml_root(doc)==NULL&&errno==ENOENT,
		"deleting the root invalidates the old document view");
	aux_lv_xml_close(doc);
	doc=load_xml(parent,xml,"<rebuild-new.xml>",NULL,&diag);
	label=doc?aux_lv_xml_find(doc,"label"):NULL;
	check(doc&&label&&aux_lv_xml_subject_attach(doc,"message")==0&&
		!strcmp(lv_label_get_text(label),"fallback"),
		"a rebuilt document does not inherit the old subject value");
	aux_lv_xml_close(doc);
	check(lv_obj_get_child_count(parent)==0,
		"closing a rebuilt document leaves no stale widgets");
}

static const char main_xml[]=
	"<?xml version=\"1.0\"?>\n"
	"<!-- directives and comments are ignored -->\n"
	"<component>\n"
	" <consts>\n"
	"  <px name=\"width\" value=\"160\"/>\n"
	"  <px name=\"height\" value=\"96\"/>\n"
	"  <string name=\"heading\" value=\"XML bridge\"/>\n"
	"  <color name=\"accent\" value=\"#00aa00\"/>\n"
	" </consts>\n"
	" <styles>\n"
	"  <style name=\"card_style\" bg_color=\"#accent\" radius=\"0\" border_width=\"0\"/>\n"
	"  <style name=\"literal_style\" bg_color=\"#00aa00\" radius=\"0\" border_width=\"0\"/>\n"
	" </styles>\n"
	" <subjects>\n"
	"  <int name=\"amount\" value=\"25\"/>\n"
	"  <int name=\"checked_flag\" value=\"1\"/>\n"
	"  <string name=\"message\" value=\"ready\"/>\n"
	" </subjects>\n"
	" <view extends=\"lv_obj\" name=\"root\" width=\"#width\""
	" height=\"#height\" class=\"screen\">\n"
	"  <lv_obj name=\"card\" styles=\"card_style:main\" x=\"8\" y=\"8\""
	" width=\"80\" height=\"24\"/>\n"
	"  <lv_label name=\"title\" text=\"#heading\"/>\n"
	"  <lv_label name=\"message\" bind_text=\"message\"/>\n"
	"  <lv_label name=\"amount_label\" bind_text=\"amount '%d'\"/>\n"
	"  <lv_slider name=\"slider\" value=\"25\" bind_value=\"amount\">\n"
	"   <lv_event-call_function trigger=\"value_changed\" callback=\"changed\"/>\n"
	"  </lv_slider>\n"
	"  <lv_checkbox name=\"check\" text=\"On\" bind_checked=\"checked_flag\"/>\n"
	"  <lv_button name=\"button\">\n"
	"   <lv_event-call_function trigger=\"clicked\" callback=\"activate\" user_data=\"#heading\"/>\n"
	"  </lv_button>\n"
	"  <lv_label name=\"status\" text=\"idle\"/>\n"
	"  <lv_obj name=\"literal\" styles=\"literal_style:default\" x=\"8\" y=\"64\""
	" width=\"20\" height=\"8\"/>\n"
	" </view>\n"
	"</component>\n";

static const char main_css[]=
	".screen{background-color:#123456;border-width:0;radius:0;}\n"
	".hot{background-color:#ff8000;border-width:0;radius:0;}\n";

static const char main_js[]=
	"const root = sys.call('ui.find', 'root');\n"
	"const title = sys.call('ui.find', 'title');\n"
	"const amountLabel = sys.call('ui.find', 'amount_label');\n"
	"const slider = sys.call('ui.find', 'slider');\n"
	"const card = sys.call('ui.find', 'card');\n"
	"const checkBox = sys.call('ui.find', 'check');\n"
	"const status = sys.call('ui.find', 'status');\n"
	"let clicks = 0, seen = null;\n"
	"function activate(event) {\n"
	"    clicks++;\n"
	"    seen = event;\n"
	"    sys.call('ui.text', status, 'clicked');\n"
	"}\n"
	"function changed(event) {\n"
	"    sys.call('ui.text', status, String(sys.call('ui.value', slider)));\n"
	"}\n"
	"const activateListener = sys.call('ui.on', 'activate', activate);\n"
	"const changedListener = sys.call('ui.on', 'changed', changed);\n"
	"if (sys.call('ui.text', title) !== 'XML bridge') throw new Error('text');\n"
	"if (sys.call('ui.text', amountLabel) !== '25') throw new Error('int binding');\n"
	"if (sys.call('ui.value', slider) !== 25) throw new Error('value binding');\n"
	"if (sys.call('ui.checked', checkBox) !== true) throw new Error('checked binding');\n";

static void test_bridge(lv_display_t*display,lv_obj_t*parent){
	script state={.bus=-1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui*ui;
	lv_obj_t*root;
	lv_obj_t*card;
	lv_obj_t*button;
	lv_obj_t*slider;
	lv_obj_t*literal;
	check(script_js.init(&state)==0,"the JavaScript engine initializes");
	ui=load_bridge(&state,parent,main_xml,main_css,&diag);
	check(ui!=NULL,"a complete XML view and CSS sheet load");
	if(!ui){
		script_js.destroy(&state);
		return;
	}
	root=aux_lv_script_ui_root(ui);
	check(root!=NULL&&!aux_lv_script_ui_closed(ui),"the bridge exposes its live root");
	check(!aux_lv_script_ui_take_redraw(ui),"loading alone does not request a second draw");
	if(root){
		card=lv_obj_get_child(root,0);
		button=lv_obj_get_child(root,6);
		slider=lv_obj_get_child(root,4);
		literal=lv_obj_get_child(root,8);
		check(color_is(lv_obj_get_style_prop(card,LV_PART_MAIN,
			LV_STYLE_BG_COLOR).color,0,0xaa,0),
			"a named color constant resolves in an XML style");
		check(literal&&color_is(lv_obj_get_style_prop(literal,LV_PART_MAIN,
			LV_STYLE_BG_COLOR).color,0,0xaa,0),
			"a literal hex color is not mistaken for a constant");
		check(color_is(lv_obj_get_style_prop(root,LV_PART_MAIN,
			LV_STYLE_BG_COLOR).color,0x12,0x34,0x56),
			"a CSS class applies to the XML view");
	}else card=button=slider=literal=NULL;
	(void)eval_script(&state,&script_js,main_js,"<main.js>",
		"the shared UI API reads text, values and checked state");
	lv_refr_now(display);
	check(pixel(4,4)==0x123456U,"the XML view and CSS paint the display");
	if(button){
		(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
		check(aux_lv_script_ui_pending(ui)==1,"an XML event queues outside LVGL");
		check(aux_lv_script_ui_dispatch(ui,1)==0&&
			aux_lv_script_ui_pending(ui)==0,"the app dispatches one queued event");
	}
	(void)eval_script(&state,&script_js,
		"if (clicks !== 1 || seen.trigger !== 'clicked' || "
		"seen.target !== 'button' || seen.user_data !== 'XML bridge') "
		"throw new Error('event payload');","<event.js>",
		"a script callback receives trigger, target and resolved user data");
	if(slider){
		(void)eval_script(&state,&script_js,
			"sys.call('ui.value', slider, 70);","<value.js>",
			"a script updates the bound slider value");
		check(aux_lv_script_ui_take_redraw(ui)&&
			!aux_lv_script_ui_take_redraw(ui),
			"a scripted value requests exactly one redraw");
		(void)lv_obj_send_event(slider,LV_EVENT_VALUE_CHANGED,NULL);
		check(aux_lv_script_ui_dispatch(ui,8)==0,
			"the value event is dispatched");
		check(aux_lv_script_ui_take_redraw(ui),
			"a callback that changes status requests a redraw");
	}
	(void)eval_script(&state,&script_js,
		"if (sys.call('ui.text', amountLabel) !== '70') "
		"throw new Error('subject binding');"
		"if (sys.call('ui.text', status) !== '70') throw new Error('changed event');",
		"<binding.js>","value changes propagate back through the subject");
	(void)eval_script(&state,&script_js,
		"sys.call('ui.visible', title, false);"
		"if (sys.call('ui.visible', title) !== false) throw new Error('visible');"
		"sys.call('ui.enabled', title, false);"
		"if (sys.call('ui.enabled', title) !== false) throw new Error('enabled');"
		"sys.call('ui.class', root, 'hot');","<attributes.js>",
		"scripts update visibility, enabled state and CSS classes");
	lv_refr_now(display);
	check(pixel(4,4)==0xff8000U,"a scripted CSS class changes rendered pixels");
	if(card){
		lv_obj_delete(card);
		(void)eval_script(&state,&script_js,
			"let invalid = false;"
			"try { sys.call('ui.text', card, 'gone'); }"
			"catch (error) { if (error.errno !== 2) throw error; invalid = true; }"
			"if (!invalid) throw new Error('external deletion');","<deleted.js>",
			"a handle is invalid after its widget is deleted externally");
	}
	(void)eval_script(&state,&script_js,
		"let denied = 0;"
		"try { sys.call('file.open', '/denied', 'r'); }"
		"catch (error) { denied = error.errno; }"
		"if (denied !== 1) throw new Error('restricted built-in');","<restricted.js>",
		"the UI bridge denies built-in file and process operations");
	(void)eval_script(&state,&script_js,
		"let missing = 0;"
		"try { sys.call('ui.missing'); }"
		"catch (error) { missing = error.errno; }"
		"if (missing !== 38) throw new Error('unknown API');","<unknown.js>",
		"an unknown UI API keeps ENOSYS instead of reporting a policy denial");
	if(button)
		for(unsigned index=0;index<TEST_EVENT_MAX+1U;index++)
			(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	check(aux_lv_script_ui_pending(ui)==64U&&
		aux_lv_script_ui_overflows(ui)==1U,
		"the queued-event bound drops excess events without growing");
	check(aux_lv_script_ui_close(ui)==0&&aux_lv_script_ui_closed(ui)&&
		aux_lv_script_ui_pending(ui)==0,
		"closing the bridge clears its queue and invalidates the view");
	errno=0;
	check(aux_lv_script_ui_dispatch(ui,1)<0&&errno==ENOENT,
		"dispatch after close reports ENOENT");
	script_shutdown(&state);
	for(script_object*object=state.objects;object;object=object->next){
		errno=0;
		check(script_object_native_data(object)==NULL,
			"script shutdown releases every native UI handle");
	}
	aux_lv_script_ui_destroy(ui);
	check(!state.restricted,"destroying the bridge restores the script policy");
	script_js.destroy(&state);
}

static const char close_xml[]=
	"<component><view name=\"root\">\n"
	" <lv_button name=\"go\">\n"
	"  <lv_event-call_function trigger=\"clicked\" callback=\"shutdown\"/>\n"
	" </lv_button>\n"
	" <lv_label name=\"status\" text=\"idle\"/>\n"
	"</view></component>\n";

static const char close_js[]=
	"const status = sys.call('ui.find', 'status');\n"
	"let calls = 0, access = 0;\n"
	"function shutdown(event) {\n"
	"    calls++;\n"
	"    sys.call('ui.close');\n"
	"    try { sys.call('ui.text', status, 'after'); }\n"
	"    catch (error) { access = error.errno; }\n"
	"}\n"
	"const shutdownListener = sys.call('ui.on', 'shutdown', shutdown);\n";

static void test_close_in_callback(lv_obj_t*parent){
	script state={.bus=-1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui*ui;
	lv_obj_t*root;
	lv_obj_t*button;
	check(script_js.init(&state)==0,"the teardown JavaScript engine initializes");
	(void)eval_script(&state,&script_js,
		"const idleTimer = sys.call('timer', 60000, () => {});","<timer.js>",
		"a long timer is queued before the UI bridge restricts the script");
	ui=load_bridge(&state,parent,close_xml,"",&diag);
	check(ui!=NULL,"the callback-teardown view loads");
	if(!ui){
		script_shutdown(&state);script_js.destroy(&state);return;
	}
	root=aux_lv_script_ui_root(ui);
	button=root?lv_obj_get_child(root,0):NULL;
	(void)eval_script(&state,&script_js,close_js,"<close.js>",
		"a script subscribes its shutdown callback");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	check(aux_lv_script_ui_dispatch(ui,1)==0&&aux_lv_script_ui_closed(ui)&&
		aux_lv_script_ui_pending(ui)==0,
		"closing inside a callback ends dispatch without leaving queued events");
	(void)eval_script(&state,&script_js,
		"if (calls !== 1 || access !== 2) throw new Error('close callback');",
		"<closed.js>","the current callback completes and later access is ENOENT");
	script_shutdown(&state);
	aux_lv_script_ui_destroy(ui);
	script_js.destroy(&state);
}

static void test_headless_bridge(void){
	script state={.bus=-1,.restricted=true};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui*ui;
	check(script_js.init(&state)==0,"the headless JavaScript engine initializes");
	ui=aux_lv_script_ui_load_apis(&state,NULL,&diag);
	check(ui!=NULL,"the headless bridge loads without a view");
	if(ui){
		check(state.restricted,"the headless bridge keeps the script restricted");
		aux_lv_script_ui_destroy(ui);
		check(state.restricted,
			"destroying the headless bridge keeps the script restricted");
		(void)eval_script(&state,&script_js,
			"let denied = 0;"
			"try { sys.call('file.open', '/denied', 'r'); }"
			"catch (error) { denied = error.errno; }"
			"if (denied !== 1) throw new Error('unrestricted');","<headless.js>",
			"a destroyed headless bridge still denies built-in file access");
	}
	script_js.destroy(&state);
}

static const char language_xml[]=
	"<component><view name=\"root\">\n"
	" <lv_label name=\"label\" text=\"before\"/>\n"
	"</view></component>\n";

static void test_xml_finalized(void*opaque){
	unsigned*count=opaque;
	if(count)(*count)++;
}

static void test_bridge_root_delete(lv_obj_t*parent){
	script state={.bus=-1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui*ui;
	lv_obj_t*root;
	unsigned finalized=0;
	check(script_js.init(&state)==0,
		"the root-delete bridge test engine initializes");
	ui=load_bridge(&state,parent,language_xml,"",&diag);
	root=ui?aux_lv_script_ui_root(ui):NULL;
	check(ui&&root,"the root-delete bridge view loads");
	check(ui&&aux_lv_script_ui_set_finalized_observer(ui,
		test_xml_finalized,&finalized)==0,
		"the root-delete bridge installs a finalization observer");
	if(root)lv_obj_delete(root);
	check(ui&&aux_lv_script_ui_closed(ui)&&!aux_lv_script_ui_root(ui),
		"external root deletion closes the XML bridge before destroy");
	check(finalized == 0,
		"external root deletion defers XML finalization until bridge destroy");
	aux_lv_script_ui_destroy(ui);
	check(finalized==1,
		"external root deletion finalizes the XML document after LVGL recursion");
	script_shutdown(&state);
	script_js.destroy(&state);
	check(lv_obj_get_child_count(parent)==0,
		"external root deletion leaves no stale bridge objects");
}

static void test_property_bridge(lv_obj_t*parent){
	static const char xml[]=
		"<component><subjects><int name=\"count\" value=\"-1\"/>"
		"<int name=\"denied\" value=\"-1\"/>"
		"</subjects><view name=\"root\">"
		"<lv_label name=\"one\" bind_text=\"count '%d'\"/>"
		"<lv_label name=\"two\" bind_text=\"count '%d'\"/>"
		"<lv_label name=\"denied\" bind_text=\"denied '%d'\"/>"
		"</view></component>";
	static const char path[]="/test/apphost-selftest";
	static const char name[]="Count";
	script state={.bus=-1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui*ui=NULL;
	ipcbus_value*initial=NULL,*updated=NULL;
	aux_lv_script_ui_property_source sources[2]={
		{
			.alias="count",.path=path,.name=name,
			.type=AUX_LV_XML_SUBJECT_INT,.check_writer=true,
		},{
			.alias="bad",.path=path,.name=name,
			.type=AUX_LV_XML_SUBJECT_INT,.check_writer=true,
		}};
	int provider=-1,property=-1;
	lv_obj_t*root;
	if(script_js.init(&state)<0){check(false,"property bridge script engine starts");return;}
	provider=ipcbus_create();
	initial=ipcbus_value_int(7);
	property=provider>=0&&initial?
		ipcbus_create_property(provider,path,name,IPCBUS_PROP_READONLY,initial,NULL,NULL):-1;
	sources[0].writer_uid=geteuid();
	sources[1].writer_uid=sources[0].writer_uid+1;
	ui=load_bridge(&state,parent,xml,"",&diag);
	check(provider>=0&&property>=0&&ui&&
		!aux_lv_script_ui_set_property_sources(ui,sources,2),
		"a host installs exact property sources");
	if(ui){
		check(eval_script(&state,&script_js,
			"sys.call('ui.bind_property', 'count', 'count');"
			"sys.call('ui.bind_property', 'denied', 'bad');",
			"<bind.js>","a script binds an allowlisted property"),
			"a script binds an allowlisted property");
		root=aux_lv_script_ui_root(ui);
		check(root&&aux_lv_script_ui_property_bindings(ui)==2&&
			aux_lv_script_ui_dispatch(ui,8)==0&&
			eval_script(&state,&script_js,
				"const a=sys.call('ui.find','one'); const b=sys.call('ui.find','two');\n"
				"const c=sys.call('ui.find','denied');\n"
				"if(sys.call('ui.text',a)!=='7'||sys.call('ui.text',b)!=='7'||"
				"sys.call('ui.text',c)!=='-1') throw new Error('initial');",
				"<bind-initial.js>","the initial property reaches every label"),
			"the initial property reaches every label");
		updated=ipcbus_value_int(19);
		check(updated&&ipcbus_property_set(property,updated)==0&&
			aux_lv_script_ui_dispatch(ui,8)==0&&
			eval_script(&state,&script_js,
				"if(sys.call('ui.text',sys.call('ui.find','one'))!=='19'||"
				"sys.call('ui.text',sys.call('ui.find','two'))!=='19'||"
				"sys.call('ui.text',sys.call('ui.find','denied'))!=='-1') throw new Error('update');",
				"<bind-update.js>","a later property update reaches the labels"),
			"a later property update reaches the labels");
		check(eval_script(&state,&script_js,
			"let denied1=false; try { sys.call('ui.bind_property','missing','count'); }"
			" catch (e) { denied1=true; } if (!denied1) throw new Error('accepted');",
			"<bind-negative.js>","unknown subjects are rejected"),
			"unknown subjects are rejected");
		check(eval_script(&state,&script_js,
			"let denied2=false; try { sys.call('ui.text',sys.call('ui.find','one'),'bad'); }"
			" catch (e) { denied2=true; } if (!denied2) throw new Error('accepted');",
			"<bound-write.js>","bound labels cannot be written by the script"),
			"bound labels cannot be written by the script");
		check(aux_lv_script_ui_set_property_sources(ui,sources,2)<0&&errno==EBUSY,
			"property sources cannot be replaced while bindings are live");
		updated=ipcbus_value_int(23);
		check(updated&&ipcbus_property_set(property,updated)==0&&
			aux_lv_script_ui_dispatch(ui,8)==0&&
			aux_lv_script_ui_unbind_property(ui,"count")==0&&
			aux_lv_script_ui_unbind_property(ui,"denied")==0&&
			aux_lv_script_ui_property_bindings(ui)==0,
			"unbinding all subjects drains queued source watches atomically");
		check(eval_script(&state,&script_js,
			"sys.call('ui.text',sys.call('ui.find','one'),'detached');",
			"<unbind-edit.js>",
			"an unbound display can be changed before it is rebound"),
			"an unbound display can be changed before it is rebound");
		check(!aux_lv_script_ui_bind_property(ui,"count","count")&&
			aux_lv_script_ui_dispatch(ui,8)==0&&
			eval_script(&state,&script_js,
				"if(sys.call('ui.text',sys.call('ui.find','one'))!=='23')"
				" throw new Error('stale');",
				"<same-source-rebind.js>",
				"rebinding the same source reapplies its current property value"),
			"rebinding the same source reapplies its current property value");
		check(aux_lv_script_ui_unbind_property(ui,"count")==0&&
			aux_lv_script_ui_property_bindings(ui)==0,
			"the same-source rebind can be drained again");
		{
			aux_lv_script_ui_property_source replacement=sources[0];
			replacement.alias="replacement";
			check(!aux_lv_script_ui_set_property_sources(ui,&replacement,1)&&
				!aux_lv_script_ui_bind_property(ui,"count","replacement")&&
				aux_lv_script_ui_dispatch(ui,8)==0,
				"a replacement source installs only after old bindings are drained");
		}
		updated=ipcbus_value_int(29);
		check(updated&&ipcbus_property_set(property,updated)==0&&
			aux_lv_script_ui_dispatch(ui,8)==0&&
			eval_script(&state,&script_js,
				"if(sys.call('ui.text',sys.call('ui.find','one'))!=='29') throw new Error('replacement');",
				"<bind-replacement.js>","replacement source updates the live binding"),
			"replacement source updates the live binding");
	}
	if(ui)aux_lv_script_ui_destroy(ui);
	if(updated)ipcbus_value_free(updated);
	if(initial)ipcbus_value_free(initial);
	if(provider>=0)ipcbus_destroy(provider);
	script_shutdown(&state);script_js.destroy(&state);
}

static void test_package_rebuild_lifecycle(lv_obj_t*parent){
	static const char xml[]=
		"<component><view name=\"root\"><lv_label name=\"label\" "
		"text=\"package\"/></view></component>";
	script state={.bus=-1,.restricted=true};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui*ui;
	unsigned before=lv_obj_get_child_count(parent);
	check(script_lua.init(&state)==0,
		"a package rebuild starts its Lua engine");
	ui=state.engine?load_bridge(&state,parent,xml,"",&diag):NULL;
	check(ui!=NULL,"a package rebuild creates its script UI");
	if(ui)aux_lv_script_ui_destroy(ui);
	script_shutdown(&state);script_lua.destroy(&state);
	check(state.engine==NULL&&state.bus==-1&&
		lv_obj_get_child_count(parent)==before,
		"a package rebuild releases the old UI and Lua engine");
	ui=NULL;
	state=(script){.bus=-1,.restricted=true};
	check(script_lua.init(&state)==0&&
		(state.engine?((ui=load_bridge(&state,parent,xml,"",&diag))!=NULL):false),
		"the next package build starts with fresh runtime state");
	if(ui)aux_lv_script_ui_destroy(ui);
	script_shutdown(&state);script_lua.destroy(&state);
	check(lv_obj_get_child_count(parent)==before,
		"the rebuilt package UI leaves no stale widgets");
}

static void test_engine_api(
	lv_obj_t*parent,const script_engine*engine,const char*source,const char*expected,
	const char*message
){
	script state={.bus=-1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui*ui;
	lv_obj_t*root;
	lv_obj_t*label;
	if(engine->init(&state)<0){check(false,message);return;}
	ui=load_bridge(&state,parent,language_xml,"",&diag);
	if(!ui){
		check(false,message);
		engine->destroy(&state);
		return;
	}
	root=aux_lv_script_ui_root(ui);
	label=root?lv_obj_get_child(root,0):NULL;
	if(label)(void)eval_script(&state,engine,source,"<language>",message);
	check(label&&!strcmp(lv_label_get_text(label),expected),
		"every language reaches the same UI operation");
	aux_lv_script_ui_destroy(ui);
	script_shutdown(&state);
	engine->destroy(&state);
}

static void test_m3_and_dynamic_ui(lv_obj_t *parent)
{
	static const char xml[] =
		"<component><view extends=\"lv_obj\" name=\"root\" "
		"flex_flow=\"column\">"
		"<m3_card name=\"card\" kind=\"outlined\">"
		"<m3_section title=\"Settings\"/>"
		"<lv_textarea name=\"input\" placeholder=\"Type\" "
		"one_line=\"true\"/>"
		"<lv_switch name=\"toggle\"/>"
		"<lv_dropdown name=\"picker\" options=\"A\nB\nC\" "
		"selected=\"1\"/>"
		"<m3_button name=\"btn\" kind=\"tonal\" label=\"Go\"/>"
		"<m3_progress_linear name=\"prog\" max=\"100\" value=\"50\"/>"
		"</m3_card>"
		"<lv_obj name=\"dyn\" flex_flow=\"column\"/>"
		"</view></component>";
	static const char js[] =
		"const input = sys.call('ui.find', 'input');\n"
		"sys.call('ui.text', input, 'hello');\n"
		"if (sys.call('ui.text', input) !== 'hello') throw 'bad text';\n"
		"sys.call('ui.placeholder', input, 'Name');\n"
		"if (sys.call('ui.placeholder', input) !== 'Name') throw 'bad ph';\n"
		"const picker = sys.call('ui.find', 'picker');\n"
		"if (sys.call('ui.value', picker) !== 1) throw 'bad sel';\n"
		"sys.call('ui.value', picker, 2);\n"
		"if (sys.call('ui.value', picker) !== 2) throw 'bad sel2';\n"
		"const dyn = sys.call('ui.find', 'dyn');\n"
		"const item = sys.call('ui.create', dyn, 'lv_label', 'row1');\n"
		"sys.call('ui.text', item, 'Dynamic');\n"
		"if (sys.call('ui.text', item) !== 'Dynamic') throw 'bad dyn';\n"
		"const theme = sys.call('ui.theme');\n"
		"if (theme !== 'dark' && theme !== 'light') throw 'bad theme';\n"
		"sys.call('ui.snackbar', 'Updated', 1000);\n"
		"sys.call('ui.remove', item);\n"
		"sys.call('ui.clear', dyn);\n";
	script state = {.bus = -1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui *ui;

	if (script_js.init(&state) < 0) {
		check(false, "JS engine init for dynamic M3 UI");
		return;
	}
	ui = load_bridge(&state, parent, xml, "", &diag);
	check(ui != NULL, "M3 and interactive LVGL XML widgets load cleanly");
	if (ui) {
		(void)eval_script(&state, &script_js, js, "<dynamic.js>",
				  "JS exercises textarea, dropdown, dynamic "
				  "create/remove/clear, theme, and snackbar");
		aux_lv_script_ui_destroy(ui);
	}
	script_shutdown(&state);
	script_js.destroy(&state);
}

static const char framework_xml[] =
	"<component><view extends=\"lv_obj\" name=\"root\">"
	"<lv_button name=\"go\">"
	"<lv_event-call_function trigger=\"clicked\" callback=\"go\"/>"
	"</lv_button>"
	"<lv_obj name=\"rows\" width=\"150\" height=\"90\"/>"
	"<lv_obj name=\"page\" width=\"100%\" height=\"100%\" hidden=\"true\">"
	"<lv_textarea name=\"field\"/><lv_image name=\"picture\"/></lv_obj>"
	"<lv_label name=\"note\" text=\"\"/>"
	"</view></component>";

static void framework_wake(void *opaque)
{
	(*(unsigned *)opaque)++;
}

static void test_framework_listeners(script *state, aux_lv_script_ui *ui)
{
	lv_obj_t *button = aux_lv_script_ui_find(ui, "go");
	unsigned wakes = 0;

	aux_lv_script_ui_set_wake(ui, framework_wake, &wakes);
	(void)eval_script(state, &script_js,
		"var hits = 0, junk = [];\n"
		"(function () { ui.on('go', function () { hits++; }); })();\n"
		"for (let i = 0; i < 1000; i++) junk = [{i}];\n",
		"<listener.js>", "a listener is registered without keeping its handle");
	wakes = 0;
	if (button)
		(void)lv_obj_send_event(button, LV_EVENT_CLICKED, NULL);
	check(wakes == 1, "a queued event wakes the host");
	check(aux_lv_script_ui_dispatch(ui, 8) == 0, "the kept listener is dispatched");
	(void)eval_script(state, &script_js,
		"if (hits !== 1) throw new Error('listener lost');\n"
		"ui.off('go');\n"
		"let gone = 0;\n"
		"try { ui.off('go'); } catch (error) { gone = error.errno; }\n"
		"if (gone !== 2) throw new Error('listener kept');\n",
		"<off.js>", "ui.off removes a listener once");
	check(!aux_lv_script_ui_listens(ui, "go"), "a removed listener is not found");
	aux_lv_script_ui_set_wake(ui, NULL, NULL);
}

static bool shows_text(lv_obj_t *object, const char *text)
{
	if (lv_obj_check_type(object, &lv_label_class) && !strcmp(lv_label_get_text(object), text))
		return true;
	for (uint32_t i = 0; i < lv_obj_get_child_count(object); i++)
		if (shows_text(lv_obj_get_child(object, (int32_t)i), text))
			return true;
	return false;
}

static void test_framework_vlist(script *state, aux_lv_script_ui *ui)
{
	lv_obj_t *rows = aux_lv_script_ui_find(ui, "rows");
	lv_obj_t *row = NULL;
	uint32_t before = rows ? lv_obj_get_child_count(rows) : 0;

	(void)eval_script(state, &script_js,
		"var bound = 0, chosen = [], opened = [], again = 0;\n"
		"var list = ui.vlist(ui.find('rows'), {count: 1000, rowHeight: 40,\n"
		"  bind: row => {\n"
		"    bound++;\n"
		"    if (list) list.refresh();\n"
		"    return {label: 'Row ' + row.index, icon: 'folder'};\n"
		"  },\n"
		"  activate: row => { opened.push(row.index); },\n"
		"  select: row => { chosen.push(row.index); }});\n"
		"if (bound < 1 || bound > 100) throw new Error('bound ' + bound);\n",
		"<vlist.js>", "a list binds only the rows near the viewport");
	for (uint32_t i = 0; rows && !row && i < lv_obj_get_child_count(rows); i++)
		if (lv_obj_has_flag(lv_obj_get_child(rows, (int32_t)i), LV_OBJ_FLAG_CLICKABLE))
			row = lv_obj_get_child(rows, (int32_t)i);
	check(row != NULL, "the list has rows to click");
	if (row)
		(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	check(aux_lv_script_ui_dispatch(ui, 8) == 0, "the row events are dispatched");
	/* The refresh asked for in bind made the rows again. */
	row = NULL;
	for (uint32_t i = 0; rows && !row && i < lv_obj_get_child_count(rows); i++)
		if (lv_obj_has_flag(lv_obj_get_child(rows, (int32_t)i), LV_OBJ_FLAG_CLICKABLE))
			row = lv_obj_get_child(rows, (int32_t)i);
	if (row)
		(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	(void)eval_script(state, &script_js,
		"if (chosen.length !== 1 || opened.length !== 1) throw new Error('row events');\n"
		"bound = 0; list.updateRow(chosen[0]);\n"
		"if (bound !== 1) throw new Error('one row bound ' + bound);\n",
		"<update.js>", "a row changes while a click on it waits");
	check(aux_lv_script_ui_dispatch(ui, 8) == 0, "the click is dispatched");
	(void)eval_script(state, &script_js,
		"if (chosen.length !== 2 || opened.length !== 2) throw new Error('lost click');\n"
		"if (list.selection().length !== 1) throw new Error('selection');\n"
		"list.setCount(0);\n"
		"if (list.selection().length !== 0) throw new Error('stale selection');\n"
		"list.setCount(20); list.updateRow(3); list.scrollTo(10); list.refresh();\n",
		"<selection.js>", "a shorter list forgets the rows it lost");
	(void)eval_script(state, &script_js,
		"var old = list;\n"
		"list = sys.call('ui.vlist', ui.find('rows'), {count: 5, bind: row => {\n"
		"  if (!again++) ui.close();\n"
		"  if (row.index === 1) throw new Error('expected by the test');\n"
		"  return {label: String(row.index), selected: row.index === 2};\n"
		"}});\n"
		"let stale = 0;\n"
		"try { old.refresh(); } catch (error) { stale = error.errno; }\n"
		"if (stale !== 2) throw new Error('replaced list');\n"
		"if (list.selection()[0] !== 2) throw new Error('bound selection');\n",
		"<replace.js>", "a direct sys.call replaces the list, and a failed bind leaves a blank row");
	(void)eval_script(state, &script_js,
		"list = ui.vlist(ui.find('rows'), {count: 2, rowHeight: 40, bind: row =>\n"
		"  row.index ? {label: 'next', chevron: true} : {label: 'first', value: 'Listening'}});\n",
		"<trailing.js>", "a row takes a value and a chevron at its end");
	check(rows && shows_text(rows, "Listening"), "the value of a row is shown");
	(void)eval_script(state, &script_js,
		"list = ui.vlist(ui.find('rows'), {count: 5, bind: row => {\n"
		"  if (row.index === 1) throw new Error('expected by the test');\n"
		"  return {label: String(row.index), selected: row.index === 2};\n"
		"}});\n",
		"<restore.js>", "plain rows follow");
	check(!aux_lv_script_ui_closed(ui), "closing while rows are bound waits");
	check(rows && lv_obj_get_child_count(rows) >= before,
		"the replaced list leaves the widget intact");
}

static void test_framework_calls(script *state, aux_lv_script_ui *ui)
{
	lv_obj_t *root = aux_lv_script_ui_root(ui);
	lv_obj_t *page = aux_lv_script_ui_find(ui, "page");

	(void)eval_script(state, &script_js,
		"const made = sys.call('ui.create', ui.find('page'), 'lv_label', null);\n"
		"ui.text(made, 'unnamed');\n"
		"sys.call('ui.create', ui.find('page'), 'lv_label');\n"
		"const button = sys.call('ui.create', ui.find('page'), 'm3_button');\n"
		"ui.text(button, 'Folder');\n"
		"if (ui.text(button) !== 'Folder') throw new Error('a made button shows its text');\n"
		"ui.a11y(ui.find('go'), {label: 'Go', role: 'button'});\n"
		"ui.a11y(ui.find('go'), {role: 'not-a-role'});\n"
		"let refused = 0;\n"
		"try { ui.a11y(ui.find('go'), {role: 'textbox'}); } catch (error) { refused = error.errno; }\n"
		"if (refused !== 22) throw new Error('a button is no text field');\n",
		"<calls.js>", "names are optional and unknown accessible roles ignored");
	(void)eval_script(state, &script_js,
		"let missing = 0;\n"
		"try { nav.push('/views/none.xml'); } catch (error) { missing = error.errno; }\n"
		"if (missing !== 2) throw new Error('missing page');\n"
		"nav.push('page', {id: 1});\n",
		"<push.js>", "only a named widget is a page");
	check(root && lv_obj_has_flag(root, LV_OBJ_FLAG_HIDDEN) &&
		page && !lv_obj_has_flag(page, LV_OBJ_FLAG_HIDDEN),
		"a pushed page takes the place of the root");
	(void)eval_script(state, &script_js,
		"if (nav.pop() !== true || nav.pop() !== false) throw new Error('pop');\n",
		"<pop.js>", "the root is never popped");
	check(root && !lv_obj_has_flag(root, LV_OBJ_FLAG_HIDDEN) &&
		page && lv_obj_has_flag(page, LV_OBJ_FLAG_HIDDEN),
		"popping hides the page and shows the root");
	(void)eval_script(state, &script_js, "nav.push('page');\n",
		"<push-again.js>", "a page is pushed again");
	check(aux_lv_script_ui_back(ui) && page && lv_obj_has_flag(page, LV_OBJ_FLAG_HIDDEN) &&
		!aux_lv_script_ui_back(ui), "Back pops a page and leaves the root alone");
}

static void test_framework_content(script *state, aux_lv_script_ui *ui)
{
	lv_obj_t *picture = aux_lv_script_ui_find(ui, "picture");

	(void)eval_script(state, &script_js,
		"const field = ui.find('field');\n"
		"ui.text(field, 'h\\u00e9llo');\n"
		"let part = ui.selection(field, 1, 4);\n"
		"if (part.text !== '\\u00e9ll' || part.start !== 1 || part.end !== 4)\n"
		"  throw new Error(JSON.stringify(part));\n"
		"part = ui.selection(field);\n"
		"if (part.text !== '\\u00e9ll') throw new Error(JSON.stringify(part));\n"
		"part = ui.selection(field, 2);\n"
		"if (part.text !== '' || part.cursor !== 2) throw new Error(JSON.stringify(part));\n",
		"<text-selection.js>", "a text selection counts characters");
	(void)eval_script(state, &script_js,
		"const svg = '<svg width=\"8\" height=\"8\"><rect width=\"8\" height=\"8\"/></svg>';\n"
		"const bytes = new Uint8Array(svg.length);\n"
		"for (let i = 0; i < svg.length; i++) bytes[i] = svg.charCodeAt(i);\n"
		"ui.image(ui.find('picture'), bytes.buffer);\n",
		"<image.js>", "an image is drawn from a blob");
	check(picture && lv_image_get_src(picture), "the widget shows the image");
	(void)eval_script(state, &script_js,
		"const refused = [];\n"
		"for (const source of ['A:/etc/passwd', '/pictures/none.png'])\n"
		"  try { ui.image(ui.find('picture'), source); } catch (error) { refused.push(error.errno); }\n"
		"if (refused.length !== 2 || refused[0] !== 22) throw new Error(refused.join());\n",
		"<image-refused.js>", "an image never comes from outside the package");
	check(picture && lv_image_get_src(picture), "a refused image leaves the old one");
	(void)eval_script(state, &script_js, "ui.image(ui.find('picture'), '');\n",
		"<image-none.js>", "an image is taken away");
}

static void test_framework_keys(script *state, aux_lv_script_ui *ui)
{
	(void)eval_script(state, &script_js,
		"var seen = [], count = 0;\n"
		"ui.keys(ui.find('root'), event => { count++; seen.push([event.code, event.key,\n"
		"  event.text, event.value, event.shift].join('/')); }, {capture: true});\n",
		"<keys-on.js>", "a widget listens for keys");
	check(!aux_lv_script_ui_key(ui, KEY_LEFTSHIFT, 1) && aux_lv_script_ui_key(ui, KEY_A, 1) &&
		aux_lv_script_ui_key(ui, KEY_A, 2) && aux_lv_script_ui_key(ui, KEY_A, 0) &&
		!aux_lv_script_ui_key(ui, KEY_LEFTSHIFT, 0) && aux_lv_script_ui_key(ui, KEY_ENTER, 1),
		"captured keys stay from the widgets, modifiers do not");
	aux_lv_script_ui_keys_reset(ui);
	check(!aux_lv_script_ui_key(ui, KEY_ENTER, 0), "a release is reported once");
	check(aux_lv_script_ui_dispatch(ui, 0) == 0, "the keys are dispatched");
	(void)eval_script(state, &script_js,
		"const expected = ['Shift/Shift//1/true', 'a/A/A/1/true', 'a/A/A/2/true', 'a/A/A/0/true',\n"
		"  'Shift/Shift//0/false', 'Enter/Enter//1/false', 'Enter/Enter//0/false'];\n"
		"if (seen.join() !== expected.join()) throw new Error(seen.join());\n"
		"count = 0;\n",
		"<keys-seen.js>", "keys carry their text, modifiers and release");
	(void)eval_script(state, &script_js,
		"var origins = [];\n"
		"ui.keys(ui.find('root'), event => { count++; origins.push(event); }, {capture: true});\n",
		"<keys-origin.js>", "a listener looks at where keys come from");
	for (unsigned int i = 0; i < 2; i++)
		(void)aux_lv_script_ui_input(ui, &(struct window_event) {
			.version = WINDOW_ABI_VERSION, .type = WINDOW_EVENT_KEYBOARD_KEY,
			.flags = i ? WINDOW_EVENT_SYNTHETIC : WINDOW_EVENT_HAS_SOURCE,
			.input = {.input_type = EV_KEY, .input_code = KEY_C, .input_value = i ? 0 : 1,
				.source_vendor = 0x1234, .source_product = 0x5678, .source_instance = 9},
		});
	check(aux_lv_script_ui_dispatch(ui, 0) == 0, "the keys of a device are dispatched");
	(void)eval_script(state, &script_js,
		"const [real, made] = origins;\n"
		"if (origins.length !== 2 || real.synthetic || real.source.vendor !== 0x1234 ||\n"
		"    real.source.product !== 0x5678 || real.source.instance !== 9)\n"
		"  throw new Error(JSON.stringify(origins));\n"
		"if (!made.synthetic || made.source !== undefined) throw new Error(JSON.stringify(made));\n"
		"count = 0;\n",
		"<keys-origin-seen.js>", "a key names its device, an injected one has none");
	for (unsigned int i = 0; i < TEST_EVENT_MAX; i++) {
		(void)aux_lv_script_ui_key(ui, KEY_B, 1);
		(void)aux_lv_script_ui_key(ui, KEY_B, 0);
	}
	check(aux_lv_script_ui_pending(ui) == 2 * TEST_EVENT_MAX &&
		!aux_lv_script_ui_overflows(ui), "a full event queue loses no key");
	while (aux_lv_script_ui_pending(ui) && aux_lv_script_ui_dispatch(ui, 0) == 0);
	(void)eval_script(state, &script_js,
		"if (count !== 128) throw new Error(count);\n"
		"ui.keys(ui.find('root'), null);\n",
		"<keys-off.js>", "every key arrives and the listener is removed");
	check(!aux_lv_script_ui_key(ui, KEY_A, 1) && !aux_lv_script_ui_pending(ui),
		"a removed listener gets no key");
}

static bool touch(aux_lv_script_ui *ui, uint32_t type, uint32_t slot, int64_t x, int64_t y)
{
	return aux_lv_script_ui_input(ui, &(struct window_event) {
		.version = WINDOW_ABI_VERSION, .type = type,
		.input = {.slot = slot, .local_x = x, .local_y = y, .source_instance = 7},
	});
}

static void test_framework_touch(script *state, aux_lv_script_ui *ui)
{
	lv_obj_t *root = aux_lv_script_ui_root(ui), *rows = aux_lv_script_ui_find(ui, "rows");

	if (root)
		lv_obj_update_layout(root);
	check(!touch(ui, WINDOW_EVENT_TOUCH_DOWN, 0, 60, 50) && !aux_lv_script_ui_pending(ui),
		"touches nothing listens for queue nothing");
	(void)eval_script(state, &script_js,
		"var fingers = [], zoom = [];\n"
		"ui.on('rows', 'touch', event => fingers.push(event));\n"
		"ui.on('rows', 'pinch', event => zoom.push(event));\n"
		"let wrong = 0;\n"
		"try { ui.on('rows', 'swipe', () => {}); } catch (error) { wrong = error.errno; }\n"
		"if (wrong !== 22) throw new Error('unknown gesture');\n",
		"<touch-on.js>", "a widget listens for touches");
	(void)touch(ui, WINDOW_EVENT_TOUCH_DOWN, 0, 40, 50);
	(void)touch(ui, WINDOW_EVENT_TOUCH_MOTION, 0, 41, 50);
	(void)touch(ui, WINDOW_EVENT_TOUCH_MOTION, 0, 42, 50);
	(void)touch(ui, WINDOW_EVENT_TOUCH_UP, 0, 42, 500);
	check(aux_lv_script_ui_pending(ui) == 3, "moves that wait become one");
	check(aux_lv_script_ui_dispatch(ui, 0) == 0, "the touches are dispatched");
	(void)eval_script(state, &script_js,
		"if (fingers.map(event => event.type).join() !== 'down,motion,up' ||\n"
		"    fingers[1].windowX !== 42 || fingers[0].source.instance !== 7 || zoom.length)\n"
		"  throw new Error(JSON.stringify(fingers));\n"
		"ui.off('rows', 'touch');\n",
		"<touch-seen.js>", "a finger belongs to the widget it went down on");
	(void)touch(ui, WINDOW_EVENT_TOUCH_DOWN, 0, 40, 50);
	(void)touch(ui, WINDOW_EVENT_TOUCH_DOWN, 1, 60, 50);
	check(touch(ui, WINDOW_EVENT_TOUCH_MOTION, 1, 80, 50), "a pinch keeps its moves from the widgets");
	(void)touch(ui, WINDOW_EVENT_TOUCH_UP, 1, 80, 50);
	(void)touch(ui, WINDOW_EVENT_TOUCH_UP, 0, 40, 50);
	check(aux_lv_script_ui_dispatch(ui, 0) == 0, "the pinch is dispatched");
	(void)eval_script(state, &script_js,
		"if (zoom.map(event => event.phase).join() !== 'begin,update,end' ||\n"
		"    zoom[1].scale !== 2 || zoom[2].scale !== 2)\n"
		"  throw new Error(JSON.stringify(zoom));\n",
		"<pinch-seen.js>", "a pinch tells its scale to the end");
	(void)touch(ui, WINDOW_EVENT_TOUCH_DOWN, 0, 40, 50);
	if (rows)
		lv_obj_delete(rows);
	check(!touch(ui, WINDOW_EVENT_TOUCH_UP, 0, 40, 50), "a deleted widget takes its listeners along");
}

static void test_framework_shortcuts(script *state, aux_lv_script_ui *ui)
{
	(void)eval_script(state, &script_js,
		"var keys = [];\n"
		"ui.shortcut('Ctrl+S', event => { keys.push(event.code + event.ctrl); });\n"
		"ui.shortcut('ctrl++', event => { keys.push('plus'); });\n"
		"ui.shortcut('F5', event => { keys.push(event.code); });\n"
		"let invalid = 0;\n"
		"try { ui.shortcut('Hyper+S', () => {}); } catch (error) { invalid = error.errno; }\n"
		"if (invalid !== 22) throw new Error('bad shortcut');\n",
		"<shortcut.js>", "shortcuts are parsed when they are registered");
	check(!aux_lv_script_ui_key(ui, KEY_S, 1), "a plain key is not the shortcut");
	check(!aux_lv_script_ui_key(ui, KEY_RIGHTCTRL, 1) &&
		aux_lv_script_ui_key(ui, KEY_S, 1) && aux_lv_script_ui_key(ui, KEY_S, 2),
		"either Ctrl key makes the shortcut, and a repeat is consumed");
	check(!aux_lv_script_ui_key(ui, KEY_LEFTSHIFT, 1) &&
		!aux_lv_script_ui_key(ui, KEY_S, 1) && aux_lv_script_ui_key(ui, KEY_EQUAL, 1),
		"only plus may be shifted");
	aux_lv_script_ui_keys_reset(ui);
	check(!aux_lv_script_ui_key(ui, KEY_S, 1) && aux_lv_script_ui_key(ui, KEY_F5, 1),
		"a reset forgets the held modifiers");
	check(aux_lv_script_ui_dispatch(ui, 8) == 0, "the shortcuts are dispatched");
	(void)eval_script(state, &script_js,
		"if (keys.join() !== 'strue,plus,f5') throw new Error(keys.join());\n",
		"<keys.js>", "each press is reported once");
}

static void test_framework_shortcut_keys(script *state, aux_lv_script_ui *ui)
{
	static const uint16_t codes[] = {
		KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K, KEY_L,
		KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X,
		KEY_Y, KEY_Z, KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
		KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10,
		KEY_F11, KEY_F12,
	};
	static const uint16_t held[] = {KEY_LEFTCTRL, KEY_LEFTALT, KEY_RIGHTSHIFT};
	bool taken = true;

	(void)eval_script(state, &script_js,
		"var pressed = [], wanted = [];\n"
		"const names = [...'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789'];\n"
		"for (let i = 1; i <= 12; i++) names.push('F' + i);\n"
		"names.forEach((name, i) => {\n"
		"  const keys = ['Ctrl+', 'Alt+', 'Shift+'][i % 3] + name;\n"
		"  wanted.push(keys);\n"
		"  ui.shortcut(keys, event => { pressed.push(event.shortcut); });\n"
		"});\n"
		"ui.shortcut('Ctrl+Alt+Shift+F12', event => { pressed.push(event.shortcut); });\n"
		"wanted.push('Ctrl+Alt+Shift+F12');\n",
		"<shortcut-keys.js>", "letters, digits and function keys take every modifier");
	for (size_t i = 0; i < sizeof(codes) / sizeof(*codes); i++) {
		(void)aux_lv_script_ui_key(ui, held[i % 3], 1);
		taken = aux_lv_script_ui_key(ui, codes[i], 1) && taken;
		(void)aux_lv_script_ui_key(ui, held[i % 3], 0);
	}
	for (size_t i = 0; i < 3; i++)
		(void)aux_lv_script_ui_key(ui, held[i], 1);
	taken = aux_lv_script_ui_key(ui, KEY_F12, 1) && taken;
	check(taken, "each registered combination is taken");
	aux_lv_script_ui_keys_reset(ui);
	check(aux_lv_script_ui_dispatch(ui, 0) == 0, "the combinations are dispatched");
	(void)eval_script(state, &script_js,
		"if (pressed.join() !== wanted.join()) throw new Error(pressed.join());\n",
		"<shortcut-seen.js>", "each combination runs its own callback");
}

/* What a script asks of a composite widget reaches the part that does it. */
static void test_framework_composites(lv_obj_t *parent)
{
	static const char xml[] =
		"<component><view extends=\"lv_obj\" name=\"root\">"
		"<m3_app_bar name=\"bar\" navigation_icon=\"&lt;\" title=\"Files\">"
		"<lv_event-call_function trigger=\"clicked\" callback=\"seen\"/></m3_app_bar>"
		"<m3_text_field name=\"search\" label=\"Search\" disabled=\"true\">"
		"<lv_event-call_function trigger=\"value_changed\" callback=\"seen\"/>"
		"<lv_event-call_function trigger=\"ready\" callback=\"seen\"/></m3_text_field>"
		"<m3_list_item name=\"row\" icon=\"*\" headline=\"One\" supporting=\"Two\"/>"
		"<m3_chip name=\"chip\" label=\"All\" checkable=\"true\">"
		"<lv_event-call_function trigger=\"value_changed\" callback=\"seen\"/></m3_chip>"
		"</view></component>";
	lv_group_t *before = lv_group_get_default(), *group = lv_group_create();
	script state = {.bus = -1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui *ui;
	lv_obj_t *input, *row;

	lv_group_set_default(group);
	if (script_js.init(&state) < 0) {
		check(false, "the composite widget test engine initializes");
		goto done;
	}
	ui = load_bridge(&state, parent, xml, "", &diag);
	check(ui != NULL, "a view of composite widgets loads");
	if (!ui)
		goto stop;
	input = aux_m3_text_field_input(aux_lv_script_ui_find(ui, "search"));
	row = aux_lv_script_ui_find(ui, "row");
	check(input && lv_obj_has_state(input, LV_STATE_DISABLED),
		"a disabled text field has a disabled input");
	(void)eval_script(&state, &script_js,
		"var events = [];\n"
		"var search = ui.find('search'), row = ui.find('row'), bar = ui.find('bar');\n"
		"ui.on('seen', event => { events.push(event.target + ' ' + event.trigger); });\n"
		"sys.call('ui.listen', search, 'focused', 'seen');\n"
		"if (ui.enabled(search) !== false || ui.enabled(search, true) !== true)\n"
		"  throw new Error('enabled');\n"
		"ui.shortcut('Ctrl+F', () => { ui.focus(search); });\n"
		"ui.shortcut('Ctrl+L', () => { ui.focus(search); ui.selection(search, 0, 1); });\n"
		"if (ui.placeholder(search, 'Name') !== 'Name') throw new Error('placeholder');\n"
		"ui.a11y(search, {label: 'Search files', role: 'searchbox'});\n"
		"if (ui.text(row) !== 'One' || ui.text(row, 'Three') !== 'Three' ||\n"
		"    ui.text(bar) !== 'Files' || ui.text(bar, 'Trash') !== 'Trash')\n"
		"  throw new Error('text');\n",
		"<composites.js>", "scripts use composite widgets by their own handle");
	check(input && !lv_obj_has_state(input, LV_STATE_DISABLED), "the input is enabled again");
	check(row && !strcmp(lv_label_get_text(lv_obj_get_child(row, 0)), "*"),
		"the headline is set and the icon stays");
	lv_group_focus_obj(row);
	check(!aux_lv_script_ui_key(ui, KEY_LEFTCTRL, 1) && aux_lv_script_ui_key(ui, KEY_F, 1) &&
		aux_lv_script_ui_dispatch(ui, 1) == 0 && lv_group_get_focused(group) == input,
		"a shortcut focuses the input of a text field");
	if (input) {
		lv_textarea_add_char(input, 'x');
		lv_obj_send_event(input, LV_EVENT_READY, NULL);
	}
	lv_obj_send_event(aux_m3_app_bar_navigation(aux_lv_script_ui_find(ui, "bar")),
		LV_EVENT_CLICKED, NULL);
	lv_obj_send_event(aux_lv_script_ui_find(ui, "chip"), LV_EVENT_VALUE_CHANGED, NULL);
	check(aux_lv_script_ui_key(ui, KEY_L, 1), "Ctrl+L runs while the text field has the focus");
	check(aux_lv_script_ui_dispatch(ui, 0) == 0, "the composite events are dispatched");
	(void)eval_script(&state, &script_js,
		"const wanted = ['search focused', 'search value_changed', 'search ready',\n"
		"  'bar clicked', 'chip value_changed', 'search focused'];\n"
		"if (events.join() !== wanted.join()) throw new Error(events.join());\n"
		"if (ui.text(search) !== 'x' || ui.selection(search).text !== 'x')\n"
		"  throw new Error('selection');\n",
		"<composite-events.js>", "events carry the name of the composite widget");
	aux_lv_script_ui_destroy(ui);
stop:
	script_shutdown(&state);
	script_js.destroy(&state);
done:
	lv_group_set_default(before);
	lv_group_delete(group);
	check(lv_obj_get_child_count(parent) == 0, "the composite view leaves no widgets");
}

static void test_framework(lv_obj_t *parent)
{
	static void (*const tests[])(script *, aux_lv_script_ui *) = {
		test_framework_listeners, test_framework_calls,
		test_framework_shortcuts, test_framework_shortcut_keys, test_framework_content,
		test_framework_keys, test_framework_touch, test_framework_vlist,
	};

	for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
		script state = {.bus = -1};
		aux_lv_script_ui_diag diag;
		aux_lv_script_ui *ui;

		if (script_js.init(&state) < 0) {
			check(false, "the framework test engine initializes");
			return;
		}
		ui = load_bridge(&state, parent, framework_xml, "", &diag);
		check(ui != NULL, "the framework view loads");
		if (ui) {
			tests[i](&state, ui);
			if (tests[i] == test_framework_vlist) {
				check(aux_lv_script_ui_dispatch(ui, 8) == 0 &&
					aux_lv_script_ui_closed(ui),
					"the next turn closes the view a bind closed");
				(void)eval_script(&state, &script_js,
					"let closed = 0;\n"
					"try { list.refresh(); } catch (error) { closed = error.errno; }\n"
					"if (closed !== 2) throw new Error('closed list');\n",
					"<closed-list.js>", "a closed list answers ENOENT");
			}
			aux_lv_script_ui_destroy(ui);
		}
		script_shutdown(&state);
		script_js.destroy(&state);
	}
	check(lv_obj_get_child_count(parent) == 0, "the framework views leave no widgets");
}

#define TEMPLATE_ROW \
	"<template name=\"row\"><lv_obj flex_flow=\"row\" class=\"row\">" \
	"<lv_label name=\"name\" long_mode=\"clip\"/><lv_label name=\"size\"/>" \
	"<lv_button name=\"del\">" \
	"<lv_event-call_function trigger=\"clicked\" callback=\"del\"/></lv_button>" \
	"</lv_obj></template>"

static const char template_xml[] =
	"<component><view extends=\"lv_obj\" name=\"root\" width=\"400\" height=\"400\">"
	TEMPLATE_ROW
	"<lv_obj name=\"head\" width=\"300\" height=\"40\">"
	"<lv_label name=\"name\"/><lv_label name=\"size\"/></lv_obj>"
	"<lv_obj name=\"rows\" width=\"300\" height=\"160\"/>"
	"</view></component>";

static lv_obj_t *template_row(lv_obj_t *rows, const char *text)
{
	for (uint32_t i = 0; rows && i < lv_obj_get_child_count(rows); i++) {
		lv_obj_t *row = lv_obj_get_child(rows, (int32_t)i);

		if (lv_obj_get_child_count(row) == 3U && !lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN) &&
		    !strcmp(lv_label_get_text(lv_obj_get_child(row, 0)), text))
			return row;
	}
	return NULL;
}

static void test_vlist_template(lv_obj_t *parent)
{
	script state = {.bus = -1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui *ui;
	lv_obj_t *rows, *row, *head;
	uint32_t before;

	if (script_js.init(&state) < 0) {
		check(false, "the template test engine initializes");
		return;
	}
	ui = load_bridge(&state, parent, template_xml, ".row{color:#ff0000}", &diag);
	check(ui != NULL, "a view with a row template loads");
	if (!ui)
		goto out;
	rows = aux_lv_script_ui_find(ui, "rows");
	head = aux_lv_script_ui_find(ui, "head");
	check(lv_obj_get_child_count(aux_lv_script_ui_root(ui)) == 2U,
		"a template shows nothing where it stands");
	(void)eval_script(&state, &script_js,
		"var seen = new Set(), bound = 0, deleted = [], sizes = [], moves = [];\n"
		"ui.on('del', event => { deleted.push(event.row); });\n"
		"var list = ui.vlist(ui.find('rows'), {count: 1000, rowHeight: 30,\n"
		"  template: 'row', header: 'head',\n"
		"  columns: [{grow: 1}, {width: 60, align: 'right'}, {width: 30}],\n"
		"  scroll: view => { moves.push(view); }, resize: view => { sizes.push(view); },\n"
		"  bind: (row, index) => {\n"
		"    bound++; seen.add(row);\n"
		"    if (index === 7) throw new Error('expected by the test');\n"
		"    ui.text(row.find('name'), 'Row ' + index);\n"
		"    ui.text(row.find('size'), String(index * 10));\n"
		"    return {selected: index === 2};\n"
		"  }});\n"
		"if (bound < 1 || bound > 100) throw new Error('bound ' + bound);\n"
		"if (list.selection()[0] !== 2) throw new Error('selection');\n"
		"let hidden = 0;\n"
		"try { sys.call('ui.vlist.cell', 999999, 'name'); } catch (error) { hidden = error.errno; }\n"
		"if (hidden !== 2) throw new Error('unknown row');\n",
		"<template.js>", "a list makes its rows from a template");
	lv_obj_update_layout(parent);
	row = template_row(rows, "Row 0");
	check(row && head && lv_obj_get_width(lv_obj_get_child(row, 1)) ==
		lv_obj_get_width(lv_obj_get_child(head, 1)),
		"the header and the rows have the same columns");
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the size report is dispatched");
	before = lv_obj_get_child_count(rows);
	if (row)
		(void)lv_obj_send_event(lv_obj_get_child(row, 2), LV_EVENT_CLICKED, NULL);
	(void)eval_script(&state, &script_js,
		"list.scrollTo(400); list.scrollTo(450); list.scrollTo(500);\n",
		"<template-scroll.js>", "the list scrolls far");
	check(template_row(rows, "Row 500") && !template_row(rows, "Row 0") &&
		lv_obj_get_child_count(rows) == before, "scrolling binds the same rows again");
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the scroll report is dispatched");
	(void)eval_script(&state, &script_js,
		"if (deleted.join() !== '0') throw new Error('row of the event: ' + deleted);\n"
		"if (sizes.length !== 1 || sizes[0].rows < 1) throw new Error('sizes ' + sizes.length);\n"
		"if (moves.length !== 1) throw new Error('moves ' + moves.length);\n"
		"const rows = seen.size, view = list.metrics();\n"
		"if (view.first !== 500) throw new Error('first ' + view.first);\n"
		"list.page(1);\n"
		"if (list.metrics().first !== 500 + view.rows) throw new Error('page');\n"
		"list.scrollTo(500 + view.rows, true);\n"
		"if (list.metrics().first !== 500 + view.rows) throw new Error('nearest');\n"
		"list.scrollTo(500);\n"
		"list.setRowHeight(24); list.setFontSize(18);\n"
		"if (list.metrics().first !== 500) throw new Error('zoom ' + list.metrics().first);\n"
		"list.setRowHeight(30);\n"
		"const count = seen.size;\n"
		"list.setColumns([{grow: 1}, {width: 60, hidden: true}, {width: 30}]);\n"
		"bound = 0; list.updateRow(500);\n"
		"if (bound !== 1) throw new Error('one row bound ' + bound);\n"
		"list.refresh();\n"
		"if (seen.size !== count) throw new Error('rows made again');\n"
		"let codes = [];\n"
		"for (const call of [() => ui.remove([...seen][0].root),\n"
		"  () => list.setColumns([{width: -1}]), () => [...seen][0].find('none'),\n"
		"  () => ui.vlist(ui.find('rows'), {count: 1, template: 'none', bind: () => {}}),\n"
		"  () => ui.vlist(ui.find('rows'), {count: 1000001}), () => list.setCount(1000001)])\n"
		"  try { call(); } catch (error) { codes.push(error.errno); }\n"
		"if (codes.join() !== '1,22,2,2,7,7') throw new Error(codes.join());\n",
		"<template-calls.js>", "pages, sizes and columns change without new rows");
	row = template_row(rows, "Row 500");
	check(row && lv_obj_has_flag(lv_obj_get_child(row, 1), LV_OBJ_FLAG_HIDDEN) &&
		lv_obj_has_flag(lv_obj_get_child(head, 1), LV_OBJ_FLAG_HIDDEN),
		"a column is hidden in the header and the rows");
	(void)eval_script(&state, &script_js,
		"list.setCount(8); list.scrollTo(0);\n", "<template-short.js>", "the list gets shorter");
	check(template_row(rows, "Row 0") && !template_row(rows, "Row 500"),
		"only the rows there are stay");
	(void)eval_script(&state, &script_js,
		"ui.clear(ui.find('rows'));\n"
		"let gone = 0;\n"
		"try { list.refresh(); } catch (error) { gone = error.errno; }\n"
		"if (gone !== 2) throw new Error('cleared list');\n"
		"for (let i = 0; i < 40; i++) list = ui.vlist(ui.find('rows'), {count: 50,\n"
		"  template: 'row', bind: (row, index) => { ui.text(row.find('name'), 'New ' + index); }});\n",
		"<template-again.js>", "a cleared or replaced list gives its rows back");
	check(template_row(rows, "New 0") != NULL, "the last list shows its rows");
	aux_lv_script_ui_destroy(ui);
out:
	script_shutdown(&state);
	script_js.destroy(&state);
	check(lv_obj_get_child_count(parent) == 0, "the template view leaves no widgets");
}

/* The delete button of the row that shows text, pressed and let go by an input device. */
static void template_press(lv_obj_t *rows, const char *text, lv_indev_t *indev)
{
	lv_obj_t *row = template_row(rows, text);

	check(row != NULL, "the row to press is shown");
	if (row)
		(void)lv_obj_send_event(lv_obj_get_child(row, 2), LV_EVENT_PRESSED, indev);
}

static void template_release(lv_obj_t *button, lv_indev_t *indev)
{
	if (button)
		(void)lv_obj_send_event(button, LV_EVENT_CLICKED, indev);
}

static void test_vlist_keys(lv_obj_t *parent)
{
	script state = {.bus = -1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui *ui;
	lv_indev_t *indev = lv_indev_create();
	lv_obj_t *rows, *row, *button;

	if (script_js.init(&state) < 0) {
		check(false, "the key test engine initializes");
		return;
	}
	ui = load_bridge(&state, parent, template_xml, "", &diag);
	check(ui != NULL && indev, "a view for lists with keys loads");
	if (!ui || !indev)
		goto out;
	rows = aux_lv_script_ui_find(ui, "rows");
	(void)eval_script(&state, &script_js,
		"var model = ['a', 'b', 'c', 'd'], got = [];\n"
		"const take = (kind, e) => { got.push(kind + ':' + (e.index ?? e.row) + ':' + e.key); };\n"
		"const see = expected => { if (got.join() !== expected) throw new Error(got.join()); got = []; };\n"
		"ui.on('del', e => { take('del', e); });\n"
		"var options = {count: 4, rowHeight: 30, template: 'row', key: index => model[index].split('/')[0],\n"
		"  select: e => { take('select', e); }, activate: e => { take('activate', e); },\n"
		"  bind: (row, index) => {\n"
		"    if (model[index] === broken) throw new Error('expected by the test');\n"
		"    ui.listen(row.find('del'), 'long_pressed', 'held');\n"
		"    ui.listen(row.find('del'), 'pressing', 'drag');\n"
		"    ui.text(row.find('name'), model[index]); }};\n"
		"var broken = '';\n"
		"ui.on('held', e => { take('held', e); });\n"
		"ui.on('drag', e => { take('drag', e); });\n"
		"var list = ui.vlist(ui.find('rows'), options);\n",
		"<keys.js>", "a list names its rows");
	row = template_row(rows, "b");
	button = row ? lv_obj_get_child(row, 2) : NULL;
	template_release(button, NULL);
	if (row)
		(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	(void)eval_script(&state, &script_js, "model = ['b', 'c', 'a', 'd']; list.refresh();\n",
		"<keys-moved.js>", "the rows change places while events wait");
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the events of a moved row are dispatched");
	(void)eval_script(&state, &script_js,
		"const chosen = expected => { const now = list.selection().map(s => s.key + '@' + s.index).join();\n"
		"  if (now !== expected) throw new Error('selected ' + now); };\n"
		"see('del:0:b,select:0:b,activate:0:b'); chosen('b@0');\n",
		"<keys-follow.js>", "events and the selection follow the row they were for");
	row = template_row(rows, "b");
	template_release(row ? lv_obj_get_child(row, 2) : NULL, NULL);
	(void)eval_script(&state, &script_js, "model = ['x', 'c', 'a', 'd']; list.refresh();\n",
		"<keys-gone.js>", "a row goes while its event waits");
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the event of a lost row is dispatched");
	(void)eval_script(&state, &script_js,
		"see(''); chosen(''); model[0] = 'b'; chosen(''); model[0] = 'x';\n",
		"<keys-dropped.js>", "the event and the selection of a lost row reach no other");

	row = template_row(rows, "c");
	button = row ? lv_obj_get_child(row, 2) : NULL;
	template_press(rows, "c", indev);
	if (button)
		(void)lv_obj_send_event(button, LV_EVENT_PRESSING, indev);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "a drag in a row is dispatched");
	(void)eval_script(&state, &script_js, "see('drag:1:c'); model = ['x', 'y', 'c', 'd']; list.refresh();\n",
		"<keys-reused.js>", "the pressed widgets get another row");
	if (button)
		(void)lv_obj_send_event(button, LV_EVENT_PRESSING, indev);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the rest of the drag is dispatched");
	(void)eval_script(&state, &script_js, "see('');\n",
		"<keys-drag.js>", "a drag that began on another row does not go on in this one");
	template_release(button, indev);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the click on a reused row is dispatched");
	(void)eval_script(&state, &script_js, "see('');\n",
		"<keys-press.js>", "a click that began on another row is none");
	template_press(rows, "y", indev);
	template_release(button, indev);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the next click is dispatched");
	(void)eval_script(&state, &script_js, "see('del:1:y');\n",
		"<keys-next.js>", "the next click counts again");

	if (button)
		(void)lv_obj_send_event(button, LV_EVENT_LONG_PRESSED, NULL);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "an event asked for in bind is dispatched");
	(void)eval_script(&state, &script_js, "see('held:1:y'); broken = 'y'; list.updateRow(1);\n",
		"<keys-listen.js>", "a row bound again has one listener, not one for each time");
	row = button ? lv_obj_get_parent(button) : NULL;
	check(row && !template_row(rows, "y"), "a row that fails to bind shows nothing");
	if (row)
		(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "a click there is dispatched");
	(void)eval_script(&state, &script_js, "see(''); broken = ''; list.updateRow(1);\n",
		"<keys-blank.js>", "and does nothing");
	check(template_row(rows, "y") == row, "the row comes back once it binds");

	(void)eval_script(&state, &script_js, "model = ['x', 'twin/1', 'twin/2', 'd']; list.refresh();\n",
		"<keys-twins.js>", "two rows have the same key");
	row = template_row(rows, "twin/2");
	template_release(row ? lv_obj_get_child(row, 2) : NULL, NULL);
	if (row)
		(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the events of one of them are dispatched");
	(void)eval_script(&state, &script_js,
		"see(''); chosen(''); model[1] = 'x1'; list.refresh();\n",
		"<keys-twins-event.js>", "they reach neither row, and none is selected");
	row = template_row(rows, "twin/2");
	template_release(row ? lv_obj_get_child(row, 2) : NULL, NULL);
	(void)eval_script(&state, &script_js, "model[0] = 'twin/1'; list.refresh();\n",
		"<keys-twins-late.js>", "another row takes the key while an event waits");
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the event is dispatched");
	(void)eval_script(&state, &script_js,
		"see(''); model = ['x', 'y', 'c', 'd']; list.refresh();\n",
		"<keys-twins-lost.js>", "it reaches neither row");

	(void)eval_script(&state, &script_js,
		"var few = model; model = Array.from({length: 100}, (_, i) => 'k' + i);\n"
		"list = ui.vlist(ui.find('rows'), Object.assign({}, options, {count: 100, multiple: true}));\n",
		"<keys-many.js>", "a list of many rows replaces it");
	for (unsigned i = 0; i < 2; i++) {
		row = template_row(rows, i ? "k1" : "k0");
		if (row)
			(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	}
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "two rows are selected");
	(void)eval_script(&state, &script_js,
		"chosen('k0@0,k1@1'); model.reverse(); list.refresh(); chosen('k0@99,k1@98');\n",
		"<keys-far.js>", "a selection follows its rows out of sight");
	row = template_row(rows, "k99");
	check(row && !lv_obj_has_state(row, LV_STATE_CHECKED), "the rows now in their place are not selected");
	(void)eval_script(&state, &script_js,
		"model.splice(98, 1); list.setCount(99); chosen('k0@98');\n"
		"model = Array.from({length: 20000}, (_, i) => 'k' + i);\n"
		"list = ui.vlist(ui.find('rows'), Object.assign({}, options, {count: 20000}));\n",
		"<keys-lost.js>", "and forgets the one that goes");
	row = template_row(rows, "k0");
	if (row)
		(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "a row of a long list is selected");
	(void)eval_script(&state, &script_js,
		"const move = (from, to) => { model.splice(to, 0, model.splice(from, 1)[0]); list.refresh(); };\n"
		"move(0, 8192); chosen('k0@8192'); move(8192, 16385); chosen('');\n"
		"model = few; got = [];\n",
		"<keys-limit.js>", "a row that moves too far at once counts as gone");

	(void)eval_script(&state, &script_js,
		"delete options.key; options.select = e => { take('select', e); list.refresh(); };\n"
		"list = ui.vlist(ui.find('rows'), options);\n",
		"<plain.js>", "a list without keys replaces it");
	row = template_row(rows, "x");
	if (row)
		(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "a click without keys is dispatched");
	(void)eval_script(&state, &script_js, "see('select:0:undefined,activate:0:undefined');\n",
		"<plain-click.js>", "a refresh in select leaves the same click its activate");
	if (row)
		(void)lv_obj_send_event(row, LV_EVENT_CLICKED, NULL);
	(void)eval_script(&state, &script_js, "list.refresh();\n", "<plain-new.js>", "the data is new");
	check(aux_lv_script_ui_dispatch(ui, 16) == 0, "the click on old data is dispatched");
	(void)eval_script(&state, &script_js, "see('');\n",
		"<plain-old.js>", "without keys a click does not outlive the data");

	(void)eval_script(&state, &script_js,
		"for (let px = 30; px < 60; px++) list.setFontSize(px);\n",
		"<sizes.js>", "a zoom through many sizes gives them back");
	row = template_row(rows, "x");
	check(row && aux_lv_font_px_of(lv_obj_get_style_text_font(row, 0)) == 59U,
		"the last size of a zoom is shown");
	aux_lv_script_ui_destroy(ui);
out:
	script_shutdown(&state);
	script_js.destroy(&state);
	lv_indev_delete(indev);
}

static void test_font_sizes(void)
{
	uint32_t base = 61, last;

	while (base < 80 && aux_lv_font_px_get(base))
		base++;
	last = base;
	check(base > 61 && base < 80 && errno == ENOSPC, "sizes in use run out with an error");
	check(aux_lv_font_px(last) == aux_lv_font_normal(), "and are not taken from their users");
	aux_lv_font_px_put(61);
	check(aux_lv_font_px_get(last) != NULL, "a size given back makes room for another");
	while (last > 61)
		aux_lv_font_px_put(last--);
}

static void test_template_errors(lv_obj_t *parent)
{
	static const char *const views[] = {
		"<view><template><lv_obj/></template></view>",
		"<view><template name=\"a\"/></view>",
		"<view><template name=\"a\"><lv_obj/><lv_obj/></template></view>",
		"<view><template name=\"a\"><lv_obj/></template>"
			"<template name=\"a\"><lv_obj/></template></view>",
		"<view><template name=\"a\"><lv_obj><template name=\"b\"><lv_obj/></template>"
			"</lv_obj></template></view>",
		"<view><template name=\"a\"><lv_obj><lv_label name=\"x\"/><lv_label name=\"x\"/>"
			"</lv_obj></template></view>",
		"<view><template name=\"a\"><nothing/></template></view>",
	};

	for (size_t i = 0; i < sizeof(views) / sizeof(*views); i++) {
		aux_lv_xml_diag diag;
		aux_lv_xml_doc *doc = aux_lv_xml_load(parent, views[i], strlen(views[i]),
			"<template.xml>", NULL, &diag);

		check(!doc && diag.error && lv_obj_get_child_count(parent) == 0,
			"a wrong template fails the view when it loads");
		aux_lv_xml_close(doc);
	}
}

static void test_framework_lua(lv_obj_t *parent)
{
	script state = {.bus = -1};
	aux_lv_script_ui_diag diag;
	aux_lv_script_ui *ui;

	if (script_lua.init(&state) < 0) {
		check(false, "the Lua framework test engine initializes");
		return;
	}
	ui = load_bridge(&state, parent, framework_xml, "", &diag);
	check(ui != NULL, "the Lua framework view loads");
	if (ui) {
		(void)eval_script(&state, &script_lua,
			"local bound=0\n"
			"local list=ui.vlist(ui.find('rows'),{count=50,key=function(i) return 'k'..i end,bind=function(row)\n"
			"  bound=bound+1 return {label='Row '..row.index} end})\n"
			"collectgarbage()\n"
			"assert(bound>0) list:setCount(3) list:refresh()\n"
			"assert(#list:selection()==0)\n",
			"<vlist.lua>", "Lua binds a list with functions and handle methods");
		(void)eval_script(&state, &script_lua,
			"local field=ui.find('field') ui.text(field,'hello')\n"
			"assert(ui.selection(field,1,3).text=='el')\n"
			"assert(ui.selection(field).start==1)\n"
			"ui.on('rows','pinch',function() end) ui.off('rows','pinch')\n"
			"ui.keys(ui.find('root'),function(e) typed=e.text end,{capture=true})\n",
			"<input.lua>", "Lua has the same input calls");
		check(aux_lv_script_ui_key(ui, KEY_7, 1), "a Lua key listener captures");
		check(aux_lv_script_ui_dispatch(ui, 8) == 0, "the Lua key is dispatched");
		(void)eval_script(&state, &script_lua, "assert(typed=='7')\n",
			"<typed.lua>", "the Lua key carries its text");
		check(aux_lv_script_ui_dispatch(ui, 8) == 0, "the Lua view is dispatched");
		aux_lv_script_ui_destroy(ui);
	}
	script_shutdown(&state);
	script_lua.destroy(&state);
}

int main(void){
	lv_display_t*display;
	lv_obj_t*screen;
#ifdef CONFIG_SCRIPT_MICROPYTHON
	int stack_top;
	extern void mp_stack_set_top(void*);
	mp_stack_set_top(&stack_top);
#endif
	lv_init();
	display=lv_display_create(TEST_WIDTH,TEST_HEIGHT);
	check(display!=NULL,"a software display is created");
	if(!display)return 1;
	lv_display_set_color_format(display,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_buffers(display,pixels,NULL,sizeof(pixels),
		LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(display,flush_display);
	screen=lv_display_get_screen_active(display);
	lv_obj_set_style_bg_color(screen,lv_color_black(),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	test_errors(screen);
	test_text_formats(screen);
	test_empty_text(screen);
	test_subject_display_growth(display,screen);
	test_subject_model(screen);
	test_limits(screen);
	test_subject_lifecycle(screen);
	test_bridge(display,screen);
	test_close_in_callback(screen);
	test_bridge_root_delete(screen);
	test_property_bridge(screen);
	test_package_rebuild_lifecycle(screen);
	test_headless_bridge();
#ifdef CONFIG_SCRIPT_MICROPYTHON
	test_engine_api(screen,&script_python,
		"import sys\nsys.call('ui.text', sys.call('ui.find', 'label'), 'py')",
		"py","MicroPython binds the same native UI API");
#endif
	test_engine_api(screen,&script_lua,
		"sys.call('ui.text', sys.call('ui.find', 'label'), 'lua');",
		"lua","Lua binds the same native UI API");
	test_engine_api(screen, &script_js,
		"sys.call('ui.text', sys.call('ui.find', 'label'), 'js');",
		"js", "JavaScript binds the same native UI API");
	test_m3_and_dynamic_ui(screen);
	test_framework(screen);
	test_framework_composites(screen);
	test_vlist_template(screen);
	test_vlist_keys(screen);
	test_font_sizes();
	test_template_errors(screen);
	test_framework_lua(screen);
	lv_display_delete(display);
	lv_deinit();
	printf("gui-xml-selftest: %u passed, %u failed\n",checks-failures,failures);
	return failures?1:0;
}
