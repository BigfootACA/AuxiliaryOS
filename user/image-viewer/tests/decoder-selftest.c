/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<errno.h>
#include<string.h>

static const uint8_t test_png_rgba[]={
	0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,
	0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x01,
	0x08,0x06,0x00,0x00,0x00,0xf4,0x22,0x7f,0x8a,0x00,0x00,0x00,
	0x0f,0x49,0x44,0x41,0x54,0x78,0x9c,0x63,0xf8,0xcf,0xc0,0xf0,
	0x1f,0x08,0x1b,0x00,0x10,0x79,0x03,0x7e,0x7d,0x63,0xce,0xd7,
	0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,0x42,0x60,0x82,
};

static const uint8_t test_jpeg_red[]={
	0xff,0xd8,0xff,0xe0,0x00,0x10,0x4a,0x46,0x49,0x46,0x00,0x01,
	0x01,0x00,0x00,0x01,0x00,0x01,0x00,0x00,0xff,0xdb,0x00,0x43,
	0x00,0x02,0x01,0x01,0x01,0x01,0x01,0x02,0x01,0x01,0x01,0x02,
	0x02,0x02,0x02,0x02,0x04,0x03,0x02,0x02,0x02,0x02,0x05,0x04,
	0x04,0x03,0x04,0x06,0x05,0x06,0x06,0x06,0x05,0x06,0x06,0x06,
	0x07,0x09,0x08,0x06,0x07,0x09,0x07,0x06,0x06,0x08,0x0b,0x08,
	0x09,0x0a,0x0a,0x0a,0x0a,0x0a,0x06,0x08,0x0b,0x0c,0x0b,0x0a,
	0x0c,0x09,0x0a,0x0a,0x0a,0xff,0xdb,0x00,0x43,0x01,0x02,0x02,
	0x02,0x02,0x02,0x02,0x05,0x03,0x03,0x05,0x0a,0x07,0x06,0x07,
	0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,
	0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,
	0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,
	0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,0x0a,
	0x0a,0x0a,0xff,0xc0,0x00,0x11,0x08,0x00,0x01,0x00,0x01,0x03,
	0x01,0x11,0x00,0x02,0x11,0x01,0x03,0x11,0x01,0xff,0xc4,0x00,
	0x14,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x08,0xff,0xc4,0x00,0x14,0x10,
	0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0xff,0xc4,0x00,0x15,0x01,0x01,0x01,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x08,0x09,0xff,0xc4,0x00,0x14,0x11,0x01,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0xff,0xda,0x00,0x0c,0x03,0x01,0x00,0x02,0x11,0x03,
	0x11,0x00,0x3f,0x00,0x17,0x8a,0x6b,0xf8,0xff,0xd9,
};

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

static void test_png(void){
	gui_image_viewer_image image={0};
	image_viewer_test_check(gui_image_viewer_decode(
		test_png_rgba,sizeof(test_png_rgba),&image
	)==0&&image.width==2&&image.height==1&&
		image.format==GUI_IMAGE_VIEWER_FORMAT_PNG,"PNG dimensions and format decode");
	image_viewer_test_check(image.pixels&&
		image_viewer_test_color(image.pixels[0],255,0,0,255)&&
		image_viewer_test_color(image.pixels[1],0,255,0,128),
		"PNG preserves RGBA channels and alpha");
	gui_image_viewer_image_destroy(&image);
}

static void test_jpeg(void){
	gui_image_viewer_image image={0};
	image_viewer_test_check(gui_image_viewer_decode(
		test_jpeg_red,sizeof(test_jpeg_red),&image
	)==0&&image.width==1&&image.height==1&&
		image.format==GUI_IMAGE_VIEWER_FORMAT_JPEG,"baseline JPEG dimensions and format decode");
	image_viewer_test_check(image.pixels&&image.pixels[0].red>220&&
		image.pixels[0].green<32&&image.pixels[0].blue<32&&
		image.pixels[0].alpha==255,"JPEG expands RGB output with opaque alpha");
	gui_image_viewer_image_destroy(&image);
}

static void test_svg(void){
	static const uint8_t svg[]=
		"<?xml version=\"1.0\"?>\n"
		"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"2\" height=\"1\">"
		"<rect width=\"2\" height=\"1\" fill=\"#ff0000\"/></svg>";
	gui_image_viewer_image image={0};
	image_viewer_test_check(gui_image_viewer_decode(svg,sizeof(svg)-1,&image)==0&&
		image.format==GUI_IMAGE_VIEWER_FORMAT_SVG&&image.width==1024&&
		image.height==512,"SVG input rasterizes through the vendored NanoSVG decoder");
	image_viewer_test_check(image.pixels&&image_viewer_test_color(
		image.pixels[0],255,0,0,255
	),"SVG fills reach the viewer's RGBA pixels");
	gui_image_viewer_image_destroy(&image);
}

static void test_decoder_failures(void){
	static const uint8_t truncated[]="P6\n2 1\n255\nabc";
	static const uint8_t bad_maximum[]="P5\n1 1\n65536\nxx";
	static const uint8_t huge[]="P1\n16384 16384\n";
	static const uint8_t unsupported[]={0x00,0x01,0x02,0x03};
	static const uint8_t truncated_png[]={0x89,'P','N','G','\r','\n',0x1a,'\n'};
	static const uint8_t truncated_jpeg[]={0xff,0xd8,0xff};
	uint8_t compressed[58];
	uint8_t huge_png[sizeof(test_png_rgba)];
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
	image_viewer_test_check(gui_image_viewer_decode(
		truncated_png,sizeof(truncated_png),&image
	)<0&&errno==EILSEQ&&image.pixels==original,"truncated PNG input fails atomically");
	image_viewer_test_check(gui_image_viewer_decode(
		truncated_jpeg,sizeof(truncated_jpeg),&image
	)<0&&errno==EILSEQ&&image.pixels==original,"truncated JPEG input fails atomically");
	memcpy(huge_png,test_png_rgba,sizeof(huge_png));
	huge_png[16]=0,huge_png[17]=0,huge_png[18]=0x40,huge_png[19]=1;
	image_viewer_test_check(gui_image_viewer_decode(
		huge_png,sizeof(huge_png),&image
	)<0&&errno==EFBIG&&image.pixels==original,"PNG dimensions are bounded before decompression");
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
	test_png();
	test_jpeg();
	test_svg();
	test_decoder_failures();
}
