"""Publish a staged MAO host through credential-free pre-signed URLs.

The caller supplies short-lived PUT URLs issued by S3, COS or an HTTPS
gateway.  This process never receives cloud credentials and never prints the
URLs, because the query string may contain the signing material.  A separate
HEAD URL is required before an upload is called ``verified``.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timezone
from pathlib import Path


OBJECTS = ("artifact", "manifest", "sourceArchive")
PROVIDERS = {"s3", "cos", "https"}


class PublishError(ValueError):
    """A release cannot be published safely."""


def digest(path: Path) -> str:
    return "sha256:" + hashlib.sha256(path.read_bytes()).hexdigest()


def validate_url(value: str, *, allow_http: bool = False) -> str:
    parsed = urllib.parse.urlparse(value)
    schemes = {"https"} | ({"http"} if allow_http else set())
    if parsed.scheme not in schemes or not parsed.netloc or parsed.username or parsed.password:
        raise PublishError("pre-signed URL must be HTTPS without embedded credentials")
    return value


def _validate_object_key(value: str) -> str:
    if not isinstance(value, str) or not value or value.startswith("/") or ".." in value.split("/"):
        raise PublishError("objectKey must be a relative object path")
    return value


def load_plan(path: Path, *, allow_http: bool = False) -> dict:
    try:
        plan = json.loads(path.read_text(encoding="utf8"))
    except (OSError, json.JSONDecodeError) as error:
        raise PublishError(f"invalid pre-signed URL plan: {error}") from error
    provider = plan.get("provider")
    if provider not in PROVIDERS:
        raise PublishError("pre-signed URL plan has an invalid provider")
    for name in OBJECTS:
        item = plan.get(name)
        if not isinstance(item, dict):
            raise PublishError(f"pre-signed URL plan is missing {name}")
        put_url = item.get("putUrl")
        if not isinstance(put_url, str):
            raise PublishError(f"{name}.putUrl is required")
        validate_url(put_url, allow_http=allow_http)
        verify_url = item.get("verifyUrl")
        if verify_url is not None:
            if not isinstance(verify_url, str):
                raise PublishError(f"{name}.verifyUrl must be a URL")
            validate_url(verify_url, allow_http=allow_http)
        _validate_object_key(item.get("objectKey"))
    download_url = plan.get("downloadUrl")
    if download_url is not None:
        if not isinstance(download_url, str):
            raise PublishError("downloadUrl must be a URL")
        validate_url(download_url, allow_http=allow_http)
    return plan


def _response_receipt(response, path: Path, object_key: str) -> dict:
    return {
        "objectKey": object_key,
        "etag": response.headers.get("ETag") or response.headers.get("Etag"),
        "versionId": response.headers.get("x-amz-version-id") or response.headers.get("x-cos-version-id"),
        "size": path.stat().st_size,
        "digest": digest(path),
    }


def upload(path: Path, url: str, object_key: str, *, timeout: float = 60.0) -> dict:
    request = urllib.request.Request(
        url,
        data=path.read_bytes(),
        method="PUT",
        headers={"Content-Type": "application/octet-stream", "Content-Length": str(path.stat().st_size)},
    )
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            if response.status < 200 or response.status >= 300:
                raise PublishError(f"upload failed with HTTP {response.status}")
            receipt = _response_receipt(response, path, object_key)
    except (OSError, urllib.error.HTTPError, urllib.error.URLError) as error:
        raise PublishError(f"upload failed: {error}") from error
    return receipt


def verify_head(receipt: dict, url: str, *, timeout: float = 30.0) -> dict:
    request = urllib.request.Request(url, method="HEAD")
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            if response.status < 200 or response.status >= 300:
                raise PublishError(f"receipt verification failed with HTTP {response.status}")
            content_length = response.headers.get("Content-Length")
            if content_length is not None and int(content_length) != receipt["size"]:
                raise PublishError("receipt verification returned an unexpected size")
            remote_etag = response.headers.get("ETag") or response.headers.get("Etag")
            if receipt["etag"] and remote_etag and receipt["etag"] != remote_etag:
                raise PublishError("receipt verification returned a different ETag")
            receipt = {**receipt, "verifiedAt": datetime.now(timezone.utc).isoformat()}
    except (OSError, ValueError, urllib.error.HTTPError, urllib.error.URLError) as error:
        raise PublishError(f"receipt verification failed: {error}") from error
    return receipt


def publish(release: Path, plan_path: Path, *, allow_http: bool = False) -> dict:
    plan = load_plan(plan_path, allow_http=allow_http)
    publication_path = release / "publication.json"
    try:
        publication = json.loads(publication_path.read_text(encoding="utf8"))
    except (OSError, json.JSONDecodeError) as error:
        raise PublishError(f"invalid publication metadata: {error}") from error
    if publication.get("ready") is True:
        raise PublishError("release is already ready")
    paths = {
        "artifact": release / publication["artifact"],
        "manifest": release / publication["manifest"],
        "sourceArchive": release / publication["sourceArchive"],
    }
    receipts: dict[str, dict] = {}
    for name in OBJECTS:
        path = paths[name]
        if not path.is_file():
            raise PublishError(f"release object is missing: {name}")
        item = plan[name]
        receipt = upload(path, item["putUrl"], item["objectKey"])
        verified = item.get("verifyUrl")
        if verified:
            receipt = verify_head(receipt, verified)
        receipts[name] = receipt

    all_verified = all("verifiedAt" in receipt for receipt in receipts.values())
    status = "verified" if all_verified else "present"
    artifact_receipt = receipts["artifact"]
    publication["downloadUrl"] = plan.get("downloadUrl")
    publication["uploadReceipt"] = {
        "status": status,
        "provider": plan["provider"],
        "objectKey": artifact_receipt["objectKey"],
        "etag": artifact_receipt["etag"],
        "versionId": artifact_receipt["versionId"],
        "objects": receipts,
    }
    missing = [item for item in publication.get("missing", []) if item not in {"uploadReceipt", "downloadUrl", "signature"}]
    if status != "verified":
        missing.append("uploadReceipt")
    if not publication.get("downloadUrl"):
        if "downloadUrl" not in missing:
            missing.append("downloadUrl")
    signature = publication.get("signature", {})
    if signature.get("status") != "verified" and "signature" not in missing:
        missing.append("signature")
    publication["missing"] = sorted(set(missing))
    publication["ready"] = not publication["missing"]
    publication_path.write_text(json.dumps(publication, indent=2) + "\n", encoding="utf8")
    return {"ok": True, "provider": plan["provider"], "objects": len(receipts),
            "uploadStatus": status, "ready": publication["ready"], "missing": publication["missing"]}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("release", type=Path)
    parser.add_argument("--plan", type=Path, required=True, help="JSON file containing pre-signed PUT and HEAD URLs")
    parser.add_argument("--allow-http", action="store_true", help="allow HTTP URLs for local test servers only")
    args = parser.parse_args(argv)
    try:
        print(json.dumps(publish(args.release.resolve(), args.plan.resolve(), allow_http=args.allow_http), sort_keys=True))
        return 0
    except (OSError, PublishError) as error:
        print(json.dumps({"ok": False, "error": str(error)}))
        return 1


if __name__ == "__main__":
    sys.exit(main())
