"""Print per-history comparisons. Run with python3 -B bench.py on macOS or Linux."""
import csv
import filecmp
import random
import resource
import sqlite3
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor
from contextlib import closing
from multiprocessing import get_context
from pathlib import Path
from statistics import mean
from tempfile import TemporaryDirectory
from time import perf_counter

from store import create, export, prune, save


def peak(who):
    rss = resource.getrusage(who).ru_maxrss
    return rss / (1048576 if sys.platform == "darwin" else 1024)


def ms(start):
    return (perf_counter() - start) * 1000


def history(root, kind, scheme, seed):
    files = {i: root / f"{i}.rws" for i in range(1, 11)}
    keep = [3, 8, 10]
    order = random.Random(seed).sample(list(files), len(files))
    if scheme == "files":
        script = Path(__file__).with_name("workspaces.R")
        subprocess.run(["Rscript", "--vanilla", script, kind, root], check=True)
        with (root / "timings.csv").open() as f:
            timings = list(csv.DictReader(f))
        writes = [float(t["save"]) for t in timings]
        reads = [float(t["load"]) for t in timings]
        sizes = {i: path.stat().st_size for i, path in files.items()}
        return (sum(sizes.values()), writes[0], mean(writes[1:]), mean(reads),
                None, sum(sizes[i] for i in keep), peak(resource.RUSAGE_CHILDREN))

    path = root / scheme
    target = root / "export.rws"

    def check(i):
        start = perf_counter()
        export(db, i, target)
        duration = ms(start)
        filecmp.clear_cache()
        if not filecmp.cmp(files[i], target, shallow=False):
            raise ValueError(f"version {i} changed")
        target.unlink()
        return duration

    writes, reads = [], []
    start = perf_counter()
    with closing(create(path, "chunks" if scheme == "latest" else scheme)) as db:
        for i, file in files.items():
            if save(db, file) != i:
                raise ValueError("unexpected version number")
            if scheme == "latest":
                prune(db, [i])
            writes.append(ms(start))
            if scheme == "latest":
                reads.append(check(i))
            start = perf_counter()
    size = path.stat().st_size

    if scheme == "latest":
        return (size, writes[0], mean(writes[1:]), mean(reads),
                None, size, peak(resource.RUSAGE_SELF))

    with closing(sqlite3.connect(path)) as db:
        for i in order:
            reads.append(check(i))
        start = perf_counter()
        prune(db, keep)
        elapsed = ms(start)
    with closing(sqlite3.connect(path)) as db:
        for i in keep:
            check(i)
    return (size, writes[0], mean(writes[1:]), mean(reads),
            elapsed, path.stat().st_size, peak(resource.RUSAGE_SELF))


def main():
    writer = csv.writer(sys.stdout)
    writer.writerow(["case", "round", "scheme", "bytes", "initial_ms", "update_ms",
                     "restore_ms", "prune_ms", "retained_bytes", "peak_mib", "latest_file_bytes"])
    rng = random.Random(281)
    for kind in ("unchanged", "edit", "bindings", "rewrite", "flights", "sharing", "large"):
        for trial in range(1, 8):
            with TemporaryDirectory() as tmp:
                root = Path(tmp) / "files"
                for scheme in ["files"] + rng.sample(["chunks", "delta", "latest"], 3):
                    # A fresh process for each peak. Exclude startup from timings.
                    with ProcessPoolExecutor(1, mp_context=get_context("spawn")) as pool:
                        result = pool.submit(history, root, kind, scheme, trial).result()
                    writer.writerow([kind, trial, scheme, *result, (root / "10.rws").stat().st_size])
                    sys.stdout.flush()


if __name__ == "__main__":
    main()
