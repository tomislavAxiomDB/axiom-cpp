#!/usr/bin/env python3
"""Package an existing Release server into a relocatable prefix and local deb.

No compilation, host installation, service activation or database creation.
The package retains the input CPU profile and exact host runtime dependencies.
"""
import argparse
import datetime
import gzip
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import tarfile


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--version', required=True)
    parser.add_argument('--source-date-epoch', type=int, required=True)
    parser.add_argument('--source-notices', type=Path,
                        help='Collected source/dependency notices bound to this exact executable')
    args = parser.parse_args()
    if not re.fullmatch(r'[0-9][0-9A-Za-z.+~]*', args.version) or args.source_date_epoch < 0:
        parser.error('invalid package version or source epoch')
    build, out = args.build.resolve(), args.output.resolve()
    assert platform.machine() == 'x86_64', 'qualify the target architecture before packaging it'
    assert not os.environ.get('DESTDIR') and not os.environ.get('LD_LIBRARY_PATH') and not os.environ.get('LD_PRELOAD')
    cache = (build / 'CMakeCache.txt').read_text()
    assert 'CMAKE_BUILD_TYPE:STRING=Release' in cache
    flags = (build / 'CMakeFiles/axiom_core.dir/flags.make').read_text()
    assert '-O3' in flags and '-fsanitize' not in flags
    source = Path(re.search(r'^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$', cache, re.M)[1])
    runtime = Path(re.search(r'^AXIOM_GRPC_RUNTIME_ROOT:PATH=(.*)$', cache, re.M)[1])
    cpu = re.search(r'^AXIOM_MARCH:STRING=(.*)$', cache, re.M)[1]
    inputs = {str(p): sha(p) for p in (build / 'server/axiomd', build / 'server/cmake_install.cmake',
        build / 'CMakeCache.txt', build / 'CMakeFiles/axiom_core.dir/flags.make', source / 'server/axiom.proto',
        runtime / 'lib/libgrpc.so', Path(__file__).resolve())}
    out.mkdir(parents=True, exist_ok=False)
    prefix = out / 'prefix'
    state = {'state': 'RUNNING', 'version': args.version, 'architecture': 'amd64', 'cpu_profile': cpu,
             'inputs_sha256': inputs, 'steps': [], 'source_date_epoch': args.source_date_epoch}
    def save():
        (out / 'status.json').write_text(json.dumps(state, indent=2) + '\n')
    def run(name, argv):
        result = subprocess.run(list(map(str, argv)), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            timeout=120, env={**os.environ, 'SOURCE_DATE_EPOCH': str(args.source_date_epoch), 'LC_ALL': 'C'})
        (out / (name + '.log')).write_text(result.stdout)
        state['steps'].append({'name': name, 'argv': list(map(str, argv)), 'exit': result.returncode}); save()
        assert result.returncode == 0, name + ': ' + result.stdout
        return result.stdout
    try:
        save()
        run('stage', ['cmake', '-DCMAKE_INSTALL_PREFIX=' + str(prefix), '-DCMAKE_INSTALL_DO_STRIP=ON',
                      '-P', build / 'server/cmake_install.cmake'])
        run('strip-runtime', ['strip', '--strip-unneeded', prefix / 'lib/axiom/libgrpc.so.29'])
        dynamic = run('dynamic', ['readelf', '-d', prefix / 'bin/axiomd'])
        paths = re.findall(r'\((?:RUNPATH|RPATH)\).*\[([^]]+)\]', dynamic)
        assert paths == ['$ORIGIN/../lib/axiom'], paths
        symbols = run('runtime-capability', ['readelf', '--dyn-syms', '--wide', prefix / 'lib/axiom/libgrpc.so.29'])
        assert 'axiom_grpc_subchannel_lifetime_v1' in symbols
        loader = run('loader', ['ldd', '-r', prefix / 'bin/axiomd'])
        assert not re.search(r'not found|undefined symbol', loader)
        dependencies = {}; libraries = []
        for line in loader.splitlines():
            found = re.match(r'\s*(\S+) => (/\S+) \(', line)
            if found:
                soname, path = found.groups()
            else:
                found = re.match(r'\s*(/\S+) \(', line)
                if not found: continue
                path = found[1]; soname = Path(path).name
            resolved = Path(path).resolve()
            if soname == 'libgrpc.so.29':
                assert resolved == (prefix / 'lib/axiom/libgrpc.so.29').resolve()
                libraries.append({'soname': soname, 'path': str(resolved.relative_to(prefix)), 'sha256': sha(resolved), 'bundled': True})
                continue
            assert not resolved.is_relative_to('/mnt') and not resolved.is_relative_to('/home'), str(resolved)
            owner = subprocess.check_output(['dpkg-query', '-S', str(resolved)], text=True).splitlines()[0].split(': ', 1)[0]
            package, version = subprocess.check_output(['dpkg-query', '-W', '-f=${Package}\t${Version}', owner], text=True).split('\t')
            dependencies[package] = version
            libraries.append({'soname': soname, 'path': str(resolved), 'sha256': sha(resolved), 'package': package, 'version': version, 'bundled': False})
        assert any(lib['bundled'] for lib in libraries)
        inventory = {'schema': 'axiom-local-runtime-inventory-v1', 'architecture': 'amd64', 'cpu_profile': cpu,
            'system': Path('/etc/os-release').read_text(), 'libraries': libraries,
            'scope': 'Runtime ELF closure; embedded source licenses and a complete release SBOM are separate release gates.'}
        share = prefix / 'share/axiom'; (share / 'runtime-inventory.json').write_text(json.dumps(inventory, indent=2) + '\n')
        if args.source_notices:
            notice_root = args.source_notices.resolve()
            notice_manifest = notice_root / 'manifest.json'
            manifest_data = json.loads(notice_manifest.read_text())
            assert manifest_data['schema'] == 'axiom-source-notices-manifest-v1'
            assert manifest_data['daemon_unstripped_sha256'] == inputs[str(build / 'server/axiomd')]
            assert json.loads((notice_root / 'runtime-inventory.json').read_text()) == inventory, 'runtime inventory changed'
            actual = {str(p.relative_to(notice_root)): sha(p) for p in notice_root.rglob('*')
                      if p.is_file() and p != notice_manifest}
            assert actual == manifest_data['files'], 'source notice files changed'
            assert not any(p.is_symlink() for p in notice_root.rglob('*')), 'notice tree contains symlinks'
            inputs.update({str(notice_root / name): digest for name, digest in actual.items()})
            inputs[str(notice_manifest)] = sha(notice_manifest)
            shutil.copytree(notice_root, share / 'source-notices')
        (share / 'LOCAL-BUILD.txt').write_text('Local qualification package. Not signed or published.\n'
            'Retains the qualified build CPU profile: ' + cpu + '\n'
            'Requires the exact runtime packages recorded in runtime-inventory.json.\n'
            'No database creation, configuration defaults or automatic service startup.\n')
        manifest = {str(p.relative_to(prefix)): {'sha256':sha(p), 'bytes':p.stat().st_size} for p in prefix.rglob('*') if p.is_file()}
        (out / 'payload-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
        # Normalize archive metadata; the payload remains the qualified binary.
        archive = out / ('axiom-' + args.version + '-amd64.tar.gz')
        with archive.open('xb') as raw, gzip.GzipFile(filename='', fileobj=raw, mode='wb', mtime=args.source_date_epoch) as zipped:
            with tarfile.open(fileobj=zipped, mode='w') as tar:
                for file in sorted(prefix.rglob('*')):
                    info = tar.gettarinfo(str(file), arcname='axiom/' + str(file.relative_to(prefix)))
                    info.uid = info.gid = 0; info.uname = info.gname = ''; info.mtime = args.source_date_epoch
                    if file.is_file():
                        with file.open('rb') as data: tar.addfile(info, data)
                    else: tar.addfile(info)
        debroot = out / 'debroot'; shutil.copytree(prefix, debroot / 'usr')
        control = debroot / 'DEBIAN'; control.mkdir()
        depends = ', '.join(name + ' (= ' + version + ')' for name, version in sorted(dependencies.items()))
        (control / 'control').write_text('Package: axiom-local\nVersion: ' + args.version + '\nArchitecture: amd64\n'
            'Maintainer: Local qualification build <noreply@localhost>\nDepends: ' + depends + '\n'
            'Description: Axiom single-node daemon local qualification package\n'
            ' Retains the qualified CPU profile and exact runtime dependencies.\n')
        deb = out / ('axiom-local_' + args.version + '_amd64.deb')
        run('deb', ['dpkg-deb', '--root-owner-group', '--build', debroot, deb])
        run('deb-info', ['dpkg-deb', '--info', deb])
        assert all(sha(p) == expected for p, expected in inputs.items())
        state.update(state='PASS_BUILD_ONLY_RELOCATION_TEST_PENDING', final_input_seals='PASS',
            artifacts=[{'path':str(p), 'sha256':sha(p), 'bytes':p.stat().st_size} for p in (archive, deb)],
            daemon_bytes=(prefix / 'bin/axiomd').stat().st_size,
            parent_production_complete=False)
    except BaseException as error:
        state.update(state='FAILED', error=repr(error)); raise
    finally:
        state['finished_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat(); save()

if __name__ == '__main__': main()
