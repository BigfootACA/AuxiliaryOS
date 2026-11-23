#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Regressions for declarations which the method-policy audit must reject."""
import contextlib
import importlib.util
import io
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location(
    'policy', Path(__file__).with_name('test-ipcbus-method-policy.py'))
policy = importlib.util.module_from_spec(spec)
spec.loader.exec_module(policy)


class Declarations(unittest.TestCase):
    def check_source(self, source, rejected, path='kernel/example.c'):
        with patch.object(policy, 'sources', lambda revision: [(path, source)]), \
                patch.object(sys, 'argv', ['policy']), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(bool(policy.main()), rejected)

    def test_descriptor_requires_both_fields(self):
        for fields in ['', '.mode=0555,', '.group=0,']:
            with self.subTest(fields=fields):
                self.check_source('static const kobject_bus_method methods[]={'
                                  '{.name="Act",.call=act,' + fields + '}};', True)

    def test_descriptor_requires_execution(self):
        for mode in ['0', '0444']:
            with self.subTest(mode=mode):
                self.check_source('static const kobject_bus_method methods[]={'
                                  '{.name="Act",.call=act,.mode=' + mode + ',.group=0}};', True)

    def test_declared_descriptor(self):
        self.check_source('static const kobject_bus_method methods[]={'
                          '{.name="Act",.call=act,.mode=0750,.group=IPCBUS_GROUP_NETADMIN}};', False)

    def test_capability_only_descriptor(self):
        self.check_source('static const kobject_bus_method methods[]={'
                          '{.name="Act",.call=act,.mode=0600,.group=0}};', False)

    def test_implicit_direct_publisher(self):
        self.check_source('ipcbus_kmethod_create("/kernel/test","Act",act,0,&method);', True)

    def test_system_only_descriptor(self):
        for mode, rejected in [('IPCBUS_SYSTEM_ONLY | 0500', False),
                               ('IPCBUS_SYSTEM_ONLY | 0400', True),
                               ('IPCBUS_ADMIN_ONLY | 0500', False),
                               ('IPCBUS_ADMIN_ONLY | 0400', True),
                               ('IPCBUS_SYSTEM_ONLY', True),
                               ('UNKNOWN_ACCESS | 0500', True)]:
            with self.subTest(mode=mode):
                self.check_source('static const kobject_bus_method methods[]={'
                                  '{.name="Act",.call=act,.mode=' + mode + ',.group=0}};', rejected)

    def test_user_publisher_requires_policy(self):
        self.check_source('ipcbus_create_method(bus,path,"Act",act,0);', True, 'user/service/main.c')
        self.check_source('ipcbus_set_mode(bus,0500);'
                          'ipcbus_create_method(bus,path,"Act",act,0);', False, 'user/service/main.c')


if __name__ == '__main__':
    unittest.main()
