import hashlib
import json
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from fetch_mcu_runtime import install_bundle


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


class FetchMcuRuntimeTest(unittest.TestCase):
    def make_bundle(self, *, platform: str = "windows", arch: str = "x64", unsafe: bool = False):
        temporary = tempfile.TemporaryDirectory()
        root = Path(temporary.name)
        source = root / "bundle-root"
        source.mkdir()
        library = source / ("mcu_core_noversion.lib" if platform == "windows" else "libmcu_core.a")
        library.write_bytes(b"closed MCU archive")
        manifest = {
            "schema": "mao.mcu.runtime/1",
            "component": "mcu",
            "platform": platform,
            "arch": arch,
            "version": "1.20.1",
            "sha256": "sha256:" + "1" * 64,
            "modelSha256": "sha256:" + "2" * 64,
            "providers": ["CPUExecutionProvider"],
            "staticLibrary": library.name,
            "linkLibrary": library.name,
            "sourcePolicy": "closed-binary-only",
        }
        (source / "mcu-runtime.json").write_text(json.dumps(manifest), encoding="utf8")
        archive = root / "mcu-runtime.tar.gz"
        with tarfile.open(archive, "w:gz") as tar:
            tar.add(source, arcname="mcu-runtime")
            if unsafe:
                info = tarfile.TarInfo("mcu-runtime/../source.rs")
                info.size = 1
                tar.addfile(info, __import__("io").BytesIO(b"x"))
        return temporary, archive, manifest

    def test_installs_binary_only_bundle_and_selects_link_archive(self):
        temporary, archive, _manifest = self.make_bundle()
        try:
            with tempfile.TemporaryDirectory() as destination:
                output = Path(destination) / "runtime"
                installed = install_bundle(archive, digest(archive), "windows", "x64", output)
                self.assertEqual(installed, output / "mcu-runtime.json")
                self.assertTrue((output / "mcu_core_noversion.lib").is_file())
                self.assertEqual(json.loads(installed.read_text())["sourcePolicy"], "closed-binary-only")
        finally:
            temporary.cleanup()

    def test_rejects_source_files_in_bundle(self):
        temporary, archive, _manifest = self.make_bundle(unsafe=True)
        try:
            with tempfile.TemporaryDirectory() as destination:
                with self.assertRaises(ValueError):
                    install_bundle(archive, digest(archive), "windows", "x64", Path(destination) / "runtime")
        finally:
            temporary.cleanup()

    def test_rejects_matrix_mismatch(self):
        temporary, archive, _manifest = self.make_bundle(platform="linux", arch="arm64")
        try:
            with tempfile.TemporaryDirectory() as destination:
                with self.assertRaises(ValueError):
                    install_bundle(archive, digest(archive), "windows", "x64", Path(destination) / "runtime")
        finally:
            temporary.cleanup()


if __name__ == "__main__":
    unittest.main()
