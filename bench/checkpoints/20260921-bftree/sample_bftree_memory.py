#!/usr/bin/env python3
"""Read-only file-cache and cgroup observations; never fault database payloads in."""
import json
import ctypes
import os
import pathlib
import re
import time


class CacheRange(ctypes.Structure):
    _fields_ = [('offset', ctypes.c_uint64), ('length', ctypes.c_uint64)]


class CacheStats(ctypes.Structure):
    _fields_ = [(name, ctypes.c_uint64) for name in
               ('cached', 'dirty', 'writeback', 'evicted', 'recently_evicted')]


def file_cache(database):
    database = pathlib.Path(database)
    paths = {str(database): 'data', str(database.with_suffix('.wal')): 'wal',
             str(database.with_suffix('.snapshot')): 'snapshot'}
    # Linux x86-64 __NR_cachestat from the installed UAPI header. Avoid the
    # installed fincore 2.41.3 WRITEBACK column bug; no file contents are read.
    if os.uname().machine != 'x86_64':
        raise RuntimeError('cachestat syscall binding requires Linux x86-64')
    libc = ctypes.CDLL(None, use_errno=True)
    libc.syscall.restype = ctypes.c_long
    page = os.sysconf('SC_PAGE_SIZE')
    rows = {}
    for name, role in paths.items():
        try:
            fd = os.open(name, os.O_RDONLY | os.O_CLOEXEC)
        except FileNotFoundError:
            continue
        try:
            extent, stats = CacheRange(0, 0), CacheStats()
            rc = libc.syscall(ctypes.c_long(451), ctypes.c_uint(fd), ctypes.byref(extent),
                              ctypes.byref(stats), ctypes.c_uint(0))
            if rc != 0:
                raise OSError(ctypes.get_errno(), 'cachestat failed')
            rows[role] = dict(size=os.fstat(fd).st_size, res=stats.cached * page,
                             dirty=stats.dirty * page, writeback=stats.writeback * page)
        finally:
            os.close(fd)
    return rows


class MemoryObserver:
    def __init__(self, root, database):
        self.root, self.database = root, database
        groups = [line[3:] for line in pathlib.Path('/proc/self/cgroup').read_text().splitlines()
                  if line.startswith('0::')]
        if len(groups) != 1:
            raise RuntimeError('cgroup v2 memory accounting required')
        self.group = pathlib.Path('/sys/fs/cgroup') / groups[0].lstrip('/')
        self.peaks = {}
        self.samples = 0

    def sample(self, phase, pid, start_ticks):
        proc = pathlib.Path('/proc', str(pid))
        if proc.joinpath('stat').read_text().rsplit(') ', 1)[1].split()[19] != str(start_ticks):
            raise RuntimeError('native PID identity changed during memory sample')
        status = dict(re.findall(r'^(VmRSS|VmHWM):\s+([0-9]+)',
                                proc.joinpath('status').read_text(), re.M))
        if set(status) != {'VmRSS', 'VmHWM'}:
            raise FileNotFoundError('native process exited during memory observation')
        stats = dict(line.split() for line in self.group.joinpath('memory.stat').read_text().splitlines())
        started = time.monotonic()
        files = file_cache(self.database)
        row = dict(phase=phase, unix_ns=time.time_ns(), native_rss_bytes=int(status['VmRSS']) * 1024,
            native_hwm_bytes=int(status['VmHWM']) * 1024,
            cgroup_current_bytes=int(self.group.joinpath('memory.current').read_text()),
            cgroup_peak_bytes=int(self.group.joinpath('memory.peak').read_text()),
            cgroup_anon_bytes=int(stats['anon']), cgroup_file_bytes=int(stats['file']),
            cgroup_dirty_bytes=int(stats['file_dirty']), cgroup_writeback_bytes=int(stats['file_writeback']),
            wal_cached_bytes=files.get('wal', {}).get('res', 0), files=files,
            file_query_seconds=time.monotonic() - started)
        row['native_rss_plus_wal_cache_bytes'] = row['native_rss_bytes'] + row['wal_cached_bytes']
        with (self.root / 'memory-samples.jsonl').open('a') as stream:
            stream.write(json.dumps(row) + '\n')
        peaks = self.peaks.setdefault(phase, {})
        for key, value in row.items():
            if key.endswith('_bytes'):
                peaks[key] = max(peaks.get(key, 0), value)
        self.samples += 1

    def finish(self):
        if not self.samples:
            raise RuntimeError('no memory observations')
        result = dict(samples=self.samples, interval_seconds=5, phase_sampled_peaks=self.peaks,
            whole_service_kernel_peak_bytes=int(self.group.joinpath('memory.peak').read_text()),
            configured_memory_max=self.group.joinpath('memory.max').read_text().strip(),
            configured_swap_max=self.group.joinpath('memory.swap.max').read_text().strip(),
            memory_events={k: int(v) for k, v in (line.split() for line in
                self.group.joinpath('memory.events').read_text().splitlines())},
            method='direct cachestat syscall plus proc and cgroup v2; no payload reads, cache eviction or mmap',
            caveat='Phase peaks are sampled. Service includes runner/monitors and all charged file cache; '
                   'RSS+WAL is not total memory. Any enabled final native snapshot uses buffered I/O; '
                   'the run configuration records whether that optional snapshot was requested.')
        if result['memory_events'].get('oom', 0) or result['memory_events'].get('oom_kill', 0):
            raise RuntimeError('service encountered OOM; cannot validate completed bounded-memory run')
        with (self.root / 'memory-summary.json').open('x') as stream:
            json.dump(result, stream, indent=2)
            stream.write('\n')
        return result
