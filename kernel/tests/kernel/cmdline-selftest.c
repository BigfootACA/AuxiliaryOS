/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<value.h>
#include<libfdt.h>
#include<kernel/core/boot.h>
#include<kernel/core/cmdline.h>
#include<kernel/tests/selftest.h>

#define CMDLINE_SELFTEST_BUFFER_SIZE 8192U

static char captured_value[CMDLINE_VALUE_MAX];
static int captured_number=7;
static bool captured_flag=true;
static bool captured_map=true,captured_nomap;

REGISTER_CMDLINE(cmdline_selftest_long){
	.key="cmdline_selftest_long=",
	.type=cmd_cb_str,
	.target.ptr=captured_value,
	.val_len=sizeof(captured_value),
};

REGISTER_CMDLINE(cmdline_selftest_number){
	.key="cmdline_selftest_number=",
	.type=cmd_cb_signed,
	.target.i=&captured_number,
	.val_len=sizeof(captured_number),
	.max.i=INT_MAX,
	.min.i=INT_MIN,
};

REGISTER_CMDLINE(cmdline_selftest_flag){
	.key="cmdline_selftest_flag",
	.type=cmd_cb_bool,
	.target.boolean=&captured_flag,
	.val_len=sizeof(captured_flag),
};

REGISTER_CMDLINE(cmdline_selftest_map){
	.key="map_cmdline_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&captured_map,
	.val_len=sizeof(captured_map),
};

REGISTER_CMDLINE(cmdline_selftest_nomap){
	.key="nomap_cmdline_selftest",
	.type=cmd_cb_bool,
	.target.boolean=&captured_nomap,
	.val_len=sizeof(captured_nomap),
};

static int cmdline_value_selftest(void)
{
	static const struct {
		const char *cmdline;
		const char *key;
		const char *value;
		size_t len;
	} cases[] = {
		{"dtb=image.dtb initrd=rootfs.img", "dtb", "image.dtb", 32},
		{"dtb=image.dtb initrd=rootfs.img", "initrd", "rootfs.img", 32},
		{"dtb=image.dtb initrd=rootfs.img", "dtb=", "image.dtb", 32},
		{"dtb=image.dtb dtb=other.dtb", "dtb", "image.dtb", 32},
		{"dtbo=bad xdtb=bad foo=dtb=bad dtb=good", "dtb", "good", 32},
		{"dtbo=bad", "dtb", NULL, 32},
		{"xdtb=bad", "dtb", NULL, 32},
		{"foo=dtb=bad", "dtb", NULL, 32},
		{"dtb= initrd=rootfs.img", "dtb", "", 32},
		{"dtb=", "dtb=", "", 32},
		{"flag dtb=image.dtb", "flag", "", 32},
		{"dtb=image.dtb flag", "flag", "", 32},
		{"dtb=image.dtb flag", "flag=", NULL, 32},
		{"dtb=image.dtb\tinitrd=rootfs.img", "dtb", "image.dtb", 32},
		{"dtb=image.dtb", "dtb", "", 1},
		{"dtb=image.dtb", "dtb", "ima", 4},
		{"dtb=foo=bar initrd=rootfs.img", "dtb", "foo=bar", 32},
		{"dtb==value", "dtb", "=value", 32},
		{"dtb==value", "dtb=", "value", 32},
		{"dtb=image.dtb", "", NULL, 32},
	};
	char buffer[34];
	const char *value;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		cmdline_set(cases[i].cmdline, 0);
		memset(buffer, 'x', sizeof(buffer));
		value = cmdline_get_value(buffer + 1, cases[i].len, cases[i].key);
		if (buffer[0] != 'x' || buffer[cases[i].len + 1] != 'x')
			return EOVERFLOW;
		if (cases[i].value) {
			if (value != buffer + 1 || strcmp(value, cases[i].value))
				return EIO;
		} else if (value || buffer[1]) {
			return EIO;
		}
	}
	memset(buffer, 'x', sizeof(buffer));
	if (cmdline_get_value(buffer, 0, "dtb") || buffer[0] != 'x')
		return EIO;
	if (cmdline_get_value(NULL, sizeof(buffer), "dtb"))
		return EIO;
	if (cmdline_get_value(buffer, sizeof(buffer), NULL) || buffer[0] != 'x')
		return EIO;
	return 0;
}

static size_t cmdline_board_line(char*line,size_t total,const char*tail){
	size_t tail_len=strlen(tail),fill=total-tail_len;
	memset(line,'x',fill);
	memcpy(line+fill,tail,tail_len);
	line[total]=0;
	return total;
}

