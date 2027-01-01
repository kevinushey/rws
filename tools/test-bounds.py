"""Tests of bounds.py and its provers. Run from the repository root, with
clang on PATH.

Each case has one or more C sources. Only lines that end in '//!' should be
reported. Then each test that was put in is made one that can fail. All
have to be reported, since a missing one would be "proved" only because
the checker takes it that nothing comes there. CLANG can name another clang.
"""

import argparse
import functools
import os
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

import bounds
import bounds_proof

# Shared with the native regression suite in bounds-proof/tests.
FIXTURES = Path(__file__).resolve().parent / "bounds-proof" / "tests" / "fixtures"
PRELUDE = (FIXTURES / "prelude.h").read_text(encoding="utf-8")
CASES = {}
for entry in (FIXTURES / "cases.txt").read_text(encoding="utf-8").splitlines():
    folder, title = entry.split(" ", 1)
    CASES[title] = {p.name: p.read_text(encoding="utf-8") for p in sorted((FIXTURES / folder).glob("*.c"))}

# Lines that clang writes for the library, and for none of the cases above: what the prover is to make of them.
READINGS = {
    "phi ptr [ inttoptr (i64 32 to ptr), %a ], [ null, %\"b c\" ]": ("phi", "", "ptr", (("inttoptr (i64 32 to ptr)", "a"), ("null", '"b c"'))),
}


# Keep these in IR so that clang cannot simplify away the cases we want
# to exercise. The prover should leave test 1 open in both functions.
PROOFS = {
    "a comma inside a range attribute": (FIXTURES / "range.ll").read_text(encoding="utf-8"),
    "alternatives when no group was settled": (FIXTURES / "alternatives.ll").read_text(encoding="utf-8"),
}


def look(clang, path, file, notes, known, reach, prove):
    checks, left, _, bodies = bounds.test((clang, path, file, notes, known, reach, False))
    return checks, set().union(*(prove((body, left, float("inf"))) for body in bodies))


