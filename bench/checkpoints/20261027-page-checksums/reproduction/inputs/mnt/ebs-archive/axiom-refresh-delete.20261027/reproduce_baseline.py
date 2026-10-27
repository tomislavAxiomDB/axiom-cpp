from pathlib import Path
import datetime, fcntl, hashlib, json, os, re, shlex, subprocess, time

P = Path(__file__).resolve().parent
B = Path('/mnt/ebs-archive/axiom-durability-build')
W = Path('/home/ubuntu/axiom-pressure-service')
T = B / 'CMakeFiles/test_trl_frontier_multiplicity.dir'
state = {'state': 'RUNNING', 'cases': [], 'steps': []}
def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    (P / 'baseline-reproduction.json').write_text(json.dumps(state, indent=2) + '\n')
def run(name, args):
    start = time.monotonic()
    with (P / (name + '.log')).open('w') as out:
        result = subprocess.run(args, cwd=B, stdout=out, stderr=subprocess.STDOUT, timeout=120)
    state['steps'].append({'name': name, 'argv': args, 'returncode': result.returncode, 'seconds': time.monotonic() - start})
    save()
    if result.returncode: raise RuntimeError(name + ' failed')
with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        assert subprocess.run(['pgrep', '-x', 'ycsb'], stdout=subprocess.DEVNULL).returncode == 1
        flags = dict(re.findall(r'^(CXX_\w+) = (.*)$', (T / 'flags.make').read_text(), re.M))
        obj = P / 'baseline-regression.o'; exe = P / 'baseline-regression'
        run('baseline-compile', ['/usr/bin/c++', *shlex.split(flags['CXX_DEFINES']), *shlex.split(flags['CXX_INCLUDES']), *shlex.split(flags['CXX_FLAGS']), '-c', str(P / 'regression-test.cpp'), '-o', str(obj)])
        args = shlex.split((T / 'link.txt').read_text())
        args = [a for a in args if not a.startswith('-Wl,--dependency-file=')]
        args = [str(obj) if a.endswith('test_trl_frontier_multiplicity.cpp.o') else a for a in args]
        args[args.index('-o') + 1] = str(exe)
        run('baseline-link', args)
        state['library_sha256'] = hashlib.sha256((B / 'libaxiom_core.a').read_bytes()).hexdigest()
        state['test_sha256'] = hashlib.sha256((P / 'regression-test.cpp').read_bytes()).hexdigest()
        names = [f'{geometry}-{mode}-{shape}' for geometry in ('byte','wide-values','wide-mask') for mode in ('discard','mixed') for shape in ('control','full-suffix','low-remainder','multiplicity','zero-width','no-epoch')]
        names += [f'{group}-{kernel}' for group in ('uninvolved-full','group-member') for kernel in ('byte','general','fused')]
        names += ['mixed-width-reject-zero-first','mixed-width-reject-zero-last','group-membership-layout-copy','singleton-refresh-relabel','active-refresh-immutable-geometry','settled-refresh-prepared-contract']
        assert len(names) == 48
        for name in names:
            start = time.monotonic()
            with (P / ('baseline-case-' + name + '.log')).open('w') as out:
                result = subprocess.run([str(exe), '--case', name], cwd=P, stdout=out, stderr=subprocess.STDOUT, timeout=30)
            state['cases'].append({'name': name, 'returncode': result.returncode, 'seconds': time.monotonic() - start})
            save()
        state['state'] = 'COMPLETED'
        state['passed'] = sum(c['returncode'] == 0 for c in state['cases'])
        state['failed'] = len(names) - state['passed']
        save()
        print(json.dumps({k: state[k] for k in ('state','passed','failed')}))
    except BaseException as error:
        state.update(state='FAILED', error=repr(error)); save(); raise