static int cmdline_board_truncation_selftest(void){
	static char line[CMDLINE_SELFTEST_BUFFER_SIZE+64U];
	const size_t capacity=CMDLINE_SELFTEST_BUFFER_SIZE-1U;
	char board[64];
	size_t length;
	cmdline_set(line,cmdline_board_line(line,capacity," board=vendor,model"));
	if(cmdline_get_length()!=capacity||cmdline_get_board(board,sizeof(board),&length)||strcmp(board,"vendor,model"))
		return EIO;
	cmdline_set(line,cmdline_board_line(line,capacity+1U," board=vendor,model"));
	if(cmdline_get_board(board,sizeof(board),&length)!=EOVERFLOW||board[0])return EIO;
	cmdline_set(line,cmdline_board_line(line,8193U," board=vendor,board-a,Z"));
	if(cmdline_get_board(board,sizeof(board),&length)!=EOVERFLOW||board[0])return EIO;
	cmdline_board_line(line,capacity,"x board=vendor,model");
	memcpy(line+capacity,"  \t ",5);
	cmdline_set(line,capacity+4U);
	if(cmdline_get_board(board,sizeof(board),&length)||strcmp(board,"vendor,model"))return EIO;
	cmdline_set("board=vendor,model",0);
	cmdline_append(line,cmdline_board_line(line,capacity-10U,"y"));
	if(cmdline_get_board(board,sizeof(board),&length)!=EOVERFLOW)return EIO;
	cmdline_set("board=vendor,model",0);
	cmdline_append("quiet",0);
	if(cmdline_get_board(board,sizeof(board),&length)||strcmp(board,"vendor,model"))return EIO;
	cmdline_set(line,cmdline_board_line(line,capacity+1U," board=vendor,model"));
	cmdline_set("board=vendor,model",0);
	if(cmdline_get_board(board,sizeof(board),&length)||strcmp(board,"vendor,model"))return EIO;
	cmdline_set(line,cmdline_board_line(line,capacity+1U," loglevel=6"));
	if(cmdline_get_board(board,sizeof(board),&length)!=EOVERFLOW)return EIO;
	cmdline_set(line,cmdline_board_line(line,capacity+19U," board=vendor,model"));
	if(cmdline_get_length()!=capacity||cmdline_get_board(board,sizeof(board),&length)!=EOVERFLOW)return EIO;
	cmdline_set(line,cmdline_board_line(line,capacity+15U," board=vendor,model"));
	if(strcmp(cmdline_get()+capacity-4U," boa")||cmdline_get_board(board,sizeof(board),&length)!=EOVERFLOW)return EIO;
	return 0;
}

static int cmdline_board_selftest(void){
	static const struct{
		const char*cmdline;
		size_t len;
		int status;
		const char*value;
		size_t length;
	}cases[]={
		{"",32,ENOENT,NULL,0},
		{"loglevel=6",32,ENOENT,NULL,0},
		{"boardx=vendor,model xboard=vendor,model",32,ENOENT,NULL,0},
		{"board",32,ENODATA,NULL,0},
		{"board=",32,ENODATA,NULL,0},
		{"board= loglevel=6",32,ENODATA,NULL,0},
		{"board=vendor,model",32,0,"vendor,model",12},
		{"loglevel=6 board=vendor.name_1+2-x quiet",32,0,"vendor.name_1+2-x",17},
		{"board=vendor,model\tquiet",32,0,"vendor,model",12},
		{"board=vendor,a board=vendor,b",32,EEXIST,NULL,8},
		{"board=vendor,a board",32,EEXIST,NULL,8},
		{"board=vendor,a boardx=1",32,0,"vendor,a",8},
		{"board=\"vendor,model\"",32,EINVAL,NULL,14},
		{"board=vendor/model",32,EINVAL,NULL,12},
		{"board=vendor=model",32,EINVAL,NULL,12},
		{"board=abcdefgh,board=bad",32,EINVAL,NULL,18},
		{"board=abcdefg",8,0,"abcdefg",7},
		{"board=abcdefgh",8,E2BIG,NULL,8},
		{"board=abcdefgh",9,0,"abcdefgh",8},
	};
	static char argument[sizeof("board=")+CMDLINE_VALUE_MAX];
	char buffer[34];
	size_t length;
	int r;
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		cmdline_set(cases[i].cmdline,0);
		memset(buffer,'x',sizeof(buffer));
		length=SIZE_MAX;
		r=cmdline_get_board(buffer+1,cases[i].len,&length);
		if(buffer[0]!='x'||buffer[cases[i].len+1]!='x')return EOVERFLOW;
		if(r!=cases[i].status||length!=cases[i].length)return EIO;
		if(cases[i].value?strcmp(buffer+1,cases[i].value):buffer[1]!=0)return EIO;
	}
	memcpy(argument,"board=",6);
	memset(argument+6,'a',CMDLINE_VALUE_MAX);
	argument[6+CMDLINE_VALUE_MAX]=0;
	cmdline_set(argument,0);
	{
		char board[CMDLINE_VALUE_MAX];
		if(cmdline_get_board(board,sizeof(board),&length)!=E2BIG||length!=CMDLINE_VALUE_MAX||board[0])return EIO;
	}
	r=cmdline_board_truncation_selftest();
	if(r)return r;
	cmdline_set("board=vendor,model",0);
	if(cmdline_get_board(NULL,sizeof(buffer),&length)!=EFAULT||length)return EIO;
	if(cmdline_get_board(buffer,0,NULL)!=EFAULT)return EIO;
	if(cmdline_get_board(buffer,sizeof(buffer),NULL)||strcmp(buffer,"vendor,model"))return EIO;
	return 0;
}

