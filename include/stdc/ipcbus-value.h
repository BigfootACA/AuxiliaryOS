/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS values: what every channel event, call and answer carries
 *
 * A value is one of
 *
 *   NULL, BOOL, INTEGER (int64_t), NUMBER (double), STRING (UTF-8 with a
 *   length), BLOB (bytes with a length), ARRAY (values by index), MAP
 *   (values by string key), FD (a descriptor) or SHM (a window of shared
 *   memory, read only or writable)
 *
 * and a message is exactly one value, the root; an empty message is NULL.
 *
 * Encoding
 *
 * Built for reading in place: a receiver looks at the message where the
 * kernel put it, in its read only pool, without copying or decoding it
 * first. Everything is little endian, every value starts on an 8 byte
 * boundary and takes a multiple of 8 bytes, so integers and numbers are
 * plain aligned loads. A value starts with a tag word, the type in bits
 * 0-7 and flags in bits 8-15, and a 32 bit argument:
 *
 *   NULL     tag, 0                                         8 bytes
 *   BOOL     tag, 0 or 1                                    8
 *   INTEGER  tag+SMALL, the value as int32_t                8
 *            tag, 0, then the int64_t                       16
 *   NUMBER   tag, 0, then the double                        16
 *   STRING   tag, length, the bytes, a NUL, padding         8 + length + 1, rounded up
 *   BLOB     tag, length, the bytes, padding                8 + length, rounded up
 *   FD       tag, index in the message's descriptors        8
 *   SHM      tag(+WRITE), index, uint64_t offset, size      24
 *   ARRAY    tag, count, uint32_t size, uint32_t index_off  16, the elements,
 *            then uint32_t offset[count] of each element from the array
 *   MAP      as ARRAY, and each entry is a key (uint32_t length, the
 *            bytes, a NUL, padding) followed by its value; after the
 *            offsets of the entries comes uint32_t order[count], the
 *            entries in key order, so a lookup is a binary search
 *
 * size is the whole container in bytes and index_off where its index
 * starts; both count from the container's first byte. Keys are compared
 * bytewise, a shorter key before a longer one it begins, and are unique.
 *
 * Descriptors travel next to the message, and FD and SHM values name them
 * by index; each one sent is named by exactly one value. The receiver
 * gets an SHM value whose offset is within the descriptor it was handed,
 * which maps nothing beyond the pages the window that was sent touches:
 * memory is shared a page at a time, so the rest of a page a window only
 * partly covers goes with it, with the same rights. A sender that hands
 * parts of one object to different receivers puts each on pages of its
 * own.
 *
 * The kernel checks every message a process sends before any receiver
 * sees it: structure, bounds, UTF-8, key order and descriptor indices.
 * Readers can therefore trust what they read. ipcbus_value_check does the
 * same for anything that did not come from the kernel.
 *
 * Three ways to use them
 *
 *   ipcbus_writer  writes a message front to back with no allocation
 *                  beyond its buffer: the fast way to build one
 *   ipcbus_view    reads a message in place: the fast way to read one
 *   ipcbus_value   a tree on the heap, for building and changing values
 *                  freely; it writes itself through a writer
 */
#ifndef _IPCBUS_VALUE_H
#define _IPCBUS_VALUE_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<sys/ipcbus.h>

typedef enum ipcbus_type{
	IPCBUS_TYPE_INVALID = 0,
	IPCBUS_TYPE_NULL    = 1,
	IPCBUS_TYPE_BOOL    = 2,
	IPCBUS_TYPE_INTEGER = 3,
	IPCBUS_TYPE_NUMBER  = 4,
	IPCBUS_TYPE_STRING  = 5,
	IPCBUS_TYPE_BLOB    = 6,
	IPCBUS_TYPE_ARRAY   = 7,
	IPCBUS_TYPE_MAP     = 8,
	IPCBUS_TYPE_FD      = 9,
	IPCBUS_TYPE_SHM     = 10,
}ipcbus_type;

// tag flags
#define IPCBUS_VALUE_SMALL 0x01U
#define IPCBUS_VALUE_WRITE 0x01U
// how deep arrays and maps may nest
#define IPCBUS_VALUE_DEPTH 64

/* ------------------------------------------------------------- checking */

// what checking a message found out about its descriptors
typedef struct ipcbus_value_check_info{
	// in: how many descriptors came with the message
	uint32_t nfds;
	// out: bit i set when descriptor i is named, as FD or as SHM
	uint32_t used;
	// out: those named by SHM, and those of them asked to be writable
	uint32_t shm;
	uint32_t shm_write;
	// out: where each SHM value is, from the start of the message
	uint32_t shm_at[IPCBUS_MAX_FDS];
}ipcbus_value_check_info;

