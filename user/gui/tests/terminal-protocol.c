/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/terminal.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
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
}

int main(void){
	test_osc_titles();
	test_alternate_screens();
	test_dec_modes();
	if(failures){
		printf("Terminal protocol selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("Terminal protocol selftest: all checks passed\n");
	return 0;
}
