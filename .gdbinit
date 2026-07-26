#define hook-quit
#	set confirm off
#end
set python print-stack full
set disassemble-next-line on
show disassemble-next-line

#break *0x200
# Break if early exception triggered

set $off=0x1000000000000
#add-symbol-file -readnow kernel.elf -o 0xffff000000000000
# Virtual address

#add-symbol-file -readnow kernel.elf -o $off+0x40000000
# ARM64 U-Boot

#add-symbol-file -readnow kernel.elf -o $off+0x40080000
# ARM64 virt

add-symbol-file -readnow kernel.elf -o $off+0x40200000
# ARM64 virt

#add-symbol-file -readnow kernel.elf -o $off+0x76190000
# ARM64 virt UEFI

#add-symbol-file -readnow kernel.elf -o $off+0x40010000
# ARM32 virt

#add-symbol-file -readnow kernel.elf -o $off+0x40400000
# ARM32 virt U-Boot

#add-symbol-file -readnow kernel.elf -o $off+0x200000
# Raspberry Pi 3B

#add-symbol-file -readnow kernel.elf -o $off+0x10000
# Raspberry Pi Zero

#add-symbol-file -readnow kernel.elf -o $off+0x60010000
# Versatile Express A9

#target remote 127.0.0.1:1234