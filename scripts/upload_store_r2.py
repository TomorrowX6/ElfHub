#!/usr/bin/env python3
"""
Upload a staged multi-platform update mirror directory (built by scripts/build_store.py)
to a Cloudflare R2 bucket via the Cloudflare REST API.

Safety: only objects under --allowed-prefix (default: fdroid/repo/, altstore/, switch/)
are ever uploaded, so existing game CDN directories in the same bucket
(https://elf.000.moe/<game>/...) are never touched or overwritten.

Authentication (via environment variables):
  - CF_ACCOUNT_ID (required)
  - CF_API_TOKEN (preferred, R2 Object Write permission)
    OR CF_AUTH_EMAIL + CF_AUTH_KEY (Global API Key)
"""

from __future__ import annotations

import argparse
import concurrent.futures
import datetime
import email.utils
import http.client
import json
import math
import os
import random
import threading
import time
import urllib.parse
from pathlib import Path
from typing import Any, Callable, Sequence


CONTENT_TYPES = {
    ".json": "application/json; charset=utf-8",
    ".html": "text/html; charset=utf-8",
    ".jar": "application/java-archive",
    ".apk": "application/vnd.android.package-archive",
    ".ipa": "application/octet-stream",
    ".nro": "application/octet-stream",
    ".zip": "application/zip",
    ".png": "image/png",
    ".webp": "image/webp",
    ".txt": "text/plain; charset=utf-8",
}

SHORT_CACHE_EXTS = {".json", ".jar", ".html"}
RETRYABLE_STATUS_CODES = frozenset({408, 429, 500, 502, 503, 504})
DEFAULT_ALLOWED_PREFIXES = ("fdroid/repo/", "altstore/", "switch/")
DEFAULT_WORKERS = 4
DEFAULT_RETRIES = 5
DEFAULT_BASE_DELAY = 2.0
DEFAULT_MAX_BACKOFF = 60.0
DEFAULT_MAX_RETRY_AFTER = 120.0


def content_type_for(path: Path) -> str:
    return CONTENT_TYPES.get(path.suffix.lower(), "application/octet-stream")


def cache_control_for(path: Path) -> str:
    if path.suffix.lower() in SHORT_CACHE_EXTS:
        return "public, max-age=60, must-revalidate"
    return "public, max-age=86400"


def is_index_file(path: Path) -> bool:
    return path.suffix.lower() in SHORT_CACHE_EXTS


def index_sort_key(rel_key: str) -> tuple[int, str]:
    """Upload underlying JSON manifests before signed entry pointers and index.html last."""
    name = rel_key.rsplit("/", 1)[-1].lower()
    if name == "index.html":
        return (3, rel_key)
    if name in {"entry.jar", "entry.json", "index-v1.jar"}:
        return (2, rel_key)
    return (1, rel_key)


def normalize_allowed_prefixes(raw_prefixes: Sequence[str] | None) -> tuple[str, ...]:
    items: list[str] = []
    source = raw_prefixes if raw_prefixes else DEFAULT_ALLOWED_PREFIXES
    for entry in source:
        for part in entry.split(","):
            p = part.strip().lstrip("/")
            if not p:
                continue
            if not p.endswith("/") or ".." in p.split("/"):
                raise ValueError(f"Invalid allowed prefix (must end with '/' without '..'): {part!r}")
            if p not in items:
                items.append(p)
    if not items:
        raise ValueError("At least one valid --allowed-prefix is required")
    return tuple(items)


def validate_rel_key(rel_key: str, allowed_prefixes: Sequence[str]) -> None:
    if not any(rel_key.startswith(prefix) for prefix in allowed_prefixes):
        allowed_desc = ", ".join(allowed_prefixes)
        raise ValueError(
            f"Refusing to upload '{rel_key}' outside allowed prefixes [{allowed_desc}] "
            "(protects game CDN files)."
        )


def parse_retry_after(
    header_value: str | None,
    *,
    now: float | None = None,
    max_delay: float = DEFAULT_MAX_RETRY_AFTER,
) -> float | None:
    if not header_value:
        return None
    raw = header_value.strip()
    if not raw:
        return None
    try:
        seconds = float(raw)
    except ValueError:
        seconds = None
    if seconds is not None:
        if not math.isfinite(seconds):
            return None
        return max(0.0, min(seconds, max_delay))

    try:
        dt = email.utils.parsedate_to_datetime(raw)
    except (TypeError, ValueError, IndexError, OverflowError):
        return None
    if dt is None:
        return None
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=datetime.timezone.utc)
    now_ts = time.time() if now is None else now
    delay = dt.timestamp() - now_ts
    if not math.isfinite(delay):
        return None
    return max(0.0, min(delay, max_delay))


