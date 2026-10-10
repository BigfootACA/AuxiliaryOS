/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"keyboard-map.h"
#include<string.h>

typedef struct keyboard_character{
	unsigned code;
	char16 normal;
	char16 shifted;
}keyboard_character;

typedef struct keyboard_scan{
	unsigned code;
	uint16_t scan;
}keyboard_scan;

static const keyboard_character characters[]={
	{KEY_1,L'1',L'!'},{KBD_KEY_2,L'2',L'@'},{KBD_KEY_3,L'3',L'#'},{KBD_KEY_4,L'4',L'$'},
	{KBD_KEY_5,L'5',L'%'},{KBD_KEY_6,L'6',L'^'},{KBD_KEY_7,L'7',L'&'},{KBD_KEY_8,L'8',L'*'},
	{KBD_KEY_9,L'9',L'('},{KBD_KEY_0,L'0',L')'},{KBD_KEY_MINUS,L'-',L'_'},{KBD_KEY_EQUAL,L'=',L'+'},
	{KBD_KEY_Q,L'q',L'Q'},{KBD_KEY_W,L'w',L'W'},{KBD_KEY_E,L'e',L'E'},{KBD_KEY_R,L'r',L'R'},
	{KBD_KEY_T,L't',L'T'},{KBD_KEY_Y,L'y',L'Y'},{KBD_KEY_U,L'u',L'U'},{KBD_KEY_I,L'i',L'I'},
	{KBD_KEY_O,L'o',L'O'},{KBD_KEY_P,L'p',L'P'},{KBD_KEY_LEFT_BRACE,L'[',L'{'},{KBD_KEY_RIGHT_BRACE,L']',L'}'},
	{KEY_A,L'a',L'A'},{KBD_KEY_S,L's',L'S'},{KBD_KEY_D,L'd',L'D'},{KBD_KEY_F,L'f',L'F'},
	{KBD_KEY_G,L'g',L'G'},{KBD_KEY_H,L'h',L'H'},{KBD_KEY_J,L'j',L'J'},{KBD_KEY_K,L'k',L'K'},
	{KBD_KEY_L,L'l',L'L'},{KBD_KEY_SEMICOLON,L';',L':'},{KBD_KEY_APOSTROPHE,L'\'',L'"'},
	{KBD_KEY_GRAVE,L'`',L'~'},{KBD_KEY_BACKSLASH,L'\\',L'|'},{KBD_KEY_Z,L'z',L'Z'},
	{KBD_KEY_X,L'x',L'X'},{KBD_KEY_C,L'c',L'C'},{KBD_KEY_V,L'v',L'V'},{KBD_KEY_B,L'b',L'B'},
	{KBD_KEY_N,L'n',L'N'},{KBD_KEY_M,L'm',L'M'},{KBD_KEY_COMMA,L',',L'<'},{KBD_KEY_DOT,L'.',L'>'},
	{KBD_KEY_SLASH,L'/',L'?'},{KEY_SPACE,L' ',L' '},{KBD_KEY_102ND,L'<',L'>'},
	{KEY_ENTER,CHAR_CARRIAGE_RETURN,CHAR_CARRIAGE_RETURN},{KBD_KEY_KP_ENTER,CHAR_CARRIAGE_RETURN,CHAR_CARRIAGE_RETURN},
	{KBD_KEY_BACKSPACE,CHAR_BACKSPACE,CHAR_BACKSPACE},{KBD_KEY_TAB,CHAR_TAB,CHAR_TAB},
	{KBD_KEY_KP_ASTERISK,L'*',L'*'},{KEY_KPMINUS,L'-',L'-'},{KEY_KPPLUS,L'+',L'+'},
	{KBD_KEY_KP_SLASH,L'/',L'/'},{KBD_KEY_KP_EQUAL,L'=',L'='},
};

static const keyboard_scan scans[]={
	{KEY_ESC,SCAN_ESC},{KEY_UP,SCAN_UP},{KEY_DOWN,SCAN_DOWN},{KEY_LEFT,SCAN_LEFT},{KEY_RIGHT,SCAN_RIGHT},
	{KBD_KEY_HOME,SCAN_HOME},{KBD_KEY_END,SCAN_END},{KEY_INSERT,SCAN_INSERT},{KEY_DELETE,SCAN_DELETE},
	{KBD_KEY_PAGE_UP,SCAN_PAGE_UP},{KBD_KEY_PAGE_DOWN,SCAN_PAGE_DOWN},{KEY_PAUSE,SCAN_PAUSE},
	{KEY_MUTE,SCAN_MUTE},{KEY_VOLUMEUP,SCAN_VOLUME_UP},{KEY_VOLUMEDOWN,SCAN_VOLUME_DOWN},
	{KEY_BRIGHTNESSUP,SCAN_BRIGHTNESS_UP},{KEY_BRIGHTNESSDOWN,SCAN_BRIGHTNESS_DOWN},{KEY_SLEEP,SCAN_SUSPEND},
	{KEY_VIDEO_NEXT,SCAN_TOGGLE_DISPLAY},{KEY_EJECTCD,SCAN_EJECT},
};

