#!/usr/bin/env python3
"""Exercise LoongArch stack offsets, comparisons and the external calling ABI."""

import argparse
import os
import subprocess
import tempfile
from pathlib import Path
from textwrap import dedent

ROOT = Path(__file__).resolve().parents[2]

# The C harness is optional and, when present, is compiled by the cross GCC,
# so that tests can check both directions of the ABI rather than just self-calls.
CASES = {
    "large_frame": (
        """
        float sum(int n, float v, int x[]) {
            float data[1024];
            int local[1024];
            data[n] = v;
            local[n] = x[1];
            return data[n] + local[n];
        }
        int main(void) {
            int x[2];
            x[1] = 20;
            outputFloat(sum(1023, 1.25, x));
            return 0;
        }
        """,
        "",
        b"21.250000\n",
    ),
    "mixed_register_abi": (
        """
        float mix(float a, int i, float b, float c, float d, float e,
                  float f, float g, float h, float j, int k) {
            return a + b + c + d + e + f + g + h + j + i * 10 + k * 100;
        }
        float invoke(void) {
            return mix(1.0, 2, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11);
        }
        """,
        """
        extern float mix(float, int, float, float, float, float,
                         float, float, float, float, int);
        extern float invoke(void);
        int main(void) {
            return mix(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11) != 1173.0f
                || invoke() != 1173.0f;
        }
        """,
        b"",
    ),
    "unordered_comparisons": (
        """
        int cmp(float a, float b) {
            return (a < b) + (a <= b) * 2 + (a > b) * 4 + (a >= b) * 8
                 + (a == b) * 16 + (a != b) * 32;
        }
        int main(void) {
            float nan;
            nan = 0.0 / 0.0;
            output(cmp(nan, 1.0));
            output(cmp(1.0, nan));
            output(cmp(2.0, 2.0));
            output(cmp(2.0, 3.0));
            output(cmp(3.0, 2.0));
            return 0;
        }
        """,
        "",
        # Cminusf orders <, <=, >, >= and ==; only != is true for NaN.
        b"32\n32\n26\n35\n44\n",
    ),
    "signed_conversion": (
        """
        int main(void) {
            int x;
            float f;
            x = 0 - 2147483647 - 1;
            f = 0.0 - 7.75;
            output(f);
            output((0 - 19) / 4);
            output(x < 1);
            output(x >= 1);
            outputFloat(0 - 5);
            return 0;
        }
        """,
        "",
        b"-7\n-4\n1\n0\n-5.000000\n",
    ),
    "void_main": (
        """
        int result;
        void main(void) {
            result = 27;
            output(result);
        }
        """,
        "",
        b"27\n",
    ),
    "negative_index": (
        """
        int noisy(void) {
            output(99);
            return 0;
        }
        int main(void) {
            int a[2];
            a[0 - 1] = noisy();
            return 1;
        }
        """,
        "",
        b"negative index exception\n",
    ),
}


def run(command):
    return subprocess.run(command, capture_output=True, check=True, timeout=15)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=ROOT / "build" / "cminusfc")
    parser.add_argument("--gcc", default="loongarch64-unknown-linux-gnu-gcc")
    parser.add_argument("--qemu", default="qemu-loongarch64")
    parser.add_argument("--tmpdir", type=Path, default=os.environ.get("PI_TMPDIR"))
    args = parser.parse_args()
    if args.tmpdir is None or not args.tmpdir.is_dir():
        parser.error("set PI_TMPDIR or pass an existing --tmpdir")

    failures = 0
    with tempfile.TemporaryDirectory(prefix="lab3-phase2-", dir=args.tmpdir) as tmp:
        for name, (source, harness, expected) in CASES.items():
            path = Path(tmp) / name
            src, asm = path.with_suffix(".cminus"), path.with_suffix(".s")
            src.write_text(dedent(source), encoding="utf-8")
            link = [args.gcc, "-static", asm, ROOT / "src" / "io" / "io.c"]
            if harness:
                c_src = path.with_suffix(".c")
                c_src.write_text(dedent(harness), encoding="utf-8")
                link.append(c_src)
            try:
                run([args.compiler.resolve(), "-S", src, "-o", asm])
                run([*link, "-o", path])
                result = run([args.qemu, path])
                if result.stdout != expected:
                    raise ValueError(f"expected {expected!r}, got {result.stdout!r}")
                print(f"PASS {name}")
            except subprocess.CalledProcessError as exc:
                failures += 1
                print(f"FAIL {name}: exit {exc.returncode}: {exc.stderr.decode(errors='replace')}")
            except (OSError, subprocess.TimeoutExpired, ValueError) as exc:
                failures += 1
                print(f"FAIL {name}: {exc}")
    print(f"Phase2 regressions: {len(CASES) - failures}/{len(CASES)}")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
