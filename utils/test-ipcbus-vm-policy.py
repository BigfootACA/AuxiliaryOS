#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""A staged VM must retain the first method-permission publication failure."""
import os
from pathlib import Path
import subprocess

source=(Path(__file__).resolve().parent.parent/'kernel/virt/core/bus.c').read_text()
start=source.index('static int vm_publish_permissions(')
brace=source.index('{',start)
end=brace+1
depth=1
while depth:
    depth+=(source[end]=='{')-(source[end]=='}')
    end+=1
code=r'''
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
typedef struct {void*props[2];void*methods[3];void*events;unsigned uid,gid;} virt_bus_vm;
#define VM_PROP_COUNT 2U
#define VM_METHOD_COUNT 3U
#define VIRT_BUS_TEST_FAIL_PERMISSIONS 1
static int virt_bus_test_create_failure;
static int failure;
static unsigned calls;
static int ipcbus_kproperty_set_perm(void*p,unsigned u,unsigned g,unsigned m,void*a,int n){
 (void)p;(void)u;(void)g;(void)m;(void)a;(void)n;return 0;
}
#define ipcbus_kchannel_set_perm ipcbus_kproperty_set_perm
static int ipcbus_kmethod_set_perm(void*p,unsigned u,unsigned g,unsigned m,void*a,int n){
 (void)p;(void)u;(void)g;(void)m;(void)a;(void)n;return (int)calls++==failure?EIO:0;
}
'''+source[start:end]+r'''
int main(void){
 unsigned failed=0;virt_bus_vm vm={0};
 for(failure=0;failure<3;failure++){
  calls=0;int r=vm_publish_permissions(&vm);
  if(r!=EIO||calls!=(unsigned)failure+1){failed++;printf("FAIL method %d error %d calls %u\n",failure,r,calls);}
 }
 failure=-1;calls=0;
 if(vm_publish_permissions(&vm)||calls!=3)failed++;
 printf("VM publication failures: %u failures in 4 scenarios\n",failed);return !!failed;
}
'''
out=Path(os.environ['O'])
probe=out/'vm-policy-probe.c'
probe.write_text(code)
binary=out/'vm-policy-probe'
subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror',str(probe),'-o',str(binary)],check=True)
raise SystemExit(subprocess.run([str(binary)]).returncode)
