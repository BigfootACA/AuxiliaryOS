/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<errno.h>
#include<string.h>

static void test_le16(uint8_t*data,size_t offset,uint16_t value){
	data[offset]=(uint8_t)value;
	data[offset+1]=(uint8_t)(value>>8);
}

static void test_le32(uint8_t*data,size_t offset,uint32_t value){
	data[offset]=(uint8_t)value;
	data[offset+1]=(uint8_t)(value>>8);
	data[offset+2]=(uint8_t)(value>>16);
	data[offset+3]=(uint8_t)(value>>24);
}

static void test_bmp_header(
	uint8_t*data,size_t size,uint32_t pixel_offset,int32_t width,
	int32_t height,uint16_t bits,uint32_t compression,uint32_t colors
){
	memset(data,0,size);
	data[0]='B',data[1]='M';
	test_le32(data,2,(uint32_t)size);
	test_le32(data,10,pixel_offset);
	test_le32(data,14,40);
	test_le32(data,18,(uint32_t)width);
	test_le32(data,22,(uint32_t)height);
	test_le16(data,26,1);
	test_le16(data,28,bits);
	test_le32(data,30,compression);
	test_le32(data,46,colors);
}

static void test_bmp_truecolor(void){
	uint8_t bmp[70];
	gui_image_viewer_image image={0};
	test_bmp_header(bmp,sizeof(bmp),54,2,2,24,0,0);
	bmp[54]=255,bmp[55]=0,bmp[56]=0;
	bmp[57]=255,bmp[58]=255,bmp[59]=255;
	bmp[62]=0,bmp[63]=0,bmp[64]=255;
	bmp[65]=0,bmp[66]=255,bmp[67]=0;
	image_viewer_test_check(gui_image_viewer_decode(bmp,sizeof(bmp),&image)==0&&
		image.width==2&&image.height==2&&image.format==GUI_IMAGE_VIEWER_FORMAT_BMP,
		"24-bit bottom-up BMP dimensions and format decode");
	image_viewer_test_check(image.pixels&&
		image_viewer_test_color(image.pixels[0],255,0,0,255)&&
		image_viewer_test_color(image.pixels[1],0,255,0,255)&&
		image_viewer_test_color(image.pixels[2],0,0,255,255)&&
		image_viewer_test_color(image.pixels[3],255,255,255,255),
		"24-bit bottom-up BMP rows are oriented and converted from BGR");
	gui_image_viewer_image_destroy(&image);
}

static void test_bmp_indexed_and_bitfields(void){
	uint8_t indexed[66],bitfields[70];
	gui_image_viewer_image image={0};
	test_bmp_header(indexed,sizeof(indexed),62,2,-1,4,0,2);
	indexed[54]=0,indexed[55]=0,indexed[56]=0;
	indexed[58]=0,indexed[59]=0,indexed[60]=255;
	indexed[62]=0x10;
	image_viewer_test_check(gui_image_viewer_decode(indexed,sizeof(indexed),&image)==0&&
		image_viewer_test_color(image.pixels[0],255,0,0,255)&&
		image_viewer_test_color(image.pixels[1],0,0,0,255),
		"indexed top-down BMP uses its palette and packed nibbles");
	gui_image_viewer_image_destroy(&image);
	test_bmp_header(bitfields,sizeof(bitfields),66,1,1,16,3,0);
	test_le32(bitfields,54,0xf800U);
	test_le32(bitfields,58,0x07e0U);
	test_le32(bitfields,62,0x001fU);
	test_le16(bitfields,66,0xf800U);
	image_viewer_test_check(gui_image_viewer_decode(bitfields,sizeof(bitfields),&image)==0&&
		image_viewer_test_color(image.pixels[0],255,0,0,255),
		"16-bit BMP bitfields scale RGB565 components");
	gui_image_viewer_image_destroy(&image);
	test_le32(bitfields,54,0xf801U);
	errno=0;
	image_viewer_test_check(gui_image_viewer_decode(bitfields,sizeof(bitfields),&image)<0&&
		errno==EILSEQ,"BMP rejects non-contiguous bitfield masks");
}

