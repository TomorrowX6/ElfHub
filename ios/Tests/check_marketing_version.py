#!/usr/bin/env python3
"""Verify marketing version consistency across ElfHub build configurations."""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]

REQUIRED_PATTERNS = {
    "project/app/build.gradle": r'"(\d+\.\d+\.\d+)-"\s*\+\s*readGitCommit',
    "ios/build-app.sh": r'\bMARKETING_VERSION="\$\{IOS_MARKETING_VERSION:-(\d+\.\d+\.\d+)\}"',
    "ios/project.yml": r"^\s*MARKETING_VERSION:\s*['\"](\d+\.\d+\.\d+)['\"]\s*$",
    "ios/App/UpdateCheck.swift": r'CFBundleShortVersionString"\]\s+as\?\s+String\)\s*\?\?\s*"(\d+\.\d+\.\d+)"',
    "cmake/switch/CMakeLists.txt": r'set\(ELFHUB_APP_VERSION\s+"(\d+\.\d+\.\d+)"',
    "cmake/switch/hub/model.h": r'^\s*#define\s+ELFHUB_APP_VERSION\s+"(\d+\.\d+\.\d+)"\s*$',
    "cmake/switch/hub/update_check.h": r'^\s*#define\s+ELFHUB_APP_VERSION\s+"(\d+\.\d+\.\d+)"\s*$',
    "cmake/switch/hub/support_ui.c": r'^\s*#define\s+ELFHUB_APP_VERSION\s+"(\d+\.\d+\.\d+)"\s*$',
}

OPTIONAL_WORKFLOW_PATTERNS = [
    r"^\s*(?:ELFHUB_RELEASE_VERSION|IOS_MARKETING_VERSION):\s*['\"]?(\d+\.\d+\.\d+)['\"]?\s*$",
]


def main() -> int:
    versions: dict[str, str] = {}
    for rel, pattern in REQUIRED_PATTERNS.items():
        path = ROOT / rel
        if not path.is_file():
            sys.exit(f"Missing required version file: {rel}")
        matches = re.findall(pattern, path.read_text(encoding="utf-8"), re.MULTILINE)
        if len(matches) != 1:
            sys.exit(f"{rel}: expected exactly 1 marketing version match, found {len(matches)}")
        versions[rel] = matches[0]

    workflow = ROOT / ".github/workflows/build.yml"
    if workflow.is_file():
        wf_text = workflow.read_text(encoding="utf-8")
        wf_matches: list[str] = []
        for pat in OPTIONAL_WORKFLOW_PATTERNS:
            wf_matches.extend(re.findall(pat, wf_text, re.MULTILINE))
        if wf_matches:
            unique_wf = set(wf_matches)
            if len(unique_wf) != 1:
                sys.exit(f".github/workflows/build.yml: conflicting versions found: {sorted(unique_wf)}")
            versions[".github/workflows/build.yml"] = next(iter(unique_wf))

    if len(set(versions.values())) != 1:
        details = "\n".join(f"  {k}: {v}" for k, v in versions.items())
        sys.exit(f"Marketing versions differ:\n{details}")

    agreed = next(iter(versions.values()))
    print(f"Marketing version consistent across {len(versions)} files: {agreed}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