def run(case, *, prove):
    name, sources = case
    root = Path(__file__).resolve().parent.parent
    clang = os.environ.get("CLANG", "clang")
    problems, wrong = [], 0
    with TemporaryDirectory() as directory:
        prelude = Path(directory) / "prelude.h"
        prelude.write_text(PRELUDE, encoding="utf-8")
        flags = ["-std=gnu99", f"-I{root / 'src'}", "-include", str(prelude)]
        paths = {}
        for file, code in sources.items():
            source = Path(directory) / file
            source.write_text(code, encoding="utf-8")
            paths[file] = str(source.with_suffix(".ll"))
            bounds.compile_source((clang, source, flags, paths[file]))
        notes, known = bounds.collect(bounds.look((path, file)) for file, path in paths.items())
        for file, path in paths.items():
            checks, left = look(clang, path, file, notes, known, False, prove)
            all_, reached = look(clang, path, file, notes, known, True, prove)
            lines = sources[file].split("\n")
            expected = {i for i, line in enumerate(lines, 1) if line.endswith("//!")}
            wrong += len(expected)
            found = {checks[i][1] for i in left if checks[i][0] == file}
            problems += [f"{file}:{i}: not reported: {lines[i - 1]}" for i in sorted(expected - found)]
            problems += [f"{file}:{i}: reported: {lines[i - 1]}" for i in sorted(found - expected)]
            for i, (where, line, _, _) in enumerate(all_):
                if i not in reached and where == file:
                    problems.append(f"{file}:{line}: taken to be never come to: {lines[line - 1]}")
    return name, problems, wrong


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    bounds.add_prover_option(parser)
    options = parser.parse_args()
    prove = bounds.make_prover(options.prover)
    failed = 0
    for line, expected in READINGS.items():
        found = bounds_proof.Proof.read(line)
        failed += found != expected
        print(f"{'ok' if found == expected else 'FAILED'}: reading {line}")
        if found != expected:
            print(f"  {found}")
    for name, body in PROOFS.items():
        found = prove((body, {1}, float("inf")))
        failed += found != {1}
        print(f"{'ok' if found == {1} else 'FAILED'}: {name}")
    ranges = (FIXTURES / "call-range.ll").read_text(encoding="utf-8")
    found = prove((ranges, {1, 2}, float("inf")))
    failed += found != {1}
    print(f"{'ok' if found == {1} else 'FAILED'}: separate call result and argument ranges")
    guards = (FIXTURES / "guards.ll").read_text(encoding="utf-8")
    found = prove((guards, {1, 2}, float("inf")))
    failed += found != {1}
    print(f"{'ok' if found == {1} else 'FAILED'}: conditional capacity and the low bit of a flag")
    room = (FIXTURES / "room.ll").read_text(encoding="utf-8")
    found = prove((room, set(range(1, 7)), float("inf")))
    failed += found != {2, 4, 6}
    print(f"{'ok' if found == {2, 4, 6} else 'FAILED'}: saturating sizes and alignment")
    shift = (FIXTURES / "shift.ll").read_text(encoding="utf-8")
    found = prove((shift, {1, 2, 3, 4}, float("inf")))
    failed += found != {2, 3, 4}
    print(f"{'ok' if found == {2, 3, 4} else 'FAILED'}: upper bound from a variable shift")
    wrapping = (FIXTURES / "wrapping.ll").read_text(encoding="utf-8")
    found = prove((wrapping, {1, 2, 3}, float("inf")))
    failed += found != {2, 3}
    print(f"{'ok' if found == {2, 3} else 'FAILED'}: upper bound for a wrapping left shift")
    scaled = (FIXTURES / "scaled.ll").read_text(encoding="utf-8")
    found = prove((scaled, set(range(1, 6)), float("inf")))
    failed += found != {4, 5}
    print(f"{'ok' if found == {4, 5} else 'FAILED'}: wrapping matrix offsets")
    selected = (FIXTURES / "selected.ll").read_text(encoding="utf-8")
    found = prove((selected, {1, 2, 3, 4}, float("inf")))
    failed += found != {3, 4}
    print(f"{'ok' if found == {3, 4} else 'FAILED'}: conditional decrement")
    counter = (FIXTURES / "counter.ll").read_text(encoding="utf-8")
    guarded = counter.replace("  br label %head\ndone:",
                              "  %again = icmp ule i64 %next, %n\n  br i1 %again, label %head, label %finish\ndone:")
    valid = True
    for example in (counter, guarded):
        valid &= not prove((example, {1, 2}, float("inf")))
        for changed in (example.replace("add i32 %count, 1", "add i32 %count, 2"),
                        example.replace("i32 %seen, i32 %count", "i32 %seen, i32 65537")):
            valid &= prove((changed, {1, 2}, float("inf"))) == {1, 2}
    failed += not valid
    print(f"{'ok' if valid else 'FAILED'}: nested counter")
    capacity = (FIXTURES / "capacity.ll").read_text(encoding="utf-8")
    found = prove((capacity, {1, 2, 3, 4}, float("inf")))
    valid = found == {3, 4}
    for changed in (capacity.replace("[ 1, %entry ]", "[ 3, %entry ]"),
                    capacity.replace("add i32 %e, 1", "add i32 %e, 2")):
        valid &= prove((changed, {1, 2, 3, 4}, float("inf"))) == {1, 3, 4}
    failed += not valid
    print(f"{'ok' if valid else 'FAILED'}: doubling table")
    advance = (FIXTURES / "advance.ll").read_text(encoding="utf-8")
    valid = not prove((advance, {1}, float("inf")))
    for changed in (advance.replace("%available, 10", "%available, 9"),
                    advance.replace("%advance, 10", "%advance, 11"),
                    advance.replace("ule i64 %newused", "uge i64 %newused"),
                    advance.replace("add nuw i64 %base", "sub nuw i64 %base")):
        valid &= prove((changed, {1}, float("inf"))) == {1}
    failed += not valid
    print(f"{'ok' if valid else 'FAILED'}: bounded advance after reserve")
    countdown = (FIXTURES / "countdown.ll").read_text(encoding="utf-8")
    valid = not prove((countdown, {1}, float("inf")))
    valid &= not prove((countdown.replace("add i64 %j, -1", "sub i64 %j, 1"), {1}, float("inf")))
    for changed in (countdown.replace("%j, -1", "%j, -2"),
                    countdown.replace("br i1 %more", "br i1 %repeat"),
                    countdown.replace("%column, %last", "%column, %rows"),
                    countdown.replace("mul nuw", "mul")):
        valid &= prove((changed, {1}, float("inf"))) == {1}
    failed += not valid
    print(f"{'ok' if valid else 'FAILED'}: last row of descending columns")
    proof = bounds_proof.Proof(countdown.replace("icmp ne", "icmp ugt"))
    proof.left_to_do = 0
    positive = {("%j",): 1, (): -1}
    valid = proof.reaches(positive, "step", "loop")
    valid &= not proof.reaches(positive, "step", "done")
    valid &= not proof.reaches({("%j",): 1, (): -2}, "step", "loop")
    failed += not valid
    print(f"{'ok' if valid else 'FAILED'}: direct guard without solver budget")
    stride = (FIXTURES / "stride.ll").read_text(encoding="utf-8")
    found = prove((stride, {1, 2}, float("inf")))
    failed += found != {1}
    print(f"{'ok' if found == {1} else 'FAILED'}: subtracting a scaled index")
    recognizer = (FIXTURES / "recognizer.ll").read_text(encoding="utf-8")
    found = prove((recognizer, {1, 2, 3, 4}, float("inf")))
    failed += found != {1, 3}
    print(f"{'ok' if found == {1, 3} else 'FAILED'}: recognizer size and early returns")
    tags = (FIXTURES / "tags.ll").read_text(encoding="utf-8")
    found = prove((tags, {1, 2, 3}, float("inf")))
    failed += found != {1, 3}
    print(f"{'ok' if found == {1, 3} else 'FAILED'}: the two tags in a range and their neighbors")
    with ThreadPoolExecutor(4) as pool:
        for name, problems, wrong in pool.map(functools.partial(run, prove=prove), CASES.items()):
            failed += bool(problems)
            print(f"{'FAILED' if problems else 'ok'}: {name}, {wrong} mistakes")
            for problem in problems:
                print(f"  {problem}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
