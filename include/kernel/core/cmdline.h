#ifndef _KERNEL_CMDLINE_H
#define _KERNEL_CMDLINE_H
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<sys/types.h>
#include<value.h>
#include<kernel/core/initdata.h>

#define CMDLINE_VALUE_MAX 2048U
#ifdef __cplusplus
extern "C"{
#endif
typedef struct cmdline_argument cmdline_argument;
typedef struct cmdline_handler cmdline_handler;
enum cmdline_callback_type{
	cmd_cb_none,
	cmd_cb_str,
	cmd_cb_unsigned,
	cmd_cb_signed,
	cmd_cb_bool,
};
#if defined(HAVE_size_t)
extern void cmdline_set(const char*cmdline,size_t len);
extern void cmdline_append(const char*cmdline,size_t len);
extern const char*cmdline_copy(char*buffer,size_t len);
extern size_t cmdline_get_length(void);
extern const char*cmdline_get_value(char*buff,size_t len,const char*key);
extern int cmdline_get_board(char*buff,size_t len,size_t*length);
#endif
#if defined(HAVE_ssize_t)
extern ssize_t cmdline_lookup(const char*key);
#endif
extern const char*cmdline_get(void);
extern bool cmdline_charger_mode(void);
#if defined(HAVE_initdata_type)
extern void cmdline_call_setup(initdata_type type);
extern void cmdline_apply_lines(const char*text,size_t len,const char*prefix,initdata_type type);
#endif
typedef void(*cmdline_callback)(cmdline_argument*arg);
#if defined(HAVE_size_t)&&defined(HAVE_value_collection_ptr)&&defined(HAVE_value_collection)
struct cmdline_handler{
	char key[128];
	uint32_t type;
	union{
		void*ptr;
		cmdline_callback func;
	}callback;
	value_collection_ptr target;
	value_collection max;
	value_collection min; // only for cmd_cb_unsigned, cmd_cb_signed
	value_collection real_true_value; // only for cmd_cb_bool
	value_collection real_false_value; // only for cmd_cb_bool
	bool have_real_true_value; // only for cmd_cb_bool
	bool have_real_false_value; // only for cmd_cb_bool
	size_t val_len;
	void*context;
};
#define HAVE_cmdline_handler
#endif
#if defined(HAVE_value_collection)
struct cmdline_argument{
	cmdline_handler*handler;
	value_collection value;
	void*data;
};
#define HAVE_cmdline_argument
#endif
#if defined(INITDATA)&&defined(HAVE_initdata_type)
#define _REGISTER_CMDLINE(_type,_key) \
	static const struct cmdline_handler cmdline_##_key;\
	INITDATA(cmdline_handler_##_key,_type,&cmdline_##_key);\
	static const struct cmdline_handler cmdline_##_key=
#define REGISTER_CMDLINE(_key) _REGISTER_CMDLINE(INITDATA_CMDLINE,_key)
#define REGISTER_EARLY_CMDLINE(_key) _REGISTER_CMDLINE(INITDATA_EARLY_CMDLINE,_key)
#endif
#ifdef __cplusplus
}
#endif
#endif
