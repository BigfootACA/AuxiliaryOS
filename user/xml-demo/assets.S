/* SPDX-License-Identifier: LGPL-3.0-or-later */

	.section .rodata.xml_demo,"a",%progbits

	.balign 8
	.global xml_demo_xml
	.type xml_demo_xml, %object
xml_demo_xml:
	.incbin "user/xml-demo/demo.xml"
	.global xml_demo_xml_end
	.type xml_demo_xml_end, %object
xml_demo_xml_end:
	.size xml_demo_xml, xml_demo_xml_end-xml_demo_xml

	.balign 8
	.global xml_demo_css
	.type xml_demo_css, %object
xml_demo_css:
	.incbin "user/xml-demo/demo.css"
	.global xml_demo_css_end
	.type xml_demo_css_end, %object
xml_demo_css_end:
	.size xml_demo_css, xml_demo_css_end-xml_demo_css

	.balign 8
	.global xml_demo_js
	.type xml_demo_js, %object
xml_demo_js:
	.incbin "user/xml-demo/demo.js"
	.global xml_demo_js_end
	.type xml_demo_js_end, %object
xml_demo_js_end:
	.size xml_demo_js, xml_demo_js_end-xml_demo_js

	.section .note.GNU-stack,"",%progbits
