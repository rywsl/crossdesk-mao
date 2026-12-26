"""Exercise CrossDesk publication against a disposable local RustFS S3 service.

This is an acceptance harness, not a production publisher. It starts the
official RustFS image, creates a bucket, generates SigV4 pre-signed PUT/HEAD
URLs locally, runs ``publish_release.py`` and verifies the resulting receipt.
No cloud credentials or publication state are written outside the staged
release directory. The RustFS container and named volume are removed unless
``--keep`` is supplied.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import hmac
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid
import base64
from pathlib import Path
from urllib.parse import quote, urlencode


IMAGE = "rustfs/rustfs:latest"
ACCESS = "maoacceptance"
SECRET = "maoacceptance-secret"
REGION = "us-east-1"
SERVICE = "s3"


def run(*args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
    return subprocess.run(args, text=True, capture_output=True, check=check)


def sha256(value: bytes) -> str:
    return hashlib.sha256(value).hexdigest()


def signing_key(secret: str, date: str, region: str, service: str) -> bytes:
    key = hmac.new(("AWS4" + secret).encode(), date.encode(), hashlib.sha256).digest()
    key = hmac.new(key, region.encode(), hashlib.sha256).digest()
    key = hmac.new(key, service.encode(), hashlib.sha256).digest()
    return hmac.new(key, b"aws4_request", hashlib.sha256).digest()


def presign(endpoint: str, bucket: str, key: str, method: str, now: dt.datetime) -> str:
    host = endpoint.removeprefix("http://").removeprefix("https://").rstrip("/")
    path = "/" + "/".join(quote(part, safe="") for part in (bucket, *key.split("/")))
    stamp = now.strftime("%Y%m%dT%H%M%SZ")
    date = now.strftime("%Y%m%d")
    credential = f"{ACCESS}/{date}/{REGION}/{SERVICE}/aws4_request"
    query = {
        "X-Amz-Algorithm": "AWS4-HMAC-SHA256",
        "X-Amz-Credential": credential,
        "X-Amz-Date": stamp,
        "X-Amz-Expires": "900",
        "X-Amz-SignedHeaders": "host",
    }
    canonical_query = urlencode(sorted(query.items()))
    canonical_headers = f"host:{host}\n"
    canonical_request = "\n".join((method, path, canonical_query, canonical_headers, "host", "UNSIGNED-PAYLOAD"))
    scope = f"{date}/{REGION}/{SERVICE}/aws4_request"
    string_to_sign = "\n".join(("AWS4-HMAC-SHA256", stamp, scope, sha256(canonical_request.encode())))
    signature = hmac.new(signing_key(SECRET, date, REGION, SERVICE), string_to_sign.encode(), hashlib.sha256).hexdigest()
    query["X-Amz-Signature"] = signature
    return endpoint.rstrip("/") + path + "?" + urlencode(sorted(query.items()))


def request(method: str, url: str, body: bytes | None = None) -> urllib.request.http.client.HTTPResponse:
    return urllib.request.urlopen(urllib.request.Request(url, data=body, method=method), timeout=30)


def sign_manifest(payload: bytes) -> tuple[str, str, object]:
    """Create an ephemeral Ed25519 signature for local acceptance only."""
    try:
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
        from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat
        private = Ed25519PrivateKey.generate()
        signature = private.sign(payload)
        public = private.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
        return base64.b64encode(signature).decode(), base64.b64encode(public).decode(), private
    except ImportError:
        try:
            from nacl.signing import SigningKey
            private = SigningKey.generate()
            signature = private.sign(payload).signature
            return base64.b64encode(signature).decode(), base64.b64encode(bytes(private.verify_key)).decode(), private
        except ImportError as error:
            raise RuntimeError("local signed acceptance requires Python cryptography or pynacl") from error


def verify_manifest_signature(payload: bytes, signature: str, public_key: str) -> None:
    signed = base64.b64decode(signature, validate=True)
    public = base64.b64decode(public_key, validate=True)
    try:
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
        Ed25519PublicKey.from_public_bytes(public).verify(signed, payload)
    except ImportError:
        from nacl.signing import VerifyKey
        VerifyKey(public).verify(payload, signed)


def wait_health(endpoint: str) -> None:
    for _ in range(60):
        try:
            with urllib.request.urlopen(endpoint + "/health", timeout=2) as response:
                if 200 <= response.status < 300:
                    return
        except (OSError, urllib.error.HTTPError):
            time.sleep(1)
    raise RuntimeError("RustFS health endpoint did not become ready")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release", type=Path, help="staged CrossDesk release directory")
    parser.add_argument("--docker", default=shutil.which("docker"), help="Docker-compatible CLI, defaults to docker")
    parser.add_argument("--keep", action="store_true", help="keep the RustFS container and volume for inspection")
    args = parser.parse_args(argv)
    if not args.docker:
        raise SystemExit("docker-compatible CLI is required")
    release = args.release.resolve()
    if not (release / "publication.json").is_file():
        raise SystemExit(f"staged release is missing publication.json: {release}")

    name = "mao-rustfs-acceptance-" + uuid.uuid4().hex[:10]
    volume = name + "-data"
    endpoint = "http://127.0.0.1:19000"
    started = False
    try:
        run(args.docker, "volume", "create", volume)
        run(args.docker, "run", "-d", "--name", name, "-p", "127.0.0.1:19000:9000",
            "-e", f"RUSTFS_ACCESS_KEY={ACCESS}", "-e", f"RUSTFS_SECRET_KEY={SECRET}",
            "-e", "RUSTFS_VOLUMES=/data", "-v", f"{volume}:/data", IMAGE)
        started = True
        wait_health(endpoint)
        bucket = "mao-release-acceptance"
        now = dt.datetime.now(dt.timezone.utc)
        # Bucket creation is deliberately signed with the same local credentials.
        bucket_url = presign(endpoint, bucket, "", "PUT", now).rstrip("/")
        with request("PUT", bucket_url):
            pass
        publication = json.loads((release / "publication.json").read_text(encoding="utf8"))
        manifest_bytes = (release / publication["manifest"]).read_bytes()
        signature, public_key, _private = sign_manifest(manifest_bytes)
        verify_manifest_signature(manifest_bytes, signature, public_key)
        download_key = f"crossdesk/{release.name}/{publication['artifact']}"
        plan: dict[str, object] = {"provider": "s3", "downloadUrl": presign(endpoint, bucket, download_key, "GET", now)}
        for name_key in ("artifact", "manifest", "sourceArchive"):
            object_key = f"crossdesk/{release.name}/{publication[name_key]}"
            plan[name_key] = {"putUrl": presign(endpoint, bucket, object_key, "PUT", now),
                              "verifyUrl": presign(endpoint, bucket, object_key, "HEAD", now), "objectKey": object_key}
        with tempfile.TemporaryDirectory(prefix="mao-rustfs-plan-") as directory:
            plan_path = Path(directory) / "presigned-plan.json"
            plan_path.write_text(json.dumps(plan, indent=2), encoding="utf8")
            result = run(sys.executable, str(Path(__file__).with_name("publish_release.py")), str(release), "--plan", str(plan_path), "--allow-http")
            report = json.loads(result.stdout)
        if report.get("uploadStatus") != "verified":
            raise RuntimeError(f"RustFS publication was not verified: {report}")
        updated = json.loads((release / "publication.json").read_text(encoding="utf8"))
        receipt = updated.get("uploadReceipt", {})
        updated["signature"] = {
            "status": "verified", "algorithm": "Ed25519", "manifest": publication["manifest"],
            "value": signature, "publicKey": public_key,
        }
        updated["missing"] = sorted(set(item for item in updated.get("missing", []) if item not in {"signature", "downloadUrl"}))
        updated["ready"] = not updated["missing"]
        (release / "publication.json").write_text(json.dumps(updated, indent=2) + "\n", encoding="utf8")
        downloaded = request("GET", updated["downloadUrl"]).read()
        if downloaded != (release / publication["artifact"]).read_bytes():
            raise RuntimeError("RustFS download URL returned different artifact bytes")
        if receipt.get("provider") != "s3" or receipt.get("status") != "verified":
            raise RuntimeError("publication.json does not contain a verified RustFS receipt")
        print(json.dumps({"ok": True, "provider": "rustfs", "release": str(release), "uploadStatus": receipt["status"], "signature": "verified", "download": "verified", "ready": updated.get("ready"), "missing": updated.get("missing", [])}, sort_keys=True))
        return 0
    finally:
        if started and not args.keep:
            run(args.docker, "rm", "-f", name, check=False)
            run(args.docker, "volume", "rm", "-f", volume, check=False)


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, subprocess.CalledProcessError, urllib.error.URLError) as error:
        print(json.dumps({"ok": False, "error": str(error)}))
        raise SystemExit(1)
