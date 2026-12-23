#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check which script names aux-app.py holds against the view, and its catalogs."""
import gettext
import importlib.util
import io
from pathlib import Path
import shutil
import tempfile
import unittest


TOOL = Path(__file__).resolve().parent / "aux-app.py"
SPEC = importlib.util.spec_from_file_location("aux_app", TOOL)
aux_app = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(aux_app)

VIEW = (
	'<component><view name="root"><lv_label name="week_0"/>'
	'<lv_event-call_function trigger="clicked" callback="tab_0"/>'
	'</view></component>'
)
MANIFEST = {"id": "org.example.names", "activities": [
	{"id": "main", "entry": {"view": "/view.xml", "script": "/main.js"}},
]}


def errors(script):
	files = {"view.xml": VIEW, "main.js": script}
	return aux_app.validate_script_apis(MANIFEST, files.__getitem__, files.__contains__)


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


if __name__ == "__main__":
	unittest.main()
