#ifndef _KERNEL_ASM_H
#define _KERNEL_ASM_H
#ifdef _ASM_FILE
#define DECL_ASM_SYM(_name,_type) _name:.globl _name;.type _name, %_type
#define DECL_ASM_FUNC(_name) DECL_ASM_SYM(_name,function)
#define DECL_ASM_VAR(_name) DECL_ASM_SYM(_name,object)
#define DECL_ASM_END(_name) .size _name, (. - _name);
#define END_ASM_FUNC(_name) DECL_ASM_END(_name)
#define END_ASM_VAR(_name) DECL_ASM_END(_name)
#define DECL_ASM_VAR8(_name,_val)   DECL_ASM_VAR(_name);.byte  _val;DECL_ASM_END(_name)
#define DECL_ASM_VAR16(_name,_val)  DECL_ASM_VAR(_name);.short _val;DECL_ASM_END(_name)
#define DECL_ASM_VAR32(_name,_val)  DECL_ASM_VAR(_name);.long  _val;DECL_ASM_END(_name)
#define DECL_ASM_VAR64(_name,_val)  DECL_ASM_VAR(_name);.quad  _val;DECL_ASM_END(_name)
#define DECL_ASM_STRING(_name,_val) DECL_ASM_VAR(_name);.ascii _val;DECL_ASM_END(_name)
#define DECL_ASM_SPACE(_name,_len)  DECL_ASM_VAR(_name);.space _len;DECL_ASM_END(_name)
#define DECL_ASM_SPACE_SIZE(_name,_len) DECL_ASM_SPACE(_name,_len);DECL_ASM_VAR64(_name##_size,_len)
#define DECL_SECTION_INFO(_name)\
	_##_name##_size = _##_name##_end - _##_name##_start;\
	PROVIDE(_name##_start = _##_name##_start);\
	PROVIDE(_name##_end   = _##_name##_end);\
	PROVIDE(_name##_size  = _##_name##_size)

#define DECL_SECTION(_section,_name,_ab,_af,_content)\
	_section _ab : _af {\
		_##_name##_start = .;\
		_content;\
		_##_name##_end = .;\
	}\
	. = ALIGN(0x1000);\

#define DECL_SECTION_ALIGN(_section,_name,_align,_content)\
	DECL_SECTION(_section,_name,ALIGN(_align),,_content)
#define DECL_SECTION_NORMAL(_section,_name)\
	DECL_SECTION(_section,_name,,,KEEP(*(_section)))
#define DECL_SECTION_NORMAL_ALIGN(_section,_name,_align)\
	DECL_SECTION(_section,_name,ALIGN(_align),,KEEP(*(_section)))

#define DECL_EMPTY_SECTION(_name,_msg,_contents)\
	_name : { _contents } \
	ASSERT(SIZEOF(_name) == 0, _msg)
#endif
#endif
