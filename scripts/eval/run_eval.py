#!/usr/bin/env python3
"""Coding eval for hermit: does a mode solve repository tasks against hidden checks?

Each task in tasks/<id>/ has:
  task.json   {"prompt": "...", "check": "shell command run in the repo after hidden/ is copied in"}
  repo/       the starting repository (committed to a fresh git repo per run)
  hidden/     checks the agent never sees
  solution/   reference files overlaid on repo/ by --validate

Every run happens in a throw-away copy with commands in the hermit sandbox (no network);
hidden checks run in the same image, also offline.

  scripts/eval/run_eval.py --validate
  scripts/eval/run_eval.py --modes build,orchestrate --reps 3 --jobs 6
"""
import argparse
import concurrent.futures as cf
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
TASKS = HERE / "tasks"
MODES = {
    "build": {"agent": "build", "orchestrate": {}},
    "orchestrate": {"agent": "orchestrate", "orchestrate": {}},
    "orchestrate-noreview": {"agent": "orchestrate", "orchestrate": {"review": False}},
    # A/B: drop the model's earlier reasoning from requests (hermit's behaviour before reasoningField).
    "build-noreasoning": {"agent": "build", "orchestrate": {}, "provider": {"reasoningField": ""}},
}


def sh(cmd, cwd, timeout=120, env=None):
    return subprocess.run(cmd, cwd=cwd, shell=isinstance(cmd, str), capture_output=True, text=True,
                          timeout=timeout, env=env)


def make_repo(task, dest, overlay_solution=False):
    shutil.copytree(TASKS / task / "repo", dest)
    if overlay_solution:
        shutil.copytree(TASKS / task / "solution", dest, dirs_exist_ok=True)
    sh("git init -q . && git config user.email eval@hermit && git config user.name eval && "
       "git config commit.gpgsign false && git add -A && git commit -qm start", dest)


def run_check(task, repo, image, timeout=600):
    hidden = TASKS / task / "hidden"
    for f in hidden.iterdir():
        shutil.copy(f, repo / f.name)
    spec = json.loads((TASKS / task / "task.json").read_text())
    cmd = ["docker", "run", "--rm", "--network", "none", "--user", f"{os.getuid()}:{os.getgid()}",
           "--volume", f"{repo}:{repo}", "--workdir", str(repo), "--env", "PYTHONDONTWRITEBYTECODE=1",
           image, "sh", "-c", spec["check"]]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        return r.returncode == 0, (r.stdout + r.stderr)[-3000:]
    except subprocess.TimeoutExpired:
        return False, "check timed out"


def validate(tasks, image):
    ok = True
    for task in tasks:
        with tempfile.TemporaryDirectory(prefix=f"eval-validate-{task}-") as tmp:
            before = Path(tmp) / "before"
            after = Path(tmp) / "after"
            make_repo(task, before)
            make_repo(task, after, overlay_solution=True)
            fails_before, _ = run_check(task, before, image)
            passes_after, out_after = run_check(task, after, image)
            good = (not fails_before) and passes_after
            ok &= good
            print(f"{'ok  ' if good else 'BAD '} {task}: check before={'pass' if fails_before else 'fail'} "
                  f"after solution={'pass' if passes_after else 'fail'}")
            if not passes_after:
                print("   ", out_after.strip().replace("\n", "\n    "))
    return ok


def orchestrate_stats(data_home):
    """Step results from the session the run saved, if it was an orchestrated run."""
    for f in (Path(data_home) / "hermit" / "sessions").glob("*.json"):
        try:
            session = json.loads(f.read_text())
        except (OSError, ValueError):
            continue
        for m in session.get("messages", []):
            stats = (m.get("meta") or {}).get("orchestrate")
            if stats:
                return stats
    return None


def run_one(args, task, mode, rep, out_dir):
    spec = json.loads((TASKS / task / "task.json").read_text())
    run_dir = Path(tempfile.mkdtemp(prefix=f"{task}-{mode}-{rep}-", dir=out_dir))
    repo = run_dir / "repo"
    make_repo(task, repo)
    data_home = run_dir / "data"
    config = {
        "model": f"eval/{args.model}",
        "provider": {"eval": {"baseUrl": args.base_url, "timeoutSeconds": 900,
                              "models": {args.model: {"vision": not args.no_vision}},
                              **MODES[mode].get("provider", {})}},
        "sandbox": {"enabled": True, "image": args.image, "env": {"PYTHONDONTWRITEBYTECODE": "1"}},
        "maxSteps": args.max_steps,
        "orchestrate": MODES[mode]["orchestrate"],
    }
    config_path = run_dir / "hermit.json"
    config_path.write_text(json.dumps(config, indent=2))
    env = dict(os.environ, HERMIT_CONFIG=str(config_path), XDG_DATA_HOME=str(data_home))
    cmd = [args.hermit, "run", "--yes", "--agent", MODES[mode]["agent"], "-C", str(repo), spec["prompt"]]
    start = time.time()
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)
    try:
        stdout, stderr = proc.communicate(timeout=args.timeout)
        exit_code = proc.returncode
    except subprocess.TimeoutExpired:
        # Interrupt like Ctrl-C so hermit stops its sandbox container; what it wrote so far is still checked.
        proc.send_signal(signal.SIGINT)
        try:
            stdout, stderr = proc.communicate(timeout=30)
        except subprocess.TimeoutExpired:
            proc.kill()
            stdout, stderr = proc.communicate()
        exit_code = "timeout"
    seconds = time.time() - start
    (run_dir / "stdout.txt").write_text(stdout)
    (run_dir / "stderr.txt").write_text(stderr)
    diff = sh("git add -A && git diff --cached --stat", repo).stdout
    passed, check_out = run_check(task, repo, args.image)
    (run_dir / "check.txt").write_text(check_out)
    tool_calls = sum(1 for line in stderr.splitlines() if line[:1] not in (" ", "h") and line.strip())
    stats = orchestrate_stats(data_home)
    result = {"task": task, "mode": mode, "rep": rep, "passed": passed, "seconds": round(seconds, 1),
              "exit": exit_code, "tool_calls": tool_calls, "diffstat": diff.strip().splitlines()[-1:] or [""],
              "orchestrate": stats, "dir": str(run_dir)}
    if not args.keep and passed:
        shutil.rmtree(repo, ignore_errors=True)
    return result