static void test_pnm_ascii(void){
	static const uint8_t pbm[]="P1\n2 1\n0 1\n";
	static const uint8_t pgm[]="P2\n# gray ramp\n2 1\n15\n0 15\n";
	static const uint8_t ppm[]="P3\n1 1\n255\n255 0 128\n";
	gui_image_viewer_image image={0};
	image_viewer_test_check(gui_image_viewer_decode(pbm,sizeof(pbm)-1,&image)==0&&
		image.format==GUI_IMAGE_VIEWER_FORMAT_PBM&&
		image_viewer_test_color(image.pixels[0],255,255,255,255)&&
		image_viewer_test_color(image.pixels[1],0,0,0,255),
		"ASCII PBM decodes white and black samples");
	gui_image_viewer_image_destroy(&image);
	image_viewer_test_check(gui_image_viewer_decode(pgm,sizeof(pgm)-1,&image)==0&&
		image.format==GUI_IMAGE_VIEWER_FORMAT_PGM&&
		image_viewer_test_color(image.pixels[0],0,0,0,255)&&
		image_viewer_test_color(image.pixels[1],255,255,255,255),
		"ASCII PGM accepts comments and scales maxval");
	gui_image_viewer_image_destroy(&image);
	image_viewer_test_check(gui_image_viewer_decode(ppm,sizeof(ppm)-1,&image)==0&&
		image.format==GUI_IMAGE_VIEWER_FORMAT_PPM&&
		image_viewer_test_color(image.pixels[0],255,0,128,255),
		"ASCII PPM decodes independent color components");
	gui_image_viewer_image_destroy(&image);
}

static void test_pnm_binary(void){
	static const uint8_t pbm[]={ 'P','4','\n','8',' ','1','\n',0xaa };
	static const uint8_t pgm[]={
		'P','5','\n','2',' ','1','\n','1','0','0','0','\n',0,0,3,232,
	};
	static const uint8_t ppm[]={
		'P','6','\n','1',' ','1','\n','2','5','5','\n',4,80,200,
	};
	gui_image_viewer_image image={0};
	image_viewer_test_check(gui_image_viewer_decode(pbm,sizeof(pbm),&image)==0&&
		image_viewer_test_color(image.pixels[0],0,0,0,255)&&
		image_viewer_test_color(image.pixels[1],255,255,255,255),
		"binary PBM expands most-significant packed bits first");
	gui_image_viewer_image_destroy(&image);
	image_viewer_test_check(gui_image_viewer_decode(pgm,sizeof(pgm),&image)==0&&
		image_viewer_test_color(image.pixels[0],0,0,0,255)&&
		image_viewer_test_color(image.pixels[1],255,255,255,255),
		"16-bit binary PGM reads big-endian samples");
	gui_image_viewer_image_destroy(&image);
	image_viewer_test_check(gui_image_viewer_decode(ppm,sizeof(ppm),&image)==0&&
		image_viewer_test_color(image.pixels[0],4,80,200,255),
		"binary PPM preserves eight-bit RGB samples");
	gui_image_viewer_image_destroy(&image);
}

static void test_decoder_failures(void){
	static const uint8_t truncated[]="P6\n2 1\n255\nabc";
	static const uint8_t bad_maximum[]="P5\n1 1\n65536\nxx";
	static const uint8_t huge[]="P1\n16384 16384\n";
	static const uint8_t unsupported[]={0x89,'P','N','G'};
	uint8_t compressed[58];
	gui_image_viewer_image image={0};
	gui_color*original;
	image_viewer_test_check(gui_image_viewer_image_allocate(
		&image,1,1,GUI_IMAGE_VIEWER_FORMAT_PPM
	)==0,"decoder failure fixture allocates an existing image");
	original=image.pixels;
	image_viewer_test_check(gui_image_viewer_decode(
		truncated,sizeof(truncated)-1,&image
	)<0&&image.pixels==original,"truncated PPM fails without replacing the current image");
	image_viewer_test_check(gui_image_viewer_decode(
		bad_maximum,sizeof(bad_maximum)-1,&image
	)<0&&image.pixels==original,"PNM rejects maxval beyond the supported 16-bit range");
	image_viewer_test_check(gui_image_viewer_decode(
		huge,sizeof(huge)-1,&image
	)<0&&errno==EFBIG&&image.pixels==original,"PNM rejects images beyond the pixel bound");
	image_viewer_test_check(gui_image_viewer_decode(
		unsupported,sizeof(unsupported),&image
	)<0&&errno==ENOTSUP&&image.pixels==original,"unknown image formats report unsupported input atomically");
	test_bmp_header(compressed,sizeof(compressed),54,1,1,24,1,0);
	image_viewer_test_check(gui_image_viewer_decode(
		compressed,sizeof(compressed),&image
	)<0&&errno==ENOTSUP&&image.pixels==original,"compressed BMP input is rejected explicitly");
	gui_image_viewer_image_destroy(&image);
}

void image_viewer_decoder_selftest(void){
	test_bmp_truecolor();
	test_bmp_indexed_and_bitfields();
	test_pnm_ascii();
	test_pnm_binary();
	test_decoder_failures();
}
