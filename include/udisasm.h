#ifndef _UDISASM_H
#define _UDISASM_H
#ifdef __cplusplus
extern "C"{
#endif
#if defined(HAVE_uint64_t)
extern uint64_t disasm(uint64_t addr,char*str);
#endif
#ifdef __cplusplus
}
#endif
#endif
