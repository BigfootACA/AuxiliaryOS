#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check which script names aux-app.py holds against the view, and its catalogs."""
import gettext
import importlib.util
import io
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile


TOOL = Path(__file__).resolve().parent / "aux-app.py"
ROOT = TOOL.parent.parent
SPEC = importlib.util.spec_from_file_location("aux_app", TOOL)
aux_app = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(aux_app)

VIEW = (
	'<component><view name="root"><lv_label name="week_0"/>'
	'<lv_event-call_function trigger="clicked" callback="tab_0"/>'
	'</view></component>'
)


def errors(script, name="main.js"):
	files = {"view.xml": VIEW, name: script}
	manifest = {"id": "org.example.names", "activities": [
		{"id": "main", "entry": {"view": "/view.xml", "script": "/" + name}},
	]}
	return aux_app.validate_script_apis(manifest, files.__getitem__, files.__contains__)


class ScriptNamesTest(unittest.TestCase):
	def test_appended_names_are_not_checked(self):
		for script in (
			"ui.on('tab_0', f); ui.find('week_' + w);",
			"ui.on('tab_0', f); sys.call('ui.find', \"week_\" + w);",
			"ui.on('tab_0', f); sys.call('vendor.' + name);",
			"for (const i of [0, 1]) ui.on('tab_' + i, f);",
			"sys.call('ui.on', 'tab_' .. i, f)",
		):
			with self.subTest(script=script):
				self.assertEqual(errors(script), [])

	def test_quotes_in_comments_open_no_string(self):
		for script in (
			"ui.on('tab_0', f);\n// The page's own.\nsys.call('ui.text', view + '_status');",
			"ui.on('tab_0', f);\n/* The page's\nown. */ sys.call('ui.text', view + '_status');",
		):
			with self.subTest(script=script):
				self.assertEqual(errors(script), [])

	def test_names_in_comments_are_not_checked(self):
		for file, script in (
			("main.js", "ui.on('tab_0', f);\n// sys.call('vendor.none');\n"),
			("main.js", "ui.on('tab_0', f);\n/* sys.call('vendor.none');\nui.find('none'); */"),
			("main.lua", "ui.on('tab_0', f)\n-- sys.call('vendor.none')\n"),
			("main.lua", "ui.on('tab_0', f)\n--[[ It's\nsys.call('vendor.none') ui.none() ]]"),
			("main.lua", "ui.on('tab_0', f)\n--[==[ ]] sys.call('vendor.none') ]==]"),
		):
			with self.subTest(script=script):
				self.assertEqual(errors(script, file), [])

	def test_strings_open_no_comment(self):
		for file, script in (
			("main.js", "ui.on('tab_0', f); open('http://a'); sys.call('vendor.none');"),
			("main.lua", "ui.on('tab_0', f) open('--[[') sys.call('vendor.none') --]]"),
			("main.lua", "ui.on('tab_0', f) open([[--]]) sys.call('vendor.none')"),
		):
			with self.subTest(script=script):
				found = errors(script, file)
				self.assertEqual(len(found), 1, found)
				self.assertIn("'vendor.none'", found[0])

	def test_a_handler_in_a_comment_does_not_count(self):
		self.assertEqual(len(errors("// ui.on('tab_0', f);")), 1)

	def test_whole_names_are_checked(self):
		for script, name in (
			("ui.on('tab_0', f); ui.find('week_');", "week_"),
			("ui.on('tab_0', f); sys.call('ui.find', 'week_');", "week_"),
			("ui.on('tab_0', f); sys.call('vendor.none');", "vendor.none"),
			("ui.on('tab_', f);", "tab_0"),
			("ui.on('page_' + i, f);", "tab_0"),
		):
			with self.subTest(script=script):
				found = errors(script)
				self.assertEqual(len(found), 1, found)
				self.assertIn(repr(name), found[0])


def prelude(language):
	"""The script text of a framework prelude, without its C string quotes."""
	source = (ROOT / "user" / "script" / f"{language[0]}.c").read_text(encoding="utf-8")
	text = source.split(f"{language[1]}_framework_prelude[] =", 1)[1].split('";\n', 1)[0] + '"'
	return "".join(re.findall(r'"((?:\\.|[^"\\])*)"', text)).replace("\\n", "\n")


