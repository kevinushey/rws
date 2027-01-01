"""Checks that the library stays inside the memory that it has: see bounds.md.

Run from the repository root, with clang on PATH:

    python tools/bounds.py --only rws-decompress

Each pointer gets a size and each access a test of it, in the LLVM IR of a
source. Clang optimizes that, which takes out each test that it can prove,
and the prover looks at what is left. What neither proves is reported.
Exits with 1 if that is anything. --only takes a part of a file name.
"""

import argparse
import ast
import atexit
import functools
import json
import keyword
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import bounds_proof
from bounds_proof import ATTACHED
from borrows import LOCAL, SYMBOL, DebugInfo, bare, closing, library_sources, split_arguments

NOTE = "rws-bounds:"

# No object is larger, and so no count of elements either.
MOST = 1 << 60

OPTIMIZE = ["-O2", "-fno-vectorize", "-fno-slp-vectorize", "-fno-unroll-loops", "-mllvm", "-inline-threshold=5000"]

# The same without what rewrites loops, for the prover to read.
PLAIN = [*OPTIMIZE, *(o for name in (
    "indvars-predicate-loops=false", "disable-lftr", "indvars-widen-indvars=false", "enable-nontrivial-unswitch=false", "replexitval=never",
) for o in ("-mllvm", "-" + name))]

ADDRESS = re.compile(r"getelementptr (?:inbounds |nuw |nusw |inrange\([^)]*\) )*\(?([\[{<].*?[\]}>](?=, ptr)|[^,]+), ptr (" + LOCAL + "|" + SYMBOL + r"|null|getelementptr .*\))((?:, i\d+ [-%\w.]+)*)\)?$")

# What R's entry points give a pointer to: bytes of each element of the vector.
ELEMENTS = {
    "INTEGER": 4, "INTEGER_RO": 4, "LOGICAL": 4, "LOGICAL_RO": 4, "REAL": 8, "REAL_RO": 8, "RAW": 1, "RAW_RO": 1,
    "COMPLEX": 16, "COMPLEX_RO": 16, "STRING_PTR_RO": 8, "STRING_PTR": 8, "VECTOR_PTR_RO": 8,
}
LENGTHS = {"XLENGTH", "LENGTH", "Rf_xlength", "Rf_length"}


def first_type(text):
    """The type that a text starts with."""
    depth = 0
    for i, c in enumerate(text):
        depth += (c in "[{<(") - (c in ")>}]")
        if depth == 0 and c in " ,":
            return text[:i]
    return text


def argument_value(arg):
    """Keep multi-token pointer constants such as getelementptr and inttoptr intact."""
    if arg.startswith("ptr "):
        return re.sub(r"^ptr (?:(?:noundef|nonnull|align \d+|noalias|readonly|writable|dead_on_unwind|captures\(\w+\)|sret\(.+?\)|byval\(.+?\)) )*", "", arg)
    return arg.split(" ")[-1]


def members(body):
    """The types of the fields of a struct."""
    return split_arguments(re.fullmatch(r"<?\{(.*)\}>?", body.strip()).group(1))


def beside(register, part):
    """The register with a size that goes along with a pointer, or with where one is kept."""
    return f"%rws.{part}." + register[1:].strip('"')


