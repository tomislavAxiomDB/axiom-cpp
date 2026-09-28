#!/usr/bin/env python3
"""Build the common phased driver against the already-qualified engine libraries.

Run only after the F pair ends. No engine recompilation or tuning. Build scratch
is ephemeral; commands, source snapshots, binaries and results stay on root EBS.
"""
import argparse
import fcntl
import hashlib
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import tarfile
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
REPO = pathlib.Path('/home/ubuntu/axiom-rolling-oversized')
CORE = REPO / 'third_party/YCSB-cpp'
OLD_BUILD = pathlib.Path('/mnt/nvme1/axiom-oversized-build.XTR07bkE')
ROCKS = pathlib.Path('/home/ubuntu/axiom-rocks-wal-off-build.20260921.3bf400ox')
ROCKS_INSTALL = pathlib.Path('/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-o3-install')
SPLINTER = pathlib.Path('/home/ubuntu/splinter-scan-lock-fix.20260924.LbfQbnMf')
SPLINTER_ADAPTER = pathlib.Path('/home/ubuntu/axiom-splinter-96-tight-5b.20260920.1gqnJn4A/provenance/frozen-source.tar.gz')
F_ROOT = pathlib.Path('/home/ubuntu/axiom-f-sharing.20260925.a0yqq3lt')


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def no_measurement():
    state = json.loads((F_ROOT / 'status.json').read_text())
    assert state['state'] == 'F_COMPLETE', state
    for arm in ('F-off', 'F-on'):
        root = F_ROOT / 'runs' / arm
        fields = dict(x.split('=', 1) for x in (root / 'tracked-service.status').read_text().splitlines() if '=' in x)
        assert fields['state'] == 'EXITED' and fields['exit'] == '0' and fields['validation'] == 'PASS'
        assert fields['permission_restore'] == 'PASS'
        for key in ('service_pid', 'ycsb_pid'):
            assert not pathlib.Path('/proc', fields[key]).exists()
        assert subprocess.check_output(['systemctl', '--user', 'show', fields['unit'], '-p', 'MainPID', '--value'], text=True).strip() == '0'
    p = subprocess.run(['pgrep', '-x', 'ycsb|axiom-ycsb|rocks-ycsb|fio|db_bench|splinterdb_test'])
    assert p.returncode == 1, 'competing measurement or process check error'


def main(root):
    no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        no_measurement()
        build(root)


