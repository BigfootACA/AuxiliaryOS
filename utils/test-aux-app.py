#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check which names in package scripts aux-app.py holds against the view."""
import importlib.util
from pathlib import Path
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


if __name__ == "__main__":
	unittest.main()