class Types:
    """What the metadata of a module says of the types of fields and parameters."""

    def __init__(self, info, bodies):
        self.info, self.bodies = info, bodies
        self.fields = {}

    def strip(self, number):
        while number and re.match(r"!DIDerivedType\(tag: DW_TAG_(typedef|const_type|volatile_type|restrict_type)", self.info.nodes.get(number, "")):
            number = self.info.ref(number, "baseType")
        return number

    def pointee(self, number):
        """Bytes of what a pointer leads to, and whether that is a struct. None for no pointer."""
        if isinstance(number, tuple):
            return number[1]
        number = self.strip(number)
        if "DW_TAG_pointer_type" not in self.info.nodes.get(number, ""):
            return None
        to = self.strip(self.info.ref(number, "baseType"))
        node = self.info.nodes.get(to, "")
        return max(1, self.info.number(to, "size") // 8), node.startswith("!DICompositeType(") and "array_type" not in node

    def constant(self, number):
        """Whether a type is a pointer to what may not be written to."""
        if isinstance(number, tuple):
            return number[4]
        number = self.strip(number)
        return "DW_TAG_pointer_type" in self.info.nodes.get(number, "") and "DW_TAG_const_type" in self.info.nodes.get(self.info.ref(number, "baseType"), "")

    def struct(self, number):
        """The name of the struct that a pointer leads to."""
        return "struct." + (number[3] if isinstance(number, tuple) else self.info.pointee(number))

    def signed(self, number):
        if isinstance(number, tuple):
            return number[2]
        return "DW_ATE_signed" in self.info.nodes.get(self.strip(number), "")

    def of(self, struct):
        """The fields of a struct by their place in it: (name, type)."""
        name = re.sub(r"^(struct|union)\.", "", struct.strip('"'))
        if name not in self.fields:
            number = self.info.structs.get(name)
            listed = re.findall(r"!\d+", self.info.nodes.get(self.info.ref(number, "elements"), "")) if number else []
            self.fields[name] = [(self.info.text(m, "name"), self.info.ref(m, "baseType")) for m in listed]
        return name, self.fields[name]


class Source:
    """One source, with a test of each access."""

    def __init__(self, path, file, notes):
        self.file, self.notes = file, notes
        self.lines = Path(path).read_text(encoding="utf-8").split("\n")
        self.info = DebugInfo(self.lines)
        self.bodies = {}
        self.strings = {}
        self.checks = []  # (line, function, what)
        self.found = {"field": defaultdict(set), "function": defaultdict(set)}
        for line in self.lines:
            if line.startswith("%") and " = type " in line:
                name, _, body = line.partition(" = type ")
                self.bodies[name] = body
            elif line.startswith("@"):
                name, _, rest = line.partition(" = ")
                text = re.search(r'constant \[\d+ x i8\] c"(.*?)"', rest)
                if text:
                    self.strings[name] = re.sub(r"\\([0-9A-F]{2})", lambda m: chr(int(m.group(1), 16)), text.group(1)).rstrip("\0")
        self.types = Types(self.info, self.bodies)
        self.runtime_offsets = {}
        runtime = self.info.structs.get("rws_runtime")
        if runtime:
            members = self.info.nodes.get(self.info.ref(runtime, "elements"), "")
            for member in re.findall(r"!\d+", members):
                bits = self.info.number(member, "offset")
                if bits % 8 == 0:
                    self.runtime_offsets[bits // 8] = self.info.text(member, "name")
        self.globals = {}  # symbol -> its type
        for line in self.lines:
            found = re.match("(" + SYMBOL + r") = .*?\b(?:global|constant) (.*)", line)
            if found:
                self.globals[found.group(1)] = first_type(found.group(2))
        self.internal = {bare(m.group(1)) for line in self.lines if line.startswith("define internal") and (m := re.search("(" + SYMBOL + r")\(", line))}
        self.definitions = {
            bare(m[1]): i for i, line in enumerate(self.lines)
            if line.startswith("define ") and (m := re.search("(" + SYMBOL + r")\(", line))
        }
        self.writes = {}  # (callee, argument, struct) -> fields possibly changed, or None
        self.reach = False  # whether each test is one that can fail, to see that it is come to
        self.signatures = {}  # of a function: (name, type) of each parameter, and what it returns
        self.sizeless = set()  # the tests of a size that nothing says
        self.passed = set()  # globals that hand sizes to a function, or back

    # -- notes

    def key(self, name):
        """An internal function belongs to this source, even if defined in a header."""
        return f"{self.file}:{name}" if name in self.internal else name

    def function_notes(self, name):
        return self.notes["function"].get(self.key(name), ())

    def signature(self, name):
        return self.signatures.get(self.key(name), (None, None))

    def read_notes(self):
        for line in self.lines:
            if line.startswith("@llvm.global.annotations"):
                for name, text in re.findall(r"\{ ptr (" + SYMBOL + r"), ptr (" + SYMBOL + ")", line):
                    note = self.strings.get(text, "")
                    if note.startswith(NOTE):
                        self.found["function"][self.key(bare(name))].add(note[len(NOTE):])
        fields = {}
        for line in self.lines:
            found = re.match(r"\s+(" + LOCAL + r") = getelementptr inbounds (?:nuw )?(%[-\w.\"]+), ptr " + LOCAL + r", i32 0, i32 (\d+)", line)
            if found:
                name, listed = self.types.of(found.group(2)[1:])
                if int(found.group(3)) < len(listed):
                    fields[found.group(1)] = f"{name}.{listed[int(found.group(3))][0]}"
            found = re.match(r"\s+(" + LOCAL + r") = call ptr @llvm\.ptr\.annotation\.p0\.p0\(ptr (" + LOCAL + r"), ptr (" + SYMBOL + ")", line)
            if found and found.group(2) in fields:
                fields[found.group(1)] = fields[found.group(2)]
                note = self.strings.get(found.group(3), "")
                if note.startswith(NOTE):
                    self.found["field"][fields[found.group(2)]].add(note[len(NOTE):])
        return self.found

    # -- the module, with its tests

    def instrument(self):
        """The text of the module."""
        self.out = []
        self.tables = set()
        inside = False
        for line in self.lines:
            if line.startswith("define "):
                inside = True
                self.start(line)
            elif inside and line == "}":
                inside = False
                self.finish()
            elif inside:
                self.body.append(line)
            elif not line.startswith("!"):
                self.out.append(ATTACHED.sub("", line))
        # Use a private slot for saves through null parameters. An alloca
        # makes clang split each save into branches in reachability mode.
        self.out.append("@rws.absent = private global i64 0, align 8")
        self.out.append("declare i64 @rws.unknown() nounwind willreturn memory(inaccessiblemem: readwrite)")
        self.out.append("declare i1 @rws.maybe() nounwind willreturn memory(inaccessiblemem: readwrite)")
        self.out.append("declare i64 @rws.xlength(ptr) memory(none) nounwind willreturn")
        if not any(line.startswith("declare void @llvm.assume(") for line in self.out):
            self.out.append("declare void @llvm.assume(i1 noundef)")
        self.out += [f"@{name} = internal global i64 0" for name in sorted(self.passed)]
        self.out += [f"declare void @rws.unproved.{i}() noreturn nounwind cold" for i in range(len(self.checks))]
        # Check the concrete rows, but leave the contents opaque to
        # ordinary lookups so Clang keeps the field tests together.
        code = "\n".join(self.out)
        for table in sorted(self.tables):
            code = code.replace(f"\n{table} = ", f"\n{table} = external constant {self.globals[table]}\n@rws.rows.{bare(table)} = ", 1)
        return code

    def start(self, line):
        self.head, self.body = line, []

    def finish(self):
        Body(self).write()


class Body:
    """One function."""

    def __init__(self, source):
        self.s, self.head, self.lines = source, source.head, source.body
        self.size, self.count = {}, 0  # pointer -> (bytes from the start of its object, bytes of that)
        self.names = {}  # register of a function of R's -> its name
        self.unknowns = set()
        self.indirect = {}  # sizes of struct arguments supplied as pointers to copies
        self.here, self.used = None, {}  # the structs that the function can reach, and their fields that it uses
        self.lengths = {}  # size_t fields no use of the parameter can change
        self.steady = {}  # a parameter whose struct stays as it is -> a copy of it
        self.incoming = {}  # entry value, or None if the field is proved untouched
        self.initializes = set()  # (parameter register, fixed field) this function may set
        self.paired = None  # next store of a count, the pointer field and its value
        self.started = {}  # (struct, its type, the field where it ends) -> what its start was set to
        self.single = {}  # a pointer that only its type says something of -> the bytes of one of those
        self.each = {}  # local variable -> integer element type
        self.elements = {}  # register -> (type, upper bound or shadow slot, local)
        found = re.search("(" + SYMBOL + r")\(", self.head)
        self.name = bare(found.group(1))
        end = closing(self.head, found.end() - 1)
        self.params = [p for p in split_arguments(self.head[found.end():end]) if p != "..."]
        scope = re.search(r"!dbg (!\d+)", self.head[end:])
        self.scope = scope and scope.group(1)
        where = self.s.info.ref(self.scope, "file") if scope else None
        text = where and self.s.info.text(where, "filename")
        self.file = os.path.basename(text.replace("\\5C", "/").replace("\\", "/")) if text else self.s.file
        listed = self.s.info.ref(self.s.info.ref(self.scope, "type"), "types") if scope else None
        # with what is returned first, which has none if it is void
        kinds = re.findall(r"!\d+|null", self.s.info.nodes.get(listed, "")[1:]) if listed else []
        self.kinds = kinds[1:]
        self.arguments = {i: p.split(" ")[-1] for i, p in enumerate(self.params)}
        self.return_storage = next((self.arguments[i] for i, p in enumerate(self.params) if "sret(" in p), None)
        self.out = []
        self.ends = {}  # block -> the one that it ends in, once it was cut
        self.looks()

    def looks(self):
        """What can be said of a register without following the code."""
        self.defs, self.stored, self.escapes, self.arrays = {}, defaultdict(list), set(), set()
        for line in self.lines:
            found = re.match(r"\s+(?:(" + LOCAL + r") = )?(\w+)(.*)", line)
            if not found or line.lstrip().startswith("#dbg"):
                continue
            result, op, rest = found.groups()
            rest = ATTACHED.sub("", rest)
            if result:
                self.defs[result] = (op, rest)
            if op == "store":
                value, to = re.match(r" (?:volatile |atomic )*(.+), ptr (.+?)(?:, align.*)?$", rest).groups()
                if value.startswith("ptr "):
                    self.stored[to].append(value[4:])
                    self.escapes.add(self.root(value[4:]))
            elif op in ("call", "tail", "ret", "phi", "select") and "@llvm." not in rest:
                self.escapes |= {self.root(r) for r in re.findall(r"ptr [^%@,()]*(" + LOCAL + ")", rest)}
                found = re.search(r"@rws_each_below\(ptr (?:noundef )?(" + LOCAL + r"), .*?, i64 (?:noundef )?(\d+)\)", rest)
                if found:
                    var = self.local_array(found.group(1))
                    ty = self.defs[var][1].split(",")[0].strip()
                    self.each[var] = self.integer_element(ty) if ty.startswith("[") else self.element_type(int(found.group(2)))
        self.moving, self.rooms = {}, []
        self.arrays = {r for r, (op, rest) in self.defs.items() if op == "alloca" and re.match(r" \[\d+ x ptr\]", rest)} - self.escapes
        for line in self.lines:
            # one that is written in any other way than a pointer at a time, or all of it with 0
            found = re.search(r"@llvm\.mem\w+\.[\w.]+\(ptr [^%@,()]*(" + LOCAL + r"), (.*)\)", line) or re.match(r"\s+store (?!ptr )\S+ .+, ptr (" + LOCAL + ")()", line)
            array = found and self.root(found.group(1))
            if array in self.arrays:
                count = int(re.match(r" \[(\d+)", self.defs[array][1]).group(1))
                if found.group(1) != array or not found.group(2).startswith(f"i8 0, i64 {8 * count},"):
                    self.arrays.discard(array)

    def root(self, register):
        """The local variable that a pointer is into, or None."""
        for _ in range(60):
            op, rest = self.defs.get(register, ("", ""))
            if op == "alloca":
                return register
            found = re.search(r", ptr (" + LOCAL + ")", rest) if op == "getelementptr" else None
            if not found:
                return None
            register = found.group(1)
        return None

    def variable(self, register):
        """The local variable that a pointer was read from, before it was moved, or None."""
        for _ in range(60):
            op, rest = self.defs.get(register, ("", ""))
            found = re.search(r", ptr (" + LOCAL + ")", rest) if op in ("getelementptr", "load") else None
            if not found:
                return None
            register = found.group(1)
            if op == "load":
                return register if self.defs.get(register, ("",))[0] == "alloca" else None
        return None

    def moved(self, register):
        """Whether a pointer can be to another element than the one that it was given as."""
        if register not in self.moving:
            self.moving[register] = False
            op, rest = self.defs.get(register, ("", ""))
            found = False
            if op == "getelementptr":
                parts = ADDRESS.match(op + rest)
                first = re.findall(r"i\d+ ([-%\w.]+)", parts.group(3))[0]
                found = first != "0" or self.moved(parts.group(2))
            elif op == "load":
                address = re.search(r", ptr (.+?)(?:, align.*)?$", rest).group(1)
                found = any(self.moved(v) for v in self.stored.get(address, ()))
            elif op in ("phi", "select"):
                found = any(self.moved(r) for r in re.findall(LOCAL, rest) if r in self.defs)
            self.moving[register] = found
        return self.moving[register]

    # -- writing

    def new(self, text, name="v"):
        self.count += 1
        register = f"%rws.{name}.{self.count}"
        self.out.append(f"  {register} = {text}")
        return register

    def wide(self, kind, value, signed=False):
        """A number as one of 64 bits."""
        if kind == "ptr":
            return self.new(f"ptrtoint ptr {value} to i64")
        if value in ("true", "false"):
            return "1" if value == "true" else "0"
        # An unsigned tag of 255 can be written as i8 -1.
        literal = not signed and kind.startswith("i") and value.startswith("-")
        if kind == "i64" or not value.startswith("%") and not literal:
            return value
        return self.new(f"{'sext' if signed else 'zext'} {kind} {value} to i64")

    def times(self, value, by, flags=""):
        if by == 1:
            return value
        return str(int(value) * by) if re.fullmatch(r"-?\d+", value) else self.new(f"mul {flags}i64 {value}, {by}")

    def plus(self, a, b):
        if "0" in (a, b):
            return b if a == "0" else a
        return self.new(f"add i64 {a}, {b}")

    def bytes_of(self, kind):
        """The size of a type, which clang works out."""
        known = {"ptr": 8, "double": 8, "float": 4}.get(kind) or (int(kind[1:]) + 7) // 8 if kind in ("ptr", "double", "float") or re.fullmatch(r"i\d+", kind) else None
        return str(known) if known else f"ptrtoint (ptr getelementptr ({kind}, ptr null, i32 1) to i64)"

    def assume(self, condition):
        self.out.append(f"  call void @llvm.assume(i1 {condition})")

    def at_most(self, value, most=MOST):
        if value.startswith("%"):
            self.assume(self.new(f"icmp ule i64 {value}, {most}"))
        return value

    def unknown(self):
        register = self.new("call i64 @rws.unknown()", "unknown")
        self.unknowns.add(register)
        return register

    def test(self, at, size, what, line, null=None, width=1):
        """That so many whole elements fit from this pointer unless it is null."""
        offset, extent = at
        inside = self.new(f"icmp ule i64 {offset}, {extent}")
        left = self.new(f"sub i64 {extent}, {offset}")
        # Count the available elements so that a proposed count times
        # its stride cannot wrap before the check.
        if width != 1:
            left = self.new(f"udiv i64 {left}, {width}")
        enough = self.new(f"icmp ule i64 {size}, {left}")
        both = self.new(f"select i1 {inside}, i1 {enough}, i1 false")
        if null:
            both = self.new(f"select i1 {null}, i1 true, i1 {both}")
        self.claim(both, what, line, extent in self.unknowns)

    def claim(self, both, what, line, sizeless=False):
        """That something is so."""
        number = len(self.s.checks)
        if sizeless:
            self.s.sizeless.add(number)
        self.s.checks.append((self.file, line, self.name, what))
        if self.s.reach:
            both = self.new("call i1 @rws.maybe()")
        self.out += [f"  br i1 {both}, label %rws.ok.{number}, label %rws.bad.{number}", f"rws.bad.{number}:",
                     f"  call void @rws.unproved.{number}()", "  unreachable", f"rws.ok.{number}:"]
        self.ends[self.block] = f"rws.ok.{number}"

    # -- pointers

    def where(self, operand):
        """What is known of the size of a pointer."""
        operand = operand.strip()
        if operand in self.size:
            return self.size[operand]
        if operand in ("null", "undef", "poison"):
            return "0", "0"
        if operand.startswith("@"):
            return "0", self.of_global(operand)
        if operand.startswith("getelementptr"):
            found = ADDRESS.match(operand)
            if found and found.group(2).startswith("@"):
                inside = f"ptrtoint (ptr {operand} to i64)"
                start = self.new(f"sub i64 {inside}, ptrtoint (ptr {found.group(2)} to i64)")
                return start, self.of_global(found.group(2))
        return "0", self.unknown()

    def of_global(self, symbol):
        kind = self.s.globals.get(symbol)
        return self.bytes_of(kind) if kind else self.unknown()

    def field_note(self, struct, index, kind, base):
        """(the notes of a field, its type)."""
        name, listed = self.s.types.of(struct)
        if index >= len(listed):
            return f"{name}.#{index}", (), None
        field, number = listed[index]
        return f"{name}.{field}", self.s.notes["field"].get(f"{name}.{field}", ()), number

    def expression(self, text, lookup, there=True):
        """A note's expression as a number of 64 bits. If the memory is there, it does not wrap."""
        text = re.sub(r"\(\s*(?:size_t|unsigned|int|u?int\d+_t)\s*\)", "", text.replace("->", "."))
        # C lets a parameter be called 'class', which Python's parser does not read as a name.
        text = re.sub(r"\b(" + "|".join(keyword.kwlist) + r")\b", r"\1__", text)
        text = re.sub(r"\b(0x[0-9a-fA-F]+|\d+)[uUlL]+\b", r"\1", text).replace("&&", " and ").replace("||", " or ")

        def plain(name):
            return name[:-2] if name.endswith("__") and keyword.iskeyword(name[:-2]) else name

        def go(node):
            if isinstance(node, ast.Constant):
                return str(node.value)
            if isinstance(node, ast.BinOp):
                op = {ast.Add: "add", ast.Sub: "sub", ast.Mult: "mul", ast.Div: "udiv", ast.LShift: "shl", ast.RShift: "lshr"}[type(node.op)]
                a, b = go(node.left), go(node.right)
                if a.isdigit() and b.isdigit():
                    return str({"add": int(a) + int(b), "sub": int(a) - int(b), "mul": int(a) * int(b), "udiv": int(a) // max(1, int(b)), "shl": int(a) << int(b), "lshr": int(a) >> int(b)}[op])
                # the memory is there, so how much it is does not wrap
                return self.new(f"{op}{' nuw' if there and op in ('add', 'mul', 'shl') else ''} i64 {a}, {b}")
            if isinstance(node, ast.Compare) and len(node.ops) == 1:
                test = {ast.LtE: "ule", ast.GtE: "uge", ast.Lt: "ult", ast.Gt: "ugt", ast.Eq: "eq", ast.NotEq: "ne"}[type(node.ops[0])]
                return self.new(f"icmp {test} i64 {go(node.left)}, {go(node.comparators[0])}")
            if isinstance(node, ast.BoolOp):
                result = go(node.values[0])
                for other in node.values[1:]:
                    result = self.new(f"{'and' if isinstance(node.op, ast.And) else 'or'} i1 {result}, {go(other)}")
                return result
            if isinstance(node, ast.Name):
                if node.id.startswith("rws_constant_"):
                    if self.s.globals.get("@" + node.id) != "i64":
                        raise ValueError(f"missing bounds constant {node.id}")
                    return self.new(f"load i64, ptr @{node.id}")
                return lookup([plain(node.id)])
            if isinstance(node, ast.Attribute):
                path = [plain(node.attr)]
                while isinstance(node.value, ast.Attribute):
                    node = node.value
                    path.insert(0, plain(node.attr))
                return lookup([plain(node.value.id), *path])
            raise SystemExit(f"cannot read the note '{text}'")

        return go(ast.parse(text.strip(), mode="eval").body)

    def read_field(self, base, struct, name):
        """A field of a struct as a number, for a note."""
        _, listed = self.s.types.of(struct)
        index = [n for n, _ in listed].index(name)
        if value := self.lengths.get((self.same(base), struct, index)):
            return value
        kind = members(self.s.bodies["%" + struct])[index]
        address = self.new(f"getelementptr {'%' + struct}, ptr {base}, i32 0, i32 {index}")
        value = self.new(f"load {kind}, ptr {address}")
        if kind == "ptr":
            return self.new(f"ptrtoint ptr {value} to i64")
        if kind == "i8" and "DW_ATE_boolean" in self.s.info.nodes.get(self.s.types.strip(listed[index][1]), ""):
            return self.wide("i1", self.new(f"trunc i8 {value} to i1"))
        return self.wide(kind, value, self.s.types.signed(listed[index][1]))

    def sized(self, register, notes, number, lookup):
        """(0, bytes) of a pointer that a note is about.

        Without one, it is to one of what its type says, unless that is bytes."""
        pointee = self.s.types.pointee(number) if number else None
        for note in notes:
            kind, _, text = note.partition(":")
            if kind == "until":
                end, start = lookup([text]), lookup([None])
                self.assume(self.new(f"icmp uge i64 {end}, {start}"))
                return "0", self.new(f"sub nuw i64 {end}, {start}")
            if kind == "has":
                width = pointee[0] if pointee else 1
                elements = self.at_most(self.expression(text, lookup), MOST // width)
                return "0", self.times(elements, width, "nuw ")
        if pointee and pointee[0] > 1:
            self.single[register] = pointee[0]
        return "0", self.unknown()

    def one(self, pointer, size):
        """Whether so many bytes are those of the one object that a pointer is to."""
        for _ in range(20):
            if pointer in self.single:
                return size.isdigit() and int(size) <= self.single[pointer]
            op, rest = self.defs.get(pointer, ("", ""))
            if op == "load" and self.kept(address := re.search(r", ptr (.+?)(?:, align.*)?$", rest).group(1)):
                given = set(self.stored[address])
                if len(given) == 1:
                    pointer = given.pop()
                    continue
            return False
        return False

    # -- the function

    def write(self):
        head = ATTACHED.sub("", self.head)
        groups = re.findall(r" #(\d+)", head)
        always = any(line.startswith(f"attributes #{g} = ") and "alwaysinline" in line for g in groups for line in self.s.lines)
        if not always and (self.name not in self.s.internal or self.s.function_notes(self.name)):
            # looked at by itself, and not in each place that calls it
            at = closing(head, re.search("(" + SYMBOL + r")\(", head).end() - 1) + 1
            head = head[:at] + re.sub(r"^((?: (?:local_)?unnamed_addr)?)", r"\1 noinline", head[at:])
        # a struct that it is given lies in nothing else that it writes to
        for register, (_, number) in self.parameter_names().items():
            pointee = self.s.types.pointee(number)
            if pointee and pointee[1]:
                head = re.sub(r"\bptr (?!noalias)((?:\w+(?:\(\d+\))? )*" + re.escape(register) + r")(?=[,)])", r"ptr noalias \1", head, count=1)
        self.out.append(head)
        self.block = ""
        first = True
        for self.index, line in enumerate(self.lines):
            if first and re.match(r"\s", line):
                first = False
                self.enter()
            self.instruction(line)
        text = "\n".join(self.out + ["}"])

        def came(found):
            part, value = int(found.group(1)), found.group(2)
            if value in self.size:
                return self.size[value][part]
            return "0" if part == 0 or value == "null" else "0"

        text = re.sub(r"<([01]) ([^>]+)>", came, text)
        for block, end in self.ends.items():
            # a way out of a block that was cut is from its last part
            old = f"%{block}" if block else f"%{len(self.params) if self.numbered() else ''}"
            # what comes in can be the size of an array, which has brackets too
            text = re.sub(r"(\[ (?:[^\[\]]|\[[^\[\]]*\])+, )" + re.escape(old) + r" \]", lambda m: f"{m.group(1)}%{end} ]", text)
        self.s.out.append(text)

    def numbered(self):
        return all(re.fullmatch(r".*%\d+", p) for p in self.params) if self.params else True

    def enter(self):
        # an array or a struct that is handed over in memory has no place of its own in the C
        names = self.parameter_names()
        function = self.s.function_notes(self.name)
        for parameter, field in self.initializers(function):
            register, number = next(((r, t) for r, (n, t) in names.items() if n == parameter), (None, None))
            struct = self.s.info.pointee(number) if number else None
            notes = self.s.notes["field"].get(f"{struct}.{field}", ())
            if "fixed" not in notes or self.s.types.constant(number) or f"steady:{parameter}" in function:
                raise SystemExit(f"{self.file}: {self.name}(): cannot initialize {parameter}->{field}")
            self.initializes.add((register, field))
        for register, (name, number) in names.items():
            if f"steady:{name}" in function:
                kind, copy = "%" + self.s.types.struct(number), beside(register, "steady")
                self.out.append(f"  {copy} = alloca {kind}")
                self.copy(kind, register, copy)
                self.steady[register] = copy
        self.entry_lengths()
        for variable, kind in self.each.items():
            slot = beside(variable, "each")
            if self.defs[variable][1].strip().startswith("[") and kind:
                self.elements[variable] = kind, slot, True
            elif not self.kept(variable) or len(self.stored[variable]) != 1:
                raise SystemExit(f"{self.file}: {self.name}(): expected a local array or pointer set once")
            self.out.append(f"  {slot} = alloca i64")
            self.out.append(f"  store i64 0, ptr {slot}")
        for param, text in self.below(self.name):
            r, number = next((r, ty) for r, (n, ty) in names.items() if n == param)
            kind = self.element_type(self.s.types.pointee(number)[0])
            if r in self.elements:
                raise SystemExit(f"duplicate element bound on {param}")
            self.elements[r] = kind, self.expression(text, lambda path: self.parameter(path, names), False), False
        for i, parameter in enumerate(self.params):
            if not parameter.startswith("ptr"):
                continue
            register = self.arguments[i]
            name, number = names.get(register, (None, None))
            by = re.search(r"\b(?:sret|byval)\((.+?)\)(?: |$)", parameter)
            notes = ["has:" + text for n, text in self.takes(self.name) if n == name]
            if by:
                self.size[register] = "0", self.bytes_of(by.group(1))
            elif register in self.indirect:
                self.size[register] = "0", self.indirect[register]
            elif notes:
                self.size[register] = self.sized(register, notes, number, lambda path: self.parameter(path, names))
            elif self.name in self.s.internal:
                self.sized(register, (), number, None)
                self.size[register] = tuple(self.new(f"load i64, ptr @{self.hand(self.name, i, part)}") for part in "on")
            else:
                self.size[register] = self.sized(register, (), number, None)
        for note in sorted(function):
            if note.startswith("preserves:"):
                text = note.partition(":")[2]
                self.incoming[text] = None if self.field_untouched(text, names) else self.expression(text, lambda path: self.parameter(path, names), False)
            if note.startswith("requires:"):
                self.assume(self.expression(note[9:], lambda path: self.parameter(path, names)))
        self.accessed = set()

    def copy(self, kind, source, to):
        """Copy a struct by its fields: clang does not look into one with padding that is copied whole."""
        body = self.s.bodies.get(kind, "")
        if not body.startswith(("{", "<{")):
            self.out.append(f"  store {kind} {self.new(f'load {kind}, ptr {source}')}, ptr {to}")
            return
        for i, member in enumerate(members(body)):
            self.copy(member, *(self.new(f"getelementptr {kind}, ptr {p}, i32 0, i32 {i}") for p in (source, to)))

    @staticmethod
    def initializers(notes):
        """The parameters and fixed fields that a function may initialize."""
        for note in notes:
            if note.startswith("initializes:"):
                yield note.partition(":")[2].split(".")

    def takes(self, name):
        """(parameter, number) of what the notes on a function say of what it is given."""
        found = [n.partition(":")[2].partition("=") for n in sorted(self.s.function_notes(name)) if n.startswith("takes:")]
        return [(n.strip(), text) for n, _, text in found]

    def given(self, name, arguments):
        """What looks up a parameter of a function in the arguments of a call."""
        listed, _ = self.s.signature(name)
        if listed is None:
            raise SystemExit(f"{self.file}:{self.line}: the parameters of {name}() are not known, which has a note")

        def lookup(path):
            index = [n for n, _ in listed].index(path[0]) + (len(arguments) - len(listed))
            arg = arguments[index]
            kind, value = arg.split(" ")[0], argument_value(arg)
            if len(path) == 1:
                return self.wide(kind, value, self.s.types.signed(listed[index - len(arguments) + len(listed)][1]))
            return self.read_field(value, self.s.types.struct(listed[index - len(arguments) + len(listed)][1]), path[-1])

        return lookup, listed

    def parameter_names(self):
        """Register of a parameter -> (its name, its type)."""
        result, kept, extended = {}, {}, {}
        for line in self.lines:
            # Clang spills an i1 parameter to an i8 local.
            found = re.match(r"\s+(" + LOCAL + r") = zext i1 (" + LOCAL + r") to i8\b", line)
            if found:
                extended[found.group(1)] = found.group(2)
            found = re.match(r"\s+store \S+ (" + LOCAL + r"), ptr (" + LOCAL + ")", line)
            if found:
                value = extended.get(found.group(1), found.group(1))
                if value in self.arguments.values():
                    kept.setdefault(found.group(2), value)
            found = re.search(r"#dbg_declare\(ptr (" + LOCAL + r"), (!\d+)", line)
            if found and self.s.info.number(found.group(2), "arg"):
                variable = self.s.info
                register = kept.get(found.group(1), found.group(1))
                number = variable.ref(found.group(2), "type")
                result[register] = variable.text(found.group(2), "name"), number
                if "!DIExpression(DW_OP_deref)" in line:
                    obj = self.s.types.strip(number)
                    if variable.nodes.get(obj, "").startswith("!DICompositeType(tag: DW_TAG_structure_type,"):
                        self.indirect[register] = str(variable.number(obj, "size") // 8)
        return result

    def parameter(self, path, names):
        register, number = next((r, n) for r, (name, n) in names.items() if name == path[0])
        kind = next(p for p in self.params if p.split(" ")[-1] == register).split(" ")[0]
        if len(path) == 1:
            return self.wide(kind, register, self.s.types.signed(number))
        struct = self.s.types.struct(number)
        for step in path[1:-1]:
            raise SystemExit(f"{self.name}: a note goes through more than one struct")
        return self.read_field(register, struct, path[-1])

    def hand(self, function, index, part):
        name = f"rws.hand.{function}.{index}.{part}"
        self.s.passed.add(name)
        return name

    def instruction(self, line):
        if line.lstrip().startswith("#dbg") or not line.strip():
            return
        label = re.match(r'([-\w.$"]+):', line)
        if label:
            self.block = label.group(1)
            self.out.append(line)
            return
        found = re.search(r"!dbg (!\d+)", line)
        at = found.group(1) if found else None
        while at and self.s.info.ref(at, "inlinedAt"):
            at = self.s.info.ref(at, "inlinedAt")
        self.line = self.s.info.number(at, "line") if at else 0
        line = ATTACHED.sub("", line)
        parts = re.match(r"\s+(?:(" + LOCAL + r") = )?(\w+) ?(.*)", line)
        if not parts:
            self.out.append(line)
            return
        result, op, rest = parts.groups()
        if self.elements:
            self.sees_to(result, op, rest)
        handler = getattr(self, "on_" + op, None)
        if handler:
            try:
                handler(line, result, rest)
            except (AttributeError, IndexError, KeyError) as problem:
                raise SystemExit(f"{self.file}:{self.line}: {self.name}(): cannot read '{line.strip()[:200]}': {problem!r}")
        else:
            self.out.append(line)

    @staticmethod
    def integer_element(kind):
        matched = re.fullmatch(r"(?:\[\d+ x )*(i(?:8|16|32|64))\]*", kind)
        return matched and matched.group(1)

    @staticmethod
    def element_type(width):
        if width not in (1, 2, 4, 8):
            raise SystemExit("unsupported integer element width")
        return f"i{8 * width}"

    def local_array(self, register):
        op, rest = self.defs[register]
        if op == "load" and (var := self.variable(register)):
            return var
        if op == "getelementptr":
            _, base, steps = ADDRESS.match(op + rest).groups()
            if all(s.split(" ")[-1] == "0" for s in steps.split(", ")[1:]):
                source, ty = self.defs.get(base, ("", ""))
                if source == "alloca" and ty.strip().startswith("["):
                    return base
        raise SystemExit("expected a local array or pointer in RWS_EACH_BELOW()")

    def below(self, name):
        return [n[6:].split("=", 1) for n in sorted(self.s.function_notes(name)) if n.startswith("below:")]

    def id_span(self, text):
        def constant(path):
            raise SystemExit("expected a constant ID span")
        span = self.expression(text, constant, False)
        if not span.isdigit() or not 0 < int(span) < 1 << 32:
            raise SystemExit("expected a positive constant ID span")
        return span

    def change_base(self, obj, struct, array, text, value):
        """A decrease needs an immediately preceding clear of the entire ID array."""
        base, span = text.split("=")
        self.id_span(span)
        _, fields = self.s.types.of(struct)
        names = [n for n, _ in fields]
        index = names.index(array)
        types = members(self.s.bodies["%" + struct])
        size = re.fullmatch(r"\[([1-9]\d*) x i32\]", types[index])
        if not size or types[names.index(base)] != "i32" or self.s.types.signed(dict(fields)[base]):
            raise SystemExit("expected a uint32_t base and inline array of uint32_t IDs")
        old = self.read_field(obj, struct, base)
        ok = self.new(f"icmp uge i64 {self.wide('i32', value)}, {old}")
        for line in reversed(self.lines[:self.index]):
            if re.match(r"\s+(?:" + LOCAL + r" = )?(?:load |getelementptr |call .*@llvm\.ptr\.annotation\.)", line):
                continue
            clear = re.match(r"\s+call void @llvm\.memset\.p0\.i64\(ptr [^%@,()]*(" + LOCAL + r"), i8 0, i64 (\d+),", line)
            if clear and int(clear[2]) == 4 * int(size[1]):
                addr = self.new(f"getelementptr %{struct}, ptr {obj}, i32 0, i32 {index}")
                cleared = self.new(f"icmp eq ptr {addr}, {clear[1]}")
                ok = self.new(f"select i1 {cleared}, i1 true, i1 {ok}")
            break
        self.claim(ok, f"lowers {base} past an ID in {array}, and so reaches", self.line)

    def element_limit(self, address, kind):
        element, bound, local = self.elements.get(address, (None, None, False))
        if element == kind and bound is not None:
            if isinstance(bound, tuple):
                ptr, span = bound
                base = self.wide("i32", self.new(f"load i32, ptr {ptr}"))
                return self.plus(base, span), False
            return (self.new(f"load i64, ptr {bound}") if local else bound), local

    def escape_element(self):
        self.claim("false", "uses what has a note on each element other than by element, and so reaches", self.line)

    def sees_to(self, result, op, rest):
        """Follow integer array addresses through subscripts and single-assignment pointer slots."""
        if op == "icmp" or op == "call" and " asm " not in rest:
            return
        for register in re.findall(LOCAL, rest):
            if register not in self.elements:
                continue
            entry = self.elements[register]
            kind, bound, local = entry
            if op == "phi" and rest.startswith("ptr "):
                incoming = re.findall(r"\[ (.+?), %", rest)
                if isinstance(bound, tuple) or (not local and bound and bound.startswith("%")) or any(self.elements.get(r) != entry for r in incoming if r != "null"):
                    entry = kind, None, False
                self.elements[result] = entry
                break
            if op == "getelementptr":
                ty, base, _ = ADDRESS.match("getelementptr " + rest).groups()
                if register == base and self.integer_element(ty) == kind:
                    self.elements[result] = entry
                    continue
            if op == "load" and rest.startswith(f"{kind}, ptr {register},"):
                continue
            if op == "store":
                ty, value, to = re.match(r"(?:volatile |atomic )*([\[{<].*?[\]}>]|\S+) (.+), ptr (.+?)(?:, align.*)?$", rest).groups()
                if ty == kind and to == register:
                    continue
                if (ty == "ptr" and value == register and self.kept(to) and self.defs[to][0] == "alloca"
                        and to not in self.each and len(self.stored[to]) == 1):
                    continue
            self.escape_element()

    def check_container(self, address):
        dest = self.same(address)
        for base, struct in self.structs_here():
            if base == dest:
                tag, fields = self.s.types.of(struct)
                if any(note.startswith(("elements:", "ids:")) for key, _ in fields for note in self.s.notes["field"].get(f"{tag}.{key}", ())):
                    self.escape_element()

    def pass_elements(self, name, arguments, pointers):
        if name == "rws_each_below" or (name or "").startswith(("llvm.lifetime.", "llvm.ptr.annotation.")):
            return
        checked = set()
        for param, text in self.below(name):
            lookup, listed = self.given(name, arguments)
            pos = [n for n, _ in listed].index(param)
            i = pos + len(arguments) - len(listed)
            number = listed[pos][1]
            kind = self.element_type(self.s.types.pointee(number)[0])
            ptr = argument_value(arguments[i])
            checked.add(i)
            if ptr == "null":
                continue
            ok = "false"
            if limit := self.element_limit(ptr, kind):
                actual, local = limit
                expected = self.expression(text, lookup, False)
                cmp = "ule" if self.s.types.constant(number) else "eq"
                ok = self.new(f"icmp {cmp} i64 {actual}, {expected}")
                if local:
                    active = self.new(f"icmp ne i64 {actual}, 0")
                    ok = self.new(f"and i1 {active}, {ok}")
            self.claim(ok, f"gives {name}() an unproved element bound for '{param}', and so reaches", self.line)
        for i, ptr in pointers:
            if i in checked or ptr not in self.elements:
                continue
            _, bound, local = self.elements[ptr]
            if (name or "").startswith("llvm.memset.") and i == 0 and arguments[1].split()[-1] == "0" and bound is not None:
                if not local and not isinstance(bound, tuple):
                    ok = self.new(f"icmp ne i64 {bound}, 0")
                    self.claim(ok, "clears an array with a zero element bound, and so reaches", self.line)
                continue
            params, result = self.s.signature(name)
            if (params and len(params) == len(arguments) and self.s.types.constant(params[i][1])
                    and not self.s.types.pointee(result)):
                continue
            self.escape_element()

    def vector_type(self, value):
        """Both alternatives must be ordinary vector types."""
        ordinary = {"10", "13", "14", "15", "16", "19", "20", "24"}
        if value in ordinary:
            return True
        op, rest = self.defs.get(value, ("", ""))
        choice = op == "select" and re.fullmatch(r" i1 " + LOCAL + r", i32 (\d+), i32 (\d+)", rest)
        return choice and set(choice.groups()) <= ordinary

    def on_alloca(self, line, result, rest):
        self.out.append(line)
        kind = re.match(r"([\[{<].*?[\]}>](?=,|$)|[^,]+)", rest).group(1)
        self.size[result] = "0", self.bytes_of(kind)
        if kind == "ptr" and result not in self.escapes:
            for part in "on":
                self.out.append(f"  {beside(result, part)} = alloca i64")
        if result in self.arrays:
            for part in "on":
                self.out.append(f"  {beside(result, part)} = alloca {kind.replace('ptr', 'i64')}")

    def kept(self, address):
        """Whether the size of what a local variable points to is kept along with it."""
        op, rest = self.defs.get(address, ("", ""))
        return op == "alloca" and rest.strip().startswith("ptr") and address not in self.escapes or self.root(address) in self.arrays

    def keeps(self, address, part):
        """Where that is kept."""
        array = self.root(address)
        if array not in self.arrays:
            return beside(address, part)
        return self.new(f"getelementptr i8, ptr {beside(array, part)}, i64 {self.where(address)[0]}")

    def reach(self, address, kind, what):
        """A test before a read or a write of a type."""
        if self.root(address) == address or address.startswith("@"):
            return
        if not self.block and (place := self.field_of(address)):
            self.accessed.add(self.same(place[0]))
        size = self.bytes_of(kind)
        if not self.one(address, size):
            self.test(self.where(address), size, what, self.line)

    def on_load(self, line, result, rest):
        kind, address = re.match(r"(?:volatile |atomic )*([\[{<].*?[\]}>]|\S+), ptr (.+?)(?:, align.*)?$", rest).groups()
        self.reach(address, kind, "reads")
        self.out.append(line)
        if kind != "ptr":
            if rest.startswith("i64, ") and (place := self.field_of(address)):
                base, struct, i = place
                if before := self.lengths.get((self.same(base), struct, i)):
                    self.out[-1] = f"  {result} = add i64 {before}, 0"
            self.limits(result, kind, address)
            if limit := self.element_limit(address, kind):
                most, local = limit
                under = self.new(f"icmp ult i64 {self.wide(kind, result)}, {most}")
                if local:
                    unset = self.new(f"icmp eq i64 {most}, 0")
                    under = self.new(f"select i1 {unset}, i1 true, i1 {under}")
                self.assume(under)
            return
        if address in self.each:
            self.elements[result] = self.each[address], beside(address, "each"), True
        elif self.elements and self.kept(address) and len(self.stored[address]) == 1:
            if self.stored[address][0] in self.elements:
                self.elements[result] = self.elements[self.stored[address][0]]
        if self.kept(address):
            self.size[result] = tuple(self.new(f"load i64, ptr {self.keeps(address, part)}") for part in "on")
            return
        for operand in (address, self.defs.get(address, ("", ""))[1]):
            index = re.search(r"@rws_r, i32 0, i32 (\d+)", operand)
            offset = re.search(r"i8, ptr @rws_r, i64 (\d+)\)?$", operand)
            field = None
            if index:
                fields = self.s.types.of("struct.rws_runtime")[1]
                if int(index[1]) < len(fields):
                    field = fields[int(index[1])][0]
            elif offset:
                field = self.s.runtime_offsets.get(int(offset[1]))
            if field:
                self.names[result] = field.removeprefix("r_")
                return
        self.size[result] = self.from_field(result, address) or ("0", self.unknown())

    def field_of(self, address):
        """The struct and field that an address is of: (base, struct, index)."""
        while True:
            op, rest = self.defs.get(address, ("", ""))
            if op == "call" and "@llvm.ptr.annotation" in rest:
                # A field of a global is annotated by a constant address.
                found = re.search(r"\(ptr (" + LOCAL + ")", rest)
                if not found:
                    return None
                address = found.group(1)
                continue
            found = re.match(r" inbounds (?:nuw )?%([-\w.\"]+), ptr (" + LOCAL + r"), i32 0, i32 (\d+)", rest) if op == "getelementptr" else None
            return found and (found.group(2), found.group(1), int(found.group(3)))
        return None

    def from_field(self, result, address):
        place = self.field_of(address)
        if not place:
            return None
        base, struct, index = place
        name, notes, number = self.field_note(struct, index, None, base)
        return self.sized(result, notes, number, lambda path: self.read_field(base, struct, path[0] or name.split(".")[1])) if number else None

    def limits(self, result, kind, address):
        """Relations and upper bounds that hold when loading a field."""
        place = self.field_of(address) if re.fullmatch(r"i\d+", kind) else None
        if place:
            base, struct, index = place
            name, notes, _ = self.field_note(struct, index, None, base)
            if not any(note.startswith(("most:", "where:")) for note in notes):
                return
            todo, seen = [(name, self.wide(kind, result))], set()
            while todo:
                field, value = todo.pop()
                if field in seen:
                    continue
                seen.add(field)
                for note in sorted(self.s.notes["field"].get(field, ())):
                    if note.startswith("where:"):
                        read = lambda path: value if path[0] == field.split(".")[-1] else self.read_field(base, struct, path[0])
                        self.assume(self.expression(note[6:], read, False))
                    if note.startswith("most:"):
                        most = self.expression(note[5:], lambda path: self.read_field(base, struct, path[0]))
                        self.assume(self.new(f"icmp ule i64 {value}, {most}"))
                        todo.append((name.split(".")[0] + "." + note[5:], most))

    def on_store(self, line, result, rest):
        kind, value, address = re.match(r"(?:volatile |atomic )*([\[{<].*?[\]}>]|\S+) (.+), ptr (.+?)(?:, align.*)?$", rest).groups()
        self.reach(address, kind, "writes")
        if address in self.elements and self.elements[address][1] is None:
            self.escape_element()
        elif limit := self.element_limit(address, kind):
            most, _ = limit
            self.claim(self.new(f"icmp ult i64 {self.wide(kind, value)}, {most}"), "sets an element to more than the note on each says, and so reaches", self.line)
        place = self.field_of(address)
        if place:
            self.set_field(kind, value, *place)
        self.out.append(line)
        if value in self.steady:
            self.out[-1] = self.out[-1].replace(f"ptr {value}, ptr", f"ptr {self.steady[value]}, ptr", 1)
        if kind == "ptr" and self.kept(address):
            for part, number in zip("on", self.where(value)):
                self.out.append(f"  store i64 {number}, ptr {self.keeps(address, part)}")

    def next_store(self, base, struct, field, tag=False):
        """A pointer's count comes next. A tag can follow other stores in the same initializer."""
        _, listed = self.s.types.of(struct)
        for i in range(self.index + 1, len(self.lines)):
            line = self.lines[i]
            if re.match(r"\s+" + LOCAL + " = getelementptr ", line):
                continue
            if tag and "@llvm.ptr.annotation" in line:
                continue
            load = re.match(r"\s+" + LOCAL + r" = load .*, ptr (" + LOCAL + ")", line)
            if load and self.defs.get(load[1], ("",))[0] == "alloca":
                continue
            store = re.match(r"\s+store .*, ptr (" + LOCAL + ")", line)
            place = store and self.field_of(store[1])
            if not place or place[1] != struct or place[2] >= len(listed):
                break
            if self.same(place[0]) != self.same(base):
                break
            if listed[place[2]][0] == field:
                return i
            if not tag:
                break
        return None

    def check_pointer(self, field, value, n, number):
        width = self.s.types.pointee(number)[0]
        null = self.new(f"icmp eq ptr {value}, null")
        self.test(self.where(value), self.new(f"select i1 {null}, i64 0, i64 {n}"), f"sets {field} to less than its note says, or", self.line, width=width)

    def set_field(self, kind, value, base, struct, index):
        """That what the notes on the fields of a struct say still holds, once one is set."""
        name, listed = self.s.types.of(struct)
        if index >= len(listed):
            return
        field = listed[index][0]
        read = lambda path: self.read_field(base, struct, path[0])
        for note in sorted(self.s.notes["field"].get(f"{name}.{field}", ())):
            what, _, text = note.partition(":")
            if what == "fixed" and self.root(base) is None and self.same(base) != self.return_storage:
                allowed = (self.same(base), field) in self.initializes
                unset = self.new(f"icmp eq i64 {read([field])}, 0") if allowed else "false"
                self.claim(unset, f"changes {field}, which is fixed, and so reaches", self.line)
            if what == "most":
                most = self.expression(text, read)
                self.claim(self.new(f"icmp ule i64 {self.wide(kind, value)}, {most}"), f"sets {field} to more than its note says, and so reaches", self.line)
            elif what == "has" and value != "null":
                at = self.next_store(base, struct, text)
                if at is not None:
                    self.paired = (at, field, value)
                else:
                    self.check_pointer(field, value, self.expression(text, read), listed[index][1])
            elif what == "until":
                self.started[self.same(base), struct, text] = self.where(value), value
                if not self.later(base, struct, text):
                    self.test(self.where(value), "0", f"moves {field} past its end, to", self.line)
        for other, _ in listed:
            for note in sorted(self.s.notes["field"].get(f"{name}.{other}", ())):
                what, _, text = note.partition(":")
                if what == "ids" and text.startswith(field + "="):
                    self.change_base(base, struct, other, text, value)
                if what == "where" and (other == field or (re.search(rf"\b{field}\b", text) and self.next_store(base, struct, other, tag=True) is None)):
                    ok = self.expression(text, lambda path: self.wide(kind, value) if path[0] == field else read(path), False)
                    self.claim(ok, f"sets {field} contrary to the note on {other}, and so reaches", self.line)
                if what == "has" and text == field and self.paired and self.paired[:2] == (self.index, other):
                    self.check_pointer(other, self.paired[2], self.wide(kind, value), dict(listed)[other])
                    self.paired = None
                elif what == "has" and re.search(rf"\b{field}\b", text) and not self.later(base, struct, other):
                    old, each = self.expression(text, read), self.s.types.pointee(dict(listed)[other])[0]
                    new = self.expression(text, lambda path: self.wide(kind, value) if path[0] == field else read(path))
                    empty = self.new(f"icmp eq i64 {read([other])}, 0")
                    self.claim(self.new(f"select i1 {empty}, i1 true, i1 {self.new(f'icmp ule i64 {new}, {old}')}"), f"says that {other} has more than it had, and so reaches", self.line)
                if what == "most" and other != field and re.search(rf"\b{field}\b", text) and not self.later(base, struct, other):
                    new = self.expression(text, lambda path: self.wide(kind, value) if path[0] == field else read(path))
                    self.claim(self.new(f"icmp ule i64 {read([other])}, {new}"), f"sets {field} so that {other} is more than its note says, and so reaches", self.line)
                if what == "until" and text == field:
                    begun = self.started.get((self.same(base), struct, field))
                    start = self.new(f"ptrtoint ptr {begun[1]} to i64") if begun else read([other])
                    at = begun[0] if begun else ("0", self.new(f"sub nuw i64 {read([field])}, {start}"))
                    self.test(at, self.new(f"sub i64 {self.new(f'ptrtoint ptr {value} to i64')}, {start}"), f"moves the end of {other} to", self.line)

    def same(self, register):
        """The one register for a pointer that is read from a local variable each time that it is used."""
        for _ in range(20):
            op, rest = self.defs.get(register, ("", ""))
            address = re.search(r", ptr (.+?)(?:, align.*)?$", rest).group(1) if op == "load" else None
            if address is None or not self.kept(address) or len(self.stored[address]) != 1:
                break
            register = self.stored[address][0]
        return register

    def may_be(self, pointer):
        """Every object a pointer may be to, where a local pointer was set more than once or the value comes through a join."""
        found, seen, todo = [], set(), [pointer]
        while todo:
            register = self.same(todo.pop())
            if len(seen) > 64 or register in seen:
                continue
            seen.add(register)
            found.append(register)
            op, rest = self.defs.get(register, ("", ""))
            if op == "load":
                address = re.search(r", ptr (.+?)(?:, align.*)?$", rest).group(1)
                todo.extend(self.stored.get(address, ()))
            elif op in ("phi", "select"):
                todo.extend(v for v in re.findall(LOCAL, rest) if v in self.defs or v in self.arguments.values())
        return found

    def later(self, base, struct, field):
        """Whether this field of the same object is set further down in the same block."""
        base = self.same(base)
        _, listed = self.s.types.of(struct)
        for line in self.lines[self.index + 1:]:
            if re.match(r'([-\w.$"]+):', line):
                break
            found = re.match(r"\s+store .*, ptr (" + LOCAL + ")", line)
            if found:
                place = self.field_of(found.group(1))
                if place and place[1] == struct and self.same(place[0]) == base:
                    if place[2] < len(listed) and listed[place[2]][0] == field:
                        return True
        return False

    def on_getelementptr(self, line, result, rest):
        self.out.append(line)
        kind, base, indices = ADDRESS.match("getelementptr " + rest).groups()
        if kind.startswith(("{", "<{")):
            self.check_container(base)
        indices = [tuple(i.split(" ")) for i in re.findall(r"i\d+ [-%\w.]+", indices)]
        offset, extent = self.where(base)
        first = self.wide(*indices[0], True)
        if first != "0":
            size = self.bytes_of(kind)
            offset = self.plus(offset, self.times(first, int(size)) if size.isdigit() else self.new(f"mul i64 {first}, {size}"))
        for step in indices[1:]:
            if kind.startswith("["):
                kind = re.match(r"\[\d+ x (.*)\]$", kind).group(1)
                size = self.bytes_of(kind)
                number = self.wide(*step, True)
                offset = self.plus(offset, self.times(number, int(size)) if size.isdigit() else self.new(f"mul i64 {number}, {size}"))
                continue
            # A field is an object of its own. What it is in has to be there:
            # a pointer to a struct is to one, unless it was moved.
            if self.moved(base):
                self.test((offset, extent), self.bytes_of(kind), "takes a field of", self.line)
            body = self.s.bodies.get(kind, kind)
            kind = members(body)[int(step[1])]
            offset, extent = "0", self.bytes_of(kind)
        if kind.startswith("[") and (place := self.field_of(result)):
            def constant(path):
                raise SystemExit("the bound on an array field must be constant")

            obj, struct, index = place
            field, notes, _ = self.field_note(struct, index, kind, obj)
            for note in sorted(notes):
                if note.startswith("ids:"):
                    key, text = note[4:].split("=")
                    span = self.id_span(text)
                    _, fields = self.s.types.of(struct)
                    i = [n for n, _ in fields].index(key)
                    if (members(self.s.bodies["%" + struct])[i] != "i32" or self.s.types.signed(fields[i][1])
                            or not re.fullmatch(r"\[[1-9]\d* x i32\]", kind) or result in self.elements):
                        raise SystemExit("expected a uint32_t base and inline array of uint32_t IDs")
                    ptr = self.new(f"getelementptr %{struct}, ptr {obj}, i32 0, i32 {i}")
                    self.elements[result] = "i32", (ptr, span), False
                if note.startswith("elements:"):
                    ty = self.integer_element(kind)
                    if not ty or result in self.elements:
                        raise SystemExit(f"expected a single bound on an inline integer array {field}")
                    bound = self.expression(note[9:], constant, False)
                    if not bound.isdigit() or not 0 < int(bound) < 1 << 64:
                        raise SystemExit(f"expected a positive constant element bound on {field}")
                    self.elements[result] = ty, bound, False
        self.size[result] = offset, extent

    def on_phi(self, line, result, rest):
        self.out.append(line)
        if not rest.startswith("ptr"):
            return
        edges = re.findall(r"\[ (.+?), (%[-\w.\"]+) \]", rest)
        for part, name in enumerate(("phi.o", "phi.n")):
            # what comes in can be further on, so it is filled in at the end
            values = [f"[ <{part} {value}>, {block} ]" for value, block in edges]
            self.out.append(f"  {beside(result, name)} = phi i64 {', '.join(values)}")
        self.size[result] = beside(result, "phi.o"), beside(result, "phi.n")

    def on_select(self, line, result, rest):
        self.out.append(line)
        found = re.match(r"(i1 \S+), ptr (.+), ptr (.+)$", rest)
        if found:
            one, other = self.where(found.group(2)), self.where(found.group(3))
            self.size[result] = tuple(self.new(f"select {found.group(1)}, i64 {a}, i64 {b}") for a, b in zip(one, other))

    def table_bound(self, ptr, text):
        """Check every constant row and the index before using the relation at that index."""
        op, rest = self.defs.get(ptr, ("", ""))
        found = re.fullmatch(r" inbounds (?:nuw )?\[(\d+) x %(struct\.[-\w.]+)\], ptr (@[-\w.]+), i64 0, i64 (%[-\w.]+)", rest)
        if op != "getelementptr" or not found:
            raise ValueError("expected an indexed struct table")
        n, struct, table, index = found.groups()
        if not any(line.startswith(f"{table} = ") and f" constant [{n} x " in line for line in self.s.lines):
            raise ValueError("expected a constant table")

        def relation(base):
            return self.expression(self.s.strings[text], lambda path: self.read_field(base, struct, path[0]), False)

        inside = self.new(f"icmp ult i64 {index}, {n}")
        self.claim(inside, "indexes past the end of a table, and so reaches", self.line)
        self.s.tables.add(table)
        valid = "true"
        for i in range(int(n)):
            row = self.new(f"getelementptr %{struct}, ptr @rws.rows.{bare(table)}, i64 {i}")
            valid = self.new(f"and i1 {valid}, {relation(row)}")
        self.claim(valid, "says what may not hold for every table entry, and so reaches", self.line)
        if not self.s.reach:
            self.assume(relation(ptr))

    def on_call(self, line, result, rest):
        at = re.search("(" + SYMBOL + "|" + LOCAL + r")\(", rest)
        if not at or " asm " in rest[: at.start()]:
            self.out.append(line)
            return
        target = at.group(1)
        arguments = split_arguments(rest[at.end():closing(rest, at.end() - 1)])
        name = bare(target) if target.startswith("@") else self.names.get(target)
        pointers = [(i, argument_value(a)) for i, a in enumerate(arguments) if a.startswith("ptr")]
        if (name or "").startswith("llvm.mem") and pointers and not (name.startswith("llvm.memset.") and arguments[1].split()[-1] == "0"):
            # Whole-object writes bypass the annotated field address.
            self.check_container(pointers[0][1])
        if self.elements or self.below(name):
            self.pass_elements(name, arguments, pointers)
        if name and name.startswith("llvm.ptr.annotation"):
            if pointers[0][1] in self.elements:
                self.elements[result] = self.elements[pointers[0][1]]
            self.out.append(f"  {result} = getelementptr i8, ptr {pointers[0][1]}, i64 0")
            self.size[result] = self.where(pointers[0][1])
            return
        if name and name.startswith(("llvm.var.annotation", "llvm.lifetime.")):
            return
        if name and name.startswith("llvm."):
            if name.startswith(("llvm.memcpy", "llvm.memmove", "llvm.memset")):
                size = arguments[2].split(" ")[-1]
                for i, pointer in pointers:
                    if size != "0" and not self.one(pointer, size):
                        self.test(self.where(pointer), size, "writes" if i == 0 else "reads", self.line)
                    if i == 0 and pointer in self.arrays:
                        self.out += [line.replace(f"{pointer},", f"{beside(pointer, part)},", 1) for part in "on"]
            self.out.append(line)
            return
        if name == "rws_table_bound":
            return self.table_bound(pointers[0][1], pointers[1][1])
        if name == "rws_room":
            offset, extent = self.where(pointers[0][1])
            self.out.append(f"  {result} = sub i64 {extent}, {offset}")
            self.rooms.append((self.block, self.new(f"icmp ule i64 {offset}, {extent}")))
            return
        if name in ("rws_bound", "rws_trusted_bound"):
            # that so much is left somewhere also says that it is not past the end
            so, rooms, self.rooms = arguments[0].split(" ")[-1], self.rooms, []
            for block, inside in rooms:
                if block != self.block:
                    raise ValueError(f"{self.file}:{self.line}: RWS_ROOM() with && or ||, which takes a note of its own")
                so = self.new(f"and i1 {so}, {inside}")
            if name == "rws_trusted_bound":
                self.assume(so)
                return
            self.claim(so, "says what may not be so, and so reaches", self.line)
            return
        if name == "rws_each_below":
            # what was written before was below what it said then
            kept, most = beside(self.local_array(pointers[0][1]), "each"), arguments[1].split(" ")[-1]
            before = self.new(f"load i64, ptr {kept}")
            self.claim(self.new(f"icmp uge i64 {most}, {before}"), "says less of each element than it did, and so reaches", self.line)
            self.out.append(f"  store i64 {most}, ptr {kept}")
            return
        if name in self.s.internal:
            for i, pointer in pointers:
                for part, number in zip("on", self.where(pointer)):
                    self.out.append(f"  store i64 {number}, ptr @{self.hand(name, i, part)}")
        notes = sorted(self.s.function_notes(name))
        initialized = set()
        incoming = {}
        if notes:
            lookup, listed = self.given(name, arguments)
            names = [n for n, _ in listed]
            for parameter, field in self.initializers(notes):
                index = names.index(parameter) + len(arguments) - len(names)
                base = self.same(dict(pointers)[index])
                initialized.add((base, field))
                # Callers rely on us to preserve fixed fields of our parameters.
                if base != self.return_storage and base in self.arguments.values() and (base, field) not in self.initializes:
                    self.claim("false", f"lets {name}() change {field}, which is fixed, and so reaches", self.line)
            for note in notes:
                if note.startswith("preserves:"):
                    text = note.partition(":")[2]
                    incoming[text] = self.expression(text, lookup, False)
                if note.startswith("requires:"):
                    self.claim(self.expression(note[9:], lookup, False), f"calls {name}() where what it requires is not so, and so reaches", self.line)
            for parameter, text in self.takes(name):
                position = names.index(parameter)
                index = position + len(arguments) - len(names)
                pointee = self.s.types.pointee(listed[position][1])
                width = pointee[0] if pointee else 1
                size = self.expression(text, lookup, False)
                pointer = argument_value(arguments[index])
                if size != "0" and pointer != "null" and not (size == "1" and self.one(pointer, str(width))):
                    null = self.new(f"icmp eq ptr {pointer}, null")
                    self.test(self.where(pointer), size, f"gives {name}() less than it takes of '{parameter}', or", self.line, null, width)
        if name in LENGTHS and result:
            # the same object has the same length each time
            length = self.at_most(self.new(f"call i64 @rws.xlength({arguments[0]})"), 1 << 52)
            kind = re.findall(r"\b(i32|i64)\b", rest[: at.start()])[-1]
            self.out.append(f"  {result} = " + (f"add i64 {length}, 0" if kind == "i64" else f"trunc i64 {length} to i32"))
            return
        read = self.only_read(arguments, name)
        kept = self.unchanged(name, arguments, [(i, p) for i, p in pointers if i not in read], initialized)
        text = rest[at.end():closing(rest, at.end() - 1)]
        if name == "Rf_protect" and len(arguments) == 1 and arguments[0].startswith("ptr "):
            self.out.append(line.replace(text, text.replace("ptr ", "ptr returned ", 1), 1))
        else:
            self.out.append(self.untouched(line, text, arguments, read))
        for address, kind, before in kept:
            # put back, and not taken to be equal: what was never set is equal to nothing
            self.out.append(f"  store {kind} {before}, ptr {address}")
        for note in notes:
            kind, _, text = note.partition(":")
            if kind == "preserves":
                after = self.expression(text, lookup, False)
                self.assume(self.new(f"icmp eq i64 {after}, {incoming[text]}"))
            elif kind == "ensures":
                self.assume(self.expression(text, lookup))
            elif kind == "iftrue":
                self.assume(self.new(f"select i1 {result}, i1 {self.expression(text, lookup)}, i1 true"))
            elif kind == "advance":
                self.assume(self.advance_limit(rest[:at.start()].split()[-1], result, text, lookup))
            elif kind in ("limit", "minimum"):
                self.assume(self.result_limit(rest[:at.start()].split()[-1], result, text, lookup, kind == "minimum"))
            elif kind == "returns":
                width = self.back(name)
                self.size[result] = "0", self.times(self.at_most(self.expression(text, lookup), MOST // width), width, "nuw ")
        # A note can cover just a prefix. Refine only a fresh unknown extent.
        if result and name == "strlen" and len(arguments) == 1 and rest[:at.start()].split()[-1] == "i64":
            self.at_most(result, MOST - 1)
            if arguments[0].startswith("ptr "):
                offset, extent = self.size.get(self.same(arguments[0].split()[-1]), (None, None))
                if offset == "0" and extent in self.unknowns:
                    self.assume(self.new(f"icmp ult i64 {result}, {extent}"))
        if result and name in ("fread", "readlinkat") and len(arguments) == 4 and rest[:at.start()].split()[-1] == "i64":
            limit = arguments[2 if name == "fread" else 3]
            if limit.startswith("i64 "):
                ok = self.new(f"icmp ule i64 {result}, {limit.split(' ')[-1]}")
                if name == "readlinkat":
                    error = self.new(f"icmp eq i64 {result}, -1")
                    ok = self.new(f"or i1 {error}, {ok}")
                self.assume(ok)
        if result in self.size:
            return
        if not result or not re.search(r"\bptr\b", rest[: at.start()]):
            return
        if name == "Rf_allocVector" and len(arguments) == 2 and arguments[1].startswith("i64 ") and self.vector_type(arguments[0].split()[-1]):
            n = self.at_most(self.new(f"call i64 @rws.xlength(ptr {result})"), 1 << 52)
            self.assume(self.new(f"icmp eq i64 {n}, {arguments[1].split()[-1]}"))
        sizes = {"malloc": 0, "realloc": 1}
        if name in ELEMENTS:
            length = self.at_most(self.new(f"call i64 @rws.xlength({arguments[0]})"), 1 << 52)
            self.size[result] = "0", self.times(length, ELEMENTS[name])
        elif name in ("__error", "__errno_location", "_errno") and not arguments:
            self.size[result] = "0", "4"
        elif name in sizes:
            self.size[result] = "0", self.at_most(arguments[sizes[name]].split(" ")[-1])
        elif name == "calloc":
            a, b = (x.split(" ")[-1] for x in arguments)
            self.size[result] = "0", self.at_most(self.new(f"mul i64 {a}, {b}"))
        elif name in self.s.internal:
            self.size[result] = tuple(self.new(f"load i64, ptr @{self.hand(name, 'back', part)}") for part in "on")
        else:
            self.size[result] = "0", self.unknown()

    def only_read(self, arguments, name):
        """The numbers of the arguments that are pointers to const, which a call is taken not to write to, and those to what it says is steady."""
        listed, _ = self.s.signature(name)
        if not listed:
            return set()
        steady = {note[7:] for note in self.s.function_notes(name) if note.startswith("steady:")}
        return {len(arguments) - len(listed) + i for i, (parameter, kind) in enumerate(listed) if self.s.types.constant(kind) or parameter in steady}

    def untouched(self, line, text, arguments, read):
        """A call that says of each argument that is a pointer to const that it is only read."""
        if not read:
            return line
        return line.replace(text, ", ".join("ptr readonly nocapture " + a[4:] if i in read and a.startswith("ptr ") else a for i, a in enumerate(arguments)), 1)

    def unchanged(self, name, arguments, pointers, initialized):
        """The fields that a call leaves as they are, and what each has before it.

        Keep the fields of a struct the function cannot write to. For one
        it can write to, keep fixed fields except those it initializes,
        and fields no use in the callee or its helpers can change."""
        if name is None or name == "free" or name.startswith("rws.") or self.line == 0 and not pointers:
            return []
        given = defaultdict(list)
        for arg, p in pointers:
            for base in self.may_be(p):
                given[base].append(arg)
        borrowed = set()
        for _, p in pointers:
            if place := self.field_of(self.same(p)):
                base, struct, i = place
                borrowed.add((self.same(base), struct, i))
        returned = {self.same(p) for i, p in pointers if "sret(" in arguments[i]}
        result = []
        for base, struct in self.structs_here():
            if base in returned:
                continue  # the call constructs a new struct here
            # Infer only fields that size buffers, across every alias.
            preserved = self.dimensions[struct].copy()
            _, listed = self.s.types.of(struct)
            for arg in given.get(base, ()):
                if not preserved:
                    break
                writes = self.writes(name, arg, struct)
                if writes is None:
                    preserved.clear()
                    break
                preserved.difference_update(listed[i][0] for i in writes)
            for i, (field, _) in enumerate(listed):
                if (base, field) in initialized or (base, struct, i) in borrowed:
                    continue
                notes = self.s.notes["field"].get(f"{struct.removeprefix('struct.')}.{field}", ())
                if "fixed" in notes or (base not in given or field in preserved) and field in self.used.get(struct, ()):
                    kind = members(self.s.bodies["%" + struct])[i]
                    if kind == "ptr" or re.fullmatch(r"i\d+", kind):
                        address = self.new(f"getelementptr %{struct}, ptr {base}, i32 0, i32 {i}")
                        if base in self.arguments.values() and base not in self.accessed:
                            if kind != "ptr" and int(kind[1:]) > 64:
                                raise ValueError("field too wide to save")
                            null = self.new(f"icmp eq ptr {base}, null")
                            address = self.new(f"select i1 {null}, ptr @rws.absent, ptr {address}")
                        result.append((address, kind, self.new(f"load {kind}, ptr {address}")))
        return result

    def structs_here(self):
        """The structs that the function has a pointer to as a parameter, or has itself."""
        if self.here is None:
            self.here, self.used, self.dimensions = [], defaultdict(set), defaultdict(set)
            for register, (_, number) in self.parameter_names().items():
                pointee = self.s.types.pointee(number)
                if pointee and pointee[1] and register not in self.steady:
                    self.here.append((register, self.s.types.struct(number)))
            for register, (op, rest) in self.defs.items():
                found = re.match(r" %(\"?struct\.[-\w.]+\"?)", rest) if op == "alloca" else None
                if found:
                    self.here.append((register, found.group(1)))
                found = re.match(r" inbounds (?:nuw )?%([-\w.\"]+), ptr " + LOCAL + r", i32 0, i32 (\d+)", rest) if op == "getelementptr" else None
                if found and int(found.group(2)) < len(self.s.types.of(found.group(1))[1]):
                    self.used[found.group(1)].add(self.s.types.of(found.group(1))[1][int(found.group(2))][0])
            for struct, fields in self.used.items():
                # along with what the notes on those say that there is as much as
                referenced = fields.copy()
                listed = {n for n, _ in self.s.types.of(struct)[1]}
                for field, _ in self.s.types.of(struct)[1]:
                    for note in self.s.notes["field"].get(f"{struct.removeprefix('struct.')}.{field}", ()):
                        if note.startswith(("has:", "until:")):
                            words = set(re.findall(r"[A-Za-z_]\w*", note.partition(":")[2])) & listed
                            if field in referenced:
                                fields.update(words)
                            self.dimensions[struct].update(words)
            self.here = [(r, s) for r, s in self.here if any(n.startswith(s.removeprefix("struct.") + ".") for n in self.s.notes["field"])]
        return self.here

    def back(self, name):
        """The bytes of each of what a function returns a pointer to."""
        _, returned = self.s.signature(name)
        pointee = self.s.types.pointee(returned)
        return pointee[0] if pointee else 1

    def within_member(self, kind, v, expr, member):
        """A use of a sibling must stay within that member."""
        if expr.startswith(f"load {kind}, ptr {v},"):
            return True
        if expr.startswith("store "):
            return expr.startswith(f"store {kind} ") and expr.split(", ")[1] == f"ptr {v}"
        if not kind.startswith("%"):
            return False
        if m := member.match(expr):
            return m[1] == kind[1:] and m[2] == v
        found = re.search("(" + SYMBOL + r")\(", expr)
        if not expr.startswith("call ") or not found:
            return False
        args = split_arguments(expr[found.end():closing(expr, found.end() - 1)])
        listed, _ = self.s.signature(bare(found[1]))
        if not listed:
            return False
        passed = False
        for i, a in enumerate(args):
            if a.split()[-1] == v:
                j = i + len(listed) - len(args)
                if j < 0 or not a.startswith("ptr ") or self.s.types.struct(listed[j][1]) != kind[1:]:
                    return False
                passed = True
        return passed

    def writes(self, name, arg, struct):
        key = name, arg, struct
        if key not in self.s.writes:
            writes = set()
            known = name in self.s.definitions and self.trace_writes(name, arg, struct, writes)
            self.s.writes[key] = writes if known else None
        return self.s.writes[key]

    def entry_lengths(self):
        """A copy or an indirect store can hide an unchanged dimension at a join."""
        here = dict(self.structs_here())
        names = self.parameter_names()
        for arg, param in enumerate(self.params):
            if not param.startswith("ptr ") or "sret(" in param:
                continue
            reg = param.split()[-1]
            struct = here.get(reg)
            if not struct or not self.dimensions[struct] or self.s.types.constant(names[reg][1]):
                continue
            writes = self.writes(self.name, arg, struct)
            if writes is None:
                continue
            kinds = members(self.s.bodies["%" + struct])
            for i, (name, _) in enumerate(self.s.types.of(struct)[1]):
                if i in writes or name not in self.dimensions[struct] or name not in self.used[struct] or kinds[i] != "i64":
                    continue
                field = self.new(f"getelementptr %{struct}, ptr {reg}, i32 0, i32 {i}")
                null = self.new(f"icmp eq ptr {reg}, null")
                at = self.new(f"select i1 {null}, ptr @rws.absent, ptr {field}")
                self.lengths[reg, struct, i] = self.new(f"load i64, ptr {at}")

    def field_untouched(self, text, names):
        """Follow a struct pointer before Clang folds its field addresses into byte offsets.
        An unknown use leaves the usual entry/return comparison in place.
        """
        param, field = text.split(".")
        reg, number = next((r, t) for r, (n, t) in names.items() if n == param)
        struct = self.s.types.struct(number)
        index = next(i for i, (f, _) in enumerate(self.s.types.of(struct)[1]) if f == field)
        arg = next(i for i, p in enumerate(self.params) if p.split()[-1] == reg)
        writes = set()
        return self.trace_writes(self.name, arg, struct, writes, field) and index not in writes

    def trace_writes(self, name, arg, struct, writes, field=None):
        """Collect the fields possibly written, giving up if the pointer escapes."""
        member = re.compile(r"getelementptr inbounds (?:nuw )?%(struct\.[-\w.]+), ptr (" + LOCAL + r"), i32 0, i32 (\d+)$")
        store = re.compile(r"store ptr (" + LOCAL + r"), ptr (" + LOCAL + "),")
        def read_only(v, expr):
            if expr.startswith("call void @llvm.memcpy."):
                args = split_arguments(expr[expr.index("(") + 1:expr.rindex(")")])
                return args[0].split()[-1] != v and args[1].split()[-1] == v
            return expr.startswith("load ") and f", ptr {v}," in expr

        # A step is a struct and optionally the member holding the pointer,
        # a local slot (None), or the type and index of an addressed field.
        calls, checked = [(name, arg, (("struct", struct, None),))], set()
        while calls:
            name, arg, path = calls.pop()
            if (name, arg, path) in checked:
                continue
            checked.add((name, arg, path))
            start = self.s.definitions[name]
            head = self.s.lines[start]
            at = re.search(SYMBOL + r"\(", head).end()
            params = split_arguments(head[at:closing(head, at - 1)])
            if arg >= len(params) or not re.fullmatch(LOCAL, params[arg].split()[-1]):
                return False
            uses, defs = defaultdict(list), {}
            for i in range(start + 1, len(self.s.lines)):
                line = self.s.lines[i].strip()
                if line == "}":
                    break
                if line.startswith(("#", "call void @llvm.lifetime.")):
                    continue
                r, _, expr = line.partition(", !dbg")[0].partition(" = ")
                if not expr:
                    r, expr = "", r
                defs[r] = expr
                for v in re.findall(LOCAL, expr):
                    uses[v].append((r, expr))

            todo, seen = [(params[arg].split()[-1], path)], set()
            while todo:
                v, path = todo.pop()
                if (v, path) in seen:
                    continue
                seen.add((v, path))
                for r, expr in uses[v]:
                    if expr.startswith("icmp "):
                        continue
                    if path[-1] is None:
                        if expr.startswith("store ptr ") and expr.split(", ")[1] == f"ptr {v}":
                            continue
                        if expr.startswith(f"load ptr, ptr {v},"):
                            todo.append((r, path[:-1]))
                            continue
                        return False
                    if (m := store.match(expr)) and m[1] == v:
                        if len(path) > 2:
                            return False
                        dest = defs.get(m[2], "")
                        if dest.startswith("alloca ptr,"):
                            todo.append((m[2], path + (None,)))
                        else:
                            slot = member.match(dest)
                            if not slot or len(path) != 1 or not defs.get(slot[2], "").startswith(f"alloca %{slot[1]},"):
                                return False
                            todo.append((slot[2], path + (("struct", slot[1], int(slot[3])),)))
                        continue
                    if len(path[-1]) == 2:
                        kind, index = path[-1]
                        if expr.startswith("call ptr @llvm.ptr.annotation."):
                            todo.append((r, path))
                        elif read_only(v, expr) or (
                            expr.startswith("getelementptr ") and uses[r] and all(read_only(r, use) for _, use in uses[r])
                        ):
                            continue
                        elif not self.within_member(kind, v, expr, member):
                            return False
                        else:
                            writes.add(index)
                        continue
                    if m := member.match(expr):
                        _, ty, target = path[-1]
                        if m[2] != v or m[1] != ty:
                            return False
                        if int(m[3]) == target:
                            todo.append((r, path[:-1] + (None,)))
                        elif len(path) == 1:
                            i = int(m[3])
                            _, fields = self.s.types.of(ty)
                            if i >= len(fields):
                                return False
                            other = fields[i][1]
                            pointee = self.s.types.pointee(other)
                            if pointee and pointee[1] and self.s.types.struct(other) == ty:
                                return False
                            kind = members(self.s.bodies["%" + ty])[i]
                            todo.append((r, ((kind, i),)))
                        continue
                    if len(path) == 2:
                        def zeroes(s, ptr):
                            return s.startswith("call void @llvm.memset.") and f" {ptr}, i8 0," in s
                        if zeroes(expr, v) or (expr.startswith(f"getelementptr i8, ptr {v}, ") and all(zeroes(s, r) for _, s in uses[r])):
                            continue
                    found = re.search("(" + SYMBOL + r")\(", expr)
                    if not expr.startswith("call ") or not found:
                        return False
                    callee = bare(found[1])
                    args = split_arguments(expr[found.end():closing(expr, found.end() - 1)])
                    passed = False
                    for j, a in enumerate(args):
                        if a.split()[-1] != v:
                            continue
                        if not a.startswith("ptr "):
                            return False
                        passed = True
                        if callee in self.s.definitions:
                            calls.append((callee, j, path))
                        else:
                            listed, _ = self.s.signature(callee)
                            if len(path) != 1 or not listed or len(args) != len(listed):
                                return False
                            p, actual = listed[j]
                            if self.s.types.struct(actual) != struct or not (
                                self.s.types.constant(actual) or field and f"preserves:{p}.{field}" in self.s.function_notes(callee)
                            ):
                                return False
                    if not passed:
                        return False
        return True

    def advance_limit(self, kind, value, text, lookup):
        """Check the byte distance without inferring any allocation at the result."""
        if kind != "ptr" or not value:
            raise SystemExit("an advance needs a pointer result")
        param, limit = text.split("=", 1)
        start = self.expression(param, lookup, False)
        end = self.wide("ptr", value)
        delta = self.new(f"sub i64 {end}, {start}")
        return self.new(f"icmp ule i64 {delta}, {self.expression(limit, lookup, False)}")

    def result_limit(self, kind, value, text, lookup, minimum):
        if kind not in ("i8", "i16", "i32", "i64") or not value:
            raise ValueError("a return bound needs an integer result")
        n = value if kind == "i64" else self.new(f"zext {kind} {value} to i64")
        limit = self.expression(text, lookup, False)
        if minimum:
            zero = self.new(f"icmp eq i64 {n}, 0")
            enough = self.new(f"icmp uge i64 {n}, {limit}")
            return self.new(f"or i1 {zero}, {enough}")
        return self.new(f"icmp ule i64 {n}, {limit}")

    def on_ret(self, line, result, rest):
        for note in sorted(self.s.function_notes(self.name)):
            kind, _, text = note.partition(":")
            if kind == "preserves":
                before = self.incoming[text]
                ok = "true"
                if before is not None:
                    names = self.parameter_names()
                    after = self.expression(text, lambda path: self.parameter(path, names), False)
                    ok = self.new(f"icmp eq i64 {after}, {before}")
                self.claim(ok, f"returns after changing {text}, and so reaches", self.line)
                continue
            if kind == "advance":
                names = self.parameter_names()
                ok = self.advance_limit(first_type(rest), rest.split()[-1], text, lambda path: self.parameter(path, names))
                self.claim(ok, "advances farther than its note says, and so reaches", self.line)
                continue
            if kind in ("limit", "minimum"):
                names = self.parameter_names()
                ok = self.result_limit(first_type(rest), rest.split()[-1], text, lambda path: self.parameter(path, names), kind == "minimum")
                what = "returns a nonzero size below its minimum, and so reaches" if kind == "minimum" else "returns more than its note says, and so reaches"
                self.claim(ok, what, self.line)
                continue
            if kind not in ("ensures", "iftrue", "returns"):
                continue
            names = self.parameter_names()
            said = self.expression(text, lambda path: self.parameter(path, names))
            if kind == "returns":
                null = self.new(f"icmp eq ptr {rest[4:]}, null")
                self.test(self.where(rest[4:]), self.new(f"select i1 {null}, i64 0, i64 {said}"), "returns less than it says, or", self.line, width=self.back(self.name))
            else:
                if kind == "iftrue":
                    said = self.new(f"select i1 {rest.split(' ')[1]}, i1 {said}, i1 true")
                self.claim(said, "returns where what it ensures is not so, of", self.line)
        if rest.startswith("ptr ") and self.name in self.s.internal:
            for part, number in zip("on", self.where(rest[4:])):
                self.out.append(f"  store i64 {number}, ptr @{self.hand(self.name, 'back', part)}")
        self.out.append(line)


def signatures(source):
    """The parameters of each function that a source defines, by name."""
    info = source.info
    found = {}
    for node in info.nodes.values():
        if not node.startswith("!DISubprogram(") or "retainedNodes:" not in node:
            continue
        name = re.search(r'\bname: "([^"]*)"', node).group(1)
        kinds = re.findall(r"!\d+|null", info.nodes.get(info.ref(re.search(r"\btype: (!\d+)", node).group(1), "types"), "")[1:])
        listed = []
        for variable in re.findall(r"!\d+", info.nodes.get(re.search(r"retainedNodes: (!\d+)", node).group(1), "")):
            if info.number(variable, "arg"):
                listed.append((info.number(variable, "arg"), info.text(variable, "name"), describe(source, info.ref(variable, "type"))))
        found[source.key(name)] = [(n, kind) for _, n, kind in sorted(listed)], describe(source, kinds[0]) if kinds else None
    return found


def describe(source, number):
    """A type without the metadata that it is in, for other sources."""
    types = source.types
    return ("type", types.pointee(number), types.signed(number), source.info.pointee(number), types.constant(number))


def compile_source(job):
    clang, source, flags, output = job
    # without the checks of the C library, which hide memcpy() and memset() behind names of their own
    command = [clang, "-S", "-emit-llvm", "-O1", "-Xclang", "-disable-llvm-passes", "-g", "-fwrapv", "-fno-strict-aliasing",
               "-fno-eliminate-unused-debug-types", "-w", "-DRWS_CHECK_BOUNDS", "-D_FORTIFY_SOURCE=0", *flags, str(source), "-o", output]
    done = subprocess.run(command, capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(f"{' '.join(command)}\n{done.stderr}")


@functools.lru_cache
def keeping(clang):
    """The options that have clang keep each assumption. Version 22 and later drop some without them, and earlier ones do not know them."""
    options = ["-mllvm", "-opt-disable=drop-unnecessary-assumes", "-mllvm", "-opt-bisect-verbose=0"]
    known = subprocess.run([clang, "-x", "c", "-fsyntax-only", *options, "-"], input="", capture_output=True, text=True)
    return [] if known.returncode else options


def optimize(clang, path, options, ending):
    command = [clang, "-x", "ir", "-S", "-emit-llvm", "-w", *options, *keeping(clang), path, "-o", path + ending]
    done = subprocess.run(command, capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(f"{path}: {done.stderr[:1500]}")
    return Path(path + ending).read_text(encoding="utf-8")


def look(job):
    """The notes in a source, and the functions that it defines."""
    source = Source(*job, None)
    return source.read_notes(), signatures(source)


def collect(sources):
    """The notes and signatures that each source can use."""
    notes = {"field": defaultdict(set), "function": defaultdict(set)}
    known = {}
    for own, functions in sources:
        known.update(functions)
        for kind, found in own.items():
            for name, texts in found.items():
                notes[kind][name] |= texts
    return notes, known


def test(job):
    """The tests of a source, those that clang left, those of no known size, and the functions with what it left."""
    clang, path, file, notes, known, reach, quick = job
    source = Source(path, file, notes)
    source.signatures = known
    source.reach = reach
    path += ".reach.ll" if reach else ".tests.ll"
    Path(path).write_text(source.instrument(), encoding="utf-8")
    left = {int(n) for n in re.findall(r"call void @rws\.unproved\.(\d+)\(\)", optimize(clang, path, OPTIMIZE, ".out"))}
    bodies = list(bounds_proof.functions(optimize(clang, path, PLAIN, ".plain"), left)) if left and not quick else []
    return source.checks, left, source.sizeless, bodies


def add_prover_option(parser):
    parser.add_argument(
        "--prover",
        choices=("python", "rust", "compare"),
        default="python",
        help="use Python (default), build and run Rust, or check that both agree",
    )


def build_prover():
    """Build once before starting the pool. Cargo knows where the executable is."""
    manifest = Path(__file__).resolve().parent / "bounds-proof" / "Cargo.toml"
    command = [
        "cargo", "build", "--release", "--locked", "--quiet", "--bin", "bounds-proof",
        "--message-format=json-render-diagnostics", "--manifest-path", str(manifest),
    ]
    messages = subprocess.check_output(command, text=True).splitlines()
    for item in map(json.loads, messages):
        if item.get("executable") and item["target"]["name"] == "bounds-proof":
            return item["executable"]
    raise RuntimeError("Cargo produced no bounds-proof executable")


# One worker per process in bounds.py, per thread in test-bounds.py.
_worker = threading.local()


def rust_proof(binary, body, left, seconds):
    if not hasattr(_worker, "process"):
        process = subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        _worker.process = process
        atexit.register(process.wait)
        atexit.register(process.stdout.close)
        atexit.register(process.stdin.close)
    process = _worker.process
    data = body.encode()
    ids = " ".join(map(str, left))
    process.stdin.write(f"{len(data)} {seconds} {ids}\n".encode())
    process.stdin.write(data)
    process.stdin.flush()
    reply = process.stdout.readline()
    fields = reply.split()
    if not reply.endswith(b"\n") or fields[:1] != [b"ok"]:
        raise RuntimeError(f"Rust prover failed on {body.splitlines()[0]} with reply {reply!r}")
    result = set(map(int, fields[1:]))
    if not result <= left:
        raise RuntimeError(f"unexpected test IDs from Rust prover: {sorted(result - left)}")
    return result


def make_prover(name):
    if name == "python":
        return prove
    return functools.partial(prove_in_rust, binary=build_prover(), compare=name == "compare")


def prove(job):
    """Which of the tests that clang left in a function may fail."""
    body, left, seconds = job
    return bounds_proof.Proof(body).unproved(left, (), seconds) & left


def prove_in_rust(job, *, binary, compare):
    rust = rust_proof(binary, *job)
    if compare:
        python = prove(job)
        if python != rust:
            raise RuntimeError(
                f"provers disagree on {job[0].splitlines()[0]}\n"
                f"only Python left {sorted(python - rust)}, only Rust left {sorted(rust - python)}"
            )
    return rust


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--clang", default=os.environ.get("CLANG", "clang"))
    parser.add_argument("--flags", default="")
    parser.add_argument("--only", default="")
    parser.add_argument("--keep", help="a directory to leave the IR in")
    parser.add_argument("--stats", action="store_true")
    parser.add_argument("--timings", action="store_true", help="write proof and total wall times to stderr")
    add_prover_option(parser)
    parser.add_argument("--quick", action="store_true", help="leave out what clang does not prove by itself")
    parser.add_argument("--seconds", type=float, default=30, help="how long to look at a function for, before what is left of it counts as not proved")
    parser.add_argument("--reach", action="store_true", help="say which tests nothing comes to, as where notes contradict each other")
    options = parser.parse_args()
    worker = make_prover("python" if options.quick else options.prover)
    start = time.perf_counter()
    root = Path(__file__).resolve().parent.parent
    sources = library_sources(root)
    bundled = root / "src" / "rws-zstd.c"  # which only says what its functions take
    flags = ["-std=gnu99", f"-I{root / 'inst' / 'include'}", *options.flags.split()]
    with tempfile.TemporaryDirectory() as directory, ProcessPoolExecutor(max(1, (os.cpu_count() or 2) * 3 // 4)) as pool:
        directory = options.keep or directory
        paths = {s: os.path.join(directory, s.stem + ".ll") for s in [*sources, bundled]}
        list(pool.map(compile_source, [(options.clang, s, flags, paths[s]) for s in paths]))
        notes, known = collect(pool.map(look, [(paths[s], s.name) for s in paths]))

        sources = [s for s in sources if options.only in s.name]
        tested = list(pool.map(test, [(options.clang, paths[s], s.name, notes, known, options.reach, options.quick) for s in sources]))
        # A few functions take most of the time. They go first, each in a process of its own.
        jobs = [(i, body) for i, (_, _, _, bodies) in enumerate(tested) for body in bodies]
        jobs.sort(key=lambda job: -len(job[1]))
        open_ = [set(left) if options.quick else set() for _, left, _, _ in tested]
        before = time.perf_counter()
        for (i, _), mine in zip(jobs, pool.map(worker, [(body, tested[i][1], options.seconds) for i, body in jobs])):
            open_[i] |= mine
        elapsed = time.perf_counter() - before

        total, report = Counter(), []
        for source, (checks, left, sizeless, _), mine in zip(sources, tested, open_):
            if options.reach:
                # a test that cannot fail even so is one that nothing comes to
                for i in sorted(set(range(len(checks))) - mine):
                    print("{}:{}: {}() has what is taken to be never come to: {}".format(*checks[i]))
                continue
            total["tests"] += len(checks)
            total["left by clang"] += len(left)
            total["left"] += len(mine)
            total["of no known size"] += len(mine & sizeless)
            report += [(*checks[i], i not in sizeless) for i in mine]
            if options.stats:
                print(f"{source.name:22} {len(checks):5} tests, {len(left):4} left by clang, {len(mine):4} left, {len(mine & sizeless):4} of them of no known size")
        for file, line, function, what, known in sorted(set(report)):
            print(f"{file}:{line}: {function}() {what} memory " + ("that may not be there" if known else "of which nothing says how much there is"))
        print(", ".join(f"{n} {what}" for what, n in total.items()))
    if options.timings:
        print(f"{len(jobs)} functions, {elapsed:.3f}s proving, {time.perf_counter() - start:.3f}s total", file=sys.stderr)
    return 1 if report else 0


if __name__ == "__main__":
    sys.exit(main())