def compute_retry_delay(
    attempt: int,
    *,
    status: int | None = None,
    retry_after: str | None = None,
    base_delay: float = DEFAULT_BASE_DELAY,
    max_delay: float = DEFAULT_MAX_BACKOFF,
    max_retry_after: float = DEFAULT_MAX_RETRY_AFTER,
    now: float | None = None,
    jitter_fn: Callable[[float, float], float] = random.uniform,
) -> float:
    if status in (429, 503):
        ra_delay = parse_retry_after(retry_after, now=now, max_delay=max_retry_after)
        if ra_delay is not None:
            return ra_delay
    exp = min(max_delay, base_delay * (2 ** max(0, attempt - 1)))
    jitter = max(0.0, jitter_fn(0.0, min(1.0, base_delay * 0.5)))
    return min(max_delay, exp + jitter)


def auth_headers() -> dict[str, str]:
    token = os.environ.get("CF_API_TOKEN", "").strip()
    if token:
        return {"Authorization": f"Bearer {token}"}
    email_addr = os.environ.get("CF_AUTH_EMAIL", "").strip()
    key = os.environ.get("CF_AUTH_KEY", "").strip()
    if email_addr and key:
        return {"X-Auth-Email": email_addr, "X-Auth-Key": key}
    raise SystemExit(
        "Missing Cloudflare credentials: set CF_API_TOKEN or (CF_AUTH_EMAIL + CF_AUTH_KEY)."
    )


def upload_object(
    account_id: str,
    bucket: str,
    key: str,
    file_path: Path,
    base_headers: dict[str, str],
    retries: int = DEFAULT_RETRIES,
    *,
    connection_factory: Callable[..., Any] = http.client.HTTPSConnection,
    sleep_fn: Callable[[float], None] = time.sleep,
    now_fn: Callable[[], float] = time.time,
    jitter_fn: Callable[[float, float], float] = random.uniform,
    base_delay: float = DEFAULT_BASE_DELAY,
    max_delay: float = DEFAULT_MAX_BACKOFF,
    max_retry_after: float = DEFAULT_MAX_RETRY_AFTER,
) -> None:
    if retries < 1:
        raise ValueError("retries must be >= 1")
    size = file_path.stat().st_size
    encoded_key = urllib.parse.quote(key, safe="/")
    api_path = f"/client/v4/accounts/{account_id}/r2/buckets/{bucket}/objects/{encoded_key}"
    headers = {
        **base_headers,
        "Content-Type": content_type_for(file_path),
        "Cache-Control": cache_control_for(file_path),
        "Content-Length": str(size),
    }

    last_err = None
    for attempt in range(1, retries + 1):
        conn = connection_factory("api.cloudflare.com", timeout=300)
        status: int | None = None
        retry_after: str | None = None
        retryable = True
        try:
            conn.putrequest("PUT", api_path)
            for hk, hv in headers.items():
                conn.putheader(hk, hv)
            conn.endheaders()
            with file_path.open("rb") as f:
                while True:
                    chunk = f.read(1024 * 1024)
                    if not chunk:
                        break
                    conn.send(chunk)
            resp = conn.getresponse()
            status = resp.status
            retry_after = resp.getheader("Retry-After")
            body = resp.read().decode("utf-8", errors="replace")
            if 200 <= status < 300:
                try:
                    parsed = json.loads(body)
                    if parsed.get("success", True):
                        return
                except json.JSONDecodeError:
                    return
                last_err = f"HTTP {status}: {body[:300]}"
            else:
                last_err = f"HTTP {status}: {body[:300]}"
                if status not in RETRYABLE_STATUS_CODES:
                    retryable = False
        except Exception as exc:
            last_err = repr(exc)
        finally:
            conn.close()

        if not retryable:
            break
        if attempt < retries:
            delay = compute_retry_delay(
                attempt,
                status=status,
                retry_after=retry_after,
                base_delay=base_delay,
                max_delay=max_delay,
                max_retry_after=max_retry_after,
                now=now_fn(),
                jitter_fn=jitter_fn,
            )
            sleep_fn(delay)

    raise RuntimeError(f"Failed to upload {key} ({size} bytes): {last_err}")


