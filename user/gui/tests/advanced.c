/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/gui.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;
static uint8_t advanced_pixels[128*64*4];

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool color_equal(gui_color first,gui_color second){
	return first.red==second.red&&first.green==second.green&&
		first.blue==second.blue&&first.alpha==second.alpha;
}

static void test_text_edit(void){
	char buffer[32]="A\xe2\x82\xac bc";
	char selected[8];
	gui_text_edit edit;
	size_t length,start,end;
	check(gui_text_edit_init(&edit,buffer,sizeof(buffer),7)==0,
		"text editor accepts valid UTF-8 storage");
	check(gui_text_edit_move_cursor(&edit,GUI_TEXT_MOVE_PREVIOUS,false)==1&&edit.cursor==6,
		"character movement follows UTF-8 scalar boundaries");
	check(gui_text_edit_move_cursor(&edit,GUI_TEXT_MOVE_PREVIOUS_WORD,false)==1&&edit.cursor==5,
		"word movement reaches the start of the previous word");
	check(gui_text_edit_set_selection(&edit,1,4)==0&&
		gui_text_edit_copy_selection(&edit,selected,sizeof(selected),&length)==0&&
		length==3&&!memcmp(selected,"\xe2\x82\xac",3),
		"selection export preserves a complete multibyte scalar");
	check(gui_text_edit_insert(&edit,"Z",1)==1&&edit.length==5&&!memcmp(edit.text,"AZ bc",5),
		"insertion replaces the selected UTF-8 range");
	check(gui_text_edit_apply_command(&edit,GUI_TEXT_COMMAND_SELECT_ALL)==1&&
		gui_text_edit_selection(&edit,&start,&end)==0&&start==0&&end==5,
		"select-all covers the complete buffer");
	check(gui_text_edit_apply_command(&edit,GUI_TEXT_COMMAND_DELETE)==1&&
		edit.length==0&&edit.cursor==0,"delete removes an active selection");
	check(gui_text_edit_set_text(&edit,"one\ntwo",7)==0&&
		gui_text_edit_move_cursor(&edit,GUI_TEXT_MOVE_LINE_START,false)==1&&edit.cursor==4&&
		gui_text_edit_move_cursor(&edit,GUI_TEXT_MOVE_LINE_END,false)==1&&edit.cursor==7,
		"line commands respect newline boundaries");
	errno=0;
	check(gui_text_edit_set_text(&edit,"\xc0\x80",2)<0&&errno==EILSEQ&&
		edit.length==7&&!memcmp(edit.text,"one\ntwo",7),
		"invalid UTF-8 is rejected without changing the edit buffer");
	check(gui_text_edit_set_text(&edit,"A\xe2\x82\xac",4)==0,
		"text editor restores multibyte test content");
	errno=0;
	check(gui_text_edit_set_selection(&edit,2,4)<0&&errno==EINVAL,
		"selection endpoints cannot split a UTF-8 scalar");
}

static int scroll_draw(
	gui_canvas*canvas,const gui_rect*viewport,
	uint64_t offset_x,uint64_t offset_y,void*opaque
){
	gui_rect fill=*viewport;
	unsigned*called=opaque;
	(*called)++;
	fill.x-=(int32_t)(offset_x%4),fill.y-=(int32_t)(offset_y%4);
	return gui_canvas_fill_rect(canvas,&fill,GUI_COLOR_WHITE);
}

static void test_scroll(void){
	gui_canvas canvas;
	gui_scroll_view view;
	gui_scroll_rect reveal={10,450,20,20};
	gui_rect track={20,2,6,100},thumb,clip={0,0,16,16};
	unsigned called=0;
	gui_scroll_init(&view);
	check(gui_scroll_set_extents(&view,1000,5000,100,100)==0&&
		gui_scroll_to(&view,UINT64_MAX,UINT64_MAX)==0&&
		view.offset_x==900&&view.offset_y==4900,
		"scroll offsets clamp to 64-bit content extents");
	check(gui_scroll_reveal(&view,&reveal)==0&&view.offset_x==10&&view.offset_y==450,
		"reveal brings an offscreen rectangle into the viewport");
	check(gui_scrollbar_thumb(&view,GUI_SCROLL_VERTICAL,&track,10,&thumb)==0&&
		thumb.height==10&&thumb.y>track.y,
		"scrollbar thumb enforces its minimum size and maps position");
	check(gui_scrollbar_drag(&view,GUI_SCROLL_VERTICAL,&track,thumb.height,
		track.y+(int32_t)track.height,0)==0&&view.offset_y==4900,
		"scrollbar drag reaches the final content offset");
	memset(advanced_pixels,0,sizeof(advanced_pixels));
	gui_canvas_init(&canvas,advanced_pixels,sizeof(advanced_pixels),32,32,32*4,GUI_PIXEL_ARGB8888);
	gui_canvas_set_clip(&canvas,&clip);
	check(gui_scroll_view_draw(&canvas,&view,&(gui_rect){4,4,24,24},scroll_draw,&called)==0&&called==1,
		"scroll view invokes its renderer under a clipped viewport");
	gui_canvas_get_clip(&canvas,&track);
	check(track.x==clip.x&&track.y==clip.y&&track.width==clip.width&&track.height==clip.height,
		"scroll view restores the caller clip");
}

