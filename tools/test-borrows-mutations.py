"""Whether borrows.py would notice a mistake in the sources. Run from the
repository root, with clang on PATH:

    python tools/test-borrows-mutations.py

It makes one mistake at a time in a copy of a source, and checks that what
borrows.py reports of the library is no longer nothing:

- a test of ALTREP(), or what readies a writer for such an object, is gone;
- so is a call of rws_writer_before_callback();
- memory is taken again as soon as there is a pointer into it.

A mistake that goes unseen has to be in UNSEEN, with the reason why it is
none. One that is there and is seen, or is no longer in the sources, fails
as well. --only takes a part of a file name or of a function to go by, and
--flags what borrows.py does.
"""

import argparse
import os
import pickle
import re
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from tempfile import TemporaryDirectory

import borrows

ROOT = Path(__file__).resolve().parent.parent

# why a line is no mistake without what is taken out of it
READER = "only a reader calls it, which has nothing lent"
PLAIN = "what it asks is in a field that is RWS_PLAIN, and so is checked where it is stored"
AGAIN = "plain_wrapper() in the same condition tests it as well"
CHOICE = "it says how the object is written, and what asks the object then has its own test"
TRUSTED = "the RWS_TRUSTED_PLAIN() after it is about what it gives"
# by the function and the line that is changed
UNSEEN = {
    ("vector_of", "if (!known || ALTREP(x) || (uint64_t) XLENGTH(x) != n)"): READER,
    ("read_codes", "if (!usable || ALTREP(x) || (size_t) XLENGTH(x) != n)"): READER,
    ("fit_doubles", "if (TYPEOF(x) != REALSXP || ALTREP(x) || (uint64_t) XLENGTH(x) < least)"): READER,
    ("rws_read_fit", "if ((TYPEOF(response) != REALSXP && TYPEOF(response) != INTSXP) || ALTREP(response) ||"): READER,
    ("rws_plan_prediction", "if (TYPEOF(frame) != VECSXP || ALTREP(frame) || XLENGTH(frame) > MAX_COLUMNS)"): PLAIN,
    ("rws_plain_elements", "if (ALTREP(R_altrep_data1(x)) || !is_wrapper(w, x, TYPEOF(x)) || !plain_wrapper(x))"): AGAIN,
    ("fit_source", "if (ALTREP(data) || !is_wrapper(w, x, type) || !plain_wrapper(x) || fit_written(w, data))"): AGAIN,
    ("can_spare", "SEXP data = ALTREP(element) ? R_altrep_data1(element) : element;"): TRUSTED,
    ("complex_attribute", "return TYPEOF(value) == STRSXP && !ALTREP(value) && !rws_has_attributes(value) ? NULL : value;"): CHOICE,
    ("glm_shares", "(ALTREP(other) && R_altrep_data1(other) == data && is_wrapper(w, other, TYPEOF(other)));"): CHOICE,
    ("follows_matrix", "if (glm_shares(w, items[at], vector, ALTREP(vector) ? R_altrep_data1(vector) : vector))"): CHOICE,
    ("write_list", "if (!table && (w->policy.try_fit || w->policy.try_glm || w->policy.try_qr_lookups) && elements == x && !ALTREP(x) &&"): CHOICE,
    ("write_wrapper_data", "bool bare = !ALTREP(data) &&"): CHOICE,
    ("table_owner", "if (p == NULL || p->twin != NULL || TYPEOF(p->object) != VECSXP || !ALTREP(p->object))"): CHOICE,
    ("native_subject", "if (!ALTREP(x))"): CHOICE,
}

GUARD = re.compile(r"\bALTREP\(|\bbefore_altrep_access\(w, |\binspect_attribute\(w, ")
CALLBACK = re.compile(r"\brws_writer_before_callback\(w\);")
TAKEN = re.compile(r"\b(rws_writer_scratch|rws_writer_plan|rws_table_insert|rws_get_span)\(([^,()]+),")

# what is put in the place of a guard: a source keeps its line numbers
INSTEAD = [
    "-DNOT_ALTREP(x)=((void)(x),0)",
    "-DATTRIBUTE_AS_IT_IS(w,x,name)=rws_map_attributes(x,find_attribute,name)",
]


def function_at(text, at):
    """The function that a place in a source is in."""
    for line in reversed(text[:at].split("\n")):
        found = re.match(r"[A-Za-z][^;=]*?\b(\w+)\(", line)
        if found:
            return found.group(1)
    return None


def in_comment(text, at):
    return text.rfind("/*", 0, at) > text.rfind("*/", 0, at)


