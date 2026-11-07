#!/usr/bin/env python3
"""Runner contract tests; no Go compilation, native build, or package download."""
import importlib.util
import json
from pathlib import Path
import shlex
import tempfile
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location('run_grocksdb', Path(__file__).with_name('run_grocksdb.py'))
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


class GoRunnerTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='axiom-go-runner-test-')
        self.addCleanup(self.directory.cleanup)
        self.build = Path(self.directory.name) / 'build with spaces'
        self.build.mkdir()
        self.source = Path('/source with spaces')
        (self.build / 'CMakeCache.txt').write_text(
            'CMAKE_C_COMPILER:FILEPATH=/native tools/gcc\n'
            'CMAKE_CXX_COMPILER:FILEPATH=/native tools/g++\n')
        self.arguments = ['c++', '-O3', '-DNDEBUG', 'test.c.o', '-o', 'test_rocksdb_c',
                          'libaxiom_rocksdb_c.a', 'libaxiom_c.a', '/system/liburing.so.2',
                          '-L/system/lib', '-lpthread']

    def prepare(self, flags=(), environ=None):
        return runner.prepare_run('/tools/go', self.source, self.build,
                                  [*self.arguments, *flags], environ or {})

    def test_release_command_and_environment_are_unchanged(self):
        original = {'PATH': '/bin', 'CC': '/ambient/gcc', 'CGO_CFLAGS': '-old',
                    'CGO_LDFLAGS': '-old-link', 'GOFLAGS': '-trimpath'}
        command, env, notices = self.prepare(environ=original)
        self.assertEqual(command, ['/tools/go', 'test', '-mod=readonly', '-count=1',
                                   '-parallel=1', '-v', './...'])
        expected = dict(original)
        expected['CGO_ENABLED'] = '1'
        expected['CGO_CFLAGS'] = shlex.join(['-I/source with spaces/include/compat',
                                            '-I/source with spaces/include'])
        expected['CGO_LDFLAGS'] = shlex.join([
            str(self.build / 'libaxiom_rocksdb_c.a'), str(self.build / 'libaxiom_c.a'),
            '/system/liburing.so.2', '-L/system/lib', '-lpthread',
            '-lstdc++', '-pthread', '-ldl', '-lm'])
        self.assertEqual(env, expected)
        self.assertEqual(notices, [])

    def test_cmake_rpath_and_dtags_keep_native_link_order(self):
        path = self.build / 'CMakeFiles/test_rocksdb_c.dir/link.txt'
        path.parent.mkdir(parents=True)
        arguments = ['c++', '-O3', '-Wl,--enable-new-dtags', 'libaxiom_rocksdb_c.a',
                     '-Wl,-rpath,/first/private/lib', '/second/private/liburing.so.2',
                     '-Wl,--disable-new-dtags,-rpath,/second/private/lib', '-lpthread']
        path.write_text(shlex.join(arguments) + '\n')
        _, env, notices = runner.prepare_run('/tools/go', self.source, self.build,
                                            runner.read_link_arguments(self.build), {})
        self.assertEqual(shlex.split(env['CGO_LDFLAGS']), [
            '-Wl,--enable-new-dtags', str(self.build / 'libaxiom_rocksdb_c.a'),
            '-Wl,-rpath,/first/private/lib', '/second/private/liburing.so.2',
            '-Wl,--disable-new-dtags,-rpath,/second/private/lib', '-lpthread',
            '-lstdc++', '-pthread', '-ldl', '-lm'])
        self.assertEqual(notices, [])
        self.assertNotIn('rpath', env['CGO_CFLAGS'])

    def test_runtime_path_forms_retain_exact_arguments(self):
        forms = [
            ['-Wl,--rpath,/private lib'], ['-Wl,-rpath=/private lib'],
            ['-Wl,--rpath=$ORIGIN/../private lib'],
            ['-Wl,-rpath', '-Wl,/private lib'],
            ['-Wl,--disable-new-dtags,-rpath', '-Wl,/private lib'],
            ['-Xlinker', '-rpath', '-Xlinker', '/private lib'],
            ['-Xlinker', '--rpath=/private lib'],
            ['-Xlinker', '--disable-new-dtags', '-Xlinker', '--enable-new-dtags'],
            ['-Wl,-rpath,/first,-rpath,/second,--disable-new-dtags']]
        for flags in forms:
            with self.subTest(flags=flags):
                libraries, instrumentation, runtime = runner.extract_flags(
                    [*self.arguments, *flags], self.build)
                self.assertEqual(libraries[-len(flags):], flags)
                self.assertEqual(instrumentation, [])
                self.assertEqual(runtime, [])

    def test_quoted_cmake_rpath_preserves_spaces_and_literal_origin(self):
        path = self.build / 'CMakeFiles/test_rocksdb_c.dir/link.txt'
        path.parent.mkdir(parents=True)
        path.write_text(shlex.join(self.arguments) + ' -Wl,-rpath,"/private library:$ORIGIN/../lib"\n')
        arguments = runner.read_link_arguments(self.build)
        self.assertEqual(arguments[-1], '-Wl,-rpath,/private library:$ORIGIN/../lib')
        _, env, _ = runner.prepare_run('/tools/go', self.source, self.build, arguments, {})
        self.assertIn("'-Wl,-rpath,/private library:$ORIGIN/../lib'", env['CGO_LDFLAGS'])
        self.assertEqual(shlex.split(env['CGO_LDFLAGS'])[-5:],
                         [arguments[-1], '-lstdc++', '-pthread', '-ldl', '-lm'])

    def test_go_whole_argument_quotes_handle_apostrophe_without_shell_concatenation(self):
        flag = "-Wl,-rpath,/private owner's library"
        _, env, _ = self.prepare([flag])
        # Go quoted.Split does not concatenate shell's '\'' escaping sequence.
        self.assertIn('"' + flag + '"', env['CGO_LDFLAGS'])
        self.assertNotIn("'\"'\"'", env['CGO_LDFLAGS'])
        with self.assertRaisesRegex(RuntimeError, 'both quote types'):
            self.prepare(['-Wl,-rpath,/a\'b"c library'])

    def test_incomplete_or_ambiguous_runtime_paths_are_rejected(self):
        malformed = [
            ['-Wl,-rpath'], ['-Wl,-rpath,'], ['-Wl,--rpath='],
            ['-Wl,-rpath,--disable-new-dtags'], ['-Wl,-rpath', '-lpthread'],
            ['-Wl,-rpath', '-Wl,'], ['-Wl,-rpath', '-Wl,/one,/two'],
            ['-Xlinker', '-rpath'], ['-Xlinker', '-rpath', '/private/lib'],
            ['-Xlinker', '-rpath', '-Xlinker', ''],
            ['-Xlinker', '-rpath', '-Xlinker', '--enable-new-dtags'],
            ['-Wl,--no-undefined,-rpath,/private/lib']]
        for flags in malformed:
            with self.subTest(flags=flags), self.assertRaisesRegex(RuntimeError, 'CMake runtime'):
                self.prepare(flags)

    def test_unrelated_compiler_and_linker_flags_are_not_forwarded(self):
        _, env, _ = self.prepare(['-O0', '-DNDEBUG', '-Wl,--as-needed',
                                  '-Wl,-rpath-link,/linktime-only/lib.so'])
        for flag in ('-O0', '-DNDEBUG', '-Wl,--as-needed', '-Wl,-rpath-link,/linktime-only/lib.so'):
            self.assertNotIn(flag, shlex.split(env['CGO_LDFLAGS']))
        self.assertFalse(any('linktime-only' in flag for flag in shlex.split(env['CGO_LDFLAGS'])))

    def test_ninja_rpath_fragments_keep_dtags_order(self):
        replies = self.build / '.cmake/api/v1/reply'
        replies.mkdir(parents=True)
        flags = ['-Wl,--enable-new-dtags', '-Wl,-rpath,/private lib:$ORIGIN',
                 '-Wl,--disable-new-dtags']
        data = {
            'index-1.json': {'reply': {'codemodel-v2': {'jsonFile': 'model.json'}}},
            'model.json': {'configurations': [{'targets': [
                {'name': 'test_rocksdb_c', 'jsonFile': 'target.json'}]}]},
            'target.json': {'link': {'commandFragments': [
                {'role': 'flags', 'fragment': shlex.join(flags[:2])},
                {'role': 'libraries', 'fragment': 'libaxiom_rocksdb_c.a'},
                {'role': 'flags', 'fragment': flags[2]}]}}}
        for name, value in data.items():
            (replies / name).write_text(json.dumps(value))
        arguments = runner.read_link_arguments(self.build)
        self.assertEqual(arguments, [*flags[:2], 'libaxiom_rocksdb_c.a', flags[2]])
        _, env, _ = runner.prepare_run('/tools/go', self.source, self.build, arguments, {})
        self.assertEqual(shlex.split(env['CGO_LDFLAGS'])[:4],
                         [*flags[:2], str(self.build / 'libaxiom_rocksdb_c.a'), flags[2]])

    def test_asan_ubsan_retains_instrumentation_and_fatal_recovery_policy(self):
        flags = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                 '-fno-omit-frame-pointer', '-static-libasan']
        with patch.object(runner.subprocess, 'check_output', return_value='gcc (GCC) 15.2.0\n'):
            command, env, notices = self.prepare(flags, {'CC': '/wrong/compiler'})
        self.assertEqual(command[2], '-asan')
        cflags, ldflags = shlex.split(env['CGO_CFLAGS']), shlex.split(env['CGO_LDFLAGS'])
        self.assertEqual(cflags[2:], flags[:-1])
        self.assertEqual(ldflags[-4:], flags)
        self.assertEqual(shlex.split(env['CC']), ['/native tools/gcc'])
        self.assertEqual(shlex.split(env['CXX']), ['/native tools/g++'])
        self.assertNotIn('-static-libasan', cflags)
        self.assertTrue(notices)

    def test_ordered_disable_does_not_select_go_asan(self):
        flags = ['-fsanitize=address,undefined', '-fno-sanitize=address',
                 '-fsanitize-recover=undefined', '-fno-sanitize-recover=all']
        command, env, _ = self.prepare(flags)
        self.assertNotIn('-asan', command)
        self.assertEqual(shlex.split(env['CGO_CFLAGS'])[2:], flags)
        self.assertEqual(runner.active_sanitizers(flags), {'undefined'})
        self.assertEqual(runner.active_sanitizers([*flags, '-fno-sanitize=all']), set())

    def test_native_gcc_tsan_uses_cgo_annotations_and_fatal_reports_without_go_race(self):
        flags = ['-fsanitize=thread,undefined', '-fno-sanitize-recover=all']
        with patch.object(runner.subprocess, 'check_output', side_effect=['-trimpath\n', 'gcc (GCC) 13\n']):
            command, env, notices = self.prepare(flags, {
                'TSAN_OPTIONS': 'history_size=7:halt_on_error=0:second_deadlock_stack=1'})
        self.assertIn('-installsuffix=tsan', command)
        self.assertNotIn('-race', command)
        self.assertIn('-fsanitize=thread', shlex.split(env['CGO_CFLAGS']))
        self.assertIn('-fsanitize=thread,undefined', shlex.split(env['CGO_CFLAGS']))
        self.assertIn('-static-libtsan', shlex.split(env['CGO_LDFLAGS']))
        self.assertIn('-fPIC', shlex.split(env['CGO_CFLAGS']))
        self.assertEqual(env['TSAN_OPTIONS'],
                         'history_size=7:halt_on_error=0:second_deadlock_stack=1:halt_on_error=1')
        self.assertTrue(any('can hide races' in notice for notice in notices))
        for key in ('CC', 'CXX', 'CGO_CFLAGS', 'CGO_LDFLAGS', 'TSAN_OPTIONS'):
            self.assertIn('grocksdb: ' + key + '=' + env[key], notices)

    def test_native_clang_tsan_does_not_add_gcc_runtime_flags(self):
        with patch.object(runner.subprocess, 'check_output', side_effect=['-race=false\n', 'clang version 19\n']):
            _, env, _ = self.prepare(['-fsanitize=thread'])
        self.assertNotIn('-static-libtsan', shlex.split(env['CGO_LDFLAGS']))
        self.assertEqual(env['TSAN_OPTIONS'], 'halt_on_error=1')

    def test_go_race_and_native_tsan_are_rejected_before_compiling(self):
        for flags in ('-race', '-trimpath -race=true'):
            with self.subTest(flags=flags), patch.object(runner.subprocess, 'check_output', return_value=flags) as probe:
                with self.assertRaisesRegex(RuntimeError, 'incompatible ABIs'):
                    self.prepare(['-fsanitize=thread'])
                self.assertEqual(probe.call_count, 1)

    def test_successful_tsan_error_exit_is_rejected(self):
        with patch.object(runner.subprocess, 'check_output', side_effect=['', 'gcc (GCC) 13']):
            with self.assertRaisesRegex(RuntimeError, 'hide native sanitizer failures'):
                self.prepare(['-fsanitize=thread'], {'TSAN_OPTIONS': 'exitcode=0'})

    def test_make_link_command_preserves_quoted_paths_and_flags(self):
        path = self.build / 'CMakeFiles/test_rocksdb_c.dir/link.txt'
        path.parent.mkdir(parents=True)
        arguments = [*self.arguments, '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
        path.write_text(shlex.join(arguments) + '\n')
        self.assertEqual(runner.read_link_arguments(self.build), arguments)

    def test_ninja_file_api_retains_flags_from_separate_fragments(self):
        replies = self.build / '.cmake/api/v1/reply'
        replies.mkdir(parents=True)
        data = {
            'index-1.json': {'reply': {'codemodel-v2': {'jsonFile': 'model.json'}}},
            'model.json': {'configurations': [{'targets': [
                {'name': 'test_rocksdb_c', 'jsonFile': 'target.json'}]}]},
            'target.json': {'link': {'commandFragments': [
                {'role': 'flags', 'fragment': '-fsanitize=address,undefined -fno-sanitize-recover=all'},
                {'role': 'libraries', 'fragment': shlex.join(self.arguments[6:])}]}}
        }
        for name, value in data.items():
            (replies / name).write_text(json.dumps(value))
        arguments = runner.read_link_arguments(self.build)
        with patch.object(runner.subprocess, 'check_output', return_value='gcc (GCC) 15.2.0\n'):
            command, env, _ = runner.prepare_run('/tools/go', self.source, self.build, arguments, {})
        self.assertIn('-asan', command)
        self.assertIn('-fsanitize=address,undefined', shlex.split(env['CGO_LDFLAGS']))
        self.assertIn(str(self.build / 'libaxiom_rocksdb_c.a'), shlex.split(env['CGO_LDFLAGS']))

    def test_missing_native_archive_is_an_error(self):
        with self.assertRaisesRegex(RuntimeError, 'compatibility library'):
            runner.extract_flags(['-fsanitize=address', '/wrong/lib.a'], self.build)


class AsanCompilerIdentityTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix='axiom-go-compiler-identity-')
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.binary = self.root / 'native-gcc-binary'
        self.binary.write_text('fixture: probes are mocked, no compiler is executed\n')
        self.cc, self.gcc = self.root / 'cc', self.root / 'gcc'
        self.cc.symlink_to(self.binary)
        self.env = {'CC': str(self.cc), 'PATH': str(self.root)}

    def probe(self, command, **kwargs):
        path, flag = command
        self.assertEqual(kwargs['env']['LC_ALL'], 'C')
        if flag == '--version':
            return Path(path).name + ' (fixture) 15.2.0\nCopyright Free Software Foundation\n'
        if flag == '-dumpmachine':
            return 'x86_64-linux-gnu\n'
        if flag == '-dumpfullversion':
            return '15.2.0\n'
        self.fail('unexpected compiler probe: ' + repr(command))

    def test_cc_alias_resolves_to_same_binary_and_target_version(self):
        self.gcc.symlink_to(self.binary)
        with patch.object(runner.subprocess, 'check_output', side_effect=self.probe):
            notice = runner.asan_compiler_alias(self.env)
        self.assertEqual(shlex.split(self.env['CC']), [str(self.gcc)])
        self.assertIn('same executable=' + str(self.binary), notice)
        self.assertIn('target=x86_64-linux-gnu; version=15.2.0', notice)

    def test_unrelated_gcc_binary_is_never_substituted(self):
        self.gcc.write_text('a different compiler\n')
        with patch.object(runner.subprocess, 'check_output', side_effect=self.probe):
            with self.assertRaisesRegex(RuntimeError, 'same target/version'):
                runner.asan_compiler_alias(self.env)
        self.assertEqual(self.env['CC'], str(self.cc))

    def test_same_binary_alias_with_different_target_is_rejected(self):
        self.gcc.symlink_to(self.binary)

        def mismatch(command, **kwargs):
            if command == [str(self.gcc), '-dumpmachine']:
                return 'different-target\n'
            return self.probe(command, **kwargs)

        with patch.object(runner.subprocess, 'check_output', side_effect=mismatch):
            with self.assertRaisesRegex(RuntimeError, 'same target/version'):
                runner.asan_compiler_alias(self.env)
        self.assertEqual(self.env['CC'], str(self.cc))

    def test_native_compiler_arguments_are_not_discarded(self):
        self.env['CC'] = shlex.join([str(self.cc), '-m32'])
        with self.assertRaisesRegex(RuntimeError, 'cannot discard'):
            runner.asan_compiler_alias(self.env)


if __name__ == '__main__':
    unittest.main()
