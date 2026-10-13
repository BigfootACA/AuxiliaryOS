#ifndef KERNEL_VIDEO_FONTS_THIN_ASCII_PRIVATE_H
#define KERNEL_VIDEO_FONTS_THIN_ASCII_PRIVATE_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>

#define P(p0,p1,p2,p3,p4,p5,p6,p7) \
	((p0<<7)|(p1<<6)|(p2<<5)|(p3<<4)|(p4<<3)|(p5<<2)|(p6<<1)|(p7<<0))

extern const void*thin_ascii_lookup_32_54(uint64_t code);
extern const void*thin_ascii_lookup_55_77(uint64_t code);
extern const void*thin_ascii_lookup_78_100(uint64_t code);
extern const void*thin_ascii_lookup_101_123(uint64_t code);

#endif
