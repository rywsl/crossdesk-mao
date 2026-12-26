import json
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from publish_release import PublishError, load_plan, publish


class UploadHandler(BaseHTTPRequestHandler):
    objects = {}

    def do_PUT(self):
        size = int(self.headers.get("Content-Length", "0"))
        self.objects[self.path] = self.rfile.read(size)
        self.send_response(200)
        self.send_header("ETag", '"test-etag"')
        self.send_header("x-amz-version-id", "v1")
        self.end_headers()

    def do_HEAD(self):
        body = self.objects.get(self.path)
        if body is None:
            self.send_response(404)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("ETag", '"test-etag"')
        self.end_headers()

    def do_GET(self):
        body = self.objects.get(self.path)
        if body is None:
            self.send_response(404)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        return


class PublishReleaseTest(unittest.TestCase):
    def setUp(self):
        UploadHandler.objects = {}
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), UploadHandler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2)

    def test_presigned_upload_and_head_receipt(self):
        base = f"http://127.0.0.1:{self.server.server_port}"
        with tempfile.TemporaryDirectory() as directory:
            release = Path(directory) / "release"
            release.mkdir()
            (release / "host.exe").write_bytes(b"host")
            (release / "manifest.unsigned.json").write_text("{}", encoding="utf8")
            (release / "source-and-notices.zip").write_bytes(b"zip")
            (release / "publication.json").write_text(json.dumps({
                "provider": "s3", "artifact": "host.exe", "manifest": "manifest.unsigned.json",
                "sourceArchive": "source-and-notices.zip", "downloadUrl": None,
                "signature": {"status": "missing"}, "uploadReceipt": {"status": "missing"},
                "ready": False, "missing": ["downloadUrl", "signature", "uploadReceipt"],
            }), encoding="utf8")
            plan = Path(directory) / "plan.json"
            plan.write_text(json.dumps({
                "provider": "s3",
                **{name: {"putUrl": f"{base}/{name}", "verifyUrl": f"{base}/{name}", "objectKey": f"mao/{name}"}
                   for name in ("artifact", "manifest", "sourceArchive")},
            }), encoding="utf8")
            result = publish(release, plan, allow_http=True)
            self.assertEqual(result["uploadStatus"], "verified")
            self.assertFalse(result["ready"])
            self.assertIn("signature", result["missing"])
            publication = json.loads((release / "publication.json").read_text(encoding="utf8"))
            self.assertEqual(publication["uploadReceipt"]["status"], "verified")
            self.assertEqual(publication["uploadReceipt"]["objects"]["artifact"]["versionId"], "v1")

    def test_rejects_embedded_credentials(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "plan.json"
            path.write_text(json.dumps({
                "provider": "s3",
                **{name: {"putUrl": "https://user:secret@example.invalid/object", "objectKey": name}
                   for name in ("artifact", "manifest", "sourceArchive")},
            }), encoding="utf8")
            with self.assertRaises(PublishError):
                load_plan(path)

    def test_verified_signature_and_download_mark_candidate_ready(self):
        base = f"http://127.0.0.1:{self.server.server_port}"
        with tempfile.TemporaryDirectory() as directory:
            release = Path(directory) / "release"
            release.mkdir()
            (release / "host.exe").write_bytes(b"host")
            (release / "manifest.unsigned.json").write_text("{}", encoding="utf8")
            (release / "source-and-notices.zip").write_bytes(b"zip")
            (release / "publication.json").write_text(json.dumps({
                "provider": "s3", "artifact": "host.exe", "manifest": "manifest.unsigned.json",
                "sourceArchive": "source-and-notices.zip", "downloadUrl": None,
                "signature": {"status": "verified", "algorithm": "Ed25519", "manifest": "manifest.unsigned.json", "value": "sig"},
                "uploadReceipt": {"status": "missing"}, "ready": False,
                "missing": ["downloadUrl", "signature", "uploadReceipt"],
            }), encoding="utf8")
            plan = Path(directory) / "plan.json"
            plan.write_text(json.dumps({
                "provider": "s3", "downloadUrl": f"{base}/artifact",
                **{name: {"putUrl": f"{base}/{name}", "verifyUrl": f"{base}/{name}", "objectKey": f"mao/{name}"}
                   for name in ("artifact", "manifest", "sourceArchive")},
            }), encoding="utf8")
            result = publish(release, plan, allow_http=True)
            self.assertTrue(result["ready"])
            self.assertEqual(result["missing"], [])


if __name__ == "__main__":
    unittest.main()
