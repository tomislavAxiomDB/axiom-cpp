"""Retry only the unchanged catalog reader's pre-read in-flight assertion."""
import ast
import inspect
from pathlib import Path
import sys
import textwrap
import time


_ENTRY_ASSERTIONS = ast.parse("""
assert pathlib.Path('/sys/class/block/nvme2n1/device/serial').read_text().strip() == SERIAL
assert pathlib.Path('/sys/class/block/nvme2n1/inflight').read_text().split() == ['0', '0']
""").body
_NO_ARGUMENTS = ast.parse('def catalog(): pass').body[0].args
_TIMEOUT = 'device did not become idle before catalog verification'


def _entry_guard(catalog):
    """Fail closed unless source identifies the isolated, pre-read assertion."""
    if sys.flags.optimize or not inspect.isfunction(catalog) or hasattr(catalog, '__wrapped__'):
        raise ValueError('catalog requires an ordinary function with assertions enabled')
    lines, first_line = inspect.getsourcelines(catalog)
    if first_line != catalog.__code__.co_firstlineno:
        raise ValueError('catalog source and code locations differ')
    source = textwrap.dedent(''.join(lines))
    tree = ast.parse(source)
    if len(tree.body) != 1 or not isinstance(tree.body[0], ast.FunctionDef):
        raise ValueError('unexpected catalog function shape')
    function = tree.body[0]
    same = lambda left, right: ast.dump(left, include_attributes=False) == ast.dump(right, include_attributes=False)
    if (function.name != 'catalog' or catalog.__code__.co_name != 'catalog'
            or function.decorator_list or not same(function.args, _NO_ARGUMENTS)
            or catalog.__code__.co_freevars or len(function.body) < 3
            or any(isinstance(node, (ast.Yield, ast.YieldFrom)) for node in ast.walk(function))
            or not all(same(actual, expected) for actual, expected
                       in zip(function.body[:2], _ENTRY_ASSERTIONS))):
        raise ValueError('unexpected catalog entry guards')
    guard = function.body[1]
    if (guard.lineno != guard.end_lineno
            or function.body[0].end_lineno >= guard.lineno
            or function.body[2].lineno <= guard.end_lineno):
        raise ValueError('catalog in-flight assertion must occupy its own line')
    return catalog.__code__, first_line + guard.lineno - 1


def make_idle_catalog(catalog, *, read_inflight=None,
                      monotonic=time.monotonic, sleep=time.sleep):
    """Bind a read-only catalog retry; never wrap benchmark or deletion work.

    Both the initial idle wait and the guarded entry race share the historical
    30-second budget. The reader, serial guard, parsing and later checks remain
    unchanged; an exception from anywhere else propagates immediately.
    """
    code, guard_line = _entry_guard(catalog)
    if read_inflight is None:
        read_inflight = Path('/sys/class/block/nvme2n1/inflight').read_text

    def idle_catalog():
        deadline = monotonic() + 30
        while True:
            if monotonic() >= deadline:
                raise TimeoutError(_TIMEOUT)
            if read_inflight().split() == ['0', '0']:
                if monotonic() >= deadline:
                    raise TimeoutError(_TIMEOUT)
                try:
                    return catalog()
                except AssertionError as error:
                    terminal = error.__traceback__
                    while terminal.tb_next is not None:
                        terminal = terminal.tb_next
                    if terminal.tb_frame.f_code is not code or terminal.tb_lineno != guard_line:
                        raise
            remaining = deadline - monotonic()
            if remaining <= 0:
                raise TimeoutError(_TIMEOUT)
            sleep(min(0.01, remaining))

    return idle_catalog