/*
 * libc/extend/ipcbus-value.c: 0 when data[0..len) is one well formed value
 * whose FD and SHM values name each of info->nfds descriptors once, else
 * EINVAL. data must be 8 byte aligned. info may be NULL for a message that
 * carries no descriptors.
 */
extern int ipcbus_value_check(const void*data,size_t len,ipcbus_value_check_info*info);

/* ---------------------------------------------------------------- views */

// the descriptors that came with a message, as numbers in this process
typedef struct ipcbus_fdset{
	const int32_t*fds;
	uint32_t count;
	// bit i set once descriptor i has been taken over by the reader
	uint32_t taken;
}ipcbus_fdset;

// a value inside a checked message; an invalid view has at == NULL
typedef struct ipcbus_view{
	const uint8_t*at;
	ipcbus_fdset*fds;
}ipcbus_view;

// the root of a message; an empty one is NULL
extern ipcbus_view ipcbus_view_root(const void*data,size_t len,ipcbus_fdset*fds);
extern ipcbus_type ipcbus_view_type(ipcbus_view v);
// the bytes the value takes, starting at v.at: what to copy to pass it on
extern size_t ipcbus_view_size(ipcbus_view v);
extern bool ipcbus_view_is_null(ipcbus_view v);
// false when the value has another type, *out untouched
extern bool ipcbus_view_bool(ipcbus_view v,bool*out);
extern bool ipcbus_view_int(ipcbus_view v,int64_t*out);
// an INTEGER reads as a NUMBER too
extern bool ipcbus_view_number(ipcbus_view v,double*out);
// NUL terminated as well as counted; NULL when not a STRING
extern const char*ipcbus_view_string(ipcbus_view v,size_t*len);
extern const void*ipcbus_view_blob(ipcbus_view v,size_t*len);
// elements of an ARRAY or entries of a MAP, 0 for anything else
extern size_t ipcbus_view_count(ipcbus_view v);
// the i-th element of an ARRAY, or the value of a MAP's i-th entry
extern ipcbus_view ipcbus_view_at(ipcbus_view v,size_t i);
// the key of a MAP's i-th entry, in the order they were written
extern const char*ipcbus_view_key_at(ipcbus_view v,size_t i,size_t*len);
// a MAP's value for key, an invalid view when there is none
extern ipcbus_view ipcbus_view_get(ipcbus_view v,const char*key);
extern ipcbus_view ipcbus_view_getn(ipcbus_view v,const char*key,size_t len);
/*
 * The descriptor an FD value names, or -1. It still belongs to the
 * message and is closed with it unless taken over with ipcbus_view_take_fd,
 * which hands it to the caller once.
 */
extern int ipcbus_view_fd(ipcbus_view v);
extern int ipcbus_view_take_fd(ipcbus_view v);

typedef struct ipcbus_shm_ref{
	// as for ipcbus_view_fd
	int fd;
	// where the window starts in what fd maps, and how long it is
	uint64_t offset;
	uint64_t size;
	bool writable;
}ipcbus_shm_ref;

extern bool ipcbus_view_shm(ipcbus_view v,ipcbus_shm_ref*out);
extern int ipcbus_view_take_shm(ipcbus_view v,ipcbus_shm_ref*out);

/* -------------------------------------------------------------- writers */

typedef struct ipcbus_writer_frame{
	uint32_t start;
	uint32_t first;
	uint8_t type;
	bool key;
}ipcbus_writer_frame;

#define IPCBUS_WRITER_INLINE_OFFSETS 64

typedef struct ipcbus_writer{
	uint8_t*buf;
	size_t len;
	size_t cap;
	// buf came from the heap and grows as needed
	bool grows;
	bool root;
	// the first error, sticky: later writes do nothing
	int error;
	unsigned depth;
	ipcbus_writer_frame open[IPCBUS_VALUE_DEPTH];
	// child offsets of every open container, one stack for all of them
	uint32_t*offs;
	size_t noffs;
	size_t offs_cap;
	uint32_t inline_offs[IPCBUS_WRITER_INLINE_OFFSETS];
	// descriptors FD and SHM values name, in index order
	int fds[IPCBUS_MAX_FDS];
	unsigned nfds;
}ipcbus_writer;

/*
 * Write into buf, which must be 8 byte aligned; ENOBUFS once it is full.
 * Or, with buf NULL, into a heap buffer that grows.
 */