static unsigned activations;

static void list_activated(
	gui_list*list,size_t index,const gui_list_item*item,void*opaque
){
	(void)list;
	(void)index;
	(void)item;
	(*(unsigned*)opaque)++;
}

static void test_list(void){
	static const gui_list_item items[]={
		{.label="Alpha",.label_length=5},
		{.label="Unavailable",.label_length=11,.flags=GUI_LIST_ITEM_DISABLED},
		{.flags=GUI_LIST_ITEM_SEPARATOR},
		{.label="Beta",.label_length=4,.detail="Ctrl+B",.detail_length=6,.flags=GUI_LIST_ITEM_CHECKED},
		{.label="Gamma",.label_length=5},
	};
	gui_canvas canvas;
	gui_theme theme;
	gui_list list;
	size_t index=GUI_LIST_NO_INDEX;
	check(gui_list_init(&list,items,sizeof(items)/sizeof(items[0]),20)==0&&
		gui_list_set_viewport(&list,128,40)==0,"list model initializes caller-owned items");
	check(gui_list_move_selection(&list,GUI_LIST_MOVE_FIRST)==1&&list.selected==0&&
		gui_list_move_selection(&list,GUI_LIST_MOVE_NEXT)==1&&list.selected==3,
		"list navigation skips disabled items and separators");
	list.action=list_activated,list.opaque=&activations;
	check(gui_list_activate(&list,list.selected)==1&&activations==1,
		"list activation reports the selected menu item");
	check(gui_list_index_at(&list,&(gui_rect){0,0,128,40},(gui_point){4,1},&index)==1&&
		index==2,"list hit testing accounts for its scroll offset");
	gui_theme_default(&theme);
	memset(advanced_pixels,0,sizeof(advanced_pixels));
	gui_canvas_init(&canvas,advanced_pixels,sizeof(advanced_pixels),128,64,128*4,GUI_PIXEL_ARGB8888);
	check(gui_list_draw(&canvas,&list,&(gui_rect){0,0,128,64},gui_font_builtin(),&theme)==0&&
		canvas.damage_valid,"list renderer damages its visible rows");
}

static void test_terminal(void){
	gui_terminal_cell cells[12];
	gui_terminal terminal;
	gui_canvas canvas;
	const gui_terminal_cell*cell;
	size_t first,count;
	check(gui_terminal_init(&terminal,cells,sizeof(cells)/sizeof(cells[0]),4,3)==0,
		"terminal initializes fixed caller-owned cell storage");
	check(gui_terminal_feed(&terminal,"A\xe2",2)==0&&
		gui_terminal_feed(&terminal,"\x82\xac",2)==0,
		"terminal accepts UTF-8 split across input blocks");
	cell=gui_terminal_cell_at(&terminal,1,0);
	check(cell&&cell->code==0x20ac,"terminal stores decoded Unicode scalars");
	{
		static const char sgr[]="\033[31;4mR\033[0m";
		check(gui_terminal_feed(&terminal,sgr,sizeof(sgr)-1)==0,
		"terminal parses bounded ANSI SGR sequences");
	}
	cell=gui_terminal_cell_at(&terminal,2,0);
	check(cell&&color_equal(cell->foreground,GUI_COLOR(205,49,49,255))&&
		(cell->attributes&GUI_TERMINAL_UNDERLINE),"terminal cells retain SGR colors and attributes");
	gui_terminal_reset(&terminal);
	check(gui_terminal_feed(&terminal,"1111222233334",13)==0,
		"terminal fills and scrolls its bounded ring");
	cell=gui_terminal_cell_at(&terminal,0,0);
	check(cell&&cell->code=='2'&&gui_terminal_cell_at(&terminal,0,1)->code=='3'&&
		gui_terminal_cell_at(&terminal,0,2)->code=='4',
		"terminal ring exposes rows in logical scroll order");
	{
		static const char csi[]="\033[1;2H\033[94mX";
		check(gui_terminal_feed(&terminal,csi,sizeof(csi)-1)==0&&
		gui_terminal_cell_at(&terminal,1,0)->code=='X',
		"terminal CSI cursor positioning addresses visible cells");
	}
	check(gui_terminal_take_damage(&terminal,&first,&count)&&first==0&&count==3,
		"terminal coalesces dirty logical rows");
	memset(advanced_pixels,0,sizeof(advanced_pixels));
	gui_canvas_init(&canvas,advanced_pixels,sizeof(advanced_pixels),32,27,32*4,GUI_PIXEL_ARGB8888);
	check(gui_terminal_draw(&canvas,&terminal,&(gui_rect){0,0,32,27},gui_font_builtin())==0&&
		canvas.damage_valid,"terminal renderer draws a clipped cell grid");
}

unsigned gui_advanced_selftest(void){
	test_text_edit();
	test_scroll();
	test_list();
	test_terminal();
	return failures;
}
