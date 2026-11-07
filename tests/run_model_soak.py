#!/usr/bin/env python3
"""Timed mixed correctness soak with exact model recovery and checked checkpoints.

Small correctness settings are explicit, unrelated to representative benchmarks.
The controller holds the benchmark lock, retains progress, and never resumes a
failed run automatically. Completion still requires resource-trend assessment.
"""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import time

def utc(): return datetime.datetime.now(datetime.timezone.utc).isoformat()

def sha(path):
    with Path(path).open('rb') as stream: return hashlib.file_digest(stream, 'sha256').hexdigest()

class Worker:
    def __init__(self, binary, output, backend, dimensions, generation, state_file, timeout, environment):
        self.timeout = timeout
        self.buffer = b''
        self.input, output_fd = os.pipe()
        self.log = (output / f'worker-{generation:04d}.log').open('xb')
        self.argv = [str(binary), str(output / 'case'), backend, *map(str, dimensions), str(output_fd), str(state_file)]
        try:
            self.process = subprocess.Popen(self.argv, stdin=subprocess.PIPE, stdout=self.log,
                                            stderr=subprocess.STDOUT, pass_fds=(output_fd,), env=environment)
        except BaseException:
            os.close(self.input); self.log.close(); raise
        finally:
            os.close(output_fd)
    def receive(self):
        deadline = time.monotonic() + self.timeout
        while b'\n' not in self.buffer:
            left = deadline - time.monotonic()
            if left <= 0: raise TimeoutError('worker response deadline exceeded')
            readable, _, _ = select.select([self.input], [], [], min(left, 1))
            if not readable: continue
            chunk = os.read(self.input, 65536)
            if not chunk: raise RuntimeError('worker closed report pipe before a response')
            self.buffer += chunk
        line, self.buffer = self.buffer.split(b'\n', 1)
        message = json.loads(line)
        if message.get('state') == 'FAILED': raise RuntimeError('worker failure: ' + message.get('error', 'unknown'))
        return message
    def command(self, command, **fields):
        self.process.stdin.write((json.dumps(dict(command=command, **fields)) + '\n').encode())
        self.process.stdin.flush()
        return self.receive()
    def close(self, kill=False):
        if kill and self.process.poll() is None: self.process.kill()
        result = self.process.wait(timeout=self.timeout)
        self.process.stdin.close(); os.close(self.input); self.log.close()
        return result

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--lock-file', type=Path, default=Path('/mnt/nvme1/.axiom-benchmark.lock'))
    parser.add_argument('--backend', choices=('directory', 'pool'), required=True)
    for name in ('duration-seconds', 'crash-seconds', 'checkpoint-seconds', 'command-timeout-seconds',
                 'operations-per-cycle', 'keys', 'snapshots', 'value-bytes'):
        parser.add_argument('--' + name, type=int, required=True)
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--cycle-period-seconds', type=float, required=True)
    args = parser.parse_args()
    positive = [getattr(args, name.replace('-', '_')) for name in ('duration-seconds', 'crash-seconds',
                'checkpoint-seconds', 'command-timeout-seconds', 'operations-per-cycle', 'keys', 'snapshots', 'value-bytes')]
    if min(positive) <= 0 or args.keys < 4 or args.seed < 0 or args.cycle_period_seconds <= 0:
        parser.error('invalid soak dimensions or schedule')
    if args.duration_seconds <= max(args.crash_seconds, args.checkpoint_seconds):
        parser.error('duration must exercise both crash and checkpoint schedules')
    if any(key.startswith(('AXIOM_', 'RINNE_')) for key in os.environ):
        parser.error('unexpected engine environment; refuse fixture drift')
    args.binary = args.binary.resolve(); args.output = args.output.resolve()
    with args.lock_file.open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        args.output.mkdir(parents=True, exist_ok=False)
        state = dict(state='RUNNING', started_utc=utc(), controller_pid=os.getpid(),
                     inputs_sha256={str(args.binary): sha(args.binary), str(Path(__file__).resolve()): sha(__file__)},
                     parameters={k: str(v) if isinstance(v, Path) else v for k, v in vars(args).items()},
                     crashes=[], checkpoints=[], generations=[], parent_production_complete=False)
        state['controller_start_ticks'] = Path('/proc/self/stat').read_text().rsplit(') ', 1)[1].split()[19]
        environment = {**os.environ, 'LANG': 'C', 'LC_ALL': 'C', 'TZ': 'UTC', 'MALLOC_ARENA_MAX': '16'}
        worker = None; generation = 0
        def save():
            temp = args.output / 'status.tmp'; temp.write_text(json.dumps(state, indent=2) + '\n')
            temp.replace(args.output / 'status.json')
        def event(message):
            message = dict(message, utc=utc(), generation=generation)
            with (args.output / 'events.jsonl').open('a') as stream: stream.write(json.dumps(message) + '\n')
            state['last_event'] = message; state['last_update_utc'] = message['utc']; save()
        def launch(state_file='-'):
            if sha(args.binary) != state['inputs_sha256'][str(args.binary)]: raise RuntimeError('worker binary changed')
            dimensions = (args.seed, args.operations_per_cycle, args.keys, args.snapshots, args.value_bytes)
            candidate = Worker(args.binary, args.output, args.backend, dimensions, generation, state_file,
                               args.command_timeout_seconds, environment)
            state['generations'].append(dict(generation=generation, pid=candidate.process.pid,
                argv=candidate.argv, model_state=str(state_file), started_utc=utc()))
            state['worker_pid'] = candidate.process.pid; save()
            return candidate
        try:
            save(); worker = launch(); ready = worker.receive()
            if ready.get('state') != 'READY' or ready.get('resumed'): raise RuntimeError('initial worker was not fresh')
            event(ready); started = time.monotonic(); state['workload_started_utc'] = utc(); save()
            next_crash = started + args.crash_seconds
            next_checkpoint = started + args.checkpoint_seconds
            next_cycle = started
            while time.monotonic() - started < args.duration_seconds:
                now = time.monotonic(); state['elapsed_seconds'] = now - started
                if now >= next_checkpoint:
                    destination = args.output / f'checkpoint-{len(state["checkpoints"])+1:04d}'
                    state['phase'] = 'checkpoint'; save()
                    message = worker.command('checkpoint', path=str(destination))
                    if message.get('state') != 'CHECKPOINT': raise RuntimeError('checkpoint was not verified')
                    state['checkpoints'].append(message); event(message)
                    next_checkpoint += args.checkpoint_seconds
                    print(utc(), 'CHECKPOINT PASS', destination.name, flush=True)
                    continue
                if now >= next_crash:
                    state['phase'] = 'sync-and-crash'; save()
                    model_file = args.output / f'model-{generation:04d}.json'
                    frozen = worker.command('freeze', path=str(model_file))
                    if frozen.get('state') != 'FROZEN': raise RuntimeError('no durable model boundary')
                    event(frozen); state_hash = sha(model_file)
                    killed_pid = worker.process.pid; result = worker.close(kill=True); worker = None
                    if result != -signal.SIGKILL: raise RuntimeError('worker did not terminate by SIGKILL')
                    generation += 1; worker = launch(model_file); resumed = worker.receive()
                    if resumed.get('state') != 'READY' or not resumed.get('resumed'):
                        raise RuntimeError('crashed model did not reopen')
                    if any(resumed.get(k) != frozen.get(k) for k in ('cycles', 'completed_operations')):
                        raise RuntimeError('reopen progress differs from acknowledged model')
                    if sha(model_file) != state_hash: raise RuntimeError('saved reference state changed')
                    state['crashes'].append(dict(pid=killed_pid, signal='SIGKILL', model=str(model_file),
                                                 model_sha256=state_hash, recovered=resumed))
                    event(resumed); next_crash += args.crash_seconds
                    print(utc(), 'CRASH/REOPEN PASS', generation, flush=True)
                    continue
                if now < next_cycle:
                    time.sleep(min(1, next_cycle-now, next_crash-now, next_checkpoint-now)); continue
                state['phase'] = 'mixed-workload'; save()
                message = worker.command('cycle')
                if message.get('state') != 'CYCLE': raise RuntimeError('mixed cycle did not finish')
                event(message); next_cycle = max(next_cycle + args.cycle_period_seconds, time.monotonic())
                print(utc(), 'CYCLE', message['cycles'], 'operations', message['completed_operations'],
                      'rss', message['statistics'].get('VmRSS:'), flush=True)
            state['phase'] = 'final-check-and-close'; save()
            final = worker.command('stop'); result = worker.close(); worker = None
            if final.get('state') != 'STOPPED' or result != 0: raise RuntimeError('worker failed final verification/close')
            if not state['crashes'] or not state['checkpoints']: raise RuntimeError('required lifecycle events did not execute')
            event(final)
            if any(sha(p) != h for p, h in state['inputs_sha256'].items()): raise RuntimeError('soak inputs changed')
            state.update(state='PASS_FUNCTIONAL_RESOURCE_REVIEW_REQUIRED', elapsed_seconds=time.monotonic()-started,
                final_input_seals='PASS', resource_assessment_required=True,
                scope='Timed correctness fixture with exact model checks, scheduled SIGKILL/reopen and verified checkpoint opens. RSS/file/space observations require trend review; no representative performance claim.')
        except BaseException as error:
            state.update(state='FAILED', error=repr(error)); raise
        finally:
            if worker is not None:
                try: state['cleanup_exit'] = worker.close(kill=True)
                except BaseException as error: state['cleanup_error'] = repr(error)
            state['finished_utc'] = utc(); save()

if __name__ == '__main__': main()
