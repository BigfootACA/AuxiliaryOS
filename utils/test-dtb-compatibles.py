#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise coverage against linked objects, headers and incomplete inputs."""
import pathlib
import subprocess
import tempfile
import textwrap
import unittest


CHECKER = pathlib.Path(__file__).with_name('check-dtb-compatibles.py')
RUNNER = CHECKER.with_name('run-tests.sh')


class CoverageTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = pathlib.Path(self.temporary.name)
        self.driver = self.root / 'kernel/drivers/display.c'
        self.driver.parent.mkdir(parents=True)
        self.driver.write_text('static of_match display_of_match[] = {\n'
                               'OF_MATCH("test,display", NULL),\n};\n')
        self.build = self.root / 'output'
        self.build.mkdir()
        self.config = self.build / '.config'
        self.config.write_text('CONFIG_DISPLAY_MSM=y\n')
        self.dts = self.root / 'test.dts'
        self.dts.write_text('/dts-v1/;\n'
                            '/ {\n'
                            '\tdisplay { compatible = "test,display"; };\n'
                            '};\n')
        self.object = self.build / 'kernel/drivers/display.c.o'
        self.object.parent.mkdir(parents=True)
        self.object.write_bytes(b'object')
        self.archive = self.build / 'kernel.a'

    def archive_objects(self, *objects):
        self.archive.unlink(missing_ok=True)
        subprocess.run(['ar', 'crsT', str(self.archive), *map(str, objects)],
                       check=True, capture_output=True)

    def check_coverage(self, *inputs):
        return subprocess.run(['python3', str(CHECKER), str(self.config),
                               '--tree', str(self.root), '--build-dir', str(self.build),
                               *map(str, inputs or (self.dts,))],
                              text=True, capture_output=True)

    def test_linked_driver(self):
        self.archive_objects(self.object)
        result = self.check_coverage()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('ENABLED test,display', result.stdout)

    def test_symbol_enabled_but_driver_not_linked(self):
        self.archive_objects()
        result = self.check_coverage()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn('MISSING test,display', result.stdout)

    def test_match_in_linked_header(self):
        header = self.driver.with_suffix('.h')
        self.driver.rename(header)
        self.driver.write_text('#include "display.h"\n')
        self.object.with_suffix('.d').write_text(f'{self.object}: {self.driver} {header}\n')
        self.archive_objects(self.object)
        result = self.check_coverage()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('kernel/drivers/display.h', result.stdout)

    def test_config_must_match_build(self):
        self.archive_objects(self.object)
        self.config = self.root / 'other.config'
        self.config.write_text('CONFIG_DISPLAY_MSM=n\n')
        result = self.check_coverage()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('config must match', result.stderr)

    def test_missing_inputs_are_an_error(self):
        self.archive_objects(self.object)
        result = self.check_coverage(self.root / 'missing')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('input does not exist', result.stderr)

    def test_missing_input_does_not_allow_partial_coverage(self):
        self.archive_objects(self.object)
        result = self.check_coverage(self.dts, self.root / 'missing')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('input does not exist', result.stderr)

    def test_unmatched_compatible_is_listed(self):
        self.archive_objects(self.object)
        self.dts.write_text('/dts-v1/;\n'
                            '/ { device { compatible = "test,unknown"; }; };\n')
        result = self.check_coverage()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('UNMATCHED test,unknown', result.stdout)

    def test_disabled_nodes_are_not_checked(self):
        disabled_driver = self.root / 'kernel/drivers/disabled.c'
        disabled_driver.write_text('static of_match disabled_of_match[] = {\n'
                                   'OF_MATCH("test,disabled", NULL),\n};\n')
        self.archive_objects(self.object)
        self.dts.write_text(textwrap.dedent('''\
            /dts-v1/;
            / {
                enabled {
                    compatible = "test,display";
                };
                okay {
                    compatible = "test,okay";
                    status = "okay";
                };
                ok {
                    compatible = "test,ok";
                    status = "ok";
                };
                disabled {
                    compatible = "test,disabled";
                    status = "disabled";
                    child {
                        compatible = "test,disabled-child";
                        status = "okay";
                    };
                };
                failed {
                    compatible = "test,fail";
                    status = "fail";
                };
                reserved {
                    compatible = "test,reserved";
                    status = "reserved";
                };
            };
        '''))
        result = self.check_coverage()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('ENABLED test,display', result.stdout)
        self.assertIn('UNMATCHED test,okay', result.stdout)
        self.assertIn('UNMATCHED test,ok', result.stdout)
        for value in ('test,disabled', 'test,disabled-child',
                      'test,fail', 'test,reserved'):
            self.assertNotIn(value, result.stdout)
        self.assertIn('compatibles: 3\n', result.stdout)
        self.assertIn('disabled nodes: 4\n', result.stdout)

    def test_helper_and_alias_nodes_are_not_devices(self):
        self.archive_objects(self.object)
        self.dts.write_text(textwrap.dedent('''\
            /dts-v1/;
            / {
                #address-cells = <1>;
                #size-cells = <1>;
                compatible = "test,root-board";
                aliases {
                    compatible = "test,alias-helper";
                    serial0 = &serial;
                };
                chosen {
                    compatible = "test,chosen-helper";
                    bootargs = "console=ttyS0";
                };
                memory@80000000 {
                    device_type = "memory";
                    compatible = "test,memory-helper";
                    reg = <0x80000000 0x100000>;
                };
                reserved-memory {
                    compatible = "test,reserved-helper";
                    #address-cells = <1>;
                    #size-cells = <1>;
                    pool@0 {
                        compatible = "test,reserved-child";
                        reg = <0 0x1000>;
                    };
                };
                __symbols__ {
                    serial = "/soc/serial@1000";
                };
                __fixups__ {
                    compatible = "test,fixups-helper";
                };
                __local_fixups__ {
                    compatible = "test,local-fixups-helper";
                };
                soc {
                    serial: serial@1000 {
                        compatible = "test,display";
                    };
                };
            };
        '''))
        result = self.check_coverage()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('ENABLED test,display', result.stdout)
        for value in ('test,alias-helper', 'test,chosen-helper',
                      'test,memory-helper', 'test,reserved-helper',
                      'test,reserved-child', 'test,fixups-helper',
                      'test,local-fixups-helper', 'test,root-board', 'serial0'):
            self.assertNotIn(value, result.stdout)
        self.assertIn('compatibles: 1\n', result.stdout)

    def test_compatible_list_is_fully_checked(self):
        self.archive_objects(self.object)
        self.dts.write_text(textwrap.dedent('''\
            /dts-v1/;
            / {
                display {
                    compatible = "test,display", "test,secondary";
                    status = "ok";
                };
            };
        '''))
        result = self.check_coverage()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('ENABLED test,display', result.stdout)
        self.assertIn('UNMATCHED test,secondary', result.stdout)
        self.assertIn('compatibles: 2\n', result.stdout)

    def test_generated_dtb_input(self):
        self.archive_objects(self.object)
        dtb = self.root / 'test.dtb'
        subprocess.run(['dtc', '-I', 'dts', '-O', 'dtb', '-o', str(dtb),
                        str(self.dts)], check=True, capture_output=True)
        result = self.check_coverage(dtb)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('ENABLED test,display', result.stdout)

    def test_runner_runs_checker_tests(self):
        runner = RUNNER.read_text()
        self.assertIn('python3 "$TOPDIR/utils/test-dtb-compatibles.py"', runner)


if __name__ == '__main__':
    unittest.main()
