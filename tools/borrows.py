"""Checks the pointers of the library: see borrows.md.

Run from the repository root, with clang on PATH:

    python tools/borrows.py

Exits with 1 if anything is reported. --clang names another clang, and
--stats says how much was looked at.
"""

import argparse
import heapq
import os
import re
import subprocess
import sys
import tempfile
from collections import defaultdict
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

NOTE = "rws-borrows:"

# where each kind of instruction has its line: see Module.instruction()
LINE = {"load": 4, "store": 3, "call": 4, "copy": 3, "touch": 2, "ret": 2}
TRUSTED = "rws_trusted"

# The struct that lent pointers matter to, and those whose fields are the same
# place however long the way that leads there.
HOLDER = "rws_writer"
SINGLE = ("rws_writer", "rws_reader")

# A path of more fields than this keeps its last ones.
LONGEST_PATH = 5

FREES = {"free", "realloc", "_free_dbg", "_realloc_dbg"}

NAME = r'(?:"[^"]*"|[-\w.$?]+)'
SYMBOL = "@" + NAME
LOCAL = r"%[-\w.]+"


# ---- LLVM IR ----


class Function:
    """One function: its blocks as short tuples, and what debug information says of it."""

    def __init__(self, name, file, internal):
        self.name = name
        self.file = file
        self.internal = internal
        self.key = f"{file}:{name}" if internal else name
        self.params = []  # their registers, or None for one that is no pointer
        self.result = None  # the one that a struct is returned in
        self.param_names = {}
        self.param_types = {}
        self.signature = None
        self.blocks = {}
        self.successors = {}
        self.order = []
        self.defs = {}
        self.stores = defaultdict(list)  # what each local variable is given
        self.trusted = []  # (line of the note, last line of the statement, reason)

    def trust(self, line):
        """The RWS_TRUSTED() that a line is under, or None."""
        for start, last, reason in self.trusted:
            if start < line <= last:
                return (self.file, start, reason)
        return None


def split_arguments(text):
    parts, depth, start, quoted = [], 0, 0, False
    for i, c in enumerate(text):
        if c == '"':
            quoted = not quoted
        elif quoted:
            continue
        elif c in "([{<":
            depth += 1
        elif c in ")]}>":
            depth -= 1
        elif c == "," and depth == 0:
            parts.append(text[start:i].strip())
            start = i + 1
    last = text[start:].strip()
    return parts + [last] if last else parts


def closing(text, start):
    """Where the parenthesis that opens at 'start' is closed."""
    depth, quoted = 0, False
    for i in range(start, len(text)):
        c = text[i]
        if c == '"':
            quoted = not quoted
        elif not quoted and c == "(":
            depth += 1
        elif not quoted and c == ")":
            depth -= 1
            if depth == 0:
                return i
    raise ValueError(f"unbalanced: {text}")


def bare(symbol):
    return symbol[1:].strip('"')


class DebugInfo:
    """What the metadata of a module says about its lines, types and variables."""

    def __init__(self, lines):
        self.nodes = {}
        for line in lines:
            if line.startswith("!") and line[1:2].isdigit():
                number, _, rest = line.partition(" = ")
                self.nodes[number] = rest.removeprefix("distinct ")
        self.structs = {}
        for number, node in self.nodes.items():
            if node.startswith("!DICompositeType(") and "elements:" in node:
                name = self.text(number, "name")
                if name:
                    self.structs.setdefault(name, number)
            elif node.startswith("!DIDerivedType(tag: DW_TAG_typedef"):
                base = self.ref(number, "baseType")
                if base and self.nodes.get(base, "").startswith("!DICompositeType(") and not self.text(base, "name"):
                    self.structs.setdefault(self.text(number, "name"), base)

    def ref(self, number, key):
        found = re.search(rf"\b{key}: (!\d+)", self.nodes.get(number, ""))
        return found and found.group(1)

    def text(self, number, key):
        found = re.search(rf'\b{key}: "([^"]*)"', self.nodes.get(number, ""))
        return found and found.group(1)

    def number(self, number, key):
        found = re.search(rf"\b{key}: (\d+)", self.nodes.get(number, ""))
        return int(found.group(1)) if found else 0

    def pointee(self, number):
        """The name of the struct that a type is, or points to or is an array of."""
        for _ in range(12):
            node = self.nodes.get(number, "")
            if node.startswith("!DICompositeType(tag: DW_TAG_array_type"):
                number = self.ref(number, "baseType")
            elif node.startswith("!DICompositeType("):
                return self.text(number, "name")
            elif node.startswith("!DIDerivedType("):
                base = self.ref(number, "baseType")
                if "DW_TAG_typedef" in node and base and self.nodes.get(base, "").startswith("!DICompositeType("):
                    return self.text(base, "name") or self.text(number, "name")
                number = base
            else:
                return None
        return None

    def members(self, number):
        """Name, struct and whether it is a pointer, for each member in order."""
        listed = self.nodes.get(self.ref(number, "elements"), "")
        result = []
        for member in re.findall(r"!\d+", listed):
            if "DW_TAG_member" not in self.nodes.get(member, ""):
                continue
            kind = self.ref(member, "baseType")
            while kind and re.search(r"DW_TAG_(typedef|const_type|volatile_type)", self.nodes.get(kind, "")):
                kind = self.ref(kind, "baseType")
            pointer = kind is not None and "DW_TAG_pointer_type" in self.nodes.get(kind, "")
            result.append((self.text(member, "name") or "?", self.pointee(self.ref(member, "baseType")), pointer))
        return result


GEP = re.compile(r"getelementptr (?:inbounds |nuw |nusw |inrange\([^)]*\) )*\(?(.+?), ptr (" + LOCAL + "|" + SYMBOL + r")((?:, i\d+ [-%\w.]+)*)")


