"""Exclusive, durable shell receipt ownership across process invocations."""
import fcntl
import json
import os
from pathlib import Path
import tempfile


class ReceiptFile:
    def __init__(self, path, target):
        self.path = Path(path)
        self.target = target
        self.lock = None

    def __enter__(self):
        fd = os.open(str(self.path) + '.lock', os.O_CREAT | os.O_RDWR, 0o600)
        self.lock = os.fdopen(fd, 'a')
        try:
            fcntl.flock(self.lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BaseException:
            self.lock.close()
            self.lock = None
            raise
        return self

    def load(self):
        if not self.path.exists():
            return None
        with self.path.open() as source:
            value = json.load(source)
        if not isinstance(value, dict) or set(value) != {'version', 'target', 'session'} or value['version'] != 1:
            raise ValueError('invalid shell receipt file')
        if value['target'] != self.target:
            raise ValueError('receipt belongs to a different target')
        return value['session']

    def save(self, session):
        if self.lock is None:
            raise RuntimeError('receipt file is not owned')
        fd, temporary = tempfile.mkstemp(prefix=self.path.name + '.', suffix='.tmp', dir=self.path.parent)
        try:
            with os.fdopen(fd, 'w') as output:
                json.dump({'version': 1, 'target': self.target, 'session': session}, output)
                output.write('\n')
                output.flush()
                os.fsync(output.fileno())
            os.replace(temporary, self.path)
            directory = os.open(self.path.parent, os.O_RDONLY | os.O_DIRECTORY)
            try:
                os.fsync(directory)
            finally:
                os.close(directory)
        finally:
            try:
                os.unlink(temporary)
            except FileNotFoundError:
                pass

    def __exit__(self, *_):
        if self.lock is not None:
            self.lock.close()
            self.lock = None
