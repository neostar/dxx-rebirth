#!/usr/bin/env python3
"""Say whether the Linux checks on GitHub passed for a commit (#98, ADR 4).

    github_check.py REV
    github_check.py --workflows

With REV, status 0: the newest run of .github/workflows/linux-check.yml for REV's
commit, with the workflow file of sdl-gpu-port, concluded success, and so
did a job for every part `check.sh --parts` names.  Status 1, with the
reason: anything else, a run of another commit or an unreadable answer from
gh among them.

With --workflows, the preflight before a push or dispatch while Actions are
on: status 0 when GitHub lists no active workflow in the fork but the two
it may run (ADR 4), else 1, naming each.  It only reads.

Status 2: a usage error.  The run's title names the commit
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
ALLOWED = {".github/workflows/d3d12-check.yml", f".github/workflows/{WORKFLOW}"}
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
    parts = output(str(DEV / "check.sh"), "--parts").split()
    if not parts:
        raise NoPass("check.sh --parts names no part")
    for part in parts:
        if jobs.get(f"part {part}") != "success":
            raise NoPass(f"{run['url']}: job 'part {part}' is "
                         f"{jobs.get(f'part {part}', 'missing')}")
    return run["url"]


def preflight():
    listed = gh("workflow", "list", "--all", "--limit", "500", "--json", "path,state")
    if not listed:
        raise NoPass("gh lists no workflow")
    # Any state but a disabled one may run; an unknown one counts.
    return sorted(w["path"] for w in listed
                  if w["path"] not in ALLOWED and not w["state"].startswith("disabled"))


def check_workflows():
    try:
        active = preflight()
    except (NoPass, KeyError, TypeError, AttributeError) as error:
        print(f"github_check.py: cannot check the workflows: {error}")
        return 1
    for path in active:
        print(f"github_check.py: {path} is active; disable it before a push or dispatch")
    if not active:
        print("github_check.py: no workflow is active but the fork's own")
    return 1 if active else 0


def main():
    if len(sys.argv) != 2:
        print("usage: github_check.py REV | --workflows", file=sys.stderr)
        return 2
    if sys.argv[1] == "--workflows":
        return check_workflows()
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
