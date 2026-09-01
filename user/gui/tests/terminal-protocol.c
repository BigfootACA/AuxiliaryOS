/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/terminal.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static int terminal_test_glyph(
	const gui_font*font,uint32_t code,uint8_t*rows,size_t row_count
){
	static const uint8_t visible[7]={0x70,0x88,0x88,0xf8,0x88,0x88,0x88};
	(void)font;
	if(!rows||row_count<sizeof(visible)){errno=ENOSPC;return -1;}
	for(size_t index=0;index<sizeof(visible);index++)rows[index]=code==' '?0:visible[index];
	return 0;
}

static const gui_font terminal_test_font={
	.glyph_width=5,
	.glyph_height=7,
	.advance=6,
	.line_gap=2,
	.glyph=terminal_test_glyph,
};

typedef struct terminal_scrollback_log terminal_scrollback_log;
typedef struct terminal_response_log terminal_response_log;

struct terminal_scrollback_log{
	uint32_t codes[8];
	size_t count;
};

struct terminal_response_log{
	uint8_t data[128];
	size_t length;
	unsigned calls;
	int error;
};

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static bool color_equal(gui_color first,gui_color second){
	return first.red==second.red&&first.green==second.green&&
		first.blue==second.blue&&first.alpha==second.alpha;
}

static bool canvas_all_color(gui_canvas*canvas,gui_color expected){
	for(uint32_t y=0;y<canvas->height;y++)for(uint32_t x=0;x<canvas->width;x++){
		gui_color actual;
		if(gui_canvas_get_pixel(canvas,(int32_t)x,(int32_t)y,&actual)<0||
			!color_equal(actual,expected))return false;
	}
	return true;
}

static bool canvas_contains_color(gui_canvas*canvas,gui_color expected){
	for(uint32_t y=0;y<canvas->height;y++)for(uint32_t x=0;x<canvas->width;x++){
		gui_color actual;
		if(gui_canvas_get_pixel(canvas,(int32_t)x,(int32_t)y,&actual)==0&&
			color_equal(actual,expected))return true;
	}
	return false;
}

static uint32_t cell_code(const gui_terminal*terminal,size_t row){
	const gui_terminal_cell*cell=gui_terminal_cell_at(terminal,0,row);
	return cell?cell->code:0;
}

static bool row_equals(const gui_terminal*terminal,size_t row,const char*expected){
	for(size_t column=0;column<terminal->columns;column++){
		const gui_terminal_cell*cell=gui_terminal_cell_at(terminal,column,row);
		if(!cell||cell->code!=(uint8_t)expected[column])return false;
	}
	return true;
}

static bool mark_rows(gui_terminal*terminal){
	for(size_t row=0;row<terminal->rows;row++){
		char marker=(char)('A'+row);
		if(gui_terminal_set_cursor(terminal,0,row)<0||gui_terminal_feed(terminal,&marker,1)<0)
			return false;
	}
	return true;
}

static void record_scrollback(
	void*opaque,const gui_terminal*terminal,const gui_terminal_cell*row
){
	terminal_scrollback_log*log=opaque;
	(void)terminal;
	if(log->count<sizeof(log->codes)/sizeof(log->codes[0]))
		log->codes[log->count++]=row[0].code;
}

static int record_response(void*opaque,const void*data,size_t length){
	terminal_response_log*log=opaque;
	if(log->error){errno=log->error;return -1;}
	if(length>sizeof(log->data)-log->length){errno=ENOSPC;return -1;}
	memcpy(log->data+log->length,data,length);
	log->length+=length,log->calls++;
	return 0;
}

static void test_status_responses(void){
	static const char initial[]="\033[?1;2c\033[?1;2c\033[0n";
	static const char positions[]="\033[5;4R\033[3;4R\033[?3;4R";
	static gui_terminal_cell cells[48];
	terminal_response_log log={0};
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,cells,48,8,6)==0&&
		gui_terminal_feed(&terminal,"\033[c\033[5n",sizeof("\033[c\033[5n")-1)==0,
		"terminal queries are harmless before a response handler is installed");
	check(gui_terminal_set_response_handler(&terminal,record_response,&log)==0&&
		gui_terminal_feed(
			&terminal,"\033[c\033[0c\033[5n",sizeof("\033[c\033[0c\033[5n")-1
		)==0&&log.calls==3&&log.length==sizeof(initial)-1&&
		!memcmp(log.data,initial,sizeof(initial)-1),
		"primary device attributes and ready status use VT-compatible replies");
	log.length=log.calls=0;
	check(gui_terminal_set_cursor(&terminal,3,4)==0&&
		gui_terminal_feed(&terminal,"\033[6n",sizeof("\033[6n")-1)==0&&
		gui_terminal_feed(
			&terminal,"\033[2;5r\033[?6h\033[3;4H\033[6n\033[?6n",
			sizeof("\033[2;5r\033[?6h\033[3;4H\033[6n\033[?6n")-1
		)==0&&log.calls==3&&log.length==sizeof(positions)-1&&
		!memcmp(log.data,positions,sizeof(positions)-1),
		"standard and DEC cursor reports use one-based origin-relative positions");
	log.length=log.calls=0;
	check(gui_terminal_feed(&terminal,"\033c\033[5n",sizeof("\033c\033[5n")-1)==0&&
		log.calls==1&&!memcmp(log.data,"\033[0n",4),
		"terminal reset preserves the installed response handler");
	check(gui_terminal_set_response_handler(&terminal,NULL,NULL)==0&&
		gui_terminal_feed(&terminal,"\033[5n",sizeof("\033[5n")-1)==0&&log.calls==1,
		"removing the response handler suppresses later replies");
	log.error=ENOSPC;
	check(gui_terminal_set_response_handler(&terminal,record_response,&log)==0,
		"response failure fixture installs its handler");
	errno=0;
	check(gui_terminal_feed(&terminal,"\033[5nX",sizeof("\033[5nX")-1)==-1&&
		errno==ENOSPC&&gui_terminal_cell_at(&terminal,0,0)->code==' ',
		"response callback failures stop feed before subsequent output");
	log.error=0;
	check(gui_terminal_feed(&terminal,"X",1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code=='X',
		"the parser returns to text state after a failed response callback");
}