static const keyboard_character keypad_characters[]={
	{KBD_KEY_KP_7,L'7',SCAN_HOME},{KBD_KEY_KP_8,L'8',SCAN_UP},{KBD_KEY_KP_9,L'9',SCAN_PAGE_UP},
	{KBD_KEY_KP_4,L'4',SCAN_LEFT},{KBD_KEY_KP_5,L'5',SCAN_NULL},{KBD_KEY_KP_6,L'6',SCAN_RIGHT},
	{KBD_KEY_KP_1,L'1',SCAN_END},{KBD_KEY_KP_2,L'2',SCAN_DOWN},{KBD_KEY_KP_3,L'3',SCAN_PAGE_DOWN},
	{KBD_KEY_KP_0,L'0',SCAN_INSERT},{KBD_KEY_KP_DOT,L'.',SCAN_DELETE},
};

bool efi_keyboard_modifier(unsigned code){
	switch(code){
		case KEY_LEFTCTRL:case KEY_RIGHTCTRL:case KEY_LEFTSHIFT:case KEY_RIGHTSHIFT:
		case KEY_LEFTALT:case KEY_RIGHTALT:case KEY_LEFTMETA:case KEY_RIGHTMETA:
		case KEY_MENU:case KBD_KEY_COMPOSE:case KBD_KEY_SYS_RQ:return true;
		default:return false;
	}
}

uint32_t efi_keyboard_modifiers(const input_stream_state*state){
	static const keyboard_scan modifiers[]={
		{KEY_LEFTSHIFT,EFI_LEFT_SHIFT_PRESSED},{KEY_RIGHTSHIFT,EFI_RIGHT_SHIFT_PRESSED},
		{KEY_LEFTCTRL,EFI_LEFT_CONTROL_PRESSED},{KEY_RIGHTCTRL,EFI_RIGHT_CONTROL_PRESSED},
		{KEY_LEFTALT,EFI_LEFT_ALT_PRESSED},{KEY_RIGHTALT,EFI_RIGHT_ALT_PRESSED},
		{KEY_LEFTMETA,EFI_LEFT_LOGO_PRESSED},{KEY_RIGHTMETA,EFI_RIGHT_LOGO_PRESSED},
		{KEY_MENU,EFI_MENU_KEY_PRESSED},{KBD_KEY_COMPOSE,EFI_MENU_KEY_PRESSED},{KBD_KEY_SYS_RQ,EFI_SYS_REQ_PRESSED},
	};
	uint32_t result=EFI_SHIFT_STATE_VALID;
	for(size_t i=0;i<ARRAY_SIZE(modifiers);i++)if(state->keys[modifiers[i].code/64U]&BIT(modifiers[i].code%64U))result|=modifiers[i].scan;
	return result;
}

bool efi_keyboard_translate(unsigned code,bool shift,bool caps,bool num,efi_input_key*key){
	memzero(key,sizeof(*key));
	for(size_t i=0;i<ARRAY_SIZE(characters);i++)if(characters[i].code==code){
		bool uppercase=shift;
		if(characters[i].normal>=L'a'&&characters[i].normal<=L'z')uppercase^=caps;
		key->unicode_char=uppercase?characters[i].shifted:characters[i].normal;
		return true;
	}
	for(size_t i=0;i<ARRAY_SIZE(keypad_characters);i++)if(keypad_characters[i].code==code){
		if(num&&!shift)key->unicode_char=keypad_characters[i].normal;
		else key->scan_code=keypad_characters[i].shifted;
		return key->scan_code||key->unicode_char;
	}
	for(size_t i=0;i<ARRAY_SIZE(scans);i++)if(scans[i].code==code){
		key->scan_code=scans[i].scan;
		return true;
	}
	if(code>=KBD_KEY_F1&&code<=KBD_KEY_F10)key->scan_code=SCAN_F1+code-KBD_KEY_F1;
	else if(code>=KBD_KEY_F11&&code<=KBD_KEY_F12)key->scan_code=SCAN_F11+code-KBD_KEY_F11;
	else if(code>=KBD_KEY_F13&&code<=KBD_KEY_F24)key->scan_code=SCAN_F13+code-KBD_KEY_F13;
	return key->scan_code!=SCAN_NULL;
}

bool efi_keyboard_code_supported(unsigned code){
	efi_input_key key;
	return efi_keyboard_modifier(code)||code==KBD_KEY_CAPS_LOCK||code==KBD_KEY_NUM_LOCK||code==KBD_KEY_SCROLL_LOCK||
		efi_keyboard_translate(code,false,false,true,&key);
}
