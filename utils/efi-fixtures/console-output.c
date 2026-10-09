/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-contract.h"

static bool cursor(uintn_t column,uintn_t row){
	efi_simple_text_output_mode*mode=console_probe.mode;
	return console_valid(mode->cursor_col==(int32_t)column&&mode->cursor_row==(int32_t)row,L"TextOut cursor tracking differs from UEFI");
}

static bool validation(void){
	console_probe.phase=L"TextOut validates This, output pointers, modes, attributes and cursor bounds";
	efi_simple_text_output_protocol*out=console_probe.output;
	uintn_t columns=0,rows=0;
	if(!console_status(out->query_mode(NULL,0,&columns,&rows),EFI_INVALID_PARAMETER)||
		!console_status(out->query_mode((void*)1,0,&columns,&rows),EFI_INVALID_PARAMETER)||
		!console_status(out->query_mode((void*)console_probe.input,0,&columns,&rows),EFI_INVALID_PARAMETER)||
		!console_status(out->query_mode(out,0,NULL,&rows),EFI_INVALID_PARAMETER)||
		!console_status(out->query_mode(out,0,&columns,(void*)1),EFI_INVALID_PARAMETER)||
		!console_status(out->output_string(out,NULL),EFI_INVALID_PARAMETER)||
		!console_status(out->output_string(out,(void*)1),EFI_INVALID_PARAMETER)||
		!console_status(out->test_string(out,(void*)1),EFI_INVALID_PARAMETER)||
		!console_status(out->query_mode(out,UINTN_MAX,&columns,&rows),EFI_UNSUPPORTED)||
		!console_status(out->set_mode(out,UINTN_MAX),EFI_UNSUPPORTED)||
		!console_status(out->set_attribute(out,UINTN_MAX),EFI_UNSUPPORTED)||
		!console_status(out->set_cursor_position(out,console_probe.columns,0),EFI_UNSUPPORTED)||
		!console_status(out->set_cursor_position(out,0,console_probe.rows),EFI_UNSUPPORTED))return false;
	return true;
}

static bool rendering(void){
	console_probe.phase=L"TextOut Reset, mode, colors, visibility, BS/CR/LF/TAB and wrap semantics";
	efi_simple_text_output_protocol*out=console_probe.output;
	if(!console_status(out->reset(out,false),EFI_SUCCESS)||!console_status(out->set_mode(out,0),EFI_SUCCESS)||!cursor(0,0))return false;
	if(!console_valid(console_probe.mode->mode==0&&console_probe.mode->attribute.num==EFI_LIGHTGRAY,L"Reset did not restore default text attributes"))
		return false;
	uintn_t attribute=EFI_TEXT_ATTR(EFI_YELLOW,EFI_BLUE);
	if(!console_status(out->set_attribute(out,attribute),EFI_SUCCESS)||
		!console_valid(console_probe.mode->attribute.num==(int32_t)attribute,L"SetAttribute did not update output mode"))return false;
	if(!console_status(out->enable_cursor(out,false),EFI_SUCCESS)||!console_valid(!console_probe.mode->cursor_visible,L"cursor remained visible")||
		!console_status(out->enable_cursor(out,true),EFI_SUCCESS)||!console_valid(console_probe.mode->cursor_visible,L"cursor remained hidden"))return false;
	if(!console_status(out->set_cursor_position(out,2,1),EFI_SUCCESS)||
		!console_status(out->output_string(out,L"Q\bR"),EFI_SUCCESS)||!cursor(3,1))return false;
	if(!console_status(out->output_string(out,L"\r"),EFI_SUCCESS)||!cursor(0,1)||
		!console_status(out->output_string(out,L"\b"),EFI_SUCCESS)||!cursor(0,1))return false;
	if(!console_status(out->set_cursor_position(out,5,1),EFI_SUCCESS)||
		!console_status(out->output_string(out,L"\n"),EFI_SUCCESS)||!cursor(5,2)||
		!console_status(out->output_string(out,L"\t"),EFI_SUCCESS)||!cursor(6,2))return false;
	uintn_t columns=console_probe.columns,rows=console_probe.rows;
	if(!console_status(out->set_cursor_position(out,columns-1,rows-2),EFI_SUCCESS)||
		!console_status(out->output_string(out,L"xY"),EFI_SUCCESS)||!cursor(1,rows-1))return false;
	if(!console_status(out->set_cursor_position(out,columns-1,rows-1),EFI_SUCCESS)||
		!console_status(out->output_string(out,L"x"),EFI_SUCCESS)||!cursor(0,rows-1))return false;
	if(!console_status(out->clear_screen(out),EFI_SUCCESS)||!cursor(0,0)||
		!console_valid(console_probe.mode->attribute.num==(int32_t)attribute,L"ClearScreen changed the selected attribute"))return false;
	char16 invalid[]={0xD800,0},mixed[]={L'A',0xD800,L'B',0};
	if(!console_status(out->test_string(out,L"\u2500\u2502\u2191"),EFI_SUCCESS)||
		!console_status(out->test_string(out,invalid),EFI_UNSUPPORTED)||
		!console_status(out->output_string(out,mixed),EFI_WARN_UNKNOWN_GLYPH)||!cursor(2,0))return false;
	return true;
}