static void test_csi_intermediates(void){
	gui_terminal_cell cells[20];
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,cells,20,4,5)==0&&
		gui_terminal_feed(
			&terminal,
			"Q\033[31;1;4m\033[4h\033[2;4r\033[?1;5;6;1000;1004;1006;2004h\033[?7;25l\033=\033(0",
			sizeof("Q\033[31;1;4m\033[4h\033[2;4r\033[?1;5;6;1000;1004;1006;2004h\033[?7;25l\033=\033(0")-1
		)==0,"DECSTR fixture configures visible terminal state");
	check(gui_terminal_feed(&terminal,"\033[!",sizeof("\033[!")-1)==0&&
		terminal.csi_intermediate=='!'&&gui_terminal_feed(&terminal,"p",1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code=='Q'&&terminal.cursor_column==0&&
		terminal.cursor_row==0&&terminal.scroll_top==0&&terminal.scroll_bottom==terminal.rows&&
		!terminal.attributes&&color_equal(terminal.foreground,terminal.default_foreground)&&
		color_equal(terminal.background,terminal.default_background)&&
		!terminal.application_cursor_keys&&!terminal.application_keypad&&!terminal.reverse_video&&
		!terminal.origin_mode&&terminal.autowrap&&!terminal.insert_mode&&terminal.cursor_visible&&
		terminal.mouse_mode==GUI_TERMINAL_MOUSE_DISABLED&&!terminal.mouse_sgr&&
		!terminal.focus_reporting&&!terminal.bracketed_paste&&
		!terminal.g0_graphics&&!terminal.g1_graphics&&!terminal.use_g1,
		"streamed DECSTR performs a soft reset without clearing screen contents");
	check(gui_terminal_feed(&terminal,"\033[?1h\033[?!p",sizeof("\033[?1h\033[?!p")-1)==0&&
		terminal.application_cursor_keys,
		"private intermediate sequences are consumed without being mistaken for DECSTR");
	check(gui_terminal_feed(
		&terminal,"\033[>0cA\033[1:2mB",sizeof("\033[>0cA\033[1:2mB")-1
	)==0&&gui_terminal_cell_at(&terminal,0,0)->code=='A'&&
		gui_terminal_cell_at(&terminal,1,0)->code=='B'&&terminal.cursor_column==2,
		"unsupported CSI parameter forms are consumed through their final bytes");
	check(gui_terminal_feed(
		&terminal,
		"\033[1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1mC",
		sizeof("\033[1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1mC")-1
	)==0&&gui_terminal_cell_at(&terminal,2,0)->code=='C'&&terminal.cursor_column==3,
		"parameter-overflow CSI sequences do not leak their final bytes into text");
}

static void test_osc_titles(void){
	gui_terminal_cell cells[8];
	gui_terminal terminal;
	const char*title=NULL;
	static const char overflow[]=
		"\033]2;0123456789012345678901234567890123456789012345678901234567890123456789\a";
	check(gui_terminal_init(&terminal,cells,8,4,2)==0,"OSC fixture initializes");
	check(gui_terminal_feed(&terminal,"\033]2;Build",sizeof("\033]2;Build")-1)==0&&
		!gui_terminal_take_title(&terminal,&title),"unterminated OSC title remains pending");
	check(gui_terminal_feed(&terminal," console\033",sizeof(" console\033")-1)==0&&
		gui_terminal_feed(&terminal,"\\",1)==0&&gui_terminal_take_title(&terminal,&title)&&
		!strcmp(title,"Build console"),"OSC 2 accepts a streaming ST terminator");
	check(gui_terminal_feed(&terminal,"\033]0;Shell\a",sizeof("\033]0;Shell\a")-1)==0&&
		gui_terminal_take_title(&terminal,&title)&&!strcmp(title,"Shell"),
		"OSC 0 accepts a BEL terminator");
	check(gui_terminal_feed(&terminal,overflow,sizeof(overflow)-1)==0&&
		!gui_terminal_take_title(&terminal,&title)&&!strcmp(terminal.title,"Shell"),
		"oversized OSC titles are discarded without replacing retained state");
	check(gui_terminal_feed(&terminal,"\033]1;Ignored\a",sizeof("\033]1;Ignored\a")-1)==0&&
		!gui_terminal_take_title(&terminal,&title),"unsupported OSC selectors are ignored");
}

static void test_osc_palette(void){
	uint8_t pixels[6*9*4];
	gui_terminal_cell cells[8];
	gui_terminal_cell history;
	gui_terminal terminal;
	static gui_terminal view;
	gui_canvas canvas;
	const gui_terminal_cell*indexed,*direct,*extended;
	gui_color custom=GUI_COLOR(0x12,0x34,0x56,255);
	check(gui_terminal_init(&terminal,cells,8,8,1)==0&&
		gui_canvas_init(&canvas,pixels,sizeof(pixels),6,9,6*4,GUI_PIXEL_ARGB8888)==0,
		"OSC palette fixture initializes");
	check(gui_terminal_feed(
		&terminal,"\033[31mA\0337\033[38;2;205;49;49mB",
		sizeof("\033[31mA\0337\033[38;2;205;49;49mB")-1
	)==0,"indexed and direct-color comparison cells parse");
	indexed=gui_terminal_cell_at(&terminal,0,0),direct=gui_terminal_cell_at(&terminal,1,0);
	history=*indexed;
	check(indexed&&indexed->foreground_indexed&&indexed->foreground_index==1&&
		direct&&!direct->foreground_indexed&&color_equal(indexed->foreground,direct->foreground),
		"indexed and truecolor cells retain distinct color provenance");
	check(gui_terminal_feed(
		&terminal,"\033]4;1;rgb:12/34/56;2;#abc\033\\",
		sizeof("\033]4;1;rgb:12/34/56;2;#abc\033\\")-1
	)==0&&color_equal(terminal.palette[1],custom)&&
		color_equal(terminal.palette[2],GUI_COLOR(0xaa,0xbb,0xcc,255))&&
		color_equal(indexed->foreground,custom)&&
		color_equal(direct->foreground,GUI_COLOR(205,49,49,255)),
		"OSC 4 accepts rgb and hash specifications without recoloring matching truecolor cells");
	view=terminal,view.cells=&history,view.cell_count=1;
	view.columns=view.rows=1,view.row_origin=view.cursor_column=view.cursor_row=0;
	view.scroll_top=0,view.scroll_bottom=1,view.cursor_visible=false;
	memset(pixels,0,sizeof(pixels));
	check(gui_terminal_draw(&canvas,&view,&(gui_rect){0,0,6,9},&terminal_test_font)==0&&
		canvas_contains_color(&canvas,custom),
		"palette-aware rendering updates indexed scrollback copies without rewriting them");
	check(gui_terminal_feed(
		&terminal,"\0338\033[3GC\033[38;5;2mD",
		sizeof("\0338\033[3GC\033[38;5;2mD")-1
	)==0,"saved and extended SGR colors select programmed palette entries");
	extended=gui_terminal_cell_at(&terminal,3,0);
	check(color_equal(gui_terminal_cell_at(&terminal,2,0)->foreground,custom)&&
		extended&&extended->foreground_indexed&&extended->foreground_index==2&&
		color_equal(extended->foreground,GUI_COLOR(0xaa,0xbb,0xcc,255)),
		"new indexed cells resolve through the programmed palette");
	check(gui_terminal_feed(&terminal,"\033]104;1\a",sizeof("\033]104;1\a")-1)==0&&
		color_equal(indexed->foreground,GUI_COLOR(205,49,49,255))&&
		color_equal(extended->foreground,GUI_COLOR(0xaa,0xbb,0xcc,255)),
		"OSC 104 resets only the requested palette entries");
	check(gui_terminal_feed(&terminal,"\033]104\a",sizeof("\033]104\a")-1)==0&&
		color_equal(extended->foreground,GUI_COLOR(13,188,121,255)),
		"OSC 104 without parameters restores the complete default palette");
	check(gui_terminal_feed(
		&terminal,"\033]4;1;rgb:12/34/56\a\033[!p",
		sizeof("\033]4;1;rgb:12/34/56\a\033[!p")-1
	)==0&&color_equal(terminal.palette[1],custom)&&!terminal.foreground_indexed,
		"DECSTR preserves programmed colors while resetting the current SGR color");
	check(gui_terminal_feed(&terminal,"\033c",sizeof("\033c")-1)==0&&
		color_equal(terminal.palette[1],GUI_COLOR(205,49,49,255)),
		"RIS restores the default terminal palette");
}

