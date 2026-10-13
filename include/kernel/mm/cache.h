#ifndef _KERNEL_CACHE_H
#define _KERNEL_CACHE_H
#ifdef __cplusplus
extern "C"{
#endif
extern void cache_all_inv_ins(void);
extern void cache_all_inv_data(void);
extern void cache_all_wb_data(void);
#if defined(HAVE_size_t)
extern void cache_wb_data(void*addr,size_t len);
extern void cache_wb_inv_data(void*addr,size_t len);
extern void cache_inv_data(void*addr,size_t len);
extern void cache_inv_ins(void*addr,size_t len);
#endif
#ifdef __cplusplus
}
#endif
#endif