def mistakes(name, text):
    """Each mistake to make in a source: (rule, function, line, what is there, the source with it)."""

    def one(rule, at, changed):
        start, end = text.rfind("\n", 0, at) + 1, text.find("\n", at)
        return rule, function_at(text, at), text.count("\n", 0, at) + 1, text[start:end].strip(), changed

    for found in GUARD.finditer(text):
        at, what = found.start(), found.group(0)
        line = text[text.rfind("\n", 0, at) + 1: text.find("\n", at)]
        if in_comment(text, at) or not line.startswith(" ") or "RWS_" in line:
            continue
        without = {"ALTREP(": "NOT_ALTREP(", "before_altrep_access(w, ": "(void) (", "inspect_attribute(w, ": "ATTRIBUTE_AS_IT_IS(w, "}[what]
        yield one("callbacks", at, text[:at] + without + text[found.end():])
    for found in CALLBACK.finditer(text):
        if not in_comment(text, found.start()):
            yield one("callbacks", found.start(), text[: found.start()] + ";" + text[found.end():])
    for found in TAKEN.finditer(text):
        at, (what, where) = found.start(), found.groups()
        line = text[text.rfind("\n", 0, at) + 1: at]
        if in_comment(text, at) or not line.startswith(" ") or "return" in line or not re.search(r"[=(,]\s*(?:\([^()]*\)\s*)?$", line):
            continue
        again = {
            "rws_writer_scratch": f"rws_writer_scratch({where}, 1);",
            "rws_writer_plan": f"rws_writer_plan({where}, 1);",
            "rws_table_insert": f"rws_table_grow({where});",
            "rws_get_span": f"rws_reader_fill({where}, 1);",
        }[what]
        end = text.index(";", at) + 1
        yield one("loans", at, f"{text[:end]} {again}{text[end:]}")


def workers():
    return max(1, (os.cpu_count() or 2) * 3 // 4)


def read(sources, flags, clang, directory):
    """Read the library once, into a file for begin()."""
    jobs = [(clang, s, flags, os.path.join(directory, f"{s.stem}.ll")) for s in sources]
    with ProcessPoolExecutor(workers()) as pool:
        modules = list(pool.map(borrows.compile_module, jobs))
    path = Path(directory) / "modules"
    path.write_bytes(pickle.dumps(modules))
    return path


def begin(path, flags, clang):
    global MODULES, FLAGS, CLANG, EFFECTS
    MODULES, FLAGS, CLANG = pickle.loads(path.read_bytes()), flags, clang
    EFFECTS = borrows.read_effects(ROOT / "tools" / "borrows-r.txt")


def try_one(job):
    """What is reported first of the library with one mistake in it, or None."""
    name, rule, changed = job
    with TemporaryDirectory() as directory:
        source = Path(directory) / name
        source.write_text(changed, encoding="utf-8")
        module = borrows.compile_module((CLANG, source, [*FLAGS, *INSTEAD, f"-I{ROOT / 'src'}"], os.path.join(directory, "it.ll")))
        reports = borrows.examine([module if m.file == name else m for m in MODULES], EFFECTS, rules=(rule,))
    return "{}:{}: {}".format(*reports[0]).split("\n")[0] if reports else None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--clang", default=os.environ.get("CLANG", "clang"))
    parser.add_argument("--flags", default="")
    parser.add_argument("--only", default="")
    parser.add_argument("--verbose", action="store_true", help="say what is reported of each")
    options = parser.parse_args()

    sources, flags = borrows.library_sources(ROOT), borrows.library_flags(ROOT, options.flags)
    found = []
    for source in sources:
        text = source.read_text(encoding="utf-8")
        for rule, function, line, what, changed in mistakes(source.name, text):
            if options.only in source.name or options.only in str(function):
                found.append((source.name, rule, function, line, what, changed))

    failed, seen, excused = [], 0, set()
    jobs = [(name, rule, changed) for name, rule, _, _, _, changed in found]
    with (
        TemporaryDirectory() as directory,
        ProcessPoolExecutor(workers(), initializer=begin, initargs=(read(sources, flags, options.clang, directory), flags, options.clang)) as pool,
    ):
        for (name, _, function, line, what, _), report in zip(found, pool.map(try_one, jobs)):
            where, key = f"{name}:{line}: {function}(): {what}", (function, what)
            if options.verbose:
                print(f"{where}\n    {report or UNSEEN.get(key, 'UNSEEN')}")
            if report:
                seen += 1
                if key in UNSEEN:
                    failed.append(f"{where}\n    is in UNSEEN, and is seen: {report}")
            elif key in UNSEEN:
                excused.add(key)
            else:
                failed.append(f"{where}\n    nothing is reported without it, or with memory taken again there")
    if not options.only:
        failed += [f"{function}(): {what}\n    is in UNSEEN, and not in the sources" for function, what in UNSEEN.keys() - {(f, w) for _, _, f, _, w, _ in found}]
    for failure in failed:
        print(failure)
    print(f"{len(found)} mistakes made: {seen} seen, {len(excused)} that are none, {len(failed)} to look at")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