static void test_alternate_screens(void){
	gui_terminal_cell primary[12],alternate[12];
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,primary,12,4,3)==0&&
		gui_terminal_set_alternate_buffer(&terminal,alternate,12)==0,
		"alternate-screen fixture uses caller-owned storage");
	check(gui_terminal_feed(&terminal,"P",1)==0&&
		gui_terminal_feed(&terminal,"\033[?47hA\033[?47l",sizeof("\033[?47hA\033[?47l")-1)==0&&
		!terminal.alternate_active&&gui_terminal_cell_at(&terminal,0,0)->code=='P',
		"DEC 47 preserves the primary screen");
	check(gui_terminal_feed(&terminal,"\033[?47h",sizeof("\033[?47h")-1)==0&&
		terminal.alternate_active&&gui_terminal_cell_at(&terminal,0,0)->code=='A',
		"DEC 47 preserves alternate-screen contents across switches");
	check(gui_terminal_feed(&terminal,"\033[?47l\033[?1047h",sizeof("\033[?47l\033[?1047h")-1)==0&&
		terminal.alternate_active&&gui_terminal_cell_at(&terminal,0,0)->code==' ',
		"DEC 1047 clears and homes the alternate screen on entry");
	check(gui_terminal_feed(&terminal,"X\033[?1047l\033[?1047h",sizeof("X\033[?1047l\033[?1047h")-1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code==' ',
		"DEC 1047 clears alternate contents when leaving and re-entering");
	check(gui_terminal_feed(&terminal,"\033[?1047l",sizeof("\033[?1047l")-1)==0&&!terminal.alternate_active&&
		gui_terminal_cell_at(&terminal,0,0)->code=='P',
		"DEC 1047 returns to the preserved primary screen");
	check(gui_terminal_set_cursor(&terminal,2,1)==0&&
		gui_terminal_feed(&terminal,"\033[?1049hZ\033[?1049l",sizeof("\033[?1049hZ\033[?1049l")-1)==0&&
		!terminal.alternate_active&&terminal.cursor_column==2&&terminal.cursor_row==1,
		"DEC 1049 saves the primary cursor and restores it after alternate use");
}

static void test_dec_modes(void){
	gui_terminal_cell cells[12],alternate[12];
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,cells,12,4,3)==0&&
		gui_terminal_set_alternate_buffer(&terminal,alternate,12)==0,
		"DEC-mode fixture initializes");
	check(gui_terminal_set_cursor(&terminal,3,2)==0&&
		gui_terminal_feed(&terminal,"\0337\033[1;1H\0338",sizeof("\0337\033[1;1H\0338")-1)==0&&
		terminal.cursor_column==3&&terminal.cursor_row==2,
		"DECSC and DECRC save and restore cursor state");
	check(gui_terminal_feed(&terminal,"\033[?1048h\033[1;1H\033[?1048l",sizeof("\033[?1048h\033[1;1H\033[?1048l")-1)==0&&
		terminal.cursor_column==3&&terminal.cursor_row==2,
		"DEC 1048 uses the DEC cursor save slot");
	check(gui_terminal_feed(&terminal,"\033[?1;6;7;25;1004;2004h",sizeof("\033[?1;6;7;25;1004;2004h")-1)==0&&
		terminal.application_cursor_keys&&terminal.origin_mode&&terminal.autowrap&&
		terminal.cursor_visible&&terminal.focus_reporting&&terminal.bracketed_paste,
		"a multi-parameter DEC set sequence applies every supported mode");
	check(gui_terminal_feed(&terminal,"\033[?1;6;7;25;1004;2004l",sizeof("\033[?1;6;7;25;1004;2004l")-1)==0&&
		!terminal.application_cursor_keys&&!terminal.origin_mode&&!terminal.autowrap&&
		!terminal.cursor_visible&&!terminal.focus_reporting&&!terminal.bracketed_paste,
		"a multi-parameter DEC reset sequence clears every supported mode");
	check(gui_terminal_feed(&terminal,"\033[?1000h\033[?1002h\033[?1000l",sizeof("\033[?1000h\033[?1002h\033[?1000l")-1)==0&&
		terminal.mouse_mode==GUI_TERMINAL_MOUSE_DRAG,
		"resetting an inactive mouse mode preserves the active higher-precedence mode");
	check(gui_terminal_feed(&terminal,"\033[?1006;9h",sizeof("\033[?1006;9h")-1)==0&&terminal.mouse_sgr&&
		terminal.mouse_mode==GUI_TERMINAL_MOUSE_X10&&
		gui_terminal_feed(&terminal,"\033[?9l",sizeof("\033[?9l")-1)==0&&
		terminal.mouse_mode==GUI_TERMINAL_MOUSE_DISABLED,
		"SGR formatting and X10 tracking are independently selectable");
	check(gui_terminal_feed(&terminal,"\033=",sizeof("\033=")-1)==0&&terminal.application_keypad&&
		gui_terminal_feed(&terminal,"\033>",sizeof("\033>")-1)==0&&!terminal.application_keypad,
		"DECKPAM and DECKPNM select application and numeric keypad modes");
	check(gui_terminal_feed(&terminal,"\033=\033c",sizeof("\033=\033c")-1)==0&&
		!terminal.application_keypad,"terminal reset restores numeric keypad mode");
}

