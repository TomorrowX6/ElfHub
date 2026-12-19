#!/usr/bin/env python3
"""
Upload staged self-hosted store artifacts to the existing ElfHub Hugging Face
Dataset repository (default: Po00/elf-assets, served via https://elf.000.moe/store/files/...).

Safety guarantees:
  - Always writes strictly under --path-in-repo (default: "store"), never dataset root.
  - Every staged file is pre-validated against --allowed-prefix (default: fdroid/repo/, altstore/, switch/).
  - Rejects symlinks and path traversal before contacting Hugging Face.
  - Uploads all staged files and prunes stale release binaries (.apk/.ipa/.zip) ONLY inside the
    active prefixes being published, in one atomic Hugging Face Hub commit so game assets in
    the dataset can never be touched.
"""

from __future__ import annotations

import argparse
import os
import posixpath
import sys
from pathlib import Path
from typing import Any


DEFAULT_HF_REPO = "Po00/elf-assets"
DEFAULT_PATH_IN_REPO = "store"
DEFAULT_ALLOWED_PREFIXES = ("fdroid/repo/", "altstore/", "switch/")
PRUNE_EXTENSIONS = (".apk", ".ipa", ".zip")


def normalize_prefixes(raw_prefixes: list[str]) -> tuple[str, ...]:
    out: list[str] = []
    for item in raw_prefixes:
        for part in item.split(","):
            p = part.strip().lstrip("/")
            if not p:
                continue
            if not p.endswith("/"):
                p += "/"
            if ".." in p.split("/"):
                raise ValueError(f"Unsafe allowed prefix: {part!r}")
            if p not in out:
                out.append(p)
    if not out:
        raise ValueError("At least one non-empty --allowed-prefix is required")
    return tuple(out)


def normalize_repo_prefix(path_in_repo: str) -> str:
    clean = path_in_repo.strip().strip("/")
    if not clean:
        raise ValueError("--path-in-repo must be non-empty (refusing to write to dataset root)")
    parts = clean.split("/")
    if any(p in ("", ".", "..") for p in parts):
        raise ValueError(f"Unsafe --path-in-repo: {path_in_repo!r}")
    return "/".join(parts)


def collect_staged_files(
    root: Path,
    allowed_prefixes: tuple[str, ...],
    *,
    skip_summary: bool = False,
) -> list[tuple[str, Path]]:
    root = root.resolve()
    if not root.is_dir():
        raise FileNotFoundError(f"Staging directory does not exist: {root}")

    files: list[tuple[str, Path]] = []
    for path in sorted(root.rglob("*")):
        if path.is_symlink():
            raise ValueError(f"Refusing to upload symlink: {path}")
        if not path.is_file():
            continue
        rel = path.relative_to(root).as_posix()
        if skip_summary and rel == "summary.json":
            continue
        norm = posixpath.normpath(rel)
        if norm != rel or norm.startswith(("/", "..")) or "/../" in f"/{norm}/":
            raise ValueError(f"Unsafe relative path: {rel!r}")
        if not any(rel.startswith(prefix) for prefix in allowed_prefixes):
            raise ValueError(
                f"Refusing to upload {rel!r}: outside allowed prefixes {allowed_prefixes}"
            )
        files.append((rel, path))

    if not files:
        raise RuntimeError(f"No uploadable files found under {root}")
    return files


