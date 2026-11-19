#include<stddef.h>
#include<stdint.h>

uint32_t crc32(const void*buffer,size_t length){
	const unsigned char*data=buffer;
	uint32_t value=0xffffffffU;
	for(size_t index=0;index<length;index++){
		value^=data[index];
		for(unsigned bit=0;bit<8;bit++)
			value=(value>>1)^((0U-(value&1U))&0xedb88320U);
	}
	return value^0xffffffffU;
}