def upload_directory(
    directory: Path,
    account_id: str,
    bucket: str,
    headers: dict[str, str],
    *,
    allowed_prefixes: Sequence[str] = DEFAULT_ALLOWED_PREFIXES,
    skip_summary: bool = False,
    workers: int = DEFAULT_WORKERS,
    retries: int = DEFAULT_RETRIES,
    uploader: Callable[..., None] = upload_object,
) -> int:
    if workers < 1:
        raise ValueError("workers must be >= 1")
    if retries < 1:
        raise ValueError("retries must be >= 1")
    prefixes = normalize_allowed_prefixes(allowed_prefixes)

    all_files = sorted(p for p in directory.rglob("*") if p.is_file())
    payloads: list[tuple[Path, str]] = []
    indexes: list[tuple[Path, str]] = []
    # Validate ALL staged object keys before uploading anything so no partial upload slips past the guard.
    for fpath in all_files:
        rel_key = fpath.relative_to(directory).as_posix()
        if skip_summary and rel_key == "build-summary.json":
            continue
        validate_rel_key(rel_key, prefixes)
        if is_index_file(fpath):
            indexes.append((fpath, rel_key))
        else:
            payloads.append((fpath, rel_key))

    indexes.sort(key=lambda item: index_sort_key(item[1]))
    print_lock = threading.Lock()

    def _upload_one(fpath: Path, rel_key: str) -> None:
        t0 = time.monotonic()
        uploader(account_id, bucket, rel_key, fpath, headers, retries)
        dt = time.monotonic() - t0
        mb = fpath.stat().st_size / (1024 * 1024)
        with print_lock:
            print(f"OK  {rel_key:<54} {mb:6.2f} MiB  ({dt:.1f}s)", flush=True)

    uploaded = 0
    # Phase 1: upload immutable/payload artifacts (APK/IPA/ZIP/icons) concurrently.
    if workers == 1 or len(payloads) <= 1:
        for fpath, rel_key in payloads:
            _upload_one(fpath, rel_key)
            uploaded += 1
    else:
        pool = concurrent.futures.ThreadPoolExecutor(max_workers=min(workers, len(payloads)))
        try:
            future_to_key = {
                pool.submit(_upload_one, fpath, rel_key): rel_key
                for fpath, rel_key in payloads
            }
            for future in concurrent.futures.as_completed(future_to_key):
                future.result()
                uploaded += 1
        except BaseException:
            pool.shutdown(wait=True, cancel_futures=True)
            raise
        else:
            pool.shutdown(wait=True)

    # Phase 2: ONLY AFTER all payload uploads succeed, upload index/manifest files sequentially
    # so clients never observe a manifest pointing to a missing payload.
    for fpath, rel_key in indexes:
        _upload_one(fpath, rel_key)
        uploaded += 1

    return uploaded


def main() -> int:
    ap = argparse.ArgumentParser(description="Upload ElfHub update mirrors to Cloudflare R2")
    ap.add_argument("--dir", required=True, type=Path, help="Staged mirror directory")
    ap.add_argument("--bucket", default=os.environ.get("CF_R2_BUCKET", "elf"))
    ap.add_argument("--account-id", default=os.environ.get("CF_ACCOUNT_ID", ""))
    ap.add_argument(
        "--allowed-prefix",
        action="append",
        dest="allowed_prefixes",
        help=(
            "Allowed object key prefix guard (repeatable or comma-separated; "
            f"default: {', '.join(DEFAULT_ALLOWED_PREFIXES)})"
        ),
    )
    ap.add_argument("--skip-summary", action="store_true", help="Skip build-summary.json")
    ap.add_argument(
        "--workers",
        type=int,
        default=DEFAULT_WORKERS,
        help=f"Parallel upload workers for payload files (default: {DEFAULT_WORKERS}; 1 = sequential)",
    )
    ap.add_argument(
        "--retries",
        type=int,
        default=DEFAULT_RETRIES,
        help=f"Max upload attempts per object (default: {DEFAULT_RETRIES})",
    )
    args = ap.parse_args()

    if not args.account_id:
        raise SystemExit("Missing --account-id / CF_ACCOUNT_ID")
    if not args.bucket:
        raise SystemExit("Missing --bucket / CF_R2_BUCKET")
    if not args.dir.is_dir():
        raise SystemExit(f"Not a directory: {args.dir}")
    if args.workers < 1:
        raise SystemExit("--workers must be >= 1")
    if args.retries < 1:
        raise SystemExit("--retries must be >= 1")

    try:
        prefixes = normalize_allowed_prefixes(args.allowed_prefixes)
    except ValueError as exc:
        raise SystemExit(str(exc))

    headers = auth_headers()
    try:
        uploaded = upload_directory(
            args.dir,
            args.account_id,
            args.bucket,
            headers,
            allowed_prefixes=prefixes,
            skip_summary=args.skip_summary,
            workers=args.workers,
            retries=args.retries,
        )
    except ValueError as exc:
        raise SystemExit(str(exc))

    print(f"Uploaded {uploaded} objects under [{', '.join(prefixes)}] to R2 bucket '{args.bucket}'.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
