set pagination off
set confirm off
set breakpoint pending off
python
import gdb
try:
    # '*' is essential: stop at the first machine instruction, before member
    # initializers can mount storage. A source-line breakpoint is too late.
    symbol = "'axiom::Database::Database(axiom::DatabaseConfig const&)'"
    bp = gdb.Breakpoint("*" + symbol)
    if not bp.is_valid() or len(bp.locations) != 1:
        raise RuntimeError("constructor entry breakpoint was not resolved uniquely")
    gdb.execute("run")
    pc = int(gdb.parse_and_eval("$pc"))
    if len(bp.locations) != 1 or pc != bp.locations[0].address:
        raise RuntimeError("inferior did not stop at constructor's first instruction")
    if gdb.selected_frame().architecture().name() != 'i386:x86-64':
        raise RuntimeError('configuration argument check requires the qualified x86-64 ABI')
    config = gdb.parse_and_eval('(axiom::DatabaseConfig*)$rsi').dereference()
    if not bool(config['page_cache_share_pipeline']):
        raise RuntimeError('cache sharing is not enabled')
    if int(config['page_cache_bytes']) != 72995569664 or int(config['memtable_pipeline_budget_bytes']) != 2550136832:
        raise RuntimeError('cache or pipeline capacity changed')
    if int(config['max_memtable_size']) != 47841280:
        raise RuntimeError('preferred per-shard memtable capacity changed')
    if int(config['resident_pipeline_budget_bytes']) != 0:
        raise RuntimeError('resident pipeline configuration changed')
    print('CONFIG_PREFLIGHT_SHARING_ENABLED floor_bytes=72995569664 pipeline_bytes=2550136832')
    print("CONFIG_PREFLIGHT_STOPPED_BEFORE_DATABASE_CONSTRUCTION")
    gdb.execute("kill")
    gdb.execute("quit 0")
except BaseException as error:
    print("CONFIG_PREFLIGHT_FAILED: " + repr(error))
    gdb.execute("quit 1")
end
