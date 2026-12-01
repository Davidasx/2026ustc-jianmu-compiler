"""Build and run each Cminusf case for the selected Lab 4 stages."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
STAGES = {
    "raw": (),
    "mem2reg": ("-mem2reg",),
    "licm": ("-mem2reg", "-licm"),
}
METRICS = re.compile(
    rb"Allocate Size \(bytes\):\r?\n(\d+)\r?\n"
    rb"Execute Cost:\r?\n(\d+)\r?\n"
    rb"Take Times \(us\):\r?\n(-?\d+)\r?\n?"
)


def run_checked(label, command, timeout):
    result = subprocess.run(command, capture_output=True, timeout=timeout)
    if result.returncode:
        diagnostics = (result.stderr or result.stdout).decode(errors="replace").strip()
        raise ValueError(f"{label} (exit {result.returncode})\n{diagnostics}")


def evaluate(case, expected, stdin, stage, work, compiler, gcc, qemu, timeout):
    assembly = work / f"{stage}.s"
    executable = work / f"{stage}.exe"
    run_checked("cminusfc failed", [compiler, "-S", *STAGES[stage], case, "-o", assembly], timeout)
    run_checked(
        "link failed", [gcc, "-static", assembly, ROOT / "src/io/io.c", "-o", executable], timeout
    )
    result = subprocess.run([qemu, executable], input=stdin, capture_output=True, timeout=timeout)
    stdout = result.stdout.replace(b"\r\n", b"\n")
    actual = stdout + f"{result.returncode}\n".encode()
    assembly.with_suffix(".out").write_bytes(actual)
    assembly.with_suffix(".stderr").write_bytes(result.stderr)
    if actual != expected:
        raise ValueError(f"wrong output: expected {expected[:160]!r}, got {actual[:160]!r}")
    metrics = METRICS.fullmatch(result.stderr)
    if not metrics:
        raise ValueError(f"missing runtime metrics: {result.stderr[:200]!r}")
    return dict(zip(("alloca", "cost", "time"), map(int, metrics.groups())))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", choices=(*STAGES, "all"))
    parser.add_argument("cases", type=Path, nargs="?", default=HERE / "testcases")
    parser.add_argument("--compiler", type=Path, default=ROOT / "build/cminusfc")
    parser.add_argument("--gcc", default="loongarch64-unknown-linux-gnu-gcc")
    parser.add_argument("--qemu", default="qemu-loongarch64")
    parser.add_argument("--timeout", type=int, default=15)
    parser.add_argument("--keep", type=Path, help="Keep the generated IR, assembly and output here.")
    parser.add_argument("--check-optimization", action="store_true", help="Check counters against case expectations.")
    args = parser.parse_args()
    compiler = args.compiler.resolve()
    if not compiler.is_file() or not os.access(compiler, os.X_OK):
        parser.error(f"build cminusfc first, or pass --compiler (looked for {compiler})")
    for tool in (args.gcc, args.qemu):
        if not shutil.which(tool):
            parser.error(f"tool not found: {tool}")
    if args.timeout < 1:
        parser.error("--timeout must be positive")
    if args.check_optimization and args.stage != "all":
        parser.error("--check-optimization requires all three stages")

    cases = sorted(args.cases.resolve().rglob("*.cminus"))
    if not cases:
        parser.error(f"no .cminus cases found in {args.cases}")
    stages = tuple(STAGES) if args.stage == "all" else (args.stage,)
    passed = 0
    optimization_checks = optimization_failures = 0
    with TemporaryDirectory(prefix="jianmu-lab4-") as temporary:
        artifacts = args.keep.resolve() if args.keep else Path(temporary)
        for case in cases:
            expected = case.with_suffix(".out")
            if not expected.is_file():
                print(f"FAIL {case.name}: missing {expected.name}", flush=True)
                continue
            expected_bytes = expected.read_bytes().replace(b"\r\n", b"\n")
            stdin = case.with_suffix(".in")
            input_bytes = stdin.read_bytes() if stdin.is_file() else b""
            work = artifacts / case.relative_to(args.cases.resolve()).with_suffix("")
            work.mkdir(parents=True, exist_ok=True)
            case_metrics = {}
            for stage in stages:
                try:
                    metrics = evaluate(
                        case, expected_bytes, input_bytes, stage, work,
                        compiler, args.gcc, args.qemu, args.timeout,
                    )
                except (ValueError, OSError, subprocess.TimeoutExpired) as error:
                    print(f"FAIL {stage:7} {case.name}: {error}", flush=True)
                    continue
                case_metrics[stage] = metrics
                print(
                    f"OK   {stage:7} {case.name}: "
                    f"alloca={metrics['alloca']} B cost={metrics['cost']} time={metrics['time']} us",
                    flush=True,
                )
                passed += 1
            expectation = case.with_suffix(".metrics.json")
            if args.check_optimization and expectation.is_file() and len(case_metrics) == len(stages):
                for check in json.loads(expectation.read_text(encoding="utf-8")):
                    metric, stage, baseline = check["metric"], check["stage"], check["baseline"]
                    value, previous = case_metrics[stage][metric], case_metrics[baseline][metric]
                    allow_equal = check.get("allow_equal", False)
                    optimization_checks += 1
                    if value > previous or (value == previous and not allow_equal):
                        optimization_failures += 1
                        relation = "<=" if allow_equal else "<"
                        print(f"FAIL {case.name}: {stage} {metric}={value}, expected {relation} {baseline} {previous}")
                    else:
                        print(f"OK   {case.name}: {stage} {metric} {previous} -> {value}")

    total = len(cases) * len(stages)
    print(f"{passed}/{total} passed")
    if args.check_optimization:
        print(f"{optimization_checks - optimization_failures}/{optimization_checks} optimization checks passed")
    return int(passed != total or optimization_failures > 0 or (args.check_optimization and not optimization_checks))


if __name__ == "__main__":
    raise SystemExit(main())
