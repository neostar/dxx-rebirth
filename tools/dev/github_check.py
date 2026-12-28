#!/usr/bin/env python3
"""Say whether the Linux checks on GitHub passed for a commit (#98, ADR 4).

    github_check.py REV

Status 0: the newest run of .github/workflows/linux-check.yml for REV's
commit, with the workflow file of sdl-gpu-port, concluded success, and so
did a job for every part `check.sh --parts` names.  Status 1, with the
reason: anything else, a run of another commit or an unreadable answer from
gh among them.  Status 2: a usage error.  The run's title names the commit
it checked (the workflow's run-name); its head is the workflow file's.
DXX_GH names the gh program.
"""

import json
import os
import pathlib
import subprocess
import sys

REPO = "neostar/dxx-rebirth"
WORKFLOW = "linux-check.yml"
BRANCH = "sdl-gpu-port"
DEV = pathlib.Path(__file__).resolve().parent


class NoPass(Exception):
    pass


def output(*command):
    try:
        return subprocess.run(command, check=True, capture_output=True, text=True,
                              timeout=60).stdout
    except (OSError, subprocess.SubprocessError) as error:
        detail = (getattr(error, "stderr", None) or str(error)).strip()
        raise NoPass(f"{command[0]} failed: {detail}") from None


def gh(*arguments):
    text = output(os.environ.get("DXX_GH", "gh"), *arguments, "-R", REPO)
    try:
        return json.loads(text)
    except ValueError:
        raise NoPass(f"gh {arguments[0]} {arguments[1]} printed no JSON") from None


def passed_run(sha):
    runs = gh("run", "list", "--workflow", WORKFLOW, "--event", "workflow_dispatch",
              "--branch", BRANCH, "--limit", "100", "--json",
              "databaseId,displayTitle,headBranch,conclusion,createdAt,url")
    ours = [r for r in runs
            if r["displayTitle"] == f"Linux checks {sha}" and r["headBranch"] == BRANCH]
    if not ours:
        raise NoPass(f"no run of {WORKFLOW} for commit {sha}")
    run = max(ours, key=lambda r: r["createdAt"])
    view = gh("run", "view", str(run["databaseId"]), "--json", "status,conclusion,jobs")
    if (run["conclusion"] != "success" or view["status"] != "completed"
            or view["conclusion"] != "success"):
        raise NoPass(f"the newest run for {sha}, {run['url']}, is "
                     f"{view['status']} {view['conclusion']}")
    jobs = {j["name"]: j["conclusion"] for j in view["jobs"]}
    for part in output(str(DEV / "check.sh"), "--parts").split():
        if jobs.get(f"part {part}") != "success":
            raise NoPass(f"{run['url']}: job 'part {part}' is "
                         f"{jobs.get(f'part {part}', 'missing')}")
    return run["url"]


def main():
    if len(sys.argv) != 2:
        print("usage: github_check.py REV", file=sys.stderr)
        return 2
    try:
        sha = output("git", "-C", str(DEV), "rev-parse", "--verify", "-q",
                     f"{sys.argv[1]}^{{commit}}").strip()
    except NoPass:
        print(f"github_check.py: {sys.argv[1]} is no commit", file=sys.stderr)
        return 2
    try:
        url = passed_run(sha)
    except (NoPass, KeyError, TypeError) as error:
        print(f"github_check.py: no pass on GitHub: {error}")
        return 1
    print(f"github_check.py: the Linux checks passed on GitHub for {sha}: {url}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