extern void ipcbus_writer_init(ipcbus_writer*w,void*buf,size_t cap);
extern void ipcbus_writer_fini(ipcbus_writer*w);
// where the buffers of a growing writer come from, from the heap unless overridden
extern void*ipcbus_buffer_alloc(size_t size);
extern void ipcbus_buffer_free(void*buffer);
// start over, keeping the buffer
extern void ipcbus_writer_reset(ipcbus_writer*w);
extern int ipcbus_write_null(ipcbus_writer*w);
extern int ipcbus_write_bool(ipcbus_writer*w,bool value);
extern int ipcbus_write_int(ipcbus_writer*w,int64_t value);
extern int ipcbus_write_number(ipcbus_writer*w,double value);
extern int ipcbus_write_string(ipcbus_writer*w,const char*str);
extern int ipcbus_write_stringn(ipcbus_writer*w,const char*str,size_t len);
extern int ipcbus_write_blob(ipcbus_writer*w,const void*data,size_t len);
// the descriptor is not duplicated; it must stay open until sent
extern int ipcbus_write_fd(ipcbus_writer*w,int fd);
extern int ipcbus_write_shm(ipcbus_writer*w,int fd,uint64_t offset,uint64_t size,bool writable);
extern int ipcbus_write_array_begin(ipcbus_writer*w);
extern int ipcbus_write_array_end(ipcbus_writer*w);
// in a MAP every value follows its key; a key may not repeat
extern int ipcbus_write_map_begin(ipcbus_writer*w);
extern int ipcbus_write_key(ipcbus_writer*w,const char*key);
extern int ipcbus_write_keyn(ipcbus_writer*w,const char*key,size_t len);
extern int ipcbus_write_map_end(ipcbus_writer*w);
/*
 * A view already checked, copied whole; its descriptors are named again.
 * Its nesting counts on from where it is put, IPCBUS_VALUE_DEPTH in all,
 * which ipcbus_view_depth tells beforehand: containers within each other.
 */
extern int ipcbus_write_view(ipcbus_writer*w,ipcbus_view v);
extern unsigned ipcbus_view_depth(ipcbus_view v);
/*
 * The finished message, 0 or the first error. Nothing may still be open,
 * and nothing written is NULL, an empty message.
 */
extern int ipcbus_writer_finish(ipcbus_writer*w,const void**data,size_t*len);

/* ---------------------------------------------------------------- trees */

typedef struct ipcbus_value ipcbus_value;

// each NULL when out of memory, or for a string that is not UTF-8
extern ipcbus_value*ipcbus_value_null(void);
extern ipcbus_value*ipcbus_value_bool(bool value);
extern ipcbus_value*ipcbus_value_int(int64_t value);
extern ipcbus_value*ipcbus_value_number(double value);
extern ipcbus_value*ipcbus_value_string(const char*str);
extern ipcbus_value*ipcbus_value_stringn(const char*str,size_t len);
extern ipcbus_value*ipcbus_value_blob(const void*data,size_t len);
extern ipcbus_value*ipcbus_value_array(void);
extern ipcbus_value*ipcbus_value_map(void);
// the descriptor is not duplicated or closed; it must outlive the tree
extern ipcbus_value*ipcbus_value_fd(int fd);
extern ipcbus_value*ipcbus_value_shm(int fd,uint64_t offset,uint64_t size,bool writable);
extern void ipcbus_value_free(ipcbus_value*v);

extern ipcbus_type ipcbus_value_type(const ipcbus_value*v);
extern size_t ipcbus_value_count(const ipcbus_value*v);
// takes item over, and frees it on failure
extern int ipcbus_value_append(ipcbus_value*array,ipcbus_value*item);
// takes item over, replacing any value the key had; frees it on failure
extern int ipcbus_value_set(ipcbus_value*map,const char*key,ipcbus_value*item);
extern ipcbus_value*ipcbus_value_at(const ipcbus_value*array,size_t i);
extern ipcbus_value*ipcbus_value_get(const ipcbus_value*map,const char*key);
extern const char*ipcbus_value_key_at(const ipcbus_value*map,size_t i);
extern bool ipcbus_value_as_bool(const ipcbus_value*v,bool*out);
extern bool ipcbus_value_as_int(const ipcbus_value*v,int64_t*out);
extern bool ipcbus_value_as_number(const ipcbus_value*v,double*out);
extern const char*ipcbus_value_as_string(const ipcbus_value*v,size_t*len);
extern const void*ipcbus_value_as_blob(const ipcbus_value*v,size_t*len);
extern int ipcbus_value_as_fd(const ipcbus_value*v);
extern bool ipcbus_value_as_shm(const ipcbus_value*v,ipcbus_shm_ref*out);

extern int ipcbus_value_write(const ipcbus_value*v,ipcbus_writer*w);
// a deep copy; FD and SHM values keep the message's descriptor numbers
extern ipcbus_value*ipcbus_value_from_view(ipcbus_view v);

#endif