def upload_directory(
    root: Path,
    repo_id: str,
    *,
    repo_type: str = "dataset",
    path_in_repo: str = DEFAULT_PATH_IN_REPO,
    allowed_prefixes: tuple[str, ...] = DEFAULT_ALLOWED_PREFIXES,
    skip_summary: bool = False,
    token: str | None = None,
    commit_message: str | None = None,
    dry_run: bool = False,
    api: Any = None,
) -> dict[str, Any]:
    repo_prefix = normalize_repo_prefix(path_in_repo)
    staged = collect_staged_files(root, allowed_prefixes, skip_summary=skip_summary)

    active_prefixes = tuple(
        p for p in allowed_prefixes if any(rel.startswith(p) for rel, _ in staged)
    )
    new_repo_paths = {f"{repo_prefix}/{rel}" for rel, _ in staged}

    if dry_run:
        return {
            "repo_id": repo_id,
            "repo_type": repo_type,
            "path_in_repo": repo_prefix,
            "active_prefixes": list(active_prefixes),
            "added": sorted(new_repo_paths),
            "deleted": [],
            "dry_run": True,
        }

    if api is None:
        from huggingface_hub import CommitOperationAdd, CommitOperationDelete, HfApi  # type: ignore

        resolved_token = token or os.environ.get("HF_TOKEN", "").strip()
        if not resolved_token:
            raise RuntimeError("HF_TOKEN environment variable (or --token) is required")
        api = HfApi(token=resolved_token)
    else:
        CommitOperationAdd = getattr(api, "CommitOperationAdd", None)
        CommitOperationDelete = getattr(api, "CommitOperationDelete", None)
        if CommitOperationAdd is None or CommitOperationDelete is None:
            from huggingface_hub import CommitOperationAdd, CommitOperationDelete  # type: ignore

    existing_files: list[str] = []
    try:
        existing_files = list(api.list_repo_files(repo_id=repo_id, repo_type=repo_type))
    except Exception as exc:
        print(f"::warning::Could not list existing files in {repo_id} ({exc}); skipping stale prune")

    active_full_prefixes = tuple(f"{repo_prefix}/{p}" for p in active_prefixes)
    stale_deletes: list[str] = []
    for remote_path in sorted(existing_files):
        if remote_path in new_repo_paths:
            continue
        if not any(remote_path.startswith(fp) for fp in active_full_prefixes):
            continue
        if remote_path.lower().endswith(PRUNE_EXTENSIONS):
            stale_deletes.append(remote_path)

    operations: list[Any] = []
    for rel, local_path in staged:
        operations.append(
            CommitOperationAdd(
                path_in_repo=f"{repo_prefix}/{rel}",
                path_or_fileobj=str(local_path),
            )
        )
    for remote_path in stale_deletes:
        operations.append(CommitOperationDelete(path_in_repo=remote_path))

    msg = commit_message or f"Update ElfHub self-hosted store ({', '.join(active_prefixes)})"
    api.create_commit(
        repo_id=repo_id,
        repo_type=repo_type,
        operations=operations,
        commit_message=msg,
    )
    print(
        f"Uploaded {len(staged)} files and pruned {len(stale_deletes)} stale binaries "
        f"under {repo_id}:{repo_prefix}/ ({', '.join(active_prefixes)})"
    )
    return {
        "repo_id": repo_id,
        "repo_type": repo_type,
        "path_in_repo": repo_prefix,
        "active_prefixes": list(active_prefixes),
        "added": sorted(new_repo_paths),
        "deleted": stale_deletes,
        "dry_run": False,
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Upload staged ElfHub store files to Hugging Face Dataset.")
    ap.add_argument("--dir", type=Path, required=True, help="Directory staged by scripts/build_store.py")
    ap.add_argument("--repo", default=DEFAULT_HF_REPO, help=f"Hugging Face dataset repo (default: {DEFAULT_HF_REPO})")
    ap.add_argument("--repo-type", default="dataset", choices=["dataset", "model", "space"])
    ap.add_argument("--path-in-repo", default=DEFAULT_PATH_IN_REPO, help="Root folder inside HF repo (default: store)")
    ap.add_argument(
        "--allowed-prefix",
        action="append",
        default=[],
        help="Allowed relative path prefix(es) (comma-separated or repeated)",
    )
    ap.add_argument("--commit-message", default=None, help="Optional HF commit message")
    ap.add_argument("--skip-summary", action="store_true", help="Ignore top-level summary.json in --dir")
    ap.add_argument("--dry-run", action="store_true", help="Validate staged files without uploading")
    args = ap.parse_args(argv)

    prefixes = normalize_prefixes(args.allowed_prefix) if args.allowed_prefix else DEFAULT_ALLOWED_PREFIXES
    upload_directory(
        args.dir,
        args.repo,
        repo_type=args.repo_type,
        path_in_repo=args.path_in_repo,
        allowed_prefixes=prefixes,
        skip_summary=args.skip_summary,
        commit_message=args.commit_message,
        dry_run=args.dry_run,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
