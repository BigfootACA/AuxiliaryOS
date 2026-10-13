#ifndef _KERNEL_MMIO_H
#define _KERNEL_MMIO_H
#ifdef __cplusplus
extern "C"{
#endif
#if defined(HAVE_uint8_t)
extern uint8_t mmio_read8(void*address);
extern void mmio_write8(void*address,uint8_t value);
#endif
#if defined(HAVE_uint16_t)
extern uint16_t mmio_read16(void*address);
extern void mmio_write16(void*address,uint16_t value);
#endif
#if defined(HAVE_uint32_t)
extern uint32_t mmio_read32(void*address);
extern void mmio_write32(void*address,uint32_t value);
#endif
#if defined(HAVE_uint64_t)
extern uint64_t mmio_read64(void*address);
extern void mmio_write64(void*address,uint64_t value);
#endif
#if defined(HAVE_uintn_t)
extern uintn_t mmio_readn(void*address);
extern void mmio_writen(void*address,uintn_t value);
#endif
#if defined(HAVE_size_t)
extern void mmio_reads(void*address,void*buffer,size_t size,int allow);
extern void mmio_writes(void*address,const void*buffer,size_t size,int allow);
#endif
#ifdef __cplusplus
}
#endif
#endif
