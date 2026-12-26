import json
import tempfile
import unittest
from pathlib import Path

from check_test_processes import violations
from release_verify import verify


class ReleaseVerifyTest(unittest.TestCase):
    def test_windows_process_policy_is_enforced(self):
        directory = Path(__file__).resolve().parent
        paths = [directory / "verify.py", directory / "test_release_verify.py"]
        self.assertEqual(violations(paths), [])

    def test_verifies_staged_release(self):
        root = Path(__file__).resolve().parents[2] / "build" / "mao" / "source-control-release3" / "0.1.0-rc.3"
        if not root.is_dir():
            self.skipTest("local staged candidate is unavailable")
        result = verify(root)
        self.assertFalse(result["ready"])
        self.assertIn("signature", result["missing"])
        self.assertIn("uploadReceipt", result["missing"])

    def test_rejects_changed_artifact(self):
        root = Path(__file__).resolve().parents[2] / "build" / "mao" / "source-control-release3" / "0.1.0-rc.3"
        if not root.is_dir():
            self.skipTest("local staged candidate is unavailable")
        with tempfile.TemporaryDirectory() as directory:
            copy = Path(directory) / root.name
            import shutil
            shutil.copytree(root, copy)
            artifact = next((copy / "host").rglob("mao-crossdesk-host.exe"))
            artifact.write_bytes(artifact.read_bytes() + b"changed")
            with self.assertRaises(ValueError):
                verify(copy)


if __name__ == "__main__":
    unittest.main()
