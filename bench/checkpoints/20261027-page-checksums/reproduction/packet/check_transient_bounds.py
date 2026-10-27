"""Check recorded streaming-route peaks against the unchanged bound."""
import json
from pathlib import Path
import re
import sys

packet = Path(sys.argv[1])
checks, failures = [], []
raw = (packet / 'run.log').read_text()
# Phase tracing can interrupt a C++ stream between a field's '=' and value.
# Remove only complete, explicitly tagged trace records to rejoin that field;
# leave original evidence untouched and reject any remaining parse gap.
normalized = re.sub(r'\[axiom-phase\][^\n]*\n', '', raw)
for number, line in enumerate(normalized.splitlines(), 1):
    if 'transient-bits-per-entry=' not in line:
        continue
    fields = dict(re.findall(r'([\w-]+)=([^\s]+)', line))
    try:
        population, bits, limit, peak = [int(fields[key]) for key in
            ['involved-entries', 'transient-bits-per-entry', 'transient-limit-bytes', 'total-route-peak-bytes']]
    except (KeyError, ValueError) as error:
        failures.append({'line': number, 'parse_error': str(error)})
        continue
    expected = max((population * bits + 7) // 8, 8 << 20)
    entry = {'line': number, 'population': population, 'bits_per_entry': bits,
             'limit': limit, 'expected_limit': expected, 'peak': peak}
    checks.append(entry)
    if bits != 1 or limit != expected or peak > limit:
        failures.append(entry)
report = {'state': 'PASS' if checks and not failures else 'FAIL',
          'profile_records_checked': len(checks), 'failures': failures,
          'peak_recorded_bytes': max(row['peak'] for row in checks),
          'maximum_fraction_of_limit': max(row['peak'] / row['limit'] for row in checks),
          'bound': 'Existing max(ceil(involved_entries / 8), 8 MiB) for streaming route work; the fixed floor is overtaken at 64 Mi entries.',
          'coverage': 'Recorded route profiles after removing complete interleaved [axiom-phase] records. Reported line numbers refer to this normalized view. Remaining parse gaps fail the check.'}
(packet / 'transient-bound-check.json').write_text(json.dumps(report, indent=2) + '\n')
print(json.dumps(report, indent=2))
assert report['state'] == 'PASS'