static void test_scroll_regions(void){
	gui_terminal_cell cells[20];
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,cells,20,4,5)==0&&mark_rows(&terminal),
		"scroll-region fixture initializes with marked rows");
	check(gui_terminal_feed(&terminal,"\033[2;4r",sizeof("\033[2;4r")-1)==0&&
		terminal.scroll_top==1&&terminal.scroll_bottom==4&&
		terminal.cursor_column==0&&terminal.cursor_row==0,
		"DECSTBM installs an inclusive one-based region and homes the cursor");
	check(gui_terminal_set_cursor(&terminal,2,3)==0&&
		gui_terminal_feed(&terminal,"\033D",sizeof("\033D")-1)==0&&
		cell_code(&terminal,0)=='A'&&cell_code(&terminal,1)=='C'&&
		cell_code(&terminal,2)=='D'&&cell_code(&terminal,3)==' '&&
		cell_code(&terminal,4)=='E'&&terminal.cursor_column==2&&terminal.cursor_row==3&&
		!terminal.scroll_sequence,"IND scrolls only at the lower margin");
	check(gui_terminal_set_cursor(&terminal,2,1)==0&&
		gui_terminal_feed(&terminal,"\033M",sizeof("\033M")-1)==0&&
		cell_code(&terminal,0)=='A'&&cell_code(&terminal,1)==' '&&
		cell_code(&terminal,2)=='C'&&cell_code(&terminal,3)=='D'&&
		cell_code(&terminal,4)=='E'&&terminal.cursor_row==1,
		"RI scrolls only at the upper margin");
	check(gui_terminal_set_cursor(&terminal,3,3)==0&&
		gui_terminal_feed(&terminal,"\033E",sizeof("\033E")-1)==0&&
		cell_code(&terminal,1)=='C'&&cell_code(&terminal,2)=='D'&&
		cell_code(&terminal,3)==' '&&terminal.cursor_column==0&&terminal.cursor_row==3,
		"NEL combines carriage return with region-aware indexing");
	check(mark_rows(&terminal)&&
		gui_terminal_feed(&terminal,"\033[S",sizeof("\033[S")-1)==0&&
		cell_code(&terminal,0)=='A'&&cell_code(&terminal,1)=='C'&&
		cell_code(&terminal,2)=='D'&&cell_code(&terminal,3)==' '&&cell_code(&terminal,4)=='E'&&
		gui_terminal_feed(&terminal,"\033[T",sizeof("\033[T")-1)==0&&
		cell_code(&terminal,1)==' '&&cell_code(&terminal,2)=='C'&&cell_code(&terminal,3)=='D',
		"SU and SD operate on the configured scrolling region");
	check(gui_terminal_feed(&terminal,"\033[4;2r",sizeof("\033[4;2r")-1)==0&&
		terminal.scroll_top==1&&terminal.scroll_bottom==4,
		"an invalid DECSTBM range leaves the current margins unchanged");
	check(gui_terminal_feed(&terminal,"\033[?6h\033[1;2H",sizeof("\033[?6h\033[1;2H")-1)==0&&
		terminal.origin_mode&&terminal.cursor_column==1&&terminal.cursor_row==1&&
		gui_terminal_feed(&terminal,"\033[99;1H\033[99A",sizeof("\033[99;1H\033[99A")-1)==0&&
		terminal.cursor_row==1&&
		gui_terminal_feed(&terminal,"\033[99B\033[2d",sizeof("\033[99B\033[2d")-1)==0&&
		terminal.cursor_row==2,
		"DECOM addresses rows relative to and clamps movement within the margins");
	check(gui_terminal_feed(&terminal,"\033[?6l\033[r",sizeof("\033[?6l\033[r")-1)==0&&
		!terminal.origin_mode&&terminal.scroll_top==0&&terminal.scroll_bottom==5&&
		terminal.cursor_column==0&&terminal.cursor_row==0,
		"resetting DECOM and DECSTBM restores the full-screen origin");
	check(mark_rows(&terminal)&&
		gui_terminal_feed(&terminal,"\033[5S",sizeof("\033[5S")-1)==0&&
		terminal.scroll_sequence==5&&cell_code(&terminal,0)==' '&&cell_code(&terminal,4)==' ',
		"full-screen multi-line scrolling reports every displaced row");
}

static void test_scrollback_notifications(void){
	gui_terminal_cell cells[12];
	gui_terminal terminal;
	terminal_scrollback_log log={0};
	check(gui_terminal_init(&terminal,cells,12,4,3)==0&&mark_rows(&terminal)&&
		gui_terminal_set_scrollback_handler(&terminal,record_scrollback,&log)==0&&
		gui_terminal_feed(&terminal,"\033[2S",sizeof("\033[2S")-1)==0&&
		log.count==2&&log.codes[0]=='A'&&log.codes[1]=='B'&&
		terminal.scroll_sequence==2&&cell_code(&terminal,0)=='C',
		"full-screen scrolling reports each displaced row in logical order");
	check(gui_terminal_set_scrollback_handler(&terminal,NULL,NULL)==0&&
		gui_terminal_feed(&terminal,"\033[S",sizeof("\033[S")-1)==0&&log.count==2,
		"clearing the scrollback handler stops displaced-row notifications");
}

static void test_buffer_scroll_regions(void){
	gui_terminal_cell primary[20],alternate[20];
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,primary,20,4,5)==0&&
		gui_terminal_set_alternate_buffer(&terminal,alternate,20)==0&&
		gui_terminal_feed(&terminal,"\033[2;4r\033[?47h",sizeof("\033[2;4r\033[?47h")-1)==0&&
		terminal.scroll_top==0&&terminal.scroll_bottom==5,
		"the alternate screen starts with independent full-screen margins");
	check(gui_terminal_feed(&terminal,"\033[1;3r\033[?47l",sizeof("\033[1;3r\033[?47l")-1)==0&&
		terminal.scroll_top==1&&terminal.scroll_bottom==4&&
		gui_terminal_feed(&terminal,"\033[?47h",sizeof("\033[?47h")-1)==0&&
		terminal.scroll_top==0&&terminal.scroll_bottom==3,
		"primary and alternate screens restore their own scrolling regions");
}

