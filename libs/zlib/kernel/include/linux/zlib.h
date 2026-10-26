/* SPDX-License-Identifier: Zlib */
#ifndef _LINUX_ZLIB_H
#define _LINUX_ZLIB_H

#ifndef NULL
#define NULL ((void*)0)
#endif

typedef unsigned char Byte;
typedef unsigned int uInt;
typedef unsigned long uLong;

#define Z_NO_FLUSH 0
#define Z_PACKET_FLUSH 2
#define Z_SYNC_FLUSH 3
#define Z_FULL_FLUSH 4
#define Z_FINISH 5
#define Z_BLOCK 6

#define Z_OK 0
#define Z_STREAM_END 1
#define Z_NEED_DICT 2
#define Z_ERRNO (-1)
#define Z_STREAM_ERROR (-2)
#define Z_DATA_ERROR (-3)
#define Z_MEM_ERROR (-4)
#define Z_BUF_ERROR (-5)
#define Z_VERSION_ERROR (-6)

#define Z_DEFLATED 8
#define MAX_WBITS 15
#define DEF_WBITS MAX_WBITS

struct internal_state;

typedef struct z_stream_s{
	const Byte*next_in;
	uLong avail_in;
	uLong total_in;
	Byte*next_out;
	uLong avail_out;
	uLong total_out;
	char*msg;
	struct internal_state*state;
	void*workspace;
	int data_type;
	uLong adler;
	uLong reserved;
}z_stream;

typedef z_stream*z_streamp;

extern int zlib_inflate_workspacesize(void);
extern int zlib_inflateInit2(z_streamp strm,int window_bits);
extern int zlib_inflate(z_streamp strm,int flush);
extern int zlib_inflateEnd(z_streamp strm);
extern int zlib_inflateReset(z_streamp strm);

#endif
