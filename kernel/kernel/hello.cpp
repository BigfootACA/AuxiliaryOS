#include<defines.h>
#include<kernel/core/log.h>
//#include<iostream>

void cpp_test_func(){
	log_debug("Hello from C++");
	//std::cout<<"Hello cout from C++"<<std::endl;
}

extern "C" void cpp_entry(){
	cpp_test_func();
}
