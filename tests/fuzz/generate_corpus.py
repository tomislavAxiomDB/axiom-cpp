#!/usr/bin/env python3
"""Recreate the small, reviewable format-boundary seed corpus."""
from pathlib import Path

def varint(value):
    parts = [value & 127]
    while value >= 128:
        value >>= 7; parts.append((value & 127) | 128)
    return bytes(reversed(parts))

def main():
    root = Path(__file__).resolve().parent / 'corpus'
    def save(target, name, data):
        path = root / target / name; path.parent.mkdir(parents=True, exist_ok=True); path.write_bytes(data)
    for value in (0, 1, 127, 128, 16383, 16384, 2**32-1, 2**32, 2**64-1, 2**64):
        save('varint', 'value-' + str(value), varint(value))
    save('varint', 'unfinished', b'\xff' * 10)
    save('varint', 'leading-zero', b'\x80\x01')
    for tag, base in ((1, 0), (12, 100), (2**59-4, 0), (1, 2**56-1), (1, 2**56), (0, 0)):
        save('record_header', f'{tag}-{base}', tag.to_bytes(8, 'big') + base.to_bytes(8, 'big'))
    for header in (0, 1, 2, 4091, 4095, 0x8000, 0x8002, 0xf002):
        save('page_header', 'header-' + str(header), header.to_bytes(2, 'big') + bytes(4094))
    def record(kind, family, key, value):
        return bytes([kind]) + varint(family) + varint(len(key)) + key + varint(len(value)) + value
    records = [record(1, 0, b'', b''), record(1, 2**32-1, b'key', b'\x00value'),
               record(2, 1, b'key', b''), record(3, 2, b'a', b'z'), record(4, 0, b'merge', b'operand')]
    magic = b'AXBATCH\x01'
    save('write_batch', 'empty', magic + bytes(4))
    save('write_batch', 'all-operations', magic + len(records).to_bytes(4, 'little') + b''.join(records))
    save('write_batch', 'truncated', magic + len(records).to_bytes(4, 'little') + b''.join(records)[:-1])
    save('write_batch', 'bad-count', magic + (2**32-1).to_bytes(4, 'little'))
    save('wal_frame', 'batch-all-operations', b'\x01' + magic + len(records).to_bytes(4, 'little') + b''.join(records))
    save('wal_frame', 'batch-empty', b'\x01' + magic + bytes(4))
    save('wal_frame', 'batch-bad-count', b'\x01' + magic + (2**32-1).to_bytes(4, 'little'))
    for kind in (0, 1, 2, 3, 7):
        save('wal_frame', 'point-kind-' + str(kind),
             b'\x02' + (1 | (kind << 56)).to_bytes(8, 'little') + b'\x03key\x00')
    save('wal_frame', 'raw-truncated-magic', b'\x00XIOMWAL\x03')

if __name__ == '__main__': main()
