/* SPDX-License-Identifier: LGPL-3.0-or-later */

	.section .rodata.calculator,"a",%progbits
	.balign 8
	.global calculator_xml
	.type calculator_xml,%object
calculator_xml:
	.incbin "user/calculator/calculator.xml"
	.global calculator_xml_end
	.type calculator_xml_end,%object
calculator_xml_end:
	.size calculator_xml,calculator_xml_end-calculator_xml
	.balign 8
	.global calculator_css
	.type calculator_css,%object
calculator_css:
	.incbin "user/calculator/calculator.css"
	.global calculator_css_end
	.type calculator_css_end,%object
calculator_css_end:
	.size calculator_css,calculator_css_end-calculator_css
	.balign 8
	.global calculator_lua
	.type calculator_lua,%object
calculator_lua:
	.incbin "user/calculator/calculator.lua"
	.global calculator_lua_end
	.type calculator_lua_end,%object
calculator_lua_end:
	.size calculator_lua,calculator_lua_end-calculator_lua
	.section .note.GNU-stack,"",%progbits