static void test_editing_commands(void){
	gui_terminal_cell cells[40];
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,cells,40,8,5)==0&&
		gui_terminal_feed(&terminal,"ABCDE",5)==0&&gui_terminal_set_cursor(&terminal,2,0)==0&&
		gui_terminal_feed(&terminal,"\033[2@",sizeof("\033[2@")-1)==0&&
		row_equals(&terminal,0,"AB  CDE "),
		"ICH shifts the current row right and fills the insertion with blanks");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_feed(&terminal,"ABCDE",5)==0&&
		gui_terminal_set_cursor(&terminal,1,0)==0&&
		gui_terminal_feed(&terminal,"\033[2P",sizeof("\033[2P")-1)==0&&
		row_equals(&terminal,0,"ADE     "),
		"DCH shifts the remaining row left and blanks its tail");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_feed(&terminal,"ABCDE",5)==0&&
		gui_terminal_set_cursor(&terminal,1,0)==0&&
		gui_terminal_feed(&terminal,"\033[2X",sizeof("\033[2X")-1)==0&&
		row_equals(&terminal,0,"A  DE   "),
		"ECH blanks bounded cells without moving the surrounding text");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_feed(&terminal,"ABCD",4)==0&&
		gui_terminal_set_cursor(&terminal,1,0)==0&&
		gui_terminal_feed(&terminal,"\033[4hX\033[4lY",sizeof("\033[4hX\033[4lY")-1)==0&&
		!terminal.insert_mode&&row_equals(&terminal,0,"AXYCD   "),
		"ANSI insert mode shifts for inserted text and restores replacement mode");
	check(gui_terminal_reset(&terminal)==0&&mark_rows(&terminal)&&
		gui_terminal_feed(&terminal,"\033[2;4r\033[3;1H\033[L",sizeof("\033[2;4r\033[3;1H\033[L")-1)==0&&
		cell_code(&terminal,0)=='A'&&cell_code(&terminal,1)=='B'&&
		cell_code(&terminal,2)==' '&&cell_code(&terminal,3)=='C'&&cell_code(&terminal,4)=='E',
		"IL shifts only the cursor suffix of the scrolling region down");
	check(gui_terminal_reset(&terminal)==0&&mark_rows(&terminal)&&
		gui_terminal_feed(&terminal,"\033[2;4r\033[2;1H\033[M",sizeof("\033[2;4r\033[2;1H\033[M")-1)==0&&
		cell_code(&terminal,0)=='A'&&cell_code(&terminal,1)=='C'&&
		cell_code(&terminal,2)=='D'&&cell_code(&terminal,3)==' '&&cell_code(&terminal,4)=='E',
		"DL shifts only the cursor suffix of the scrolling region up");
	check(mark_rows(&terminal)&&gui_terminal_set_cursor(&terminal,0,0)==0&&
		gui_terminal_feed(&terminal,"\033[99L\033[99M",sizeof("\033[99L\033[99M")-1)==0&&
		cell_code(&terminal,0)=='A'&&cell_code(&terminal,1)=='B'&&
		cell_code(&terminal,2)=='C'&&cell_code(&terminal,3)=='D'&&cell_code(&terminal,4)=='E',
		"line editing outside the scrolling region has no effect");
}

static void test_delayed_autowrap(void){
	gui_terminal_cell primary[8],alternate[8];
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,primary,8,4,2)==0&&
		gui_terminal_set_alternate_buffer(&terminal,alternate,8)==0&&
		gui_terminal_feed(&terminal,"ABCD",4)==0&&
		row_equals(&terminal,0,"ABCD")&&terminal.cursor_column==3&&
		terminal.cursor_row==0&&terminal.wrap_pending&&!terminal.scroll_sequence,
		"filling the final column defers autowrap until another printable character");
	check(gui_terminal_feed(&terminal,"\rZ",2)==0&&row_equals(&terminal,0,"ZBCD")&&
		terminal.cursor_column==1&&terminal.cursor_row==0&&!terminal.wrap_pending,
		"carriage return cancels pending autowrap before replacement text");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_feed(&terminal,"ABCDE",5)==0&&
		row_equals(&terminal,0,"ABCD")&&row_equals(&terminal,1,"E   ")&&
		terminal.cursor_column==1&&terminal.cursor_row==1&&!terminal.wrap_pending,
		"the next printable character performs one delayed line wrap");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_set_cursor(&terminal,0,1)==0&&
		gui_terminal_feed(&terminal,"WXYZ",4)==0&&terminal.wrap_pending&&
		!terminal.scroll_sequence&&gui_terminal_feed(&terminal,"Q",1)==0&&
		terminal.scroll_sequence==1&&row_equals(&terminal,0,"WXYZ")&&
		row_equals(&terminal,1,"Q   "),
		"pending autowrap at the bottom scrolls only when the next character arrives");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_feed(&terminal,"ABCD\0337\r\0338E",10)==0&&
		row_equals(&terminal,0,"ABCD")&&row_equals(&terminal,1,"E   ")&&
		terminal.cursor_row==1,
		"DECSC and DECRC preserve pending autowrap with the saved cursor");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,"ABCD\033[?7lE",sizeof("ABCD\033[?7lE")-1)==0&&
		row_equals(&terminal,0,"ABCE")&&!terminal.autowrap&&!terminal.wrap_pending&&
		terminal.cursor_row==0,
		"disabling DECAWM cancels pending wrap and retains the final column");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_feed(&terminal,"ABCD",4)==0&&
		gui_terminal_feed(&terminal,"\033[?47h",sizeof("\033[?47h")-1)==0&&
		!terminal.wrap_pending&&terminal.primary_state.wrap_pending&&
		gui_terminal_feed(&terminal,"WXYZ\033[?47l",sizeof("WXYZ\033[?47l")-1)==0&&
		terminal.wrap_pending&&terminal.alternate_state.wrap_pending&&
		gui_terminal_feed(&terminal,"\033[?47h",sizeof("\033[?47h")-1)==0&&
		terminal.wrap_pending,
		"primary and alternate screens preserve independent pending-wrap state");
}

static void test_wide_characters(void){
	static const char mixed[]="A\xe4\xb8\xad" "B";
	static const char edge[]="ABCD\xe4\xb8\xad";
	static const char combining[]="A\xcc\x81" "B";
	gui_terminal_cell cells[18];
	gui_terminal terminal;
	const gui_terminal_cell*lead,*continuation;
	check(gui_terminal_init(&terminal,cells,18,6,3)==0&&
		gui_terminal_feed(&terminal,mixed,sizeof(mixed)-1)==0,
		"wide-character fixture accepts mixed UTF-8 output");
	lead=gui_terminal_cell_at(&terminal,1,0);
	continuation=gui_terminal_cell_at(&terminal,2,0);
	check(lead&&lead->code==0x4e2d&&!lead->continuation&&
		continuation&&continuation->continuation&&!continuation->code&&
		gui_terminal_cell_at(&terminal,3,0)->code=='B'&&terminal.cursor_column==4,
		"East Asian wide glyphs reserve a marked two-column cell pair");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,edge,sizeof(edge)-1)==0&&
		gui_terminal_cell_at(&terminal,4,0)->code==0x4e2d&&
		gui_terminal_cell_at(&terminal,5,0)->continuation&&terminal.cursor_column==5&&
		terminal.wrap_pending&&gui_terminal_feed(&terminal,"Z",1)==0&&
		gui_terminal_cell_at(&terminal,0,1)->code=='Z',
		"a wide glyph ending at the margin retains delayed autowrap semantics");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_set_cursor(&terminal,5,0)==0&&
		gui_terminal_feed(&terminal,"\xe4\xb8\xad",3)==0&&
		gui_terminal_cell_at(&terminal,0,1)->code==0x4e2d&&
		gui_terminal_cell_at(&terminal,1,1)->continuation&&terminal.cursor_column==2,
		"a wide glyph that cannot fit wraps atomically before being stored");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,"\xe4\xb8\xad" "X",4)==0&&
		gui_terminal_set_cursor(&terminal,0,0)==0&&
		gui_terminal_feed(&terminal,"\033[P",sizeof("\033[P")-1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code=='X'&&
		!gui_terminal_cell_at(&terminal,0,0)->continuation&&
		!gui_terminal_cell_at(&terminal,1,0)->continuation,
		"deleting a wide lead consumes its continuation without leaving an orphan");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,"\xe4\xb8\xad" "X",4)==0&&
		gui_terminal_set_cursor(&terminal,1,0)==0&&
		gui_terminal_feed(&terminal,"\033[@",sizeof("\033[@")-1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code==' '&&
		gui_terminal_cell_at(&terminal,1,0)->code==0x4e2d&&
		gui_terminal_cell_at(&terminal,2,0)->continuation&&
		gui_terminal_cell_at(&terminal,3,0)->code=='X',
		"inserting from a wide continuation aligns the edit to the complete glyph");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,"\xe4\xb8\xad" "X",4)==0&&
		gui_terminal_set_cursor(&terminal,1,0)==0&&
		gui_terminal_feed(&terminal,"\033[X",sizeof("\033[X")-1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code==' '&&
		gui_terminal_cell_at(&terminal,1,0)->code==' '&&
		gui_terminal_cell_at(&terminal,2,0)->code=='X',
		"erasing a wide continuation clears the complete glyph pair");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,combining,sizeof(combining)-1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code=='A'&&
		gui_terminal_cell_at(&terminal,0,0)->combining_count==1&&
		gui_terminal_cell_at(&terminal,0,0)->combining[0]==0x301&&
		gui_terminal_cell_at(&terminal,1,0)->code=='B'&&terminal.cursor_column==2,
		"zero-width combining input is retained without consuming a terminal column");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,"\xe4\xb8\xad\xcc\x81",5)==0&&
		gui_terminal_cell_at(&terminal,0,0)->combining_count==1&&
		gui_terminal_cell_at(&terminal,0,0)->combining[0]==0x301&&
		!gui_terminal_cell_at(&terminal,1,0)->combining_count&&terminal.cursor_column==2,
		"a combining mark attaches to a wide lead rather than its continuation");
	check(gui_terminal_init(&terminal,cells,18,1,1)==0&&
		gui_terminal_feed(&terminal,"\xe4\xb8\xad",3)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code==0xfffdU&&
		!gui_terminal_cell_at(&terminal,0,0)->continuation,
		"a terminal too narrow for a wide glyph stores a single-cell replacement");
}

static void test_combining_rendering(void){
	uint8_t pixels[6*9*4];
	gui_terminal_cell cells[1];
	gui_terminal terminal;
	gui_canvas canvas;
	gui_color pixel;
	memset(pixels,0,sizeof(pixels));
	check(gui_terminal_init(&terminal,cells,1,1,1)==0&&
		gui_canvas_init(&canvas,pixels,sizeof(pixels),6,9,6*4,GUI_PIXEL_ARGB8888)==0&&
		gui_terminal_feed(&terminal,"A\xcc\x81",3)==0,
		"combining-mark rendering fixture initializes");
	gui_terminal_set_cursor_visible(&terminal,false);
	check(gui_terminal_draw(
		&canvas,&terminal,&(gui_rect){0,0,6,9},&terminal_test_font
	)==0&&gui_canvas_get_pixel(&canvas,2,1,&pixel)==0&&
		color_equal(pixel,terminal.default_foreground),
		"a common combining mark is overlaid at the base glyph origin");
}

static void test_tab_stops(void){
	static gui_terminal_cell primary[40],alternate[40];
	gui_terminal terminal;
	const gui_terminal_cell*cell;
	check(gui_terminal_init(&terminal,primary,40,20,2)==0&&
		gui_terminal_set_alternate_buffer(&terminal,alternate,40)==0&&
		gui_terminal_feed(&terminal,"\033[1mA\tB",sizeof("\033[1mA\tB")-1)==0&&
		gui_terminal_cell_at(&terminal,8,0)->code=='B'&&terminal.cursor_column==9,
		"HT advances to the default eight-column stop without changing rows");
	cell=gui_terminal_cell_at(&terminal,4,0);
	check(cell&&cell->code==' '&&!cell->attributes,
		"HT does not materialize styled spaces in skipped cells");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_set_cursor(&terminal,5,0)==0&&
		gui_terminal_feed(&terminal,"\033H",sizeof("\033H")-1)==0&&
		gui_terminal_set_cursor(&terminal,0,0)==0&&gui_terminal_feed(&terminal,"\tX",2)==0&&
		gui_terminal_cell_at(&terminal,5,0)->code=='X',
		"HTS creates a custom stop used by horizontal tab");
	check(gui_terminal_set_cursor(&terminal,5,0)==0&&
		gui_terminal_feed(&terminal,"\033[g",sizeof("\033[g")-1)==0&&
		gui_terminal_set_cursor(&terminal,0,0)==0&&gui_terminal_feed(&terminal,"\tY",2)==0&&
		gui_terminal_cell_at(&terminal,8,0)->code=='Y',
		"TBC clears the stop at the current cursor column");
	check(gui_terminal_feed(&terminal,"\033[3g",sizeof("\033[3g")-1)==0&&
		gui_terminal_set_cursor(&terminal,0,0)==0&&gui_terminal_feed(&terminal,"\t",1)==0&&
		terminal.cursor_column==19,
		"TBC mode 3 clears all stops and tabs to the final column");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_set_cursor(&terminal,0,0)==0&&
		gui_terminal_feed(&terminal,"\033[2I",sizeof("\033[2I")-1)==0&&
		terminal.cursor_column==16&&gui_terminal_feed(&terminal,"\033[Z",sizeof("\033[Z")-1)==0&&
		terminal.cursor_column==8&&gui_terminal_feed(&terminal,"\033[2Z",sizeof("\033[2Z")-1)==0&&
		terminal.cursor_column==0,
		"CHT and CBT traverse multiple configured tab stops in both directions");
	check(gui_terminal_set_cursor(&terminal,5,0)==0&&
		gui_terminal_feed(&terminal,"\033H\033[?47h",sizeof("\033H\033[?47h")-1)==0&&
		gui_terminal_set_cursor(&terminal,0,0)==0&&gui_terminal_feed(&terminal,"\t",1)==0&&
		terminal.cursor_column==5,
		"primary and alternate screens share terminal-level tab stops");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_feed(&terminal,"\t",1)==0&&
		terminal.cursor_column==8,
		"terminal reset restores default tab stops");
}

