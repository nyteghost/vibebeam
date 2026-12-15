"""Offline tests for the Linux TrueHDR fetcher. Run with python -B <this file>."""
from contextlib import redirect_stdout
import hashlib
import importlib.util
import io
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch
import zipfile

script = Path(__file__).resolve().parents[2] / 'tools/linux_truehdr/fetch_runtime.py'
spec = importlib.util.spec_from_file_location('fetch_runtime', script)
assert spec and spec.loader
fetch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fetch)


@unittest.skipUnless(sys.platform.startswith('linux'), 'Linux TrueHDR fetcher')
class FetchTests(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = Path(root.name)
        self.dest = self.root / 'runtime'
        data = io.BytesIO()
        with zipfile.ZipFile(data, 'w') as archive:
            archive.writestr('nvvfx/libs/test.so', b'fixture')
        self.payload = data.getvalue()
        self.digest = hashlib.sha256(self.payload).hexdigest()

    def invoke(self, *args):
        with patch.object(sys, 'argv', ['fetch_runtime.py', str(self.dest), *args]), \
                patch.object(fetch, 'SHA256', self.digest):
            with redirect_stdout(io.StringIO()):
                fetch.main()

    def test_total_deadline_interrupts_a_single_read_and_cleans_up(self):
        started = self.root / 'reading'
        finished = self.root / 'finished'

        class SlowResponse(io.BytesIO):
            def read(self, size=-1):
                if self.tell() == 0:
                    return super().read(10)
                if self.tell() >= len(self.getvalue()):
                    return b''
                started.touch()
                time.sleep(2)  # No return to the outer loop during this read.
                finished.touch()
                return super().read(size)

        with patch.object(fetch, 'DOWNLOAD_TIMEOUT', 0.5, create=True), \
                patch.object(fetch.urllib.request, 'urlopen', return_value=SlowResponse(self.payload)):
            with self.assertRaisesRegex(TimeoutError, 'TrueHDR download'):
                self.invoke()
        self.assertTrue(started.exists())
        self.assertFalse(finished.exists())
        self.assertEqual(list(self.root.iterdir()), [started])

    def check_runtime(self):
        self.assertEqual((self.dest / 'nvvfx/libs/test.so').read_bytes(), b'fixture')
        self.assertEqual((self.dest / 'runtime-provenance.txt').read_text(),
                         f'url={fetch.URL}\nsha256={self.digest}\n')
        self.assertFalse(list(self.root.glob('truehdr-fetch-*')))

    def test_completed_download_is_verified_and_published(self):
        with patch.object(fetch.urllib.request, 'urlopen', return_value=io.BytesIO(self.payload)):
            self.invoke()
        self.check_runtime()

    def test_corrupt_download_is_not_published(self):
        with patch.object(fetch.urllib.request, 'urlopen', return_value=io.BytesIO(b'wrong')):
            with self.assertRaisesRegex(RuntimeError, 'digest mismatch'):
                self.invoke()
        self.assertEqual(list(self.root.iterdir()), [])

    def test_worker_failure_is_not_mistaken_for_completion(self):
        with patch.object(fetch.urllib.request, 'urlopen', side_effect=SystemExit(7)):
            with self.assertRaisesRegex(RuntimeError, 'TrueHDR download failed.*7'):
                self.invoke()
        self.assertEqual(list(self.root.iterdir()), [])

    def test_local_wheel_skips_download_but_not_verification(self):
        local = self.root / 'cached.whl'
        with patch.object(fetch.urllib.request, 'urlopen', side_effect=AssertionError('network access')):
            local.write_bytes(b'wrong')
            with self.assertRaisesRegex(RuntimeError, 'digest mismatch'):
                self.invoke('--wheel', str(local))
            local.write_bytes(self.payload)
            self.invoke('--wheel', str(local))
        self.check_runtime()
        self.assertEqual(local.read_bytes(), self.payload)


if __name__ == '__main__':
    unittest.main()
