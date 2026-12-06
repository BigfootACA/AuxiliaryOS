#!/usr/bin/env python3
import hashlib
import json
import os
import pathlib
import random
import struct
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
COMPILER = pathlib.Path(os.environ['SECPOLC'])
TESTDIR = os.environ['TESTDIR']
BASE = (ROOT / 'tests/secpolc/base.te').read_text()
PREFIX = '''policy_serial 1;
class file { read write }
attribute domain;
type subject, domain;
type object;
bool switch false;
tunable development false;
'''


def sections(data):
    count = struct.unpack_from('<I', data, 24)[0]
    return {struct.unpack_from('<I', data, 80 + index * 24)[0]:
            struct.unpack_from('<QQ', data, 80 + index * 24 + 8)
            for index in range(count)}


def records(data, section, fmt):
    offset, length = sections(data)[section]
    size = struct.calcsize(fmt)
    if length % size:
        raise ValueError('unaligned section')
    return list(struct.iter_unpack(fmt, data[offset:offset + length]))


def validate_fixture(data, previous):
    if len(data) < 80 or data[:8] != b'AUXPOL\x00\x01':
        return False
    version, header, serial, count, reserved = struct.unpack_from('<IIQII', data, 8)
    if version != 1 or count > 64 or header != 80 + count * 24 or header > len(data):
        return False
    if reserved or any(data[64:80]) or serial <= previous:
        return False
    digest = data[32:64]
    if hashlib.sha256(data[:32] + bytes(32) + data[64:]).digest() != digest:
        return False
    seen = set()
    end = header
    for index in range(count):
        section, flags, offset, length = struct.unpack_from('<IIQQ', data, 80 + 24 * index)
        if section in seen or flags & ~1:
            return False
        if (section in range(1, 18) and flags) or (section not in range(1, 18) and not flags & 1):
            return False
        if offset < end or offset > len(data) or length > len(data) - offset:
            return False
        seen.add(section)
        end = offset + length
    if not set(range(1, 18)).issubset(seen):
        return False
    try:
        types = records(data, 4, '<II')
        classes = records(data, 2, '<IIII')
        _, strings_length = sections(data)[1]
        if any(name >= strings_length for name, _, _, _ in classes):
            return False
        for source, target, class_id, _, mask, _, _ in records(data, 7, '<IIIIQII'):
            if source >= len(types) or target >= len(types) or class_id >= len(classes):
                return False
            if mask >> classes[class_id][2]:
                return False
        if any(member[0] >= len(types) for member in records(data, 6, '<I')):
            return False
        if any(op not in range(1, 7) for op, _ in records(data, 11, '<II')):
            return False
        if any(op not in range(1, 12) for op, _ in records(data, 13, '<II')):
            return False
        if any(kind not in range(1, 5) for kind, _, _, _ in records(data, 17, '<IIII')):
            return False
    except (ValueError, struct.error):
        return False
    return True


class CompilerTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(dir=TESTDIR)
        self.work = pathlib.Path(self.directory.name)
        self.output = self.work / 'policy.bin'

    def tearDown(self):
        self.directory.cleanup()

    def compile(self, source, *extra):
        policy = self.work / 'policy.te'
        policy.write_text(source)
        return subprocess.run([str(COMPILER), '-o', str(self.output), *map(str, extra), str(policy)],
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)

    def reject(self, source, message):
        result = self.compile(source)
        self.assertNotEqual(result.returncode, 0, result.stderr)
        self.assertIn(message, result.stderr)
        self.assertFalse(self.output.exists())

    def test_audit2allow_generates_safe_compilable_rules(self):
        denial = {'type': 'AVC_DENIED', 'scontext': 'system_u:system_r:app_t:s0',
                  'tcontext': 'system_u:object_r:data_t:s0:c0', 'tclass': 'file',
                  'perms': 'read open'}
        records = [denial, denial, dict(denial, type='CAP_DENIED'),
                   dict(denial, scontext='unknown'),
                   dict(denial, perms='read }; allow attacker attacker:file write;'),
                   dict(denial, tclass='file;evil')]
        audit = self.work / 'audit.jsonl'
        audit.write_text('\n'.join(map(json.dumps, records)) + '\n{malformed\n')
        result = subprocess.run([str(COMPILER), '--audit2allow', str(audit)],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, 'allow app_t data_t:file { read open };\n')
        declarations = 'policy_serial 1;\nclass file { read open }\ntype app_t;\ntype data_t;\n'
        compiled = self.compile(declarations + result.stdout)
        self.assertEqual(compiled.returncode, 0, compiled.stderr)
        self.assertTrue(validate_fixture(self.output.read_bytes(), 0))

    def test_audit2allow_file_output_and_source_protection(self):
        audit = self.work / 'audit.jsonl'
        content = json.dumps({'type': 'AVC_DENIED', 'scontext': 'u:r:app_t:s0',
                              'tcontext': 'u:r:data_t:s0', 'tclass': 'file',
                              'perms': 'read'}) + '\n'
        audit.write_text(content)
        draft = self.work / 'draft.te'
        result = subprocess.run([str(COMPILER), '--audit2allow', '-o', str(draft), str(audit)],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(draft.read_text(), 'allow app_t data_t:file { read };\n')

        result = subprocess.run([str(COMPILER), '--audit2allow', '-o', str(audit), str(audit)],
                                capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(audit.read_text(), content)
        hardlink = self.work / 'hardlink.jsonl'
        os.link(audit, hardlink)
        result = subprocess.run([str(COMPILER), '--audit2allow', '-o', str(hardlink), str(audit)],
                                capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(audit.read_text(), content)
        result = subprocess.run([str(COMPILER), '--audit2allow', '-'], input=content,
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, 'allow app_t data_t:file { read };\n')
        result = subprocess.run([str(COMPILER), '--audit2allow', '-o', str(draft),
                                 str(self.work / 'missing.jsonl')],
                                capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(draft.read_text(), 'allow app_t data_t:file { read };\n')

    def test_audit2allow_reports_unknown_context_and_preserves_neverallow(self):
        audit = self.work / 'audit.jsonl'
        audit.write_text('\n'.join(map(json.dumps, [
            {'type': 'AVC_DENIED', 'seq': 1, 'scontext': 'unknown',
             'tcontext': 'unknown', 'tclass': 'security', 'perms': 'task_kill'},
            {'type': 'CAP_DENIED', 'seq': 2, 'scontext': 'unknown',
             'tcontext': 'unknown', 'tclass': 'capability', 'perms': 'sys_time'},
            {'type': 'AVC_DENIED', 'seq': 3, 'scontext': 'u:r:app_t:s0',
             'tcontext': 'u:r:data_t:s0', 'tclass': 'file', 'perms': 'read'},
        ])) + '\n')
        result = subprocess.run([str(COMPILER), '--audit2allow', str(audit)],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('skipped 1', result.stderr)
        self.assertEqual(result.stdout, 'allow app_t data_t:file { read };\n')
        policy = ('policy_serial 1;\nclass file { read write }\n'
                  'type app_t;\ntype data_t;\n'
                  'neverallow app_t data_t:file { read };\n')
        compiled = self.compile(policy + result.stdout)
        self.assertNotEqual(compiled.returncode, 0, compiled.stderr)
        self.assertIn('neverallow', compiled.stderr)

    def test_binary_and_reports(self):
        report, header, digest = (self.work / name for name in ('report', 'classes.h', 'digest'))
        result = self.compile(BASE, '--report', report, '--header', header, '--sha256', digest)
        self.assertEqual(result.returncode, 0, result.stderr)
        data = self.output.read_bytes()
        self.assertTrue(validate_fixture(data, 0))
        self.assertEqual(data[32:64].hex(), digest.read_text().strip())
        self.assertIn('allow data_t:file { read }', report.read_text())
        self.assertIn('development not', report.read_text())
        self.assertIn('#define AUXPOL_CLASS_FILE 0U', header.read_text())
        self.assertIn('#define AUXPOL_PERM_0_FILE_READ (UINT64_C(1) << 0)', header.read_text())
        self.assertIn('X(0, file, 3)', header.read_text())
        self.assertIn('X(0, 0, file, read)', header.read_text())
        self.assertEqual(len(records(data, 8, '<IIIIII')), 2)
        self.assertEqual(len(records(data, 12, '<IIIIQ')), 1)
        self.assertEqual(len(records(data, 14, '<I')), 2)
        self.assertEqual(len(records(data, 15, '<IIII')), 1)
        self.assertEqual(len(records(data, 16, '<I')), 2)
        self.assertEqual(len(records(data, 9, '<II')), 1)
        contexts = records(data, 17, '<IIII')
        self.assertEqual([item[0] for item in contexts], [1, 2, 3, 4])
        strings_offset, _ = sections(data)[1]
        context_offset = strings_offset + contexts[0][2]
        context_end = data.index(b'\x00', context_offset)
        self.assertEqual(data[context_offset:context_end], b'system_u:object_r:data_t:s0:c0,c1')
        compile_header = subprocess.run(['cc', '-std=c11', '-Werror', '-fsyntax-only', '-x', 'c',
                                         str(header)], capture_output=True, text=True)
        self.assertEqual(compile_header.returncode, 0, compile_header.stderr)

    def test_deterministic_and_path_order(self):
        first = self.work / 'a.te'
        second = self.work / 'z.te'
        first.write_text(PREFIX)
        second.write_text('allow subject object:file read;\n')
        cmd = [str(COMPILER), '-o', str(self.output)]
        run = subprocess.run(cmd + [str(second), str(first)], capture_output=True)
        self.assertEqual(run.returncode, 0, run.stderr)
        first_bytes = self.output.read_bytes()
        run = subprocess.run(cmd + [str(first), str(second)], capture_output=True)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(first_bytes, self.output.read_bytes())

    def test_tree_base_classes(self):
        result = subprocess.run([str(COMPILER), '-o', str(self.output),
                                 str(ROOT / 'data/security/00-classes.te'),
                                 str(ROOT / 'tests/secpolc/tree-policy.te')],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        data = self.output.read_bytes()
        self.assertEqual(len(records(data, 2, '<IIII')), 27)
        self.assertTrue(validate_fixture(data, 0))

    def test_file_context_prefix_records(self):
        source = PREFIX + 'level s0 {}; file_context "/tmp/new" system_u:object_r:object:s0;'
        result = self.compile(source)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(records(self.output.read_bytes(), 17, '<IIII')[0][0], 5)
        self.output.unlink()
        for path in ('/tmp/*', '/tmp/../new', '/tmp/new/', '/tmp/(new|old)'):
            self.reject(PREFIX + 'level s0 {}; file_context "' + path +
                        '" system_u:object_r:object:s0;', 'invalid context path')

    def test_neverallow_both_boolean_branches(self):
        for body in ('if (switch) { allow subject object:file write; }',
                     'if (switch) { } else { allow subject object:file write; }',
                     'if (switch and false) { allow subject object:file write; }'):
            with self.subTest(body=body):
                self.reject(PREFIX + 'neverallow subject object:file write;\n' + body, 'neverallow violation')

    def test_neverallow_all_source_branches(self):
        deny = 'neverallow subject object:file write;'
        allow = 'allow subject object:file write;'
        cases = (
            deny + allow,
            'if (false) { ' + deny + ' }' + allow,
            'if (development) { ' + deny + ' }' + allow,
            'if (true) { } else { ' + deny + ' }' + allow,
            'if (switch) { ' + deny + ' }' + allow,
            'if (switch and false) { ' + deny + ' }' + allow,
            'if (false) { ' + deny + ' } else { '
            'neverallow subject object:file read; }' + allow,
            'if (false) { ' + deny + ' } else { '
            'neverallow subject object:file read; }'
            'allow subject object:file { read write };',
            deny + 'if (development) { ' + allow + ' }',
            'if (false) { ' + deny + allow + ' }',
            'if (false) { if (switch) { ' + deny + ' } }' + allow,
        )
        for source in cases:
            with self.subTest(source=source):
                self.output.unlink(missing_ok=True)
                self.reject(PREFIX + source, 'neverallow violation')

    def test_compiled_out_tunable(self):
        result = self.compile(PREFIX + '''neverallow subject object:file write;
if (development) { allow subject object:file read;
                   auditallow subject object:file write;
                   dontaudit subject object:file write; }
else { allow subject object:file read; }
''')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(records(self.output.read_bytes(), 7, '<IIIIQII')), 1)

    def test_runtime_boolean_expressions(self):
        source = PREFIX + '''bool other true;
if (switch and not other) { allow subject object:file read; }
else { allow subject object:file write; }
'''
        result = self.compile(source)
        self.assertEqual(result.returncode, 0, result.stderr)
        data = self.output.read_bytes()
        conditions = records(data, 10, '<II')
        nodes = records(data, 11, '<II')
        rules = records(data, 7, '<IIIIQII')
        self.assertEqual(len(rules), 2)
        for switch in (False, True):
            for other in (False, True):
                values = (switch, other)
                enabled = []
                for rule in rules:
                    first, count = conditions[rule[5]]
                    stack = []
                    for opcode, argument in nodes[first:first + count]:
                        if opcode == 1:
                            stack.append(values[argument])
                        elif opcode == 2:
                            stack.append(not stack.pop())
                        else:
                            right, left = stack.pop(), stack.pop()
                            stack.append({3: lambda: left and right, 4: lambda: left or right,
                                          5: lambda: left != right, 6: lambda: left == right}[opcode]())
                    self.assertEqual(len(stack), 1)
                    if stack[0]:
                        enabled.append(rule[4])
                self.assertEqual(enabled, [1 if switch and not other else 2])

    def test_runtime_transitions_rejected_and_tunables_folded(self):
        self.reject(PREFIX + 'if (switch) { type_transition subject object:file subject; }',
                    'runtime conditional transitions')
        result = self.compile(PREFIX + '''if (development) {
type_transition subject object:file subject;
} else { type_transition subject object:file object; }
''')
        self.assertEqual(result.returncode, 0, result.stderr)
        transitions = records(self.output.read_bytes(), 8, '<IIIIII')
        self.assertEqual(len(transitions), 1)
        self.assertEqual(transitions[0][4], 1)

    def test_attributes_include_later_types(self):
        self.reject('''policy_serial 1; class file { write } attribute domain;
type object; neverallow domain object:file write;
type late, domain; allow late object:file write;
''', 'neverallow violation')

    def test_complement_includes_later_types(self):
        self.reject('''policy_serial 1; class file { write } type excluded; type object;
neverallow ~{ excluded } object:file write;
type late; allow late object:file write;
''', 'neverallow violation')

    def test_self(self):
        self.reject(PREFIX + 'neverallow domain self:file write; allow subject subject:file write;',
                    'neverallow violation')

    def test_errors(self):
        cases = [
            (PREFIX + 'allow missing object:file read;', 'unknown type'),
            (PREFIX + 'allow subject object:missing read;', 'unknown class'),
            (PREFIX + 'allow subject object:file missing;', 'unknown permission'),
            (PREFIX + 'type subject;', 'duplicate name'),
            (PREFIX + 'type self;', 'reserved name'),
            (PREFIX + 'attribute t1;', 'reserved name'),
            (PREFIX + 'class FILE { read }', 'class header name collision'),
            (PREFIX + 'class sock { read READ }', 'duplicate permission'),
            (PREFIX + 'type other, missing;', 'unknown attribute'),
            (PREFIX + 'if (missing) {}', 'unknown boolean'),
            (PREFIX + 'allow subject object:file { };', 'unknown permission'),
            (PREFIX + 'type_transition subject object:file object;'
                      'type_transition subject object:file subject;', 'duplicate transition'),
            (PREFIX + 'if (switch) { constrain file read (t1 == subject); }',
             'runtime conditional constraints'),
            (PREFIX + 'mls_constrain file read (u1 dom u2);', 'incompatible constraint'),
            (PREFIX + 'mls_constrain file read (t1 == missing);', 'unknown constraint operand'),
            (PREFIX + 'mls_constrain file read (subject == object);', 'type constraint requires a variable'),
            (PREFIX + 'file_context "/x" system_u:object_r:object:s0', 'unknown context level'),
            (PREFIX + 'category c0; level s0 { missing };', 'unknown category'),
            (PREFIX + 'category c0; level s0 { c0 c0 };', 'duplicate category'),
            (PREFIX + 'level s0 {}; ipcbus_context "/x" other:object_r:object:s0',
             'unknown context user'),
            (PREFIX + 'level s0 {}; ipcbus_context "/../x" system_u:object_r:object:s0',
             'invalid context path'),
            (PREFIX + 'level s0 {}; ipcbus_context "/x" system_u:object_r:missing:s0',
             'unknown context type'),
            (PREFIX + 'level s0 {}; ipcbus_context "/x" system_u:object_r:object:s1',
             'unknown context level'),
            (PREFIX + 'category c0; level s0 {}; ipcbus_context "/x" system_u:object_r:object:s0:c0',
             'unknown or disallowed context category'),
            (PREFIX + 'level s0 {}; ipcbus_context "/x" system_u:object_r:object:s0;'
                      'ipcbus_context "/x" system_u:object_r:object:s0;', 'duplicate context'),
            (PREFIX + 'level s0 {}; device_context "/dev/input/event?" system_u:object_r:object:s0;',
             'invalid context path'),
            (PREFIX + 'policy_serial 2;', 'duplicate policy_serial'),
            (PREFIX.replace('policy_serial 1;', 'policy_serial 0;'), 'invalid policy serial'),
            (PREFIX.replace('policy_serial 1;', ''), 'missing policy_serial'),
            (PREFIX + 'class many { ' + ' '.join('p%d' % i for i in range(65)) + ' }',
             'too many permissions'),
        ]
        for source, message in cases:
            with self.subTest(message=message):
                self.reject(source, message)

    def test_expression_limits(self):
        expression = ' or '.join(['(t1 == subject)'] * 22)
        self.reject(PREFIX + 'mls_constrain file read (' + expression + ');', 'expression too large')
        expression = 'not ' * 66 + '(t1 == subject)'
        self.reject(PREFIX + 'mls_constrain file read (' + expression + ');', 'nesting too deep')

    def test_constraint_stack_boundary(self):
        expression = '(t1 == subject)'
        for _ in range(14):
            expression = '(t1 == subject and ' + expression + ')'
        result = self.compile(PREFIX + 'mls_constrain file read (' + expression + ');')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.output.unlink()
        expression = '(t1 == subject and ' + expression + ')'
        self.reject(PREFIX + 'mls_constrain file read (' + expression + ');', 'stack exceeds 16')

    def test_failed_compile_preserves_existing_policy(self):
        self.output.write_bytes(b'old policy')
        result = self.compile(PREFIX + 'allow missing object:file read;')
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.output.read_bytes(), b'old policy')

    def test_output_does_not_overwrite_source_or_report(self):
        source = self.work / 'input.te'
        source.write_text(BASE)
        result = subprocess.run([str(COMPILER), '-o', str(source), str(source)], capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(source.read_text(), BASE)
        result = self.compile(BASE, '--report', self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        result = self.compile(BASE, '--report', str(self.work) + '/./policy.bin')
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())

    def test_reusable_corpus(self):
        result = self.compile(BASE)
        self.assertEqual(result.returncode, 0, result.stderr)
        target = self.work / 'corpus'
        result = subprocess.run(['python3', str(ROOT / 'tests/secpolc/make-corpus.py'),
                                 str(self.output), str(target)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest = json.loads((target / 'manifest.json').read_text())
        self.assertGreaterEqual(len(manifest), 20)
        for item in manifest:
            with self.subTest(fixture=item['file']):
                self.assertEqual(validate_fixture((target / item['file']).read_bytes(),
                                                  item['previous_serial']), item['accepted'])

    def test_mutated_source_inputs(self):
        generator = random.Random(236)
        alphabet = 'abcdefghijklmnopqrstuvwxyz0123456789{}();:*,!~#\n '
        for iteration in range(128):
            source = list(BASE)
            for _ in range(1 + iteration % 4):
                position = generator.randrange(len(source))
                source[position] = generator.choice(alphabet)
            self.output.unlink(missing_ok=True)
            result = self.compile(''.join(source))
            self.assertGreaterEqual(result.returncode, 0, result.stderr)
            self.assertNotIn('Sanitizer', result.stderr)
            if result.returncode == 0:
                self.assertTrue(validate_fixture(self.output.read_bytes(), 0))
            else:
                self.assertFalse(self.output.exists())


if __name__ == '__main__':
    unittest.main(verbosity=2)
