import argparse
import hashlib
import json
import os
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_static_ort import resolve_providers
from verify_static_runtime import verify


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def receipt_digest(root: Path, libraries: list[str]) -> str:
    return hashlib.sha256(
        "\n".join(f"{name}:{digest(root / name)}" for name in libraries).encode()
    ).hexdigest()


class StaticRuntimeVerificationTest(unittest.TestCase):
    def test_gpu_first_provider_resolution_keeps_cpu_fallback(self):
        self.assertEqual(
            resolve_providers("DmlExecutionProvider,CPUExecutionProvider", "Windows"),
            ["DmlExecutionProvider", "CPUExecutionProvider"],
        )
        self.assertEqual(resolve_providers("AUTO", "Windows"), ["DmlExecutionProvider", "CPUExecutionProvider"])
        with patch.dict(os.environ, {
            "CUDA_PATH": "",
            "CUDA_HOME": "",
            "ROCM_PATH": "",
            "HIP_PATH": "",
        }, clear=False):
            self.assertEqual(resolve_providers("AUTO", "Linux"), ["CPUExecutionProvider"])

    def make_inputs(self, shared: bool = False):
        directory = tempfile.TemporaryDirectory()
        root = Path(directory.name)
        include = root / "install" / "include"
        library_dir = root / "install" / "lib"
        include.mkdir(parents=True)
        library_dir.mkdir(parents=True)
        (include / "onnxruntime_c_api.h").write_text("/* test */\n", encoding="utf8")
        suffix = ".dll" if shared else ".a"
        library = f"install/lib/libonnxruntime{suffix}"
        (root / library).write_bytes(b"static test archive")
        model = root / "model.onnx"
        model.write_bytes(b"model")
        ort_hash = receipt_digest(root, [library])
        (root / "ort-static.json").write_text(
            json.dumps({
                "schema": "mao.ort-static/1",
                "version": "1.20.1",
                "sha256": ort_hash,
                "libraries": [library],
                "providers": ["CPUExecutionProvider"],
            }),
            encoding="utf8",
        )
        args = argparse.Namespace(
            root=str(root),
            include=str(include),
            model=str(model),
            ort_version="1.20.1",
            ort_sha256=ort_hash,
            model_sha256=digest(model),
        )
        return directory, root, args

    def test_accepts_static_archives_under_the_install_tree(self):
        directory, _root, args = self.make_inputs()
        try:
            result = verify(args)
            self.assertEqual(result["schema"], "mao.ort-static/1")
            self.assertEqual(result["libraries"], ["install/lib/libonnxruntime.a"])
        finally:
            directory.cleanup()

    def test_rejects_shared_onnxruntime_input(self):
        directory, _root, args = self.make_inputs(shared=True)
        try:
            with self.assertRaises(ValueError):
                verify(args)
        finally:
            directory.cleanup()


if __name__ == "__main__":
    unittest.main()
