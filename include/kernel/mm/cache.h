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
typedef struct cache_range{void*addr;size_t len;}cache_range;
#ifdef __aarch64__
extern void cache_wb_ranges(const cache_range*ranges,size_t count);
extern void cache_wb_inv_ranges(const cache_range*ranges,size_t count);
extern void cache_inv_ranges(const cache_range*ranges,size_t count);
#else
static inline void cache_wb_ranges(const cache_range*ranges,size_t count){
	for(size_t i=0;i<count;i++)cache_wb_data(ranges[i].addr,ranges[i].len);
}
static inline void cache_wb_inv_ranges(const cache_range*ranges,size_t count){
	for(size_t i=0;i<count;i++)cache_wb_inv_data(ranges[i].addr,ranges[i].len);
}
static inline void cache_inv_ranges(const cache_range*ranges,size_t count){
	for(size_t i=0;i<count;i++)cache_inv_data(ranges[i].addr,ranges[i].len);
}
#endif
#endif
#ifdef __cplusplus
}
#endif
#endif