class Module:
    def __init__(self, path, file):
        self.file = file
        self.functions = {}
        self.notes = defaultdict(set)  # function -> the notes on it
        self.fields = defaultdict(set)  # field -> the notes on it
        self.taken = set()  # functions whose address something keeps
        self.initial = {}  # variable -> the symbols that it starts with, and the structs that it is made of
        self.types = {}
        self.structs = {}
        lines = Path(path).read_text(encoding="utf-8", errors="replace").split("\n")
        self.info = DebugInfo(lines)
        self.strings = {}
        self.globals = {}
        for line in lines:
            if line.startswith("@"):
                self.read_global(line)
            elif line.startswith("%") and " = type " in line:
                name, _, body = line.partition(" = type ")
                self.types[name[1:].strip('"')] = body
        self.name_structs()
        self.read_functions(lines)
        self.read_notes(lines)
        del self.info, self.strings, self.types, self.globals

    # -- types

    def name_structs(self):
        for name, number in self.info.structs.items():
            self.structs[name] = self.info.members(number)
        for name, (struct, kind) in self.globals.items():
            # a variable whose struct has no name lends it its own
            if struct.startswith("struct.anon") and kind in self.info.nodes:
                self.structs[struct] = self.info.members(kind)
                self.types.setdefault(struct + "/name", name)

    def field(self, struct, index):
        """The name of a field, as 'rws_table.keys'."""
        struct = struct.strip('"')
        for prefix in ("struct.", "union."):
            struct = struct.removeprefix(prefix)
        members = self.structs.get(struct) or self.structs.get("struct." + struct)
        shown = self.types.get("struct." + struct + "/name", struct)
        body = self.types.get("struct." + struct)
        if members and index < len(members) and (body is None or len(split_arguments(body.strip("<>{} "))) == len(members)):
            return f"{shown}.{members[index][0]}"
        return f"{shown}.#{index}"

    # -- globals

    def read_global(self, line):
        name, _, rest = line.partition(" = ")
        found = re.search(r'constant \[\d+ x i8\] c"(.*?)"', rest)
        if found:
            text = re.sub(r"\\([0-9A-F]{2})", lambda m: chr(int(m.group(1), 16)), found.group(1))
            self.strings["@" + bare(name)] = text.rstrip("\0")
            return
        if name.startswith("@llvm."):
            return
        found = re.search(r"\bglobal %(\"?struct\.[^ ,]+)", rest)
        debug = re.search(r"!dbg (!\d+)", rest)
        if found and debug:
            variable = self.info.ref(debug.group(1), "var")
            self.globals[bare(name)] = (found.group(1).strip('"'), self.info.ref(variable, "type"))
        symbols = {bare(s) for s in re.findall(SYMBOL, rest)}
        self.initial[bare(name)] = (symbols, set(re.findall(r"%struct\.([\w.]+)", rest)))
        self.taken.update(symbols)

    # -- functions

    def read_functions(self, lines):
        function = None
        for line in lines:
            if line.startswith("define "):
                function, block = self.start(line), "entry"
                function.blocks[block] = []
                function.order.append(block)
                self.functions[function.key] = function
            elif function is None:
                continue
            elif line.startswith("}"):
                self.finish(function)
                function = None
            elif line[:1] not in (" ", ""):
                found = re.match(r"(" + NAME + r"):", line)
                if found:
                    block = found.group(1).strip('"')
                    function.blocks[block] = []
                    function.order.append(block)
            elif line.strip():
                self.instruction(function, block, line.strip())

    def start(self, line):
        found = re.search(SYMBOL + r"\(", line)
        name = bare(found.group(0)[:-1])
        end = closing(line, found.end() - 1)
        parameters = split_arguments(line[found.end():end])
        subprogram = re.search(r"!dbg (!\d+)", line[end:])
        file, self.scope = self.file, None
        if subprogram:
            self.scope = subprogram.group(1)
            path = self.info.text(self.info.ref(self.scope, "file"), "filename")
            file = os.path.basename(path.replace("\\\\", "/").replace("\\", "/")) if path else file
        function = Function(name, file, " internal " in line[: found.start()])
        returns = re.split(r"\s+", line[: found.start()].strip())[-1]
        kinds = [p.split(" ", 1)[0] for p in parameters if p != "..."]
        function.signature = (returns, tuple(kinds))
        function.params = [p.split(" ")[-1] if p.startswith("ptr") else None for p in parameters if p != "..."]
        for i, parameter in enumerate(parameters):
            if " sret(" in parameter:
                function.result = i
        return function

    def finish(self, function):
        for block in function.order:
            items = function.blocks[block]
            for at, item in enumerate(items):
                if item[0] == "call" and item[2] == "@" + TRUSTED:
                    # the statement after it, up to its first call or assignment
                    last = item[4]
                    for later in items[at + 1:]:
                        line = LINE.get(later[0]) and later[LINE[later[0]]]
                        last = max(last, line or 0)
                        if later[0] in ("call", "store") and line > item[4]:
                            break
                    function.trusted.append((item[4], last, item[6]))
                if item[0] == "store" and item[4]:
                    function.stores[item[2]].append(item[1])

    def line(self, text):
        """The line in the function itself: for code that was inlined, that of the call."""
        found = re.search(r"!dbg (!\d+)", text)
        location = found and found.group(1)
        outer = location and self.info.ref(location, "inlinedAt")
        while outer:
            location, outer = outer, self.info.ref(outer, "inlinedAt")
        return self.info.number(location, "line") if location else 0

    def declare(self, function, block, text):
        """A variable: its name, and the struct it is or points to."""
        found = re.search(r"dbg[._]declare\((?:metadata )?ptr (" + LOCAL + r"),\s*(?:metadata )?(!\d+)", text)
        if not found:
            return
        register, variable = found.groups()
        place = self.info.number(variable, "arg")
        if not place:
            function.blocks[block].append(("new", register))
        else:
            function.param_names[self.info.text(variable, "name")] = place - 1
            function.param_types[place - 1] = self.info.pointee(self.info.ref(variable, "type"))

    def instruction(self, function, block, text):
        items = function.blocks[block]
        if text.startswith("#dbg_"):
            self.declare(function, block, text)
            return
        result, rest = None, text
        found = re.match(r"(" + LOCAL + r") = ", text)
        if found:
            result, rest = found.group(1), text[found.end():]
        op = rest.split(" ", 1)[0].rstrip(",")
        line = self.line(text)
        rest = re.sub(r"(, !\w+ !\d+)+$", "", rest)

        item = None
        if op == "alloca":
            item = ("alloca", result)
        elif op == "load":
            kind, pointer = re.match(r"load (?:volatile |atomic )*(.+?), ptr (.+?)(?:, align.*)?$", rest).groups()
            item = ("load", result, self.operand(function, pointer, result), kind == "ptr", line)
        elif op == "store":
            found = re.match(r"store (?:volatile |atomic )*(\S+|[\[{<].*?[\]}>]) (.+), ptr (.+?)(?:, align.*)?$", rest)
            kind, value, pointer = found.groups()
            item = ("store", self.operand(function, value), self.operand(function, pointer), line, kind == "ptr")
        elif op == "getelementptr":
            item = self.address(result, rest)
        elif op == "phi" and rest.startswith("phi ptr"):
            edges = re.findall(r"\[ (.+?), %(" + NAME + r") \]", rest)
            values = tuple(self.operand(function, v) for v, _ in edges)
            item = ("choice", result, values, tuple(b.strip('"') for _, b in edges))
        elif op == "select" and " ptr " in rest:
            values = re.findall(r", ptr ([^,]+)", rest)
            item = ("choice", result, tuple(self.operand(function, v) for v in values), None)
        elif op in ("call", "tail", "musttail", "notail", "invoke"):
            item = self.call(function, block, result, rest, line)
        elif op == "ret":
            found = re.match(r"ret ptr (" + LOCAL + ")", rest)
            item = ("ret", found.group(1) if found else None, line)
        elif op == "unreachable":
            item = ("unreachable",)
        elif op == "br" or op == "switch" or re.match(r"i\d+ -?\d+, label %", rest):
            targets = re.findall(r"label %(" + NAME + ")", rest)
            function.successors.setdefault(block, []).extend(t.strip('"') for t in targets)
        elif op == "atomicrmw" or op == "cmpxchg":
            raise ValueError(f"{function.key}: cannot read '{text}'")
        if item:
            items.append(item)
            if result:
                function.defs[result] = item

    def operand(self, function, text, result=None):
        """A register, a global as '@name', a field of one as '@struct.field', or None."""
        text = text.strip()
        if text.startswith("getelementptr"):
            found = GEP.match(text)
            if found:
                numbers = re.findall(r"i\d+ (-?\d+)", found.group(3))
                if len(numbers) >= 2 and found.group(1).startswith("%"):
                    return "@" + self.field(found.group(1)[1:], int(numbers[1]))
                return found.group(2) if found.group(2).startswith("@") else None
            return None
        found = re.match(LOCAL + "|" + SYMBOL, text)
        if not found:
            return None
        name = found.group(0)
        if name.startswith("@"):
            if bare(name) in self.globals and result is not None:
                # the first field of a struct is where the struct is
                return "@" + self.field(self.globals[bare(name)][0], 0)
            self.taken.add(bare(name))
            return "@" + bare(name)
        return name

    def address(self, result, rest):
        found = GEP.match(rest)
        kind, base, indices = found.groups()
        numbers = [i.split(" ")[-1] for i in re.findall(r"i\d+ [-%\w.]+", indices)]
        field = None
        if kind.startswith("%") and len(numbers) >= 2 and numbers[1].lstrip("-").isdigit():
            field = self.field(kind[1:], int(numbers[1]))
        moved = numbers[0] != "0" or (field is None and len(numbers) > 1)
        if base.startswith("@"):
            base = "@" + bare(base)
        return ("address", result, base, field, moved)

    def call(self, function, block, result, rest, line):
        at = re.search(r"(" + SYMBOL + "|" + LOCAL + r")\(", rest)
        if not at or re.search(r"\basm\b", rest[: at.start()]):
            return None
        target, end = at.group(1), closing(rest, at.end() - 1)
        texts = split_arguments(rest[at.end():end])
        if target.startswith("@llvm."):
            name = bare(target)
            if name.startswith("llvm.dbg.declare"):
                self.declare(function, block, rest)
                return None
            operands = [self.operand(function, t.split(" ")[-1]) if t.startswith("ptr") else None for t in texts]
            if name.startswith("llvm.ptr.annotation"):
                self.pending_field_note(function, operands)
                return ("choice", result, (operands[0],), None)
            if name.startswith(("llvm.memcpy", "llvm.memmove")):
                return ("copy", operands[0], operands[1], line)
            if name.startswith("llvm.memset"):
                return ("touch", operands[0], line)
            return None
        arguments = []
        for text in texts:
            if text.startswith("ptr"):
                value = re.search(r"(getelementptr .*|null|undef|poison|" + SYMBOL + "|" + LOCAL + ")$", text)
                arguments.append(self.operand(function, value.group(1)) if value else None)
            else:
                arguments.append(None)
        kinds = tuple(t.split(" ", 1)[0] for t in texts)
        before = rest[: at.start()].strip()
        before = re.sub(r"\([^()]*\)$", "", before).strip()
        returns = before.split(" ")[-1] if before else "void"
        if target.startswith("@"):
            target = "@" + bare(target)
        self.taken.update(a[1:] for a in arguments if a and a.startswith("@"))
        reason = self.strings.get(arguments[0], "") if target == "@" + TRUSTED and arguments and arguments[0] else None
        return ("call", result, target, tuple(arguments), line, (returns, kinds), reason)

    # -- notes

    def pending_field_note(self, function, operands):
        """The note on a field, which clang repeats wherever the field is used."""
        text = self.strings.get(operands[1], "")
        if not text.startswith(NOTE):
            return
        register = operands[0]
        while register in function.defs and function.defs[register][0] == "choice":
            register = function.defs[register][2][0]
        item = function.defs.get(register)
        if item and item[0] == "address" and item[3]:
            self.fields[item[3]].add(text[len(NOTE):])

    def read_notes(self, lines):
        for line in lines:
            if not line.startswith("@llvm.global.annotations"):
                continue
            for name, text in re.findall(r"\{ ptr (" + SYMBOL + r"), ptr (" + SYMBOL + ")", line):
                note = self.strings.get("@" + bare(text), "")
                if note.startswith(NOTE):
                    self.notes[bare(name)].add(note[len(NOTE):])


