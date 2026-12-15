"""
package_submission.py -- builds the two zips the Brightspace submission asks
for (PROJECT_SPEC.md, "Deliverables and Submission"):

    1. zipped embedded source code  -> dist/traffic-glosa-embedded.zip
    2. zipped host-side code        -> dist/traffic-glosa-host.zip

    python tools/package_submission.py            # from the last commit
    python tools/package_submission.py --ref main # from another branch or tag

The zips are made with `git archive`, so they contain exactly what is
committed at that ref and nothing else. That is the point: a developer's
`sdkconfig` holds their WiFi password, and `build/`, `managed_components/`,
recorded sessions and the history databases are all on disk but ignored by
git, so none of them can end up in a submission by accident.

It refuses to run with uncommitted changes, unless --allow-dirty is given,
because the zips would then silently differ from the working copy.
"""
import argparse
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
DIST = REPO / "dist"

# What goes in each zip. README, the design doc and the walkthrough go in
# both, so each zip makes sense on its own.
SHARED = ["README.md", "docs"]
EMBEDDED = ["common", "junction", "car", "test"] + SHARED
HOST = ["host"] + SHARED


def git(*args: str) -> str:
    return subprocess.run(["git", *args], cwd=REPO, check=True,
                          capture_output=True, text=True).stdout.strip()


def archive(ref: str, name: str, paths: list[str]) -> Path:
    out = DIST / f"{name}.zip"
    git("archive", "--format=zip", f"--prefix={name}/", "-o", str(out), ref, *paths)
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--ref", default="HEAD", help="commit, branch or tag to package")
    ap.add_argument("--allow-dirty", action="store_true",
                    help="package even with uncommitted changes")
    args = ap.parse_args()

    if git("status", "--porcelain") and not args.allow_dirty:
        print("Uncommitted changes: commit them first, or pass --allow-dirty.\n"
              "(The zips are built from the commit, not from the files on disk.)")
        return 1

    DIST.mkdir(exist_ok=True)
    commit = git("rev-parse", "--short", args.ref)
    for name, paths in (("traffic-glosa-embedded", EMBEDDED),
                        ("traffic-glosa-host", HOST)):
        out = archive(args.ref, name, paths)
        print(f"{out.relative_to(REPO)}  {out.stat().st_size / 1024:.0f} KB")

    remote = git("remote", "get-url", "origin")
    print(f"\nBuilt from {args.ref} at {commit}.")
    print(f"Repository link for the submission: {remote.removesuffix('.git')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