def members(text, start, separator):
	"""The names of the object literal that starts there, not those nested in it."""
	names, depth, at = set(), 0, text.index(start) + len(start) - 1
	while True:
		if text[at] in "{([":
			depth += 1
		elif text[at] in "})]":
			depth -= 1
			if not depth:
				return names
		if depth == 1 and text[at] in "{,":
			name = re.match(r"\s*(\w+)" + separator, text[at + 1:])
			if name:
				names.add(name.group(1))
		at += 1


class ApiTablesTest(unittest.TestCase):
	"""An API added to the framework must be added to the tables of aux-app.py as well."""
	NATIVE = ("user/gui/lvgl-script-ui.c", "user/pkgd/app-api.c", "user/apphost/main.c")

	def test_globals_are_those_of_the_preludes(self):
		script = prelude(("javascript", "js"))
		lua = prelude(("lua", "lua"))
		for namespace, known in aux_app.PRELUDE_GLOBAL_APIS.items():
			with self.subTest(namespace=namespace, language="JavaScript"):
				self.assertEqual(members(script, f"globalThis.{namespace}={{", ":"), known)
			with self.subTest(namespace=namespace, language="Lua"):
				found = members(lua, f"{namespace}={{", "=")
				found.update(re.findall(rf"\b{namespace}\.(\w+)=", lua))
				self.assertEqual(found, known)

	def test_native_names_are_known(self):
		names = set()
		for path in self.NATIVE:
			source = (ROOT / path).read_text(encoding="utf-8")
			names.update(re.findall(r'^\s*\{"([a-z]\w*(?:\.\w+)+)",\s*"', source, re.M))
		self.assertGreater(len(names), 60)
		self.assertEqual(names - aux_app.FRAMEWORK_SYS_APIS, set())

	def test_state_and_launch_are_accepted(self):
		self.assertEqual(errors(
			"ui.on('tab_0', f); app.saveState({}); app.restoreState(); app.clearState();\n"
			"app.launch('org.example.other', []); app.on('back', f);"
		), [])

	def test_launch_arguments_are_checked(self):
		def refused(options):
			manifest = {"activities": [{"entry": {"view": "/view.xml"}, "launchArguments": options}]}
			found = aux_app.validate_manifest_dict(manifest, lambda path: True)
			return any("launch argument" in error for error in found)
		self.assertFalse(refused({"-d": "display", "--display": "display", "-g": "text"}))
		for options in ({"-": "none"}, {"-D": "display"}, {"-dd": "display"}, {"--display": "number"}):
			self.assertTrue(refused(options), options)

	def test_saved_passwords_are_pointed_out(self):
		field = "ui.dialog({fields: [{name: 'key', type: 'password'}]}, f);"
		warning = aux_app.saved_password_warning
		self.assertIsNone(warning([field], True))
		self.assertIsNone(warning(["app.saveState({});"], False))
		self.assertIn("incomplete static scan", warning(["app.saveState({});"], True))
		self.assertIsNotNone(warning(["sys.call('state.save', {});", field], False))


class DesktopPrivilegesTest(unittest.TestCase):
	C_VERSION = (
		"[Desktop Entry]\nX-AuxiliaryOS-Capabilities=net_admin\n"
		"X-AuxiliaryOS-Groups=syslog;settings\n"
	)

	def test_order_does_not_matter(self):
		text = (
			"[Desktop Entry]\nX-AuxiliaryOS-Groups = settings;syslog;\n"
			"X-AuxiliaryOS-Capabilities=net_admin\n"
		)
		self.assertEqual(aux_app.compare_desktop_privileges(text, self.C_VERSION), [])
		self.assertEqual(aux_app.compare_desktop_privileges("", "[Desktop Entry]\n"), [])

	def test_differences_are_named(self):
		text = "[Desktop Entry]\nX-AuxiliaryOS-Groups=settings;boot\n"
		self.assertEqual(aux_app.compare_desktop_privileges(text, self.C_VERSION), [
			"X-AuxiliaryOS-Groups: missing syslog",
			"X-AuxiliaryOS-Groups: extra boot",
			"X-AuxiliaryOS-Capabilities: missing net_admin",
		])

	def test_session_identity_needs_the_c_version(self):
		text = "[Desktop Entry]\nX-AuxiliaryOS-Identity=session\n"
		self.assertEqual(aux_app.check_desktop_identity("[Desktop Entry]\n", None), [])
		self.assertEqual(aux_app.check_desktop_identity(text, "terminal.desktop"), [])
		for wrong in (text + "X-AuxiliaryOS-Identity=session\n",
			"[Desktop Entry]\nX-AuxiliaryOS-Identity=root\n"):
			with self.subTest(text=wrong):
				self.assertEqual(
					len(aux_app.check_desktop_identity(wrong, "terminal.desktop")), 1)
		self.assertEqual(len(aux_app.check_desktop_identity(text, None)), 1)
		self.assertEqual(aux_app.compare_desktop_privileges(text, self.C_VERSION), [
			"X-AuxiliaryOS-Groups: missing settings;syslog",
			"X-AuxiliaryOS-Capabilities: missing net_admin",
		])