static void test_repeated_graphics(void){
	gui_terminal_cell cells[12];
	gui_terminal terminal;
	static const char euro[]="\xe2\x82\xac\033[2b";
	check(gui_terminal_init(&terminal,cells,12,6,2)==0&&
		gui_terminal_feed(&terminal,"A\033[3b",sizeof("A\033[3b")-1)==0&&
		row_equals(&terminal,0,"AAAA  ")&&terminal.cursor_column==4&&
		gui_terminal_feed(&terminal,"\033[b",sizeof("\033[b")-1)==0&&
		row_equals(&terminal,0,"AAAAA ")&&terminal.cursor_column==5,
		"REP repeats the preceding graphic with explicit and default counts");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,euro,sizeof(euro)-1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code==0x20ac&&
		gui_terminal_cell_at(&terminal,1,0)->code==0x20ac&&
		gui_terminal_cell_at(&terminal,2,0)->code==0x20ac,
		"REP retains a complete preceding Unicode code point");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,"\033[3b",sizeof("\033[3b")-1)==0&&
		row_equals(&terminal,0,"      ")&&terminal.cursor_column==0,
		"REP without a preceding graphic leaves terminal contents unchanged");
}

static void test_sgr_attributes(void){
	gui_terminal_cell cells[4];
	gui_terminal terminal;
	const gui_terminal_cell*styled,*reset;
	uint16_t extended=GUI_TERMINAL_BOLD|GUI_TERMINAL_DIM|GUI_TERMINAL_ITALIC|
		GUI_TERMINAL_BLINK|GUI_TERMINAL_HIDDEN|GUI_TERMINAL_STRIKETHROUGH;
	check(gui_terminal_init(&terminal,cells,4,4,1)==0&&
		gui_terminal_feed(
			&terminal,"\033[1;2;3;5;8;9mA\033[22;23;25;28;29mB",
			sizeof("\033[1;2;3;5;8;9mA\033[22;23;25;28;29mB")-1
		)==0,
		"SGR accepts the complete xterm intensity, italic, blink, conceal, and strike set");
	styled=gui_terminal_cell_at(&terminal,0,0),reset=gui_terminal_cell_at(&terminal,1,0);
	check(styled&&(styled->attributes&extended)==extended&&reset&&!(reset->attributes&extended),
		"SGR 22, 23, 25, 28, and 29 independently clear extended attributes");
	check(gui_terminal_feed(&terminal,"\033[6mC",sizeof("\033[6mC")-1)==0&&
		(gui_terminal_cell_at(&terminal,2,0)->attributes&GUI_TERMINAL_BLINK),
		"rapid blink selects the same steady-visible blink presentation state");
}

static void test_sgr_rendering(void){
	uint8_t normal_pixels[6*9*4],styled_pixels[6*9*4];
	gui_terminal_cell cell;
	gui_terminal terminal;
	gui_canvas normal,styled;
	const gui_font*font=&terminal_test_font;
	gui_color dim=gui_theme_blend(GUI_COLOR_BLACK,GUI_COLOR(229,229,229,255),128);
	check(gui_terminal_init(&terminal,&cell,1,1,1)==0,
		"SGR rendering fixture initializes");
	gui_terminal_set_cursor_visible(&terminal,false);
	memset(normal_pixels,0,sizeof(normal_pixels)),memset(styled_pixels,0,sizeof(styled_pixels));
	check(gui_canvas_init(
		&normal,normal_pixels,sizeof(normal_pixels),6,9,6*4,GUI_PIXEL_ARGB8888
	)==0&&gui_canvas_init(
		&styled,styled_pixels,sizeof(styled_pixels),6,9,6*4,GUI_PIXEL_ARGB8888
	)==0,"SGR rendering canvases initialize");
	check(gui_terminal_feed(&terminal,"A",1)==0&&
		gui_terminal_draw(&normal,&terminal,&(gui_rect){0,0,6,9},font)==0&&
		gui_terminal_reset(&terminal)==0&&gui_terminal_feed(
			&terminal,"\033[3mA",sizeof("\033[3mA")-1
		)==0,
		"normal and italic glyph fixtures parse");
	gui_terminal_set_cursor_visible(&terminal,false);
	check(gui_terminal_draw(&styled,&terminal,&(gui_rect){0,0,6,9},font)==0&&
		memcmp(normal_pixels,styled_pixels,sizeof(normal_pixels)),
		"italic rendering shears the terminal glyph bitmap");
	memset(styled_pixels,0,sizeof(styled_pixels));
	check(gui_terminal_reset(&terminal)==0,
		"dim rendering resets terminal state");
	gui_terminal_set_cursor_visible(&terminal,false);
	check(gui_terminal_feed(&terminal,"\033[2mA",sizeof("\033[2mA")-1)==0&&
		gui_terminal_draw(&styled,&terminal,&(gui_rect){0,0,6,9},font)==0&&
		canvas_contains_color(&styled,dim),"dim rendering blends glyphs toward the cell background");
	memset(styled_pixels,0xff,sizeof(styled_pixels));
	check(gui_terminal_reset(&terminal)==0,
		"conceal rendering resets terminal state");
	gui_terminal_set_cursor_visible(&terminal,false);
	check(gui_terminal_feed(&terminal,"\033[8mA",sizeof("\033[8mA")-1)==0&&
		gui_terminal_draw(&styled,&terminal,&(gui_rect){0,0,6,9},font)==0&&
		canvas_all_color(&styled,GUI_COLOR_BLACK),"conceal rendering suppresses glyphs and decorations");
	memset(styled_pixels,0,sizeof(styled_pixels));
	check(gui_terminal_reset(&terminal)==0,
		"strikethrough rendering resets terminal state");
	gui_terminal_set_cursor_visible(&terminal,false);
	check(gui_terminal_feed(&terminal,"\033[9m ",sizeof("\033[9m ")-1)==0&&
		gui_terminal_draw(&styled,&terminal,&(gui_rect){0,0,6,9},font)==0&&
		canvas_contains_color(&styled,GUI_COLOR(229,229,229,255)),
		"strikethrough rendering draws a visible mid-cell rule even for spaces");
}

