#include<defines.h>
#include<kernel/core/dyndbg.h>
#include<kernel/core/log.h>
//#include<iostream>

static dyndbg_site cpp_link_site = {
	.module = "kernel",
	.file = "kernel/kernel/hello.cpp",
	.function = "cpp_test_func",
	.line = 6,
	.format = "C++ dynamic debug linkage probe",
	.flags = 0,
};

void cpp_test_func(){
	(void)dyndbg_site_enabled(&cpp_link_site);
	log_debug("Hello from C++");
	//std::cout<<"Hello cout from C++"<<std::endl;
}

extern "C" void cpp_entry(){
	cpp_test_func();
}