PO = (
	'msgid ""\nmsgstr "Content-Type: text/plain; charset=UTF-8\\n"\n\n'
	'msgid "Open"\nmsgstr "開啟"\n'
)


class PackTest(unittest.TestCase):
	def test_tests_are_packed_only_when_asked_for(self):
		for options, packed in (([], False), (["--tests"], True)):
			with self.subTest(options=options), tempfile.TemporaryDirectory() as name:
				archive = Path(name) / "calculator.zip"
				# As apps/Makefile adds them; packing does not look into the library.
				program = ROOT / "user/calculator"
				added = {
					"/icons/calculator.svg": ROOT / "data/icons/calculator.svg",
					"/lib/libaux-calculator.so": ROOT / "apps/calculator/native.c",
					"/views/main.xml": program / "calculator.xml",
					"/styles/main.css": program / "calculator.css",
					"/scripts/calculator.lua": program / "calculator.lua",
				}
				files = [f"--add-file={path}={source}" for path, source in added.items()]
				subprocess.run([sys.executable, str(TOOL), "pack", "--quiet", *options, *files,
					str(ROOT / "apps/calculator"), str(archive)], check=True)
				with zipfile.ZipFile(archive) as package:
					self.assertEqual("tests/selftest.lua" in package.namelist(), packed)


@unittest.skipUnless(shutil.which("msgfmt"), "msgfmt is not installed")
class CatalogTest(unittest.TestCase):
	def test_po_files_become_the_package_catalogs(self):
		with tempfile.TemporaryDirectory() as name:
			source = Path(name)
			(source / "po").mkdir()
			(source / "po" / "zh_TW.po").write_text(PO, encoding="utf-8")
			catalogs = aux_app.compile_catalogs(source)
			self.assertEqual(list(catalogs), ["locale/zh_TW.mo"])
			messages = gettext.GNUTranslations(io.BytesIO(catalogs["locale/zh_TW.mo"]))
			self.assertEqual(messages.gettext("Open"), "開啟")

	def test_other_names_are_refused(self):
		with tempfile.TemporaryDirectory() as name:
			source = Path(name)
			(source / "po").mkdir()
			(source / "po" / "chinese.po").write_text(PO, encoding="utf-8")
			with self.assertRaises(SystemExit):
				aux_app.compile_catalogs(source)


class LaunchOptionsTest(unittest.TestCase):
	def test_every_c_option_with_a_value_is_declared(self):
		# pkgd takes the value of an undeclared option for the next argument.
		for app in ("terminal", "log-viewer"):
			source = (ROOT / "user" / app / "options.c").read_text(encoding="utf-8")
			expected = {}
			for name, code in re.findall(r'\{"([a-z-]+)",required_argument,NULL,([^}]+)\}', source):
				kind = "display" if name == "display" else "text"
				expected["--" + name] = kind
				if code.startswith("'"):
					expected["-" + code[1]] = kind
			short = re.search(r'getopt_long\(argc,argv,"([^"]*)"', source)[1]
			manifest = json.loads((ROOT / "apps" / app / "manifest.json").read_text(encoding="utf-8"))
			with self.subTest(app=app):
				self.assertEqual({"-" + flag for flag in re.findall(r"(\w):", short)},
					{name for name in expected if len(name) == 2})
				self.assertEqual(manifest["activities"][0]["launchArguments"], expected)


if __name__ == "__main__":
	unittest.main()
