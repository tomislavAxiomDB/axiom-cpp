set pagination off
set print thread-events off
python
import datetime, gdb, json, pathlib, time
started = time.monotonic()
result = {'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'workers': [], 'errors': []}
path = pathlib.Path('/mnt/nvme1/axiom-pressure-service.20261020/independent-pacing-v28/partition-addresses.json')
try:
    line_bytes = int(pathlib.Path('/sys/devices/system/cpu/cpu0/cache/index0/coherency_line_size').read_text())
    result['cache_line_bytes'] = line_bytes
    for thread in gdb.selected_inferior().threads():
        thread.switch()
        frame = gdb.newest_frame()
        while frame:
            if 'MergePartition(' in (frame.name() or ''):
                try:
                    output = frame.read_var('out')
                    fields = {name: int(output[name].address) for name in
                              ['keys_flipped', 'keys_consumed', 'point_max_seq', 'last_key']}
                    result['workers'].append({'tid': thread.ptid[1], 'name': thread.name,
                        'fields': fields, 'lines': {name: address // line_bytes for name, address in fields.items()}})
                    break
                except (gdb.error, ValueError, TypeError) as error:
                    result['errors'].append(str(error))
            frame = frame.older()
    shared = []
    workers = result['workers']
    for i, first in enumerate(workers):
        for second in workers[i + 1:]:
            for a, line in first['lines'].items():
                for b, other_line in second['lines'].items():
                    if line == other_line:
                        shared.append({'first_tid': first['tid'], 'first_field': a,
                            'second_tid': second['tid'], 'second_field': b, 'cache_line': line})
    result['shared_lines'] = shared
    result['state'] = 'CAPTURED' if workers else 'NO_LIVE_PARTITION_FRAMES'
except Exception as error:
    result.update(state='CAPTURE_FAILED', error=repr(error))
finally:
    result['python_capture_seconds'] = time.monotonic() - started
    path.write_text(json.dumps(result, indent=2) + '\n')
    gdb.execute('detach')
end