def build(root):
    assert not root.exists(), root
    root.mkdir()
    shutil.copy2(__file__, root / 'build_phases.py')
    for name in ('flags.make', 'link.txt'):
        shutil.copy2(OLD_BUILD / 'CMakeFiles/ycsb.dir' / name, root / ('qualified-axiom-' + name))
    (root / 'native-provenance.json').write_text(json.dumps({
        'axiom_qualified_campaign': str(F_ROOT),
        'axiom_qualified_binary_sha256': '40152fdd419176f6c6fa505a1a33c36aa39fd32ab316c718c5b1a2974103366f',
        'rocks_adapter_source': str(ROCKS / 'source/rocksdb'),
        'rocks_native_install': str(ROCKS_INSTALL),
        'splinter_fixed_native': str(SPLINTER),
        'splinter_adapter_archive': str(SPLINTER_ADAPTER)}, indent=2))
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-phase-build.', dir='/mnt/nvme1'))
    (root / 'scratch.json').write_text(json.dumps({'build_scratch': str(scratch)}, indent=2))
    source = root / 'source'
    source.mkdir()
    for name in ('core', 'utils', 'axiom'):
        shutil.copytree(CORE / name, source / name)
    shutil.copytree(ROCKS / 'source/rocksdb', source / 'rocksdb')
    (source / 'splinterdb').mkdir()
    with tarfile.open(SPLINTER_ADAPTER, 'r:gz') as archive:
        for name in ('splinterdb_db.h', 'splinterdb_db.cc'):
            member = archive.extractfile('ycsb-source/splinterdb/' + name)
            assert member is not None
            (source / 'splinterdb' / name).write_bytes(member.read())
    # Preserve qualified Rocks settings but surface iterator I/O errors. The
    # old adapter returned OK even if iteration had failed. No tuning change.
    rocksrc = source / 'rocksdb/rocksdb_db.cc'
    before = rocksrc.read_text()
    old = '  delete db_iter;\n  return kOK;\n}\n\nDB::Status RocksdbDB::UpdateSingle'
    new = ('  const auto status = db_iter->status();\n  delete db_iter;\n'
           '  return status.ok() ? kOK : kError;\n}\n\nDB::Status RocksdbDB::UpdateSingle')
    assert before.count(old) == 1
    rocksrc.write_text(before.replace(old, new))
    shutil.copy2(HERE / 'test_phase_driver.cc', source / 'test_phase_driver.cc')
    shutil.copy2(HERE / 'test_phase_native.cc', source / 'test_phase_native.cc')
    shutil.copy2(HERE / 'test_phase_output.py', root / 'test_phase_output.py')
    manifest = {str(p.relative_to(root)): digest(p) for p in source.rglob('*') if p.is_file()}
    (root / 'source-hashes.json').write_text(json.dumps(manifest, indent=2))
    commands = []

    def run(label, argv, **kwargs):
        commands.append({'label': label, 'argv': list(map(str, argv))})
        (root / 'commands.json').write_text(json.dumps(commands, indent=2))
        with (root / (label + '.log')).open('x') as out:
            subprocess.run(list(map(str, argv)), stdout=out, stderr=subprocess.STDOUT, check=True, **kwargs)

    common = ['/usr/bin/c++', '-O3', '-DNDEBUG', '-std=gnu++17', '-DHDRMEASUREMENT', '-pthread',
              '-I' + str(source), '-I' + str(CORE / 'HdrHistogram_c/include')]
    def compile_one(name, path, extra=()):
        obj = scratch / (name + '.o')
        run('compile-' + name, [*common, *extra, '-c', path, '-o', obj])
        return obj

    objects = [compile_one(p.stem, p) for p in sorted((source / 'core').glob('*.cc')) if p.name != 'ycsbc.cc']
    main_obj = compile_one('ycsbc', source / 'core/ycsbc.cc')
    hdr = OLD_BUILD / 'HdrHistogram_c/src/libhdr_histogram_static.a'
    test_obj = compile_one('test-phase-driver', source / 'test_phase_driver.cc')
    native_test_obj = compile_one('test-phase-native', source / 'test_phase_native.cc')
    run('link-test', ['/usr/bin/c++', '-pthread', *objects, test_obj, hdr, '-lz', '-o', scratch / 'test_phase_driver'])
    (root / 'directed').mkdir()
    run('directed-tests', [scratch / 'test_phase_driver', root / 'directed'])
    run('directed-accounting', ['python3', '-B', root / 'test_phase_output.py', root / 'directed'])
    binaries = root / 'bin'
    binaries.mkdir()
    flags = (OLD_BUILD / 'CMakeFiles/ycsb.dir/flags.make').read_text().splitlines()
    axiom_extra = []
    for line in flags:
        if line.startswith(('CXX_DEFINES = ', 'CXX_INCLUDES = ')):
            axiom_extra.extend(shlex.split(line.split(' = ', 1)[1]))
    # Put the new common core first; retain exact engine/header compile options.
    axiom_objs = [compile_one('axiom-' + p.stem, p, axiom_extra)
                  for p in sorted((source / 'axiom').glob('*.cc'))]
    old_link = shlex.split((OLD_BUILD / 'CMakeFiles/ycsb.dir/link.txt').read_text())
    libs = old_link[old_link.index('-o') + 2:]
    libs = [str(OLD_BUILD / x) if not x.startswith(('-', '/')) else x for x in libs]
    run('link-axiom', ['/usr/bin/c++', '-O3', '-DNDEBUG', '-pthread', *objects, main_obj,
                       *axiom_objs, '-o', binaries / 'axiom', *libs])
    run('link-native-axiom', ['/usr/bin/c++', '-O3', '-DNDEBUG', '-pthread', *objects, native_test_obj,
                            *axiom_objs, '-o', binaries / 'native-axiom', *libs])
    rock_obj = compile_one('rocks-adapter', rocksrc, ['-isystem', str(ROCKS_INSTALL / 'include')])
    rock_lib = ROCKS_INSTALL / 'lib/librocksdb.a'
    run('link-rocks', ['/usr/bin/c++', '-O3', '-DNDEBUG', '-pthread', *objects, main_obj,
                      rock_obj, '-o', binaries / 'rocks', rock_lib, hdr, '-ljemalloc', '-lgflags',
                      '-lsnappy', '-lbz2', '-llz4', '-lzstd', '-lz', '-lm', '-lrt', '-ldl'])
    run('link-native-rocks', ['/usr/bin/c++', '-O3', '-DNDEBUG', '-pthread', *objects, native_test_obj,
                             rock_obj, '-o', binaries / 'native-rocks', rock_lib, hdr, '-ljemalloc', '-lgflags',
                             '-lsnappy', '-lbz2', '-llz4', '-lzstd', '-lz', '-lm', '-lrt', '-ldl'])
    splinter_lib = SPLINTER / 'libsplinterdb.so'
    assert digest(splinter_lib) == '67134a4cdb90431bc5a703d5cf752948ed095ed508c7483d54b9b350fb0b8a1e'
    os.link(splinter_lib, binaries / 'libsplinterdb.so')
    spl_obj = compile_one('splinter-adapter', source / 'splinterdb/splinterdb_db.cc',
                         ['-I' + str(SPLINTER / 'source/include'), '-DSPLINTERDB_PLATFORM_DIR=platform_linux'])
    run('link-splinter', ['/usr/bin/c++', '-O3', '-DNDEBUG', '-pthread', *objects, main_obj,
                         spl_obj, '-o', binaries / 'splinter', binaries / 'libsplinterdb.so',
                         '-Wl,-rpath,' + str(binaries), hdr, '-lz', '-lm', '-lrt'])
    run('link-native-splinter', ['/usr/bin/c++', '-O3', '-DNDEBUG', '-pthread', *objects, native_test_obj,
                                spl_obj, '-o', binaries / 'native-splinter', binaries / 'libsplinterdb.so',
                                '-Wl,-rpath,' + str(binaries), hdr, '-lz', '-lm', '-lrt'])
    assert manifest == {str(p.relative_to(root)): digest(p) for p in source.rglob('*') if p.is_file()}
    native_paths = {pathlib.Path(x) for x in libs if x.startswith('/') and pathlib.Path(x).is_file()}
    native_paths.update((rock_lib, splinter_lib))
    result = dict(state='BUILT_NOT_NATIVE_QUALIFIED', common_objects={str(p): digest(p) for p in objects},
                  native_libraries={str(p): digest(p) for p in sorted(native_paths)},
                  binaries={p.name: digest(p) for p in binaries.iterdir() if p.is_file()},
                  engine_changes='none; Rocks adapter additionally surfaces iterator status errors')
    (root / 'build-result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result, indent=2), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('root', type=pathlib.Path)
    main(p.parse_args().root.resolve())
