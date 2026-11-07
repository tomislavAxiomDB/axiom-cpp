import io
import json
from pathlib import Path
import tempfile
import unittest

from axiom_client.shell import Shell, binary, run_commands
from axiom_client.shell_state import ReceiptFile
from axiom_client.session import Session
from axiom_client.client import Client
from axiom_client.config import ClientLimits
from test_contract import Stub, LostReply, reply


class MemoryReceipt:
    def __init__(self, saved): self.saved = saved
    def load(self): return json.loads(json.dumps(self.saved))
    def save(self, state): self.saved = json.loads(json.dumps(state))


class ShellTests(unittest.TestCase):
    def setUp(self):
        self.client = object.__new__(Client)
        self.client.limits = ClientLimits(1, 4096, 8192)
        self.stub = self.client._stub = Stub()
        self.receipt = MemoryReceipt(Session(self.client, 'a' * 64, 100000).state())
        self.shell = Shell(self.client, self.receipt, None, lambda item: None)

    def run_script(self, commands, **options):
        output = io.StringIO()
        source = io.BytesIO(('\n'.join(json.dumps(c) for c in commands) + '\n').encode())
        code = run_commands(self.shell, source, output, io.StringIO(), 8192, **options)
        return code, [json.loads(line) for line in output.getvalue().splitlines()]

    def test_uncertainty_stops_script_and_survives_shell_restore(self):
        self.stub.actions = [LostReply(), reply(replayed=True)]
        code, output = self.run_script([{'op': 'put', 'key': {'base64': 'AP8='}, 'value': 'v', 'durability': 'sync'},
                                       {'op': 'put', 'key': 'different', 'value': 'v', 'durability': 'sync'}])
        self.assertEqual(code, 1)
        self.assertEqual(len(output), 1)
        self.assertEqual(len(self.stub.calls), 1)
        self.assertTrue(self.receipt.saved['pending']['uncertain'])
        self.shell = Shell(self.client, self.receipt, None, lambda item: None)
        code, output = self.run_script([{'op': 'retry'}])
        self.assertEqual(code, 0)
        self.assertTrue(output[0]['result']['replayed'])
        self.assertEqual(self.stub.calls[0], self.stub.calls[1])

    def test_explicit_continue_can_resolve_but_keeps_failure_exit(self):
        self.stub.actions = [LostReply(), reply(replayed=True)]
        code, output = self.run_script([{'op': 'put', 'key': 'k', 'value': 'v', 'durability': 'sync'},
                                       {'op': 'retry'}], continue_on_error=True)
        self.assertEqual(code, 1)
        self.assertEqual([row['ok'] for row in output], [False, True])
        self.assertIsNone(self.receipt.saved['pending'])

    def test_invalid_commands_do_not_submit(self):
        for command in [
            {'op': 'put', 'key': 'k', 'value': 'v'},
            {'op': 'put', 'key': 'k', 'value': 'v', 'durability': 'sync', 'typo': True},
            {'op': 'drop-namespace', 'name': 'n', 'expected_id': 0},
            {'op': 'scan', 'limit': True},
            {'op': 'batch', 'durability': 'sync', 'mutations': [{'op': 'put', 'key': 'k'}]},
            {'op': 'begin', 'mode': 'optimistic', 'durability': 'unknown'},
        ]:
            code, _ = self.run_script([command]); self.assertEqual(code, 1)
        self.assertEqual(self.stub.calls, [])

    def test_input_bounds_and_duplicate_fields(self):
        for data, limit in [(b'{"op":"get","op":"put"}\n', 100), (b'x' * 101, 100)]:
            output = io.StringIO()
            self.assertEqual(run_commands(self.shell, io.BytesIO(data), output, io.StringIO(), limit), 1)
            self.assertFalse(json.loads(output.getvalue())['ok'])
        self.assertEqual(self.stub.calls, [])

    def test_binary_input(self):
        self.assertEqual(binary({'base64': 'AP8='}), b'\x00\xff')
        self.assertEqual(binary('text'), b'text')
        for bad in ({'base64': '?'}, ['bytes'], 1, {'base64': 'YQ==', 'extra': 1}):
            with self.assertRaises(ValueError): binary(bad)

    def test_receipt_exclusivity_target_and_atomic_roundtrip(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'receipt.json'
            with ReceiptFile(path, 'target') as receipt:
                self.assertIsNone(receipt.load())
                receipt.save(self.receipt.saved)
                self.assertEqual(receipt.load(), self.receipt.saved)
                self.assertEqual(path.stat().st_mode & 0o777, 0o600)
                with self.assertRaises(BlockingIOError):
                    with ReceiptFile(path, 'target'): pass
            with ReceiptFile(path, 'other-target') as receipt:
                with self.assertRaises(ValueError): receipt.load()
            with ReceiptFile(path, 'target') as receipt:
                self.assertEqual(receipt.load(), self.receipt.saved)