def compile_module(job):
    clang, source, flags, output = job
    command = [clang, "-S", "-emit-llvm", "-O0", "-Xclang", "-disable-llvm-passes",
               "-g", "-fno-eliminate-unused-debug-types", "-w", "-DRWS_CHECK_BORROWS", *flags, str(source), "-o", output]
    done = subprocess.run(command, capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(f"{' '.join(command)}\n{done.stderr}")
    return Module(output, Path(source).name)


# ---- the library as a whole ----


class Library:
    def __init__(self, modules, effects):
        self.effects, self.hands = effects
        self.functions = {}
        self.structs = {}
        self.notes = defaultdict(set)
        self.fields = defaultdict(set)
        taken = set()
        for module in modules:
            for key, function in module.functions.items():
                self.functions.setdefault(key, function)
            for struct, members in module.structs.items():
                self.structs.setdefault(struct, members)
            for field, notes in module.fields.items():
                self.fields[field] |= notes
            for name, notes in module.notes.items():
                self.notes[name] |= notes
            taken |= {(module, name) for name in module.taken}
        self.member = {f"{s}.{m}": (kind, pointer) for s, members in self.structs.items() for m, kind, pointer in members}
        self.into = defaultdict(set)
        for field, notes in self.fields.items():
            for note in notes:
                if note.startswith("into:"):
                    self.into[field].add(field.rsplit(".", 1)[0] + "." + note[5:])
        self.inside = {field for field, notes in self.fields.items() if "inside" in notes}
        self.address = {field for field, notes in self.fields.items() if "address" in notes}
        self.by_signature = defaultdict(set)
        self.by_name = defaultdict(list)
        for key, function in self.functions.items():
            self.by_name[function.name].append(key)
        for module, name in taken:
            for key in self.by_name.get(name, ()):
                self.by_signature[self.functions[key].signature].add(key)
        self.problems = set()
        self.unknown = set()
        self.held = self.follow(modules)
        self.calls = {}  # what each call can reach
        self.handed = {}  # and the functions that it hands over: (key, the call of it, whether it always runs)
        self.guessed = {}  # those known by nothing but the type of a pointer
        self.callers = defaultdict(set)
        callees = {}
        for key, function in self.functions.items():
            callees[key] = reached = set()
            for block in function.order:
                for item in function.blocks[block]:
                    if item[0] == "call":
                        self.calls[id(item)] = self.targets(function, item)
                        if len(self.calls[id(item)]) > 1:
                            self.guessed[function.file, item[4]] = self.calls[id(item)]
                        self.handed[id(item)] = list(self.passed(function, item))
                        reached |= {t[1] for t in self.calls[id(item)] if t[0] == "library"}
                        reached |= {other for other, _, _ in self.handed[id(item)]}
            for other in reached:
                self.callers[other].add(key)
        self.rank = ranks(callees)

    def resolve(self, function, name):
        keys = self.by_name.get(name, ())
        for key in keys:
            other = self.functions[key]
            if not other.internal or other.file == function.file or len(keys) == 1:
                return key
        return keys[0] if keys else None

    def follow(self, modules):
        """What can be in each field, variable and parameter that a pointer to a function is kept in.

        A field is one place in every struct of its type. None stands for
        something that this does not follow."""
        held, copies = defaultdict(set), defaultdict(set)
        for module in modules:
            for variable, (symbols, structs) in module.initial.items():
                # in any of the fields, where the variable is a struct
                fields = [f"{s}.{m}" for s in structs for m, _, pointer in self.structs.get(s, ()) if pointer]
                for name in symbols:
                    for key in self.by_name.get(name, ()):
                        for place in (f"{module.file}@{variable}", *fields):
                            held[place].add(key)

        def source(function, register, depth=0):
            """Where a pointer comes from: a set of functions, places, or None."""
            if register is None or depth > 20:
                return {None} if depth > 20 else set()
            if register.startswith("@"):
                key = self.resolve(function, register[1:])
                return {("is", key)} if key else {("in", self.home(function, register))}
            if register in function.params:
                return {("in", (function.key, function.params.index(register)))}
            item = function.defs.get(register)
            if item and item[0] == "load":
                origin = function.defs.get(item[2])
                if origin and origin[0] == "alloca":
                    return set().union(*(source(function, v, depth + 1) for v in function.stores[item[2]]))
                return {("in", self.home(function, item[2]))}
            if item and item[0] == "choice":
                return set().union(*(source(function, v, depth + 1) for v in item[2]))
            return {None}

        def give(place, found):
            for one in found:
                if one is None:
                    held[place].add(None)
                elif one[0] == "is":
                    held[place].add(one[1])
                elif one[1] != place:
                    copies[one[1]].add(place)

        for function in self.functions.values():
            for block in function.order:
                for item in function.blocks[block]:
                    if item[0] == "store" and item[4]:
                        place = self.home(function, item[2])
                        if place:
                            give(place, source(function, item[1]))
                    elif item[0] == "call" and item[2].startswith("@"):
                        key = self.resolve(function, item[2][1:])
                        for index, argument in enumerate(item[3]) if key else ():
                            if argument:
                                give((key, index), source(function, argument))
        waiting = [place for place in held]
        while waiting:
            place = waiting.pop()
            for other in copies.get(place, ()):
                if not held[place] <= held[other]:
                    held[other] |= held[place]
                    waiting.append(other)
        return held

    def home(self, function, register):
        """The field or variable that a register is the address of."""
        if register is None:
            return None
        if register.startswith("@"):
            name = register[1:]
            return name if "." in name and name.rsplit(".", 1)[0] in self.structs else f"{function.file}@{name}"
        item = function.defs.get(register)
        while item and item[0] == "address" and not item[3]:
            item = function.defs.get(item[2])
        return item[3] if item and item[0] == "address" else None

    def targets(self, function, item):
        """What a call can reach: ('library', key), ('R', effect, name), ('argument', index) or ('other', name)."""
        target = item[2]
        if target.startswith("@"):
            key = self.resolve(function, target[1:])
            return [("library", key)] if key else [("other", target[1:])]  # of the C library, or RWS_TRUSTED()
        found = self.pointer(function, target, set())
        if found is None:
            place = self.home(function, (function.defs.get(target) or (None, None, None))[2])
            keys = self.held.get(place, ())
            if place in self.effects:
                return [("R", self.effects[place], place)]
            if keys and None not in keys:
                return [("library", key) for key in sorted(keys)]
        if found:
            for kind, *rest in found:
                if kind == "unlisted":
                    self.problems.add((function.file, item[4], f"calls R's {rest[0]}, whose effects are not listed"))
            return [t for t in found if t[0] != "unlisted"]
        keys = self.by_signature.get(item[5], ())
        if not keys:
            self.unknown.add((function.file, item[4], function.name))
        return [("library", key) for key in sorted(keys)]

    def pointer(self, function, register, seen):
        """What a pointer to a function can be, or None if only its type says."""
        if register is None or register in seen:
            return []
        seen.add(register)
        if register.startswith("@"):
            field = register[1:].removeprefix("rws_runtime.").removeprefix("r_")
            if field in self.effects:
                return [("R", self.effects[field], field)]
            key = self.resolve(function, register[1:])
            if key:
                return [("library", key)]
            return [("unlisted", field)] if register.startswith(("@rws_runtime.", "@parts.")) else None
        if register in function.params:
            return [("argument", function.params.index(register))]
        item = function.defs.get(register)
        if item is None:
            return None
        if item[0] == "load":
            source = item[2]
            if source and source.startswith("@"):
                return self.pointer(function, source, seen)
            origin = function.defs.get(source)
            if origin and origin[0] == "alloca" and function.stores[source]:
                results = [self.pointer(function, value, seen) for value in function.stores[source]]
                return None if any(r is None for r in results) else sum(results, [])
            return None
        if item[0] == "choice":
            results = [self.pointer(function, value, seen) for value in item[2]]
            return None if any(r is None for r in results) else sum(results, [])
        return None

    def passed(self, function, item):
        """The functions that a call hands to what it calls, as calls of them in turn."""
        name = next((t[2] for t in self.calls[id(item)] if t[0] == "R"), None)
        turns = {turn[0]: turn[1:] for turn in self.hands.get(name, ())}
        order = [index for index in turns] + [i for i in range(len(item[3])) if i not in turns]
        for index in order:
            argument = item[3][index] if index < len(item[3]) else None
            if argument is None:
                continue
            for target in self.pointer(function, argument, set()) or ():
                if target[0] == "library":
                    count = len(self.functions[target[1]].params)
                    always, given = turns.get(index, (False, ()))
                    given = [item[3][g] if g is not None else None for g in given] + [None] * count
                    called = ("call", None, "@" + self.functions[target[1]].name, tuple(given[:count]), item[4], None, None)
                    yield target[1], called, always


def ranks(callees):
    """A number for each function that is above those of what it calls, cycles aside."""
    rank = {}
    for start in callees:
        stack = [(start, iter(sorted(callees[start])))] if start not in rank else []
        rank.setdefault(start, None)
        while stack:
            key, rest = stack[-1]
            other = next((o for o in rest if o not in rank), None)
            if other is None:
                rank[key] = len(rank)
                stack.pop()
            else:
                rank[other] = None
                stack.append((other, iter(sorted(callees[other]))))
    order = sorted(rank, key=lambda k: rank[k])
    return {key: i for i, key in enumerate(order)}


def settle(library, visit):
    """Call 'visit' for each function, and again for what calls one for which it returned True."""
    waiting = [(rank, key) for key, rank in library.rank.items()]
    heapq.heapify(waiting)
    queued = set(library.rank)
    while waiting:
        _, key = heapq.heappop(waiting)
        queued.discard(key)
        if visit(key):
            for caller in library.callers[key] - queued:
                heapq.heappush(waiting, (library.rank[caller], caller))
                queued.add(caller)


# ---- places ----

NOWHERE = (None, ())


class Places:
    """Where each pointer of a function leads, as far as its definition says."""

    def __init__(self, library, function):
        self.library = library
        self.function = function
        self.known = {}
        self.parameter = {p: i for i, p in enumerate(function.params) if p}

    def of(self, register):
        if register is None or register.startswith("@"):
            return NOWHERE
        if register in self.known:
            return self.known[register]
        self.known[register] = NOWHERE  # while it is being worked out
        self.known[register] = found = self.find(register)
        return found

    def find(self, register):
        if register in self.parameter:
            index = self.parameter[register]
            return (("parameter", index, "result") if index == self.function.result else ("parameter", index), ())
        item = self.function.defs.get(register)
        if item is None:
            return NOWHERE
        if item[0] == "alloca":
            return (("local", register), ())
        if item[0] == "address":
            root, path = self.of(item[2])
            return normal((root, path + (item[3],) if item[3] else path))
        if item[0] == "load":
            origin = self.function.defs.get(item[2])
            if origin and origin[0] == "alloca":
                return self.same([v for v in self.function.stores[item[2]] if v is not None])
            return NOWHERE
        if item[0] == "choice":
            return self.same([v for v in item[2] if v is not None])
        return NOWHERE

    def same(self, registers):
        found = {self.of(r) for r in registers}
        return found.pop() if len(found) == 1 else NOWHERE

    def struct(self, register):
        """The struct that a pointer leads to, or None."""
        root, path = self.of(register)
        if path:
            return self.library.member.get(path[-1], (None, False))[0]
        if root and root[0] == "parameter":
            return self.function.param_types.get(root[1])
        item = self.function.defs.get(register)
        if item and item[0] == "load" and item[2] and not item[2].startswith("@"):
            path = self.of(item[2])[1]
            if path:
                return self.library.member.get(path[-1], (None, False))[0]
        return None

    def slot(self, register):
        """The local variable, or its field, that a pointer leads to, or None."""
        root, path = self.of(register)
        return (root[1], path) if root and root[0] == "local" else None

    def indexed(self, register):
        """Whether a pointer can be to a different element each time that it is used."""
        for _ in range(50):
            item = self.function.defs.get(register)
            if item is None:
                return False
            if item[0] == "address":
                if item[4]:
                    return True
                register = item[2]
            elif item[0] == "load":
                given = self.function.stores.get(item[2], ())
                if len(given) != 1:
                    return True
                register = given[0]
            elif item[0] == "choice" and len(item[2]) == 1:
                register = item[2][0]  # what a note on a field goes through
            else:
                return item[0] != "alloca"
        return True

    def moved(self, register):
        """Whether an index was applied on the way, so that a store there replaces only part."""
        item = self.function.defs.get(register)
        while item and (item[0] == "address" or item[0] == "choice" and len(item[2]) == 1):
            if item[0] == "address" and item[4]:
                return True
            item = self.function.defs.get(item[2] if item[0] == "address" else item[2][0])
        return False


def normal(place):
    """A place, without what leads to the writer or the reader that it is in."""
    root, path = place
    if root and (root[0] == "local" or len(root) == 3):
        return place
    for i, field in enumerate(path[1:], 1):
        if field.split(".", 1)[0] in SINGLE:
            return (None, path[i:][-LONGEST_PATH:])
    if len(path) > LONGEST_PATH:
        return (None, path[-LONGEST_PATH:])
    return place


def owners(library, place):
    """The places that own what the pointer kept in 'place' can point into."""
    root, path = place
    into = library.into.get(path[-1])
    return [(root, path[:-1] + (owner,)) for owner in sorted(into)] if into else [place]


def alias(a, b):
    """Whether two places can be one. Two parameters are taken to differ."""
    if a[0] is None and b[0] is None:
        long, short = (a[1], b[1]) if len(a[1]) >= len(b[1]) else (b[1], a[1])
        return bool(short) and long[len(long) - len(short):] == short
    if a[0] is None or b[0] is None:
        rooted, other = (b, a) if a[0] is None else (a, b)
        return rooted[0][0] != "local" and bool(rooted[1]) and bool(other[1]) and starts(rooted[1], other[1])
    return a[0] == b[0] and (starts(a[1], b[1]) if a[1] and b[1] else a[1] == b[1])


def starts(a, b):
    return a[: len(b)] == b or b[: len(a)] == a


def shown(place):
    path = place[1]
    return ".".join([path[0]] + [field.split(".", 1)[1] for field in path[1:]]) if path else "what it was given"


# ---- pointers into memory that was freed or moved ----


class PlaceSets:
    """Sets of places as the bits of integers."""

    def __init__(self):
        self.places = []
        self.bits = {}
        self.anywhere = 0  # those that start at no parameter or variable
        self.masks = {}

    def bit(self, place):
        found = self.bits.get(place)
        if found is None:
            found = self.bits[place] = 1 << len(self.places)
            self.places.append(place)
            if place[0] is None:
                self.anywhere |= found
        return found

    def each(self, mask):
        while mask:
            low = mask & -mask
            yield self.places[low.bit_length() - 1]
            mask ^= low

    def meets(self, place, mask):
        """Whether 'place' can be one of a set."""
        known, count = self.masks.get(place, (0, 0))
        if count < len(self.places):
            for i in range(count, len(self.places)):
                if alias(place, self.places[i]):
                    known |= 1 << i
            self.masks[place] = (known, len(self.places))
        return known & mask != 0


class Summary:
    """What a caller has to know of a function."""

    def __init__(self):
        self.kills = 0  # places whose memory it can free or move
        self.frees = frozenset()  # arguments that it frees
        self.leaves = frozenset()  # places that it leaves with the address of what it freed
        self.fills = 0  # places that it gives something else
        self.late = {}  # argument -> places that it uses the argument after freeing
        self.returns = frozenset()  # what the pointer it returns leads into
        self.keeps = frozenset()  # (what, argument, path): kept in what the argument points to
        self.escapes = frozenset()  # (argument, field): kept in a field
        self.swaps = frozenset()  # (pair of places that it swaps, whether it always does)
        self.noted = False  # whether that is from a note, and not from what it calls
        self.gives = False  # whether what it returns is the caller's
        self.resets = set()  # arguments whose struct it overwrites first
        self.version = 0


# What a pointer can lead into the memory of. Each is
#   ("place", place, line taken, None or how it was lost), or
#   ("argument", index, places freed so far, None or how it was lost).
NOTHING = frozenset()


def together(a, b):
    """What a pointer leads into that is one or the other, with no loan in there twice."""
    if a == b or not b:
        return a
    if len(b) == 1 and not a:
        return b
    kept = {}
    for loan in sorted(a | b, key=lambda l: l[3] or (0, "")):
        if loan[0] == "argument":
            name = ("argument", loan[1], loan[3] is None)
            before = kept.get(name)
            kept[name] = (*before[:2], before[2] | loan[2], before[3]) if before else loan
        else:
            kept.setdefault((*loan[:3], loan[3] is None), loan)
    return frozenset(kept.values())


class Loans:
    def __init__(self, library):
        self.library = library
        self.sets = PlaceSets()
        self.summaries = {k: Summary() for k in library.functions}
        self.places = {k: Places(library, f) for k, f in library.functions.items()}
        self.reports = set()
        self.used = set()
        self.reporting = False
        self.owned = {field for field, notes in library.fields.items() if "owned" in notes}
        self.freed = {}
        self.shared = {}
        self.pairs = []
        for key, function in library.functions.items():
            self.shared[key] = between_blocks(function)
            for item in function.blocks[function.order[0]]:
                if item[0] in ("copy", "touch"):
                    root, path = self.places[key].of(item[1])
                    if root and root[0] == "parameter" and not path:
                        self.summaries[key].resets.add(root[1])
            for note in library.notes.get(function.name, ()):
                kind, _, text = note.partition(":")
                if kind == "moves":
                    self.summaries[key].kills |= self.sets.bit(self.expression(function, text))
                elif kind == "gives":
                    self.summaries[key].gives = True
                elif kind == "swaps":
                    self.summaries[key].swaps |= {(len(self.pairs), True)}
                    self.summaries[key].noted = True
                    self.pairs.append(tuple(self.expression(function, t.strip())[1] for t in text.split(",")))

    def run(self):
        def visit(key):
            before = self.summaries[key].version
            self.function(key)
            return self.summaries[key].version != before

        settle(self.library, visit)
        self.reporting = True
        for key in self.library.functions:
            self.function(key)
        for field, (file, line) in sorted(self.freed.items()):
            if field not in self.owned:
                self.reports.add((file, line, f"frees {field}, which is not marked RWS_OWNED"))
        for field in sorted(self.owned - set(self.freed)):
            self.reports.add(("rws-borrows.h", 0, f"{field} is marked RWS_OWNED, but nothing frees it"))

    def expression(self, function, text):
        """The place that a note names, as in w->scratch."""
        name, *fields = re.split(r"->|\.", text.replace(" ", ""))
        index = function.param_names.get(name)
        if index is None:
            raise SystemExit(f"{function.file}: {function.name}() has no parameter '{name}', which its note names")
        struct, path = function.param_types.get(index), ()
        for field in fields:
            path += (f"{struct}.{field}",)
            if path[-1] not in self.library.member:
                raise SystemExit(f"{function.file}: no field {path[-1]}, which the note on {function.name}() names")
            struct = self.library.member[path[-1]][0]
        return normal((("parameter", index), path))

    # -- one function

    def function(self, key):
        self.key = key
        self.f = f = self.library.functions[key]
        self.p = self.places[key]
        self.summary = self.summaries[key]
        self.given = {p: frozenset([("argument", i, 0, None)]) for i, p in enumerate(f.params) if p}
        states = {f.order[0]: ({}, 0, NOTHING, NOTHING)}
        place = {name: i for i, name in enumerate(f.order)}
        waiting = [0]
        while waiting:
            block = f.order[heapq.heappop(waiting)]
            state = self.block(block, states[block])
            for target in f.successors.get(block, ()):
                merged = self.join(states.get(target), state)
                if merged is not None:
                    states[target] = merged
                    if place[target] not in waiting:
                        heapq.heappush(waiting, place[target])

    @staticmethod
    def join(old, new):
        """The two states as one, or None if that is the old one."""
        if old is None:
            return new
        slots, changed = old[0], False
        for slot, value in new[0].items():
            before = slots.get(slot, NOTHING)
            both = together(before, value)
            if both != before:
                if not changed:
                    slots, changed = dict(slots), True
                slots[slot] = both
        killed, freed, swapped = old[1] | new[1], old[2] | new[2], old[3]
        if new[3] != swapped:
            both = old[3] & new[3]
            swapped = both | {(pair, False) for pair, _ in (old[3] | new[3]) - both}
        if not changed and (killed, freed, swapped) == old[1:]:
            return None
        return (slots, killed, freed, swapped)

    def add(self, name, value):
        """Something more for the callers to know."""
        before = getattr(self.summary, name)
        after = before | value
        if after != before:
            setattr(self.summary, name, after)
            self.summary.version += 1

    def report(self, line, message):
        if not self.trusts(line) and self.reporting:
            self.reports.add((self.f.file, line, message))

    def trusts(self, line):
        """Whether a line is under an RWS_TRUSTED(), which then was needed."""
        trust = self.f.trust(line)
        if trust:
            self.used.add(trust)
        return trust is not None

    def value(self, register):
        if register is None or register[0] == "@":
            return NOTHING
        return self.values.get(register, NOTHING)

    def set(self, register, value):
        if value:
            self.values[register] = value
        else:
            self.values.pop(register, None)

    def use(self, register, line, how):
        for loan in self.value(register):
            if loan[0] == "address":
                self.report(line, f"{how} what {loan[1][1][-1]} has, which is only an address to compare")
            elif loan[3] is not None:
                self.report(line, f"{how} {self.describe(loan)}")
            elif loan[0] == "argument" and loan[2] and not self.trusts(line):
                before = self.summary.late.get(loan[1], 0)
                if loan[2] | before != before:
                    self.summary.late[loan[1]] = loan[2] | before
                    self.summary.version += 1

    @staticmethod
    def describe(loan):
        lost, by = loan[3]
        if loan[0] == "argument":
            return f"an argument that {by} freed on line {lost}"
        return f"a pointer into {shown(loan[1])}, taken on line {loan[2]}, after {by} on line {lost}"

    def kill(self, mask, line, by):
        """What the places of a set owned is no longer there."""
        if not mask:
            return
        self.killed |= mask
        meets, how = self.sets.meets, (line, by)

        def lost(loan):
            if loan[0] in ("address", "gone"):
                return loan
            if loan[0] == "place":
                return (*loan[:3], how) if loan[3] is None and meets(loan[1], mask) else loan
            return loan if loan[2] | mask == loan[2] else ("argument", loan[1], loan[2] | mask, loan[3])

        self.change(lost)

    def kill_argument(self, index, line, by):
        self.freed_arguments |= {index}
        self.change(lambda l: (*l[:3], (line, by)) if l[0] == "argument" and l[1] == index and l[3] is None else l)

    def change(self, function):
        for values in (self.slots, self.values):
            for name, value in values.items():
                if value:
                    values[name] = together(NOTHING, frozenset(map(function, value)) - {None})

    def free(self, register, line, by):
        """Free what a pointer leads to."""
        value = [loan for loan in self.value(register) if loan[0] != "address"]
        item = self.f.defs.get(register)
        for loan in value:
            if loan[0] == "place":
                if loan[1][1]:
                    self.freed.setdefault(loan[1][1][-1], (self.f.file, line))
                self.kill(self.sets.bit(loan[1]), line, by)
                if len(value) == 1 and item and item[0] == "load" and self.p.of(item[2]) == loan[1] and not self.p.indexed(item[2]):
                    self.leave_gone(loan[1], line, by)
            else:
                self.kill_argument(loan[1], line, by)

    def gone(self, place):
        """How what a place has the address of was lost, or None."""
        for mark in self.slots.get(("gone", place), ()):
            return mark[3]
        return None

    def leave_gone(self, place, line, by):
        if place[0] is None and (not place[1] or place[1][0].split(".", 1)[0] not in SINGLE):
            return  # any struct of its kind
        self.slots["gone", place] = frozenset([("gone", place, line, (line, by))])

    def fill(self, register, whole=False):
        """Something else is stored where a pointer leads."""
        root, path = self.p.of(register)
        if not path and not (root and root[0] == "parameter"):
            return
        for place in self.through((root, path)):
            if place[0] is None or place[0][0] == "parameter":
                bit = self.sets.bit(place)
                if self.summary.fills & bit == 0:
                    self.summary.fills |= bit
                    self.summary.version += 1
            self.refill(place, whole)

    def refill(self, place, whole):
        for mark in [m for m in self.slots if m[0] == "gone"]:
            if mark[1] == place or whole and mark[1][0] == place[0] and starts(mark[1][1], place[1]):
                del self.slots[mark]

    def through(self, place):
        """A place as it was called before the function swapped it with another.

        Both, where it only may have."""
        found = {place}
        for pair, always in self.swapped if place[1] else ():
            for a, b in (self.pairs[pair], self.pairs[pair][::-1]):
                if place[1][-len(a):] == a:
                    other = (place[0], place[1][: -len(a)] + b)
                    found = {other} if always else {place, other}
                    break
        return found

    def swap(self, pairs):
        """Swap each of some pairs, or put them back."""
        now = dict(self.swapped)
        for pair, always in pairs:
            if now.get(pair) is False or not always:
                now[pair] = False
            elif pair in now:
                del now[pair]
            else:
                now[pair] = True
        self.swapped = frozenset(now.items())

    def related(self, field, place):
        """Whether 'field' is where a pointer into 'place' belongs."""
        owner = place[1][-1] if place[1] else None
        return field == owner or owner not in self.owned or owner in self.library.into.get(field, ())

    def keep(self, value, register, line, inside=()):
        """A pointer is stored where 'register' leads, which is no local variable."""
        root, path = self.p.of(register)
        path += inside
        if path and path[-1] in self.library.address or self.summary.noted:
            return
        value = [loan for loan in value if loan[0] != "address"]
        if path and path[-1] in self.library.inside:
            leads = {loan[1] for loan in self.value(register)}
            value = [loan for loan in value if loan[1] not in leads]
        for loan in value:
            what = loan[1]
            if path and loan[0] == "place" and self.related(path[-1], what):
                continue
            holders = [root[1]] if root and root[0] == "parameter" else []
            if path and path[0].split(".", 1)[0] in SINGLE and len(root or ()) != 3:
                holders = []  # nothing that the caller has only for the moment
            elif not holders and not path:
                holders = [h[1] for h in self.value(register) if h[0] == "argument"]
            if holders and not self.trusts(line):
                self.add("keeps", frozenset(((loan[0], what), h, path) for h in holders))
            elif path and loan[0] == "argument":
                if not self.trusts(line):
                    self.add("escapes", {(what, path[-1])})
            elif path:
                self.report(line, f"{path[-1]} keeps a pointer into {shown(what)}")

    # -- one block

    def block(self, block, state):
        self.slots, self.killed, self.freed_arguments, self.swapped = dict(state[0]), *state[1:]
        self.values = dict(self.given)
        for register in self.shared[self.key]:
            self.set(register, self.slots.get((register, ()), NOTHING))
        items = self.f.blocks[block]
        for at, item in enumerate(items):
            kind = item[0]
            if kind == "load":
                self.load(item)
            elif kind == "store":
                self.store(item)
            elif kind == "address":
                self.set(item[1], self.value(item[2]))
            elif kind == "choice" and item[3]:
                self.set(item[1], self.slots.get((item[1], ()), NOTHING))
            elif kind == "choice":
                self.set(item[1], NOTHING.union(*(self.value(v) for v in item[2])))
            elif kind == "copy":
                self.copy(item)
            elif kind == "new":
                self.slots = {slot: v for slot, v in self.slots.items() if slot[0] != item[1]}
            elif kind == "touch":
                if self.p.slot(item[1]) is None:
                    self.use(item[1], item[2], "clears")
                    self.fill(item[1], True)
            elif kind == "call":
                self.call(item, at + 1 == len(items) or items[at + 1][0] != "unreachable")
            elif kind == "ret":
                self.leave(item)
        for register in self.shared[self.key]:
            self.slots[register, ()] = self.values.get(register, NOTHING)
        for target in self.f.successors.get(block, ()):
            for item in self.f.blocks[target]:
                if item[0] == "choice" and item[3]:
                    came = item[2][item[3].index(block)] if block in item[3] else None
                    self.slots[item[1], ()] = self.value(came)
        return (self.slots, self.killed, self.freed_arguments, self.swapped)

    def load(self, item):
        _, result, pointer, is_pointer, line = item
        slot = self.p.slot(pointer)
        if slot is not None:
            if is_pointer:
                self.set(result, together(self.slots.get(slot, NOTHING), self.slots.get((slot[0], None), NOTHING)))
            return
        self.use(pointer, line, "reads through")
        if is_pointer and pointer is not None and pointer[0] != "@":
            place = self.p.of(pointer)
            if place[1] and place[1][-1] in self.library.inside:
                self.set(result, self.value(pointer))
            elif place[1] or place[0] and place[0][0] == "parameter":
                self.values[result] = self.taken(place, line)

    def store(self, item):
        _, value, pointer, line, is_pointer = item
        slot = self.p.slot(pointer)
        if slot is None:
            self.use(pointer, line, "writes through")
            if is_pointer:
                self.keep(self.value(value), pointer, line)
                self.let_go(pointer)
                self.fill(pointer)
        elif is_pointer:
            new = self.value(value)
            if any(loan[3] for loan in new) and self.trusts(line):
                new = frozenset((*loan[:3], None) for loan in new)
            self.slots[slot] = together(self.slots.get(slot, NOTHING), new) if self.p.moved(pointer) else new

    def let_go(self, pointer):
        """A field gets another pointer, so what it had is for whoever has that now."""
        place = self.p.of(pointer)
        if not place[1] or place[1][-1] not in self.owned or self.p.moved(pointer) or self.summary.noted:
            return
        places = self.through(place)
        self.change(lambda l: None if l[0] == "place" and l[1] in places and l[3] is None else l)

    def copy(self, item):
        _, dest, source, line = item
        to, origin = self.p.slot(dest), self.p.slot(source)
        if to is None:
            self.use(dest, line, "writes through")
            self.fill(dest, True)
        if origin is None:
            self.use(source, line, "reads through")
        if origin is not None:
            for (variable, path), value in list(self.slots.items()):
                if variable != origin[0] or path is None or path[: len(origin[1])] != origin[1]:
                    continue
                rest = path[len(origin[1]):]
                if to is not None:
                    self.slots[(to[0], to[1] + rest)] = value
                elif rest:
                    self.keep(value, dest, line, rest)
        elif to is not None:
            struct = self.p.struct(source) or self.p.struct(dest)
            root, path = self.p.of(source)
            for name, _, is_pointer in self.library.structs.get(struct, ()):
                if is_pointer:
                    field = f"{struct}.{name}"
                    inside = field in self.library.inside
                    value = self.value(source) if inside else self.taken((root, path + (field,)), line)
                    self.slots[(to[0], to[1] + (field,))] = value

    def taken(self, place, line):
        """What a pointer read from 'place' leads into."""
        if not place[1]:
            found = {place}
        elif place[1][-1] in self.library.address:
            return frozenset([("address", place, line, None)])
        else:
            found = set().union(*(self.through(normal(p)) for p in owners(self.library, place)))
        return frozenset(("place", p, line, self.gone(p)) for p in found)

    def places_of(self, place, item):
        """Where a place of what is called can be, as this function knows it."""
        root, path = place
        if root is None:
            return self.through(place)
        if root[0] != "parameter" or root[1] >= len(item[3]):
            return set()
        base, start = self.p.of(item[3][root[1]])
        return self.through(normal((base, start + path)))

    def places_for(self, mask, item):
        """The same for a set of them."""
        sets = self.sets
        result = 0 if self.swapped else mask & sets.anywhere
        for place in sets.each(mask if self.swapped else mask & ~sets.anywhere):
            for known in self.places_of(place, item):
                result |= sets.bit(known)
        return result

    def call(self, item, returns):
        _, result, target, arguments, line, _, _ = item
        name = target[1:]
        if name in FREES:
            self.use(arguments[0], line, "frees")
            self.free(arguments[0], line, f"{name}()")
            return
        for argument in arguments:
            if argument and self.p.slot(argument) is None:
                self.use(argument, line, f"passes to {name}()" if target[0] == "@" else "passes on")
        if not returns:
            return
        returned = NOTHING
        entered = [(t[1], item) for t in self.library.calls[id(item)] if t[0] == "library"]
        entered += [(key, called) for key, called, _ in self.library.handed[id(item)]]
        for key, called in entered:
            returned = together(returned, self.enter(self.library.functions[key], self.summaries[key], called))
        if result:
            self.set(result, returned)

    def enter(self, other, summary, item):
        """What a call of 'other' does to the pointers here. Returns what its result leads into."""
        _, _, _, arguments, line, _, _ = item
        called = f"{other.name}()"
        given = [self.value(a) for a in arguments]
        for index, mask in summary.late.items():
            if index >= len(arguments):
                continue
            lost = None
            for loan in self.value(arguments[index]):
                if loan[0] == "place" and loan[3] is None:
                    lost = self.places_for(mask, item) if lost is None else lost
                    if self.sets.meets(loan[1], lost):
                        self.report(line, f"passes a pointer into {shown(loan[1])}, taken on line {loan[2]}, "
                                          f"to {called}, which uses it after freeing or moving that")
        self.kill(self.places_for(summary.kills, item), line, called)
        for place in self.sets.each(summary.kills & ~self.sets.anywhere):
            if not place[1]:  # freed through a pointer to where it is kept
                for known in self.places_of(place, item):
                    if known[1]:
                        self.freed.setdefault(known[1][-1], (self.f.file, line))
        for known in self.sets.each(self.places_for(summary.fills, item)):
            self.refill(known, True)
        for place in summary.leaves:
            if place[0] is None or not self.p.indexed(arguments[place[0][1]]):
                for known in self.places_of(place, item):
                    self.leave_gone(known, line, called)
        for index in summary.resets:
            slot = self.p.slot(arguments[index])
            if slot is not None and not slot[1] and not self.p.moved(arguments[index]):
                self.slots = {s: v for s, v in self.slots.items() if s[0] != slot[0]}
        for index in summary.frees:
            if index < len(arguments):
                self.free(arguments[index], line, called)

        def known(kind, what):
            if kind == "argument":
                return given[what] if what < len(given) else NOTHING
            return frozenset(("place", place, line, None) for place in self.places_of(what, item))

        for (kind, what), index, path in summary.keeps:
            if index >= len(arguments):
                continue
            slot = self.p.slot(arguments[index])
            if slot is not None:
                kept = (slot[0], slot[1] + path if path else None)
                self.slots[kept] = together(self.slots.get(kept, NOTHING), known(kind, what))
            else:
                self.keep(known(kind, what), arguments[index], line, path)
        for index, field in () if summary.escapes and self.trusts(line) else summary.escapes:
            for loan in known("argument", index):
                if loan[0] == "address":
                    continue
                if loan[0] == "argument":
                    self.add("escapes", {(loan[1], field)})
                elif not self.related(field, loan[1]):
                    self.report(line, f"{called} leaves a pointer into {shown(loan[1])} in {field}")
        self.swap(summary.swaps)
        return NOTHING if summary.gives else NOTHING.union(*(known(*r) for r in summary.returns))

    def leave(self, item):
        _, register, line = item
        if not self.summary.noted:
            for place in self.sets.each(self.killed & ~self.sets.anywhere):
                if place[0][0] == "local":
                    self.killed &= ~self.sets.bit(place)
            self.add("kills", self.killed)
        self.add("frees", self.freed_arguments)
        self.add("leaves", {m[1] for m in self.slots if m[0] == "gone" and (m[1][0] is None or m[1][0][0] == "parameter")})
        for loan in self.value(register):
            if loan[3] is not None:
                self.report(line, f"returns {self.describe(loan)}")
            if loan[0] == "argument" or loan[0] == "place" and (loan[1][0] is None or loan[1][0][0] == "parameter"):
                self.add("returns", {(loan[0], loan[1])})
        if not self.summary.noted:
            self.add("swaps", self.swapped)


def between_blocks(function):
    """The registers that a block uses and another defines, parameters aside."""
    home, shared = {}, set()
    for name in function.order:
        for item in function.blocks[name]:
            if item[0] in ("load", "address", "choice", "call") and item[1]:
                home[item[1]] = name
    for name in function.order:
        for item in function.blocks[name]:
            for part in item[1:4]:
                for register in part if isinstance(part, tuple) else (part,):
                    if isinstance(register, str) and home.get(register, name) != name:
                        shared.add(register)
    return shared


# ---- pointers into R's vectors when R code runs ----


class Lending:
    """Whether a writer can have something lent to it at each call that runs R code."""

    def __init__(self, library, places):
        self.library = library
        self.places = places
        self.lends, self.settles = {}, set()
        for name, notes in library.notes.items():
            for note in notes:
                kind, _, text = note.partition(":")
                for key in library.by_name.get(name, ()):
                    if kind == "lends":
                        self.lends[key] = self.parameter(key, text)
                    elif kind == "settles":
                        self.settles.add(key)
        # whether something is lent once a function returns, by whether anything was before
        self.after = {key: [False, False] for key in library.functions}
        self.lent = {key: set() for key in library.functions}  # parameters that it leaves with something
        self.entered = {}  # what is called with something lent, and from where
        self.runs_code = set()
        self.reports = set()
        self.used = set()
        self.calls = {key: self.outline(function) for key, function in library.functions.items()}

    def parameter(self, key, name):
        index = self.library.functions[key].param_names.get(name)
        if index is None:
            raise SystemExit(f"{key}() has no parameter '{name}', which its note names")
        return index

    def outline(self, function):
        """The calls of each block that matter here: (item, what it reaches, whether it returns)."""
        library, result = self.library, {}
        for name in function.order:
            items, calls = function.blocks[name], []
            for at, item in enumerate(items):
                if item[0] == "ret":
                    calls.append((item, None, True))
                elif item[0] == "call":
                    targets = library.calls[id(item)] + [("library", *handed) for handed in library.handed[id(item)]]
                    if any(t[0] == "library" or t[0] == "R" and t[1] == "code" for t in targets):
                        calls.append((item, targets, at + 1 == len(items) or items[at + 1][0] != "unreachable"))
            result[name] = calls
        return result

    def holder(self, key, item, index):
        """True if an argument belongs to a writer, an index if to a parameter, or None."""
        argument = item[3][index] if index < len(item[3]) else None
        places = self.places[key]
        root, path = places.of(argument)
        structs = [field.split(".", 1)[0] for field in path] + [places.struct(argument)]
        if HOLDER in structs:
            return True
        if any(s in SINGLE for s in structs):
            return None
        return root[1] if root and root[0] == "parameter" else True

    def effect(self, key, item, target, lent):
        """Whether something is lent after a call."""
        other = target[1]
        if other in self.settles:
            return False
        after = self.after[other][lent] or (other in self.lends and lent)
        for index in {self.lends[other]} if other in self.lends else self.lent[other]:
            holder = self.holder(key, item, index)
            if holder is True:
                after = True
            elif holder is not None and holder not in self.lent[key]:
                self.lent[key].add(holder)
                self.changed = True
        return after

    def walk(self, key, lent, visit=None):
        """Whether something can be lent on return. 'visit' sees each call, with whether it is there."""
        function, calls = self.library.functions[key], self.calls[key]
        states, waiting, result = {function.order[0]: lent}, [function.order[0]], False

        def block(name, lent, visit):
            nonlocal result
            for item, targets, returns in calls[name]:
                if targets is None:
                    result = result or lent
                    continue
                called = [t for t in targets if len(t) == 2 or t[0] != "library"]
                if visit and returns:
                    visit(item, called, lent)
                after = [self.effect(key, item, t, lent) for t in called if t[0] == "library"]
                if after:
                    lent = any(after)
                # then what the call was handed, in turn
                for target in targets:
                    if target[0] == "library" and len(target) == 4:
                        if visit and returns:
                            visit(item, [target], lent)
                        after = self.effect(key, target[2], target, lent)
                        lent = after if target[3] else lent or after
            return lent

        while waiting:
            name = waiting.pop()
            out = block(name, states[name], None)
            for target in function.successors.get(name, ()):
                if target not in states or (out and not states[target]):
                    states[target] = out
                    waiting.append(target)
        if visit:
            for name, value in states.items():
                block(name, value, visit)
        return result

    def dangerous(self, targets):
        return [t for t in targets if t[0] == "R" and t[1] == "code" or t[0] == "library" and t[1] in self.runs_code]

    def run(self):
        library = self.library

        def summarize(key):
            self.changed = False
            for lent in (False, True):
                if key not in self.settles and not self.after[key][lent] and self.walk(key, lent):
                    self.after[key][lent] = self.changed = True
            return self.changed

        def runs(key):
            if key in self.runs_code or not any(
                targets and self.dangerous(targets) for calls in self.calls[key].values() for _, targets, _ in calls
            ):
                return False
            self.runs_code.add(key)
            return True

        settle(library, summarize)
        settle(library, runs)

        waiting, done, sites = sorted(library.functions), {}, set()
        while waiting:
            key = waiting.pop()
            lent = key in self.entered
            if done.get(key) == lent or key in self.settles or key not in self.runs_code:
                continue
            done[key] = lent

            def visit(item, targets, lent, key=key):
                dangerous = self.dangerous(targets) if lent else ()
                trust = dangerous and library.functions[key].trust(item[4])
                if trust:
                    self.used.add(trust)
                    return
                for target in dangerous:
                    if target[0] == "R":
                        sites.add((key, item[4], target[2]))
                    elif target[1] not in self.entered and target[1] not in self.settles:
                        self.entered[target[1]] = (key, item[4])
                        waiting.append(target[1])

            self.walk(key, lent, visit)
        for key, line, name in sites:
            trail, at = "", key
            for _ in range(8):
                if at in self.entered:
                    at, called = self.entered[at]
                    caller = library.functions[at]
                    trail += f"\n    called by {caller.name}() at {caller.file}:{called}"
            self.reports.add((library.functions[key].file, line,
                              f"runs R code through {name} while a writer can have pointers into R's vectors{trail}"))


# ---- putting it together ----


def read_effects(path):
    """What each entry point can do, and how each is known to call the functions it is handed."""
    effects, hands = {}, {}
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        words = line.split("#", 1)[0].split()
        if not words:
            continue
        kind, *names = words
        if kind in ("code", "altrep", "quiet"):
            effects.update((name, kind) for name in names)
        elif kind == "hands":
            turns = []
            for turn in names[1:]:
                index, maybe, given = re.fullmatch(r"(\d+)(\??)\(([-\d,]*)\)", turn).groups()
                turns.append((int(index), not maybe, tuple(int(g) if g != "-" else None for g in given.split(","))))
            hands[names[0]] = turns
        else:
            raise SystemExit(f"{path}: unknown effect '{kind}'")
    return effects, hands


def trusts(library):
    return {(f.file, line, reason) for f in library.functions.values() for line, _, reason in f.trusted}


def check(sources, flags, effects, clang="clang", stats=False):
    """Every report on 'sources', as (file, line, message), in order."""
    with tempfile.TemporaryDirectory() as directory:
        jobs = [(clang, s, flags, os.path.join(directory, f"{Path(s).stem}.ll")) for s in sources]
        if len(jobs) == 1:
            modules = [compile_module(jobs[0])]
        else:
            with ProcessPoolExecutor(min(len(jobs), max(1, (os.cpu_count() or 2) // 2), 8)) as pool:
                modules = list(pool.map(compile_module, jobs))
    return examine(modules, effects, stats)


def examine(modules, effects, stats=False):
    """The same for sources that are already read."""
    library = Library(modules, effects)
    loans = Loans(library)
    loans.run()
    lending = Lending(library, loans.places)
    lending.run()

    reports = set(library.problems) | loans.reports | lending.reports
    for file, line, name in library.unknown:
        reports.add((file, line, f"{name}() calls through a pointer that nothing was found for"))
    for trust in trusts(library) - loans.used - lending.used:
        reports.add((trust[0], trust[1], f"nothing here needs RWS_TRUSTED(\"{trust[2]}\")"))
    if stats:
        blocks = sum(len(f.order) for f in library.functions.values())
        calls = [t for v in library.calls.values() for t in v if t[0] == "R"]
        print(f"{len(library.functions)} functions, {blocks} blocks, {len(calls)} calls into R")
        print(f"{len(lending.runs_code)} functions can run R code, {len(lending.entered)} of them with something lent")
        print(f"{len(loans.owned)} fields own memory, {len(library.into)} point into it, {len(trusts(library))} calls are trusted")
        print(f"{sum(t[1] == 'altrep' for t in calls)} calls can run the methods of an ALTREP object, which are not checked")
    return sorted(reports)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--clang", default=os.environ.get("CLANG", "clang"))
    parser.add_argument("--stats", action="store_true")
    options = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    listed = (root / "cmake" / "sources.txt").read_text().split()
    # Zstandard is not ours to annotate, and calls nothing of R's
    sources = [root / s for s in listed if not s.endswith("rws-zstd.c")]
    flags = ["-std=gnu99", f"-I{root / 'inst' / 'include'}"]
    reports = check(sources, flags, read_effects(root / "tools" / "borrows-r.txt"), options.clang, options.stats)
    for file, line, message in reports:
        print(f"{file}:{line}: {message}")
    print(f"{len(reports)} reported" if reports else "nothing to report")
    return 1 if reports else 0


if __name__ == "__main__":
    sys.exit(main())
