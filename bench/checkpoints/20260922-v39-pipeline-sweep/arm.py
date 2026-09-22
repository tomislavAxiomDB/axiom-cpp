"""Exact configuration-only transformations of the measured V39 2x runner."""
SCALES = {'1x': 1, '4x': 4, '8x': 8}
MEMTABLE = {arm: 11960320 * scale for arm, scale in SCALES.items()}
PIPELINE = {arm: 637534208 * scale for arm, scale in SCALES.items()}
BINARY_SHA = '3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74'


def transform_runner(text, arm):
    if arm not in SCALES:
        raise ValueError('unauthorized memory multiplier')
    changes = (
        ('axiom-ycsb-postload-oversized-incoming-axiom-a-5b-*.service',
         'axiom-ycsb-postload-v39-*-axiom-a-5b-*.service'),
        ('Oversized incoming Axiom candidate refused:', 'V39 memory sweep candidate refused:'),
        ('-p axiom.memtable_bytes=23920640 -p axiom.memtable_pipeline_budget_bytes=1275068416',
         f'-p axiom.memtable_bytes={MEMTABLE[arm]} -p axiom.memtable_pipeline_budget_bytes={PIPELINE[arm]}'),
        ('--axiom-memtable-bytes 23920640 --axiom-memtable-pipeline-budget-bytes 1275068416',
         f'--axiom-memtable-bytes {MEMTABLE[arm]} --axiom-memtable-pipeline-budget-bytes {PIPELINE[arm]}'),
        ('   rg -q "\\[tiering\\] rolling-oversized-fold-commit" run.log; then',
         '   python3 "$result/verify_fold_policy.py" run.log > fold-policy.json; then'),
        ('summary.json tracked-service.status cpu-io-samples.tsv',
         'summary.json fold-policy.json tracked-service.status cpu-io-samples.tsv'),
    )
    for old, new in changes:
        if text.count(old) != 1:
            raise ValueError('unexpected frozen runner: ' + old)
        text = text.replace(old, new)
    for invariant in ('export AXIOM_ROLLING_OVERSIZED_FOLD=1',
                      'axiom.page_cache_bytes=65536', 'axiom.disable_wal=true',
                      'axiom.rolling_bottom=true', '-ge 805306368',
                      'prior_service_ticks', 'prior_ycsb_ticks',
                      'fresh-pool-header', 'sleep 30\nsleep 30'):
        if invariant not in text:
            raise ValueError('missing preserved invariant: ' + invariant)
    return text