static int cmdline_fdt_selftest(void){
	char storage[512],original[sizeof(storage)];
	fdt tree=storage;
	const char*options="init=/usr/bin/esysmgr usb_gadget_functions=adb loglevel=6";
	const char *stale = "init=/init androidboot.mode=charger";
	int chosen;
	if(fdt_create_empty_tree(tree,sizeof(storage)))return EINVAL;
	chosen=fdt_add_subnode(tree,0,"chosen");
	if(chosen<0||fdt_setprop_string(tree,chosen,"bootargs",stale))return EINVAL;
	memcpy(original,storage,sizeof(storage));
	cmdline_set(options,0);
	kernel_fdt_import_cmdline(tree);
	if(strcmp(cmdline_get(),options)||memcmp(original,storage,sizeof(storage)))return EIO;
	if (cmdline_charger_mode())
		return EIO;
	cmdline_set(NULL,0);
	kernel_fdt_import_cmdline(tree);
	if(strcmp(cmdline_get(),stale))return EIO;
	if (!cmdline_charger_mode())
		return EIO;
	cmdline_set("",0);
	kernel_fdt_import_cmdline(tree);
	if(strcmp(cmdline_get(),stale))return EIO;
	if(fdt_delprop(tree,chosen,"bootargs"))return EINVAL;
	cmdline_set(NULL,0);
	kernel_fdt_import_cmdline(tree);
	if(cmdline_get_length())return EIO;
	return 0;
}

static int cmdline_selftest(void){
	static char saved[CMDLINE_SELFTEST_BUFFER_SIZE];
	static char oversized[CMDLINE_SELFTEST_BUFFER_SIZE+128U];
	static const char prefix[]="cmdline_selftest_long=";
	static char argument[sizeof(prefix)+CMDLINE_VALUE_MAX];
	int r=0;
	cmdline_copy(saved,sizeof(saved));
	cmdline_set("xandroidboot.mode=charger androidboot.mode=charger-only", 0);
	if (cmdline_charger_mode())
		r = EIO;
	cmdline_set("androidboot.mode==charger", 0);
	if (cmdline_charger_mode())
		r = EIO;
	captured_number=7,captured_flag=true;
	cmdline_set("cmdline_selftest_number=invalid nocmdline_selftest_flag",0);
	cmdline_call_setup(INITDATA_CMDLINE);
	if(captured_number!=7||captured_flag)r=EIO;
	captured_map=true,captured_nomap=false;
	cmdline_set("nomap_cmdline_selftest",0);
	cmdline_call_setup(INITDATA_CMDLINE);
	if(!captured_map||!captured_nomap)r=EIO;
	cmdline_set("nonomap_cmdline_selftest",0);
	cmdline_call_setup(INITDATA_CMDLINE);
	if(!captured_map||captured_nomap)r=EIO;
	captured_nomap=true;
	cmdline_set("nomap_cmdline_selftest=false",0);
	cmdline_call_setup(INITDATA_CMDLINE);
	if(!captured_map||captured_nomap)r=EIO;
	cmdline_set("first\tsecond\r\nthird",0);
	cmdline_append("fourth\vfifth",0);
	if(strcmp(cmdline_get(),"first second third fourth fifth"))r=EIO;
	memset(oversized,'x',sizeof(oversized));
	cmdline_set(oversized,sizeof(oversized));
	if(cmdline_get_length()!=CMDLINE_SELFTEST_BUFFER_SIZE-1U)r=EOVERFLOW;
	memcpy(argument,prefix,sizeof(prefix)-1);
	for(size_t i=0;i<CMDLINE_VALUE_MAX-1;i++)argument[sizeof(prefix)-1+i]='a'+i%26;
	argument[sizeof(prefix)+CMDLINE_VALUE_MAX-2]=0;
	cmdline_set(argument,0);
	cmdline_call_setup(INITDATA_CMDLINE);
	if(memcmp(captured_value,argument+sizeof(prefix)-1,CMDLINE_VALUE_MAX))r=EOVERFLOW;

	if (!r)
		r = cmdline_value_selftest();
	if(!r)r=cmdline_board_selftest();
	if(!r)r=cmdline_fdt_selftest();
	cmdline_set(saved,strlen(saved));
	return r;
}

REGISTER_DRIVER_SELFTEST(cmdline,"cmdline","kernel command line self test",cmdline_selftest,SELFTEST_DEFAULT);