static void test_special_graphics(void){
	gui_terminal_cell cells[8];
	gui_terminal terminal;
	check(gui_terminal_init(&terminal,cells,8,8,1)==0&&
		gui_terminal_feed(&terminal,"\033(0lqk\033(Bx",sizeof("\033(0lqk\033(Bx")-1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code==0x250c&&
		gui_terminal_cell_at(&terminal,1,0)->code==0x2500&&
		gui_terminal_cell_at(&terminal,2,0)->code==0x2510&&
		gui_terminal_cell_at(&terminal,3,0)->code=='x',
		"G0 DEC special graphics map line-drawing bytes and return to ASCII");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,"\033)0\016x\017x",sizeof("\033)0\016x\017x")-1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code==0x2502&&
		gui_terminal_cell_at(&terminal,1,0)->code=='x'&&!terminal.use_g1,
		"SO and SI select designated G1 and G0 character sets");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(&terminal,"\033(",sizeof("\033(")-1)==0&&
		gui_terminal_feed(&terminal,"0q",2)==0&&gui_terminal_cell_at(&terminal,0,0)->code==0x2500,
		"streamed character-set designation retains parser state between feeds");
	check(gui_terminal_reset(&terminal)==0&&
		gui_terminal_feed(
			&terminal,"\033(0\0337\033(B\0338q",sizeof("\033(0\0337\033(B\0338q")-1
		)==0&&gui_terminal_cell_at(&terminal,0,0)->code==0x2500,
		"DECSC and DECRC preserve designated and selected character sets");
	check(gui_terminal_reset(&terminal)==0&&gui_terminal_feed(&terminal,"q",1)==0&&
		gui_terminal_cell_at(&terminal,0,0)->code=='q',
		"terminal reset restores the default ASCII character set");
}

static void test_special_graphics_rendering(void){
	uint8_t pixels[18*9*4];
	gui_terminal_cell cells[3];
	gui_terminal terminal;
	gui_canvas canvas;
	gui_color foreground=GUI_COLOR(229,229,229,255),pixel;
	memset(pixels,0,sizeof(pixels));
	check(gui_terminal_init(&terminal,cells,3,3,1)==0&&
		gui_canvas_init(&canvas,pixels,sizeof(pixels),18,9,18*4,GUI_PIXEL_ARGB8888)==0&&
		gui_terminal_feed(&terminal,"\033(0lqk",sizeof("\033(0lqk")-1)==0,
		"DEC line-rendering fixture initializes");
	gui_terminal_set_cursor_visible(&terminal,false);
	check(gui_terminal_draw(
		&canvas,&terminal,&(gui_rect){0,0,18,9},&terminal_test_font
	)==0,"DEC line-drawing cells render successfully");
	check(gui_canvas_get_pixel(&canvas,5,4,&pixel)==0&&color_equal(pixel,foreground)&&
		gui_canvas_get_pixel(&canvas,6,4,&pixel)==0&&color_equal(pixel,foreground)&&
		gui_canvas_get_pixel(&canvas,11,4,&pixel)==0&&color_equal(pixel,foreground)&&
		gui_canvas_get_pixel(&canvas,12,4,&pixel)==0&&color_equal(pixel,foreground),
		"adjacent DEC horizontal line cells join without advance gaps");
	check(gui_canvas_get_pixel(&canvas,3,8,&pixel)==0&&color_equal(pixel,foreground)&&
		gui_canvas_get_pixel(&canvas,15,8,&pixel)==0&&color_equal(pixel,foreground)&&
		gui_canvas_get_pixel(&canvas,0,0,&pixel)==0&&color_equal(pixel,GUI_COLOR_BLACK),
		"DEC corners extend vertically while preserving untouched backgrounds");
}

static void test_reverse_video(void){
	uint8_t pixels[6*9*4];
	gui_terminal_cell cells[1];
	gui_terminal terminal;
	gui_canvas canvas;
	gui_color pixel;
	memset(pixels,0,sizeof(pixels));
	check(gui_terminal_init(&terminal,cells,1,1,1)==0&&
		gui_canvas_init(&canvas,pixels,sizeof(pixels),6,9,6*4,GUI_PIXEL_ARGB8888)==0,
		"reverse-video rendering fixture initializes");
	gui_terminal_set_cursor_visible(&terminal,false);
	check(gui_terminal_take_damage(&terminal,NULL,NULL)&&
		gui_terminal_feed(&terminal,"\033[?5h",sizeof("\033[?5h")-1)==0&&
		terminal.reverse_video&&gui_terminal_take_damage(&terminal,NULL,NULL)&&
		gui_terminal_draw(&canvas,&terminal,&(gui_rect){0,0,6,9},&terminal_test_font)==0&&
		gui_canvas_get_pixel(&canvas,5,8,&pixel)==0&&color_equal(pixel,terminal.default_foreground),
		"DECSCNM reverses existing cell and frame colors and damages the screen");
	check(gui_terminal_feed(&terminal,"\033[7m ",sizeof("\033[7m ")-1)==0&&
		gui_terminal_set_cursor(&terminal,0,0)==0&&
		gui_terminal_draw(&canvas,&terminal,&(gui_rect){0,0,6,9},&terminal_test_font)==0&&
		gui_canvas_get_pixel(&canvas,5,8,&pixel)==0&&color_equal(pixel,terminal.default_background),
		"cell inverse and global reverse video cancel rather than swapping twice");
	gui_terminal_set_cursor_visible(&terminal,true);
	check(gui_terminal_draw(&canvas,&terminal,&(gui_rect){0,0,6,9},&terminal_test_font)==0&&
		gui_canvas_get_pixel(&canvas,5,8,&pixel)==0&&color_equal(pixel,terminal.default_foreground),
		"the cursor remains visible by reversing an already inverted cell");
	check(gui_terminal_feed(&terminal,"\033[?5l",sizeof("\033[?5l")-1)==0&&
		!terminal.reverse_video,"resetting DECSCNM restores normal screen colors");
}

int main(void){
	test_status_responses();
	test_csi_intermediates();
	test_osc_titles();
	test_osc_palette();
	test_alternate_screens();
	test_dec_modes();
	test_scroll_regions();
	test_scrollback_notifications();
	test_buffer_scroll_regions();
	test_editing_commands();
	test_delayed_autowrap();
	test_wide_characters();
	test_tab_stops();
	test_repeated_graphics();
	test_sgr_attributes();
	test_sgr_rendering();
	test_special_graphics();
	test_special_graphics_rendering();
	test_combining_rendering();
	test_reverse_video();
	if(failures){
		printf("Terminal protocol selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("Terminal protocol selftest: all checks passed\n");
	return 0;
}