def summarize(results, modes, tasks):
    print("\npass rate per task (passed/runs):")
    header = f"{'task':16s}" + "".join(f"{m:>22s}" for m in modes)
    print(header)
    for task in tasks:
        row = f"{task:16s}"
        for m in modes:
            rs = [r for r in results if r["task"] == task and r["mode"] == m]
            if rs:
                p = sum(r["passed"] for r in rs)
                t = sum(r["seconds"] for r in rs) / len(rs)
                row += f"{f'{p}/{len(rs)}  ({t:.0f}s)':>22s}"
            else:
                row += f"{'-':>22s}"
        print(row)
    total = f"{'TOTAL':16s}"
    for m in modes:
        rs = [r for r in results if r["mode"] == m]
        cell = f"{sum(r['passed'] for r in rs)}/{len(rs)}"
        total += f"{cell:>22s}"
    print(total)
    for m in modes:
        rs = [r for r in results if r["mode"] == m and r["orchestrate"]]
        if not rs:
            continue
        events = [e for r in rs for s in (r["orchestrate"].get("stepResults") or []) for e in s.get("events", [])]
        kinds = {}
        for e in events:
            kinds[e.get("result")] = kinds.get(e.get("result"), 0) + 1
        steps = [r["orchestrate"].get("steps", 0) for r in rs]
        print(f"\n{m}: mean plan steps {sum(steps) / len(steps):.1f}; step outcomes {kinds}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--validate", action="store_true", help="check that every task's check fails before and passes with its solution")
    ap.add_argument("--modes", default="build,orchestrate")
    ap.add_argument("--tasks", default="", help="comma-separated task ids (default: all)")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--hermit", default=str(HERE.parent.parent / "build" / "hermit"))
    ap.add_argument("--base-url", default="http://127.0.0.1:8000/v1")
    ap.add_argument("--model", default="inkling-mini")
    ap.add_argument("--image", default="hermit-sandbox:latest")
    ap.add_argument("--timeout", type=int, default=600, help="seconds per run; the run is interrupted and its work so far is checked")
    ap.add_argument("--max-steps", type=int, default=500)
    ap.add_argument("--no-vision", action="store_true", help="do not send images to the model (the read tool refuses them)")
    ap.add_argument("--out", default="", help="directory for run artefacts (default: a temp dir)")
    ap.add_argument("--keep", action="store_true", help="keep the repositories of passing runs too")
    args = ap.parse_args()

    tasks = sorted(p.name for p in TASKS.iterdir() if (p / "task.json").exists())
    if args.tasks:
        tasks = [t for t in tasks if t in args.tasks.split(",")]
    if args.validate:
        sys.exit(0 if validate(tasks, args.image) else 1)

    modes = args.modes.split(",")
    for m in modes:
        if m not in MODES:
            sys.exit(f"unknown mode {m}; choose from {', '.join(MODES)}")
    out_dir = Path(args.out or tempfile.mkdtemp(prefix="hermit-eval-"))
    out_dir.mkdir(parents=True, exist_ok=True)
    results_path = out_dir / "results.jsonl"
    print(f"artefacts: {out_dir}", flush=True)
    jobs = [(t, m, r) for r in range(args.reps) for t in tasks for m in modes]
    results = []
    with cf.ThreadPoolExecutor(args.jobs) as ex:
        futures = {ex.submit(run_one, args, t, m, r, out_dir): (t, m, r) for t, m, r in jobs}
        for fut in cf.as_completed(futures):
            t, m, r = futures[fut]
            try:
                res = fut.result()
            except Exception as e:  # keep going; record the harness failure
                res = {"task": t, "mode": m, "rep": r, "passed": False, "seconds": 0, "exit": f"harness: {e}",
                       "tool_calls": 0, "diffstat": [""], "orchestrate": None, "dir": ""}
            results.append(res)
            with results_path.open("a") as f:
                f.write(json.dumps(res) + "\n")
            print(f"[{len(results)}/{len(jobs)}] {'PASS' if res['passed'] else 'fail'} {t:14s} {m:22s} "
                  f"{res['seconds']:6.0f}s exit={res['exit']}", flush=True)
    summarize(results, modes, tasks)


if __name__ == "__main__":
    main()
