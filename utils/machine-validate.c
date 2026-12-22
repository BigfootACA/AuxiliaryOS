/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Build-time check of machine descriptions. Every section but smbios goes
 * through the kernel's own structural checks; the smbios section goes through
 * the SMBIOS binding's own builder. The section name decides which.
 */

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/firmware/smbios-dt.h>

/* A root that the description's first match-* node fits, so SMBIOS can build. */
static int fitting_root(const void*blob,void*root,size_t size){
	int node,prop,status=fdt_create_empty_tree(root,(int)size);
	if(status)return status;
	fdt_for_each_subnode(node,blob,0){
		if(strncmp(fdt_get_name(blob,node,NULL),"match-",6))continue;
		fdt_for_each_property_offset(prop,blob,node){
			const char*name;
			int len;
			const void*value=fdt_getprop_by_offset(blob,prop,&name,&len);
			if((status=fdt_setprop(root,0,name,value,len)))return status;
		}
		break;
	}
	/* One CPU and one memory range, so fill-from-system fields have a source. */
	int cpus=fdt_add_subnode(root,0,"cpus");
	if(cpus<0)return cpus;
	if((status=fdt_setprop_u32(root,cpus,"#address-cells",1))||(status=fdt_setprop_u32(root,cpus,"#size-cells",0)))return status;
	int cpu=fdt_add_subnode(root,cpus,"cpu@0");
	if(cpu<0)return cpu;
	if((status=fdt_setprop_string(root,cpu,"device_type","cpu"))||(status=fdt_setprop_string(root,cpu,"compatible","arm,armv8"))||
		(status=fdt_setprop_u32(root,cpu,"reg",0)))return status;
	if((status=fdt_setprop_u32(root,0,"#address-cells",2))||(status=fdt_setprop_u32(root,0,"#size-cells",2)))return status;
	int memory=fdt_add_subnode(root,0,"memory@80000000");
	if(memory<0)return memory;
	fdt64_t range[2]={cpu_to_fdt64(0x80000000ULL),cpu_to_fdt64(0x40000000ULL)};
	if((status=fdt_setprop_string(root,memory,"device_type","memory"))||
		(status=fdt_setprop(root,memory,"reg",range,sizeof(range))))return status;
	return 0;
}

static int check_smbios(const char*file,const void*blob,size_t size){
	char error[160]="";
	smbios_dt_result result={0};
	if(fdt_subnode_offset(blob,0,"smbios")<0)return 0;
	/* Room for every match-* property the description may carry, plus the CPU and memory. */
	size_t room=size+16384;
	unsigned char*root=malloc(room);
	if(!root||fitting_root(blob,root,room)){
		free(root);
		fprintf(stderr,"%s: cannot build a fitting root\n",file);
		return 1;
	}
	uint8_t*baseline=NULL;
	size_t length=0;
	if(smbios_generate_records(root,&baseline,&length)){
		free(root);
		fprintf(stderr,"%s: cannot generate a baseline\n",file);
		return 1;
	}
	const char*board=fdt_getprop(root,0,"board",NULL);
	int status=smbios_dt_build(blob,size,root,board,baseline,length,&result,error,sizeof(error));
	free(result.data);
	free(baseline);
	free(root);
	if(status)fprintf(stderr,"%s: smbios: %s\n",file,error[0]?error:"invalid");
	return status?1:0;
}

int main(int argc,char**argv){
	int status=0;
	for(int i=1;i<argc;i++){
		static unsigned char blob[MACHINE_DESCRIPTION_MAX_SIZE+1];
		char error[160];
		FILE*f=fopen(argv[i],"rb");
		size_t size=f?fread(blob,1,sizeof(blob),f):0;
		if(f)fclose(f);
		if(!size){fprintf(stderr,"%s: cannot read\n",argv[i]);status=1;continue;}
		if(machine_description_validate(blob,size,error,sizeof(error))){
			fprintf(stderr,"%s: %s\n",argv[i],error);
			status=1;
			continue;
		}
		if(check_smbios(argv[i],blob,size))status=1;
	}
	return status;
}