static bool public_mode_patch(void){
	console_probe.phase=L"writable protocol tables and Mode mirror are not trusted private state";
	efi_simple_text_output_protocol*out=console_probe.output;
	if(!console_status(out->clear_screen(out),EFI_SUCCESS))return false;
	efi_simple_text_output_mode*mode=console_probe.mode;
	int32_t max_mode=mode->max_mode,attribute=mode->attribute.num;
	mode->max_mode=INT32_MAX;
	mode->mode=INT32_MAX;
	mode->cursor_col=INT32_MAX;
	mode->cursor_row=INT32_MAX;
	mode->attribute.num=INT32_MAX;
	out->mode=(void*)1;
	uintn_t columns=0,rows=0;
	efi_status queried=out->query_mode(out,0,&columns,&rows);
	efi_status rendered=out->output_string(out,L"Z");
	out->mode=mode;
	if(!console_status(queried,EFI_SUCCESS)||!console_status(rendered,EFI_SUCCESS)||
		!console_valid(columns==console_probe.columns&&rows==console_probe.rows,L"QueryMode trusted a patched user mode mirror"))return false;
	if(!console_status(out->output_string(out,L"Q"),EFI_SUCCESS)||!cursor(2,0)||
		!console_valid(mode->mode==0&&mode->max_mode==max_mode&&mode->attribute.num==attribute,L"OutputString trusted patched mode/cursor/color fields"))
		return false;
	efi_simple_text_output_protocol*original=console_probe.system->con_stdout;
	console_probe.system->con_stdout=(void*)1;
	queried=out->query_mode(out,0,&columns,&rows);
	console_probe.system->con_stdout=original;
	if(!console_status(queried,EFI_SUCCESS))return false;
	efi_simple_text_input_protocol*input=console_probe.system->con_stdin;
	console_probe.system->con_stdin=(void*)1;
	efi_input_key key={0};
	efi_status read=console_probe.input->read_key_stroke(console_probe.input,&key);
	console_probe.system->con_stdin=input;
	if(!console_status(read,EFI_NOT_READY)||!console_status(out->reset(out,true),EFI_SUCCESS))return false;
	return true;
}

bool console_output_tests(void){
	efi_simple_text_output_protocol*out=console_probe.output;
	console_probe.mode=out->mode;
	if(!console_valid(console_probe.mode&&console_probe.mode->max_mode>=1,L"TextOut mode mirror is absent"))return false;
	if(!console_status(out->query_mode(out,0,&console_probe.columns,&console_probe.rows),EFI_SUCCESS))return false;
	if(!console_valid(console_probe.columns>=80&&console_probe.rows>=25,L"console mode is smaller than UEFI's mandatory 80x25 minimum"))return false;
	return validation()&&rendering()&&public_mode_patch();
}
