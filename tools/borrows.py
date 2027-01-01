"""Checks the pointers of the library: see borrows.md.

Run from the repository root, with clang on PATH:

    python tools/borrows.py

Exits with 1 if anything is reported, which includes code that it cannot
read. --clang names another clang, --flags has more flags for it, and --stats
says how much was looked at.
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

# stands for the register of a value that R gives to what it calls
UNKNOWN = "%?"

# Instructions that make a number of numbers. Any other that is not followed
# below is reported, as it could carry a pointer.
OF_NUMBERS = set("""
  add sub mul udiv sdiv urem srem shl lshr ashr and or xor zext sext trunc freeze icmp
  fadd fsub fmul fdiv frem fneg fcmp fpext fptrunc fptosi fptoui sitofp uitofp bitcast ptrtoint
  extractelement insertelement shufflevector extractvalue insertvalue phi select ret
""".split())

TRUSTED = "rws_trusted"
TRUSTED_PLAIN = "rws_trusted_plain"
ASKS_ONLY = "rws_asks_only"
ATTRIBUTES_ASK = "rws_attributes_ask"
KNOWN_PLAIN = "rws_known_plain"

STATEMENTS = {TRUSTED, TRUSTED_PLAIN, ASKS_ONLY, ATTRIBUTES_ASK, KNOWN_PLAIN}

# The types of R whose objects can be ALTREP: vectors, by TYPEOF().
VECTORS = {10, 13, 14, 15, 16, 19, 24}

# The struct that lent pointers matter to, and those whose fields are the same
# place however long the way that leads there.
HOLDER = "rws_writer"
SINGLE = ("rws_writer", "rws_reader")

# A path of more fields than this keeps its last ones.
LONGEST_PATH = 5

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
        self.line = self.last = 0  # where it starts, and ends
        self.param_names = {}
        self.param_types = {}
        self.signature = None
        self.blocks = {}
        self.successors = {}
        self.order = []
        self.defs = {}
        self.stores = defaultdict(list)  # what each local variable is given
        self.path = file  # with the directory
        self.trusted = []  # (line of the note, last line of the statement after it, reason)
        self.declared = []  # (register of a parameter, what debug information says of it)
        self.kinds = {}  # local variable -> its type
        self.made = {}  # register -> the instruction that gives it
        self.numbers = set()  # registers that have a pointer as a number
        self.given = {}  # the register of each parameter, also of a number -> which it is
        self.whole = {}  # register that has a whole struct -> ("memory", where it was read) or ("result", call)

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


def statement_end(path, line):
    """The last line of the statement that follows the one on a line of a source.

    Of an 'if' or a loop, that of what is in its parentheses."""
    text = "\n".join(Path(path).read_text(encoding="utf-8").split("\n")[line:])
    depth = 0
    inside = 0  # of braces that are no block
    for token in re.finditer(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|/\*.*?\*/|//[^\n]*|[(){};]', text, re.S):
        found = token.group(0)
        before = text[: token.start()]
        if found == "{" and (inside or re.search(r"(?:=\s*(?:\([^()]*\))?|\b(?:struct|union|enum)(?:\s+\w+)?)\s*$", before)):
            inside += 1
        elif found == "}" and inside:
            inside -= 1
        elif found == "(":
            depth += 1
        elif found == ")":
            depth -= 1
            if depth == 0 and re.match(r"\s*(?:/\*.*?\*/\s*)*(?:if|for|while|switch)\b", text, re.S):
                break
        elif depth == 0 and not inside and found in ("{", "}", ";"):
            break
    return line + 1 + text.count("\n", 0, token.start())


def bare(symbol):
    return symbol[1:].strip('"')


def has_pointer(text):
    """Whether a type, or an instruction on what is of some types, is about pointers."""
    return re.search(r"\bptr\b", text) is not None


def extent(kind):
    """The bytes that a type takes, and that it is aligned to."""
    if kind in ("ptr", "double"):
        return 8, 8
    if kind == "float":
        return 4, 4
    number = re.fullmatch(r"i(\d+)", kind)
    if number:
        size = max(1, int(number.group(1)) // 8)
        return size, size
    array = re.fullmatch(r"[\[<](\d+) x (.+)[\]>]", kind)
    if array:
        size, aligned = extent(array.group(2))
        return int(array.group(1)) * size, aligned
    parts = layout(kind) if kind.startswith("{") else None
    if not parts:
        raise SystemExit(f"cannot tell the size of the type {kind}")
    return parts[-1][1] + extent(parts[-1][0])[0], max(extent(part)[1] for part, _ in parts)


def layout(kind):
    """The parts of a type that is written out, as (type, bytes from its start)."""
    parts, at = [], 0
    array = re.fullmatch(r"[\[<](\d+) x (.+)[\]>]", kind)
    for part in [array.group(2)] * int(array.group(1)) if array else split_arguments(kind[1:-1]):
        size, aligned = extent(part)
        at += -at % aligned
        parts.append((part, at))
        at += size
    return parts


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

    def depth(self, number):
        """How many pointers lead to what a type points to in the end."""
        count = 0
        while number:
            node = self.nodes.get(number, "")
            if not node.startswith(("!DIDerivedType(", "!DICompositeType(tag: DW_TAG_array_type")):
                break
            count += "DW_TAG_pointer_type" in node
            number = self.ref(number, "baseType")
        return count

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


# what is no pointer to anything
CONSTANT = re.compile(r"null|undef|poison|zeroinitializer|true|false|[-+\d.e]+|0x\w+|inttoptr \(i64 -?\d+ to ptr\)")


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
        self.depths = {}  # field -> how many pointers lead to what it is about
        self.offsets = {}  # (struct, bytes from its start) -> the field that starts there
        self.unread = []  # (file, line, function, what it has that was not understood)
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
        del self.info, self.strings, self.types, self.globals, self.offsets

    # -- types

    def name_structs(self):
        for name, number in self.info.structs.items():
            self.structs[name] = self.info.members(number)
            for member in re.findall(r"!\d+", self.info.nodes.get(self.info.ref(number, "elements"), "")):
                self.depths[f"{name}.{self.info.text(member, 'name')}"] = self.info.depth(self.info.ref(member, "baseType"))
                self.offsets.setdefault((name, self.info.number(member, "offset") // 8), self.info.text(member, "name"))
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
            where = self.info.ref(self.scope, "file")
            path = [(self.info.text(where, key) or "").replace("\\5C", "/").replace("\\", "/") for key in ("directory", "filename")]
            path = os.path.join(*path)
            file = os.path.basename(path)
        function = Function(name, file, " internal " in line[: found.start()])
        function.path = path if subprogram else file
        function.line = self.info.number(self.scope, "line") if self.scope else 0
        returns = re.split(r"\s+", line[: found.start()].strip())[-1]
        kinds = [p.split(" ", 1)[0] for p in parameters if p != "..."]
        function.signature = (returns, tuple(kinds))
        function.params = [p.split(" ")[-1] if p.startswith("ptr") else None for p in parameters if p != "..."]
        function.given = {p.split(" ")[-1]: i for i, p in enumerate(parameters) if p != "..."}
        for i, parameter in enumerate(parameters):
            if " sret(" in parameter:
                function.result = i
        return function

    def finish(self, function):
        for block in function.order:
            items = function.blocks[block]
            for at, item in enumerate(items):
                if item[0] == "choice" and item[3] and any(b not in function.blocks for b in item[3]):
                    items[at] = (*item[:3], tuple(b if b in function.blocks else "entry" for b in item[3]), item[4])
                    if item[1] in function.defs:
                        function.defs[item[1]] = items[at]
            for at, item in enumerate(items):
                if item[0] == "call" and item[2] == "@" + TRUSTED:
                    function.trusted.append((item[4], statement_end(function.path, item[4]), item[6]))
                if item[0] == "store" and item[4]:
                    function.stores[item[2]].append(item[1])
                if item[0] == "ret":
                    function.last = max(function.last, item[2])
        # Not by its number: a struct can come in as several, or be returned in one.
        for register, name, struct in function.declared:
            came = (function.stores.get(register) or [register])[0]
            if came in function.params:
                function.param_names[name] = function.params.index(came)
                function.param_types[function.params.index(came)] = struct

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
            function.declared.append((register, self.info.text(variable, "name"), self.info.pointee(self.info.ref(variable, "type"))))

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
        line = self.at = self.line(text)
        rest = re.sub(r"(, !\w+ !\d+)+$", "", rest)

        item = None
        if op == "alloca":
            item = ("alloca", result)
            function.kinds[result] = re.match(r"alloca ([^,]+|[{\[].*[}\]])(?:, |$)", rest).group(1)
        elif op == "load":
            kind, pointer = re.match(r"load (?:volatile |atomic )*([\[{<].*?[\]}>]|\S+), ptr (.+?)(?:, align.*)?$", rest).groups()
            item = ("load", result, self.operand(function, pointer, result), kind == "ptr" or self.disguised(function, kind, pointer), line)
            if item[3] and kind != "ptr":
                function.numbers.add(result)
            if kind != "ptr" and has_pointer(kind):
                function.whole[result] = ("memory", item[2])
        elif op == "store":
            found = re.match(r"store (?:volatile |atomic )*([\[{<].*?[\]}>]|\S+) (.+), ptr (.+?)(?:, align.*)?$", rest)
            kind, value, pointer = found.groups()
            if kind != "ptr" and has_pointer(kind):
                for offset, part in self.parts(function, block, kind, value, line):
                    where = self.within(function, block, self.operand(function, pointer), offset)
                    items.append(("store", part, where, line, True, None))
                return
            constant = {"true": True, "1": True, "false": False, "0": False}.get(value) if kind in ("i1", "i8") else None
            held = self.operand(function, value) if kind == "ptr" or value.startswith("%") else None
            item = ("store", held, self.operand(function, pointer), line, kind == "ptr", constant)
        elif op == "extractvalue":
            kind, value, index = re.match(r"extractvalue ([\[{<].*[\]}>]|\S+) (\S+), (.+)$", rest).groups()
            if has_pointer(kind):
                parts = dict(self.parts(function, block, kind, value, line))
                offset = [o for _, o in layout(kind)][int(index)] if index.isdigit() else None
                if offset in parts:
                    item = ("choice", result, (parts[offset],), None, False)
        elif op == "inttoptr":
            number = rest.split(" ")[2]
            if number in function.given:
                function.params[function.given[number]] = number
            if number in function.given or number in function.numbers or function.made.get(number) == "call":
                item = ("choice", result, (number,), None, False)
        elif op == "getelementptr":
            item = self.address(function, result, rest)
        elif op == "phi" and rest.startswith(("phi ptr", "phi i1")):
            edges = re.findall(r"\[ (.+?), %(" + NAME + r") \]", rest)
            values = tuple({"true": True, "false": False}.get(v, self.operand(function, v)) for v, _ in edges)
            item = ("choice", result, values, tuple(b.strip('"') for _, b in edges), rest.startswith("phi i1"))
        elif op in ("zext", "trunc", "freeze") and not has_pointer(rest) or op == "xor" and rest.endswith(", true"):
            found = re.match(r"\w+ (?:nuw |nsw |nneg )*i\d+ (" + LOCAL + ")", rest)
            item = ("same", result, found.group(1), op == "xor") if found else None
        elif op == "icmp":
            found = re.match(r"icmp (eq|ne) (ptr|i\d+) (" + LOCAL + r"), (null|false|-?\d+)$", rest)
            if found:
                equal, number = found.group(1) == "eq", found.group(4)
                if found.group(2) == "ptr":
                    item = ("null", result, found.group(3), equal)
                elif found.group(2) == "i1" or number != "0":
                    item = ("equals", result, found.group(3), equal, int(number)) if number.lstrip("-").isdigit() else ("same", result, found.group(3), equal)
                else:
                    item = ("equals", result, found.group(3), equal, 0)
        elif op == "select" and " ptr " in rest:
            values = re.findall(r", ptr ([^,]+)", rest)
            item = ("choice", result, tuple(self.operand(function, v) for v in values), None, False)
        elif op in ("call", "tail", "musttail", "notail"):
            item = self.call(function, block, result, rest, line)
        elif op == "ret":
            found = re.match(r"ret (?:\w+ )*?(ptr|i\d+) (" + LOCAL + ")", rest)
            pointer = found and (found.group(1) == "ptr" or found.group(2) in function.numbers)
            whole = re.match(r"ret ([\[{<].*[\]}>]) (\S+)$", rest)
            if whole and has_pointer(whole.group(1)):
                parts = tuple(p for _, p in self.parts(function, block, *whole.groups(), line))
                items.append(("choice", "%whole", parts + (None,), None, False))
                function.defs["%whole"] = items[-1]
                items.append(("ret", "%whole", line, None))
                return
            item = ("ret", found.group(2) if pointer else None, line, found.group(2) if found and not pointer else None)
        elif op == "unreachable":
            item = ("unreachable",)
        elif op == "br" or op == "switch" or re.match(r"i\d+ -?\d+, label %", rest):
            targets = [t.strip('"') for t in re.findall(r"label %(" + NAME + ")", rest)]
            function.successors.setdefault(block, []).extend(targets)
            found = re.match(r"br i1 (" + LOCAL + ")", rest)
            if found:
                item = ("branch", found.group(1), *targets)
            found = re.match(r"switch i\d+ (" + LOCAL + ")", rest)
            if found:
                item = ("switch", found.group(1), {})
            found = re.match(r"i\d+ (-?\d+), label %", rest)
            if found:
                items[-1][2].setdefault(targets[0], set()).add(int(found.group(1)))
        # numbers of numbers, and what there is nothing to know of
        known = item or op in OF_NUMBERS and (op == "ptrtoint" or op == "icmp" or not has_pointer(rest)) or rest in ("]", "ret void")
        if not known and not (op in ("br", "switch") or re.match(r"i\d+ -?\d+, label %", rest) or op in ("call", "tail")):
            self.unread.append((function.file, line, function.name, rest))
        if result:
            function.made[result] = "call" if op == "tail" else op
        if item:
            items.append(item)
            if result and item[0] not in ("same", "null", "equals") and not (item[0] == "choice" and item[4]):
                function.defs[result] = item

    def disguised(self, function, kind, register):
        """Whether what is read as a number is a pointer: a struct that has only that is handed over so."""
        item = function.defs.get(register)
        struct, _, name = (item[3] or "").partition(".") if item and item[0] == "address" else ("", "", "")
        return kind == "i64" and any(m == name and pointer for m, _, pointer in self.structs.get(struct, ()))

    def parts(self, function, block, kind, value, line):
        """The pointers in a whole struct: (where each is in it, a register that has it)."""
        source = function.whole.get(value)
        if source is None:
            self.unread.append((function.file, line, function.name, f"{kind} {value}"))
            return []
        result = []
        for i, (element, offset) in enumerate(layout(kind)):
            if element != "ptr":
                continue
            part = f"{value}.{offset}"
            if part not in function.defs:
                if source[0] == "memory":
                    where = self.within(function, block, source[1], offset)
                    item = ("load", part, where, True, line)
                else:
                    item = ("choice", part, (source[1], None), None, False)
                function.blocks[block].append(item)
                function.defs[part] = item
            result.append((offset, part))
        return result

    def within(self, function, block, register, offset):
        """A register for the address of the field that starts so many bytes into a struct."""
        where = f"{register}+{offset}"
        if where not in function.defs:
            item = ("address", where, register, self.field_at(function, register, offset), False)
            function.blocks[block].append(item)
            function.defs[where] = item
        return where

    def field_at(self, function, register, offset):
        kind = function.kinds.get(register, "")
        struct = kind.removeprefix("%").strip('"').removeprefix("struct.")
        name = self.offsets.get((struct, offset))
        return f"{struct}.{name}" if name else f"{struct or 'struct'}.+{offset}"

    def operand(self, function, text, result=None):
        """A register, a global as '@name', a field of one as '@struct.field', or None."""
        text = text.strip()
        if text.startswith("getelementptr"):
            found = GEP.match(text)
            if found and found.group(2).startswith("@"):
                numbers = re.findall(r"i\d+ (-?\d+)", found.group(3))
                if len(numbers) >= 2 and found.group(1).startswith("%"):
                    return "@" + self.field(found.group(1)[1:], int(numbers[1]))
                return found.group(2)
        found = re.match(LOCAL + "|" + SYMBOL, text)
        if not found:
            if not CONSTANT.fullmatch(text):
                self.unread.append((function.file, self.at, function.name, text))
            return None
        name = found.group(0)
        if name.startswith("@"):
            if bare(name) in self.globals and result is not None:
                # the first field of a struct is where the struct is
                return "@" + self.field(self.globals[bare(name)][0], 0)
            self.taken.add(bare(name))
            return "@" + bare(name)
        return name

    def address(self, function, result, rest):
        found = GEP.match(rest)
        kind, base, indices = found.groups()
        numbers = [i.split(" ")[-1] for i in re.findall(r"i\d+ [-%\w.]+", indices)]
        field = None
        if kind.startswith("%") and len(numbers) >= 2 and numbers[1].lstrip("-").isdigit():
            field = self.field(kind[1:], int(numbers[1]))
        elif kind.startswith("{") and len(numbers) == 2 and numbers[1].isdigit():
            field = self.field_at(function, base, layout(kind)[int(numbers[1])][1])
        moved = numbers[0] != "0" or (field is None and len(numbers) > 1)
        if base.startswith("@"):
            base = "@" + bare(base)
        return ("address", result, base, field, moved)

    def call(self, function, block, result, rest, line):
        assembly = re.search(r"\basm (?:\w+ )*(\"[^\"]*\"), (\"[^\"]*\")", rest)
        at = re.search(r"(" + SYMBOL + "|" + LOCAL + r")\(", rest)
        if assembly or not at:
            if not assembly or has_pointer(rest[: assembly.start()] + rest[assembly.end():]):
                self.unread.append((function.file, line, function.name, rest))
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
                return ("choice", result, (operands[0],), None, False)
            if name.startswith(("llvm.memcpy", "llvm.memmove")):
                return ("copy", operands[0], operands[1], line)
            if name.startswith("llvm.memset"):
                return ("touch", operands[0], line)
            # none of the others keeps or frees what it is given
            for operand in filter(None, operands):
                function.blocks[block].append(("use", operand, line))
            return None
        arguments = []
        for text in texts:
            value = re.search(r"(getelementptr .*|inttoptr .*|null|undef|poison|" + SYMBOL + "|" + LOCAL + ")$", text)
            if not has_pointer(text):
                arguments.append(value.group(1) if value and value.group(1) in function.numbers else None)
            elif text.startswith("ptr") and value:
                arguments.append(self.operand(function, value.group(1)))
            else:
                self.unread.append((function.file, line, function.name, text))
                arguments.append(UNKNOWN)
        kinds = tuple(t.split(" ", 1)[0] for t in texts)
        before = rest[: at.start()].strip()
        before = re.sub(r"\([^()]*\)$", "", before).strip()
        returns = before.split(" ")[-1] if before else "void"
        whole = re.search(r"[\[{<][^\[{<]*[\]}>]$", before)
        if whole and has_pointer(whole.group(0)):
            function.whole[result] = ("result", result)
        if target.startswith("@"):
            target = "@" + bare(target)
        self.taken.update(a[1:] for a in arguments if a and a.startswith("@"))
        told = {"@" + TRUSTED: 0, "@" + TRUSTED_PLAIN: 1, "@" + ASKS_ONLY: 2, "@" + ATTRIBUTES_ASK: 2}.get(target)
        reason = self.strings.get(arguments[told], "") if told is not None and arguments[told] else None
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
        self.effects, self.hands, self.asks, self.plain, self.harmless, self.frees = effects
        self.functions = {}
        self.structs = {}
        self.depths = {}
        self.notes = defaultdict(set)
        self.fields = defaultdict(set)
        taken = set()
        for module in modules:
            for key, function in module.functions.items():
                self.functions.setdefault(key, function)
            for struct, members in module.structs.items():
                self.structs.setdefault(struct, members)
            self.depths.update(module.depths)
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
        self.never = {field for field, notes in self.fields.items() if "plain" in notes}
        self.by_signature = defaultdict(set)
        self.by_name = defaultdict(list)
        for key, function in self.functions.items():
            self.by_name[function.name].append(key)
        for module, name in taken:
            for key in self.by_name.get(name, ()):
                self.by_signature[self.functions[key].signature].add(key)
        self.problems = {
            (file, line, f"{name}() has what this does not read: {' '.join(what.split())[:100]}")
            for module in modules for file, line, name, what in module.unread
        }
        self.unknown = set()
        self.problems |= {("rws-borrows.h", 0, message) for message in self.misplaced()}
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

    def misplaced(self):
        """The notes that are about nothing that the checker knows."""
        kinds = {"function": {"moves", "swaps", "lends", "settles", "gives", "plain"}, "field": {"owned", "into", "inside", "address", "plain"}}
        for what, notes, known in ("function", self.notes, self.by_name), ("field", self.fields, self.member):
            for name, texts in notes.items():
                if name not in known:
                    yield f"the {what} {name} has a note, and is not found"
                for text in texts:
                    if text.split(":")[0] not in kinds[what]:
                        yield f"the note '{text}' on {name} is none for a {what}"
        for field, owners in self.into.items():
            for owner in owners - set(self.member):
                yield f"{field} is said to point into {owner}, which there is none of"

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
            if key:
                return [("library", key)]
            name = target[1:]
            if "ptr" in item[5][1] and name not in self.harmless | self.frees and name not in STATEMENTS:
                self.problems.add((function.file, item[4], f"calls {name}(), which is neither of the library nor listed"))
            return [("other", name)]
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
                    given = [item[3][g] if g is not None else UNKNOWN for g in given] + [UNKNOWN] * count
                    called = ("call", None, "@" + self.functions[target[1]].name, tuple(given[:count]), item[4], None, None)
                    yield target[1], called, always


def ranks(callees):
    """A number for each function that is above those of what it calls, cycles aside."""
    done, seen = {}, set()
    for start in callees:
        stack = []
        if start not in seen:
            seen.add(start)
            stack.append((start, iter(sorted(callees[start]))))
        while stack:
            key, rest = stack[-1]
            other = next((o for o in rest if o not in seen), None)
            if other is None:
                done[key] = len(done)
                stack.pop()
            else:
                seen.add(other)
                stack.append((other, iter(sorted(callees[other]))))
    return done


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
        # what the pointer it returns leads into, and the places freed since it had that
        self.returns = frozenset()
        # (what, argument, path, whether it is gone, places freed since): kept in what the argument points to
        self.keeps = frozenset()
        self.reads = {}  # place of a pointer that it uses as the caller left it -> places freed before
        self.always = frozenset()  # places that it gives something else whichever way it goes
        self.escapes = frozenset()  # (argument, field): kept in a field
        self.swaps = frozenset()  # (pair of places that it swaps, whether it always does)
        self.noted = False  # whether that is from a note, and not from what it calls
        self.gives = False  # whether what it returns is the caller's
        self.resets = set()  # arguments whose struct it overwrites first
        self.version = 0


# What a pointer can lead into the memory of. Each is
#   ("place", place, line taken, None or how it was lost),
#   ("detached", (place, line replaced), line taken, None or how it was lost), or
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
        self.ways = None  # the places filled on each way out
        states = {f.order[0]: ({}, 0, NOTHING, NOTHING, NOTHING)}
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
        if self.ways is not None and self.ways != self.summary.always:
            self.summary.always = self.ways
            self.summary.version += 1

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
        filled = old[4] & new[4]
        if not changed and (killed, freed, swapped, filled) == old[1:]:
            return None
        return (slots, killed, freed, swapped, filled)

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
        self.use_loans(self.value(register), line, how)

    def use_loans(self, loans, line, how, mask=0, by=None):
        """Pointers are used, after what frees the places of a set if one is given."""
        for loan in loans:
            if loan[0] == "address":
                self.report(line, f"{how} what {loan[1][1][-1]} has, which is only an address to compare")
            elif loan[3] is not None:
                self.report(line, f"{how} {self.describe(loan)}")
            elif loan[0] == "argument":
                self.note(self.summary.late, loan[1], loan[2] | mask, line)
            elif loan[0] == "detached":
                continue  # a change to the field now affects its replacement
            elif mask and self.sets.meets(loan[1], mask):
                self.report(line, f"{how} {self.describe((*loan[:3], (line, by)))}")
            elif self.left(loan[1]):
                self.note(self.summary.reads, loan[1], self.killed | mask, line, True)

    def note(self, where, name, mask, line, empty=False):
        """Something for the callers that is used after the places of a set are freed."""
        before = where.get(name)
        if mask | (before or 0) != (before or 0) or empty and before is None:
            if not (mask and self.trusts(line)):
                where[name] = mask | (before or 0)
                self.summary.version += 1

    def left(self, place):
        """Whether a place is in what a parameter points to, and as the caller left it.

        What the one writer or reader has is not asked about: see leave_gone()."""
        root, path = place
        if not root or root[0] != "parameter" or path and path[0].split(".", 1)[0] in SINGLE:
            return False
        return not any(f[0] == root and path[: len(f[1])] == f[1] for f in self.filled)

    @staticmethod
    def describe(loan):
        lost, by = loan[3]
        if loan[0] == "argument":
            return f"an argument that {by} freed on line {lost}"
        place = loan[1][0] if loan[0] == "detached" else loan[1]
        return f"a pointer into {shown(place)}, taken on line {loan[2]}, after {by} on line {lost}"

    def kill(self, mask, line, by, detached=None):
        """What the places of a set owned is no longer there."""
        if not mask:
            return
        self.killed |= mask
        meets, how = self.sets.meets, (line, by)

        # Freeing a saved pointer invalidates callers' loans into the
        # original allocation, but leaves the replacement alone here.
        def affected(loan):
            if detached is not None:
                return loan[0] == "detached" and loan[1] == detached
            return loan[0] == "place" and meets(loan[1], mask)

        if self.f.trust(line):
            held = (loan for values in (self.slots, self.values) for value in values.values() for loan in value)
            if any(loan[3] is None and affected(loan) for loan in held):
                self.trusts(line)
            return

        def lost(loan):
            if loan[0] in ("address", "gone"):
                return loan
            if loan[0] in ("place", "detached"):
                return (*loan[:3], how) if loan[3] is None and affected(loan) else loan
            return loan if loan[2] | mask == loan[2] else ("argument", loan[1], loan[2] | mask, loan[3])

        self.change(lost)

    def kill_argument(self, index, line, by):
        self.freed_arguments |= {index}
        self.change(lambda l: (*l[:3], (line, by)) if l[0] == "argument" and l[1] == index and l[3] is None else l)

    def change(self, function):
        for values in (self.slots, self.values):
            for name, value in values.items():
                if value:
                    values[name] = together(NOTHING, frozenset(map(function, value)))

    def free(self, register, line, by):
        """Free what a pointer leads to."""
        value = [loan for loan in self.value(register) if loan[0] != "address"]
        item = self.f.defs.get(register)
        for loan in value:
            if loan[0] in ("place", "detached"):
                detached = loan[1] if loan[0] == "detached" else None
                place = detached[0] if detached else loan[1]
                if place[1]:
                    self.freed.setdefault(place[1][-1], (self.f.file, line))
                self.kill(self.sets.bit(place), line, by, detached)
                if detached:
                    continue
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
        if root and root[0] == "parameter" and not self.p.moved(register):
            self.replace((root, path))
        for place in self.through((root, path)):
            if place[0] is None or place[0][0] == "parameter":
                bit = self.sets.bit(place)
                if self.summary.fills & bit == 0:
                    self.summary.fills |= bit
                    self.summary.version += 1
            self.refill(place, whole)

    def replace(self, place):
        """What is there is certain to be something else now."""
        self.filled |= {place}
        for slot in [s for s in self.slots if s[0] == ("kept", place[0][1]) and s[1][: len(place[1])] == place[1]]:
            del self.slots[slot]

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
            if loan[0] in ("gone", "detached"):
                continue
            if path and loan[0] == "place" and self.related(path[-1], what):
                continue
            holders = [root[1]] if root and root[0] == "parameter" else []
            if path and path[0].split(".", 1)[0] in SINGLE and len(root or ()) != 3:
                holders = []  # nothing that the caller has only for the moment
            elif not holders and not path:
                holders = [h[1] for h in self.value(register) if h[0] == "argument"]
            if holders and not self.trusts(line):
                for holder in holders:
                    slot = ("kept", holder), path
                    self.slots[slot] = together(self.slots.get(slot, NOTHING), frozenset([loan]))
            elif path and loan[0] == "argument":
                if not self.trusts(line):
                    self.add("escapes", {(what, path[-1])})
            elif path:
                self.report(line, f"{path[-1]} keeps a pointer into {shown(what)}")

    # -- one block

    def block(self, block, state):
        self.slots, self.killed, self.freed_arguments, self.swapped, self.filled = dict(state[0]), *state[1:]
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
            elif kind == "choice" and item[4]:
                continue
            elif kind == "choice" and item[3]:
                self.set(item[1], self.slots.get((item[1], ()), NOTHING))
            elif kind == "choice":
                self.set(item[1], NOTHING.union(*(self.value(v) for v in item[2])))
            elif kind == "copy":
                self.copy(item)
            elif kind == "new":
                self.slots = {slot: v for slot, v in self.slots.items() if slot[0] != item[1]}
            elif kind == "use":
                if self.p.slot(item[1]) is None:
                    self.use(item[1], item[2], "uses")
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
                if item[0] == "choice" and item[3] and not item[4]:
                    came = item[2][item[3].index(block)] if block in item[3] else None
                    self.slots[item[1], ()] = self.value(came)
        return (self.slots, self.killed, self.freed_arguments, self.swapped, self.filled)

    def stored(self, slot):
        """Loans in a local field, including stores to the whole object."""
        return together(self.slots.get(slot, NOTHING), self.slots.get((slot[0], None), NOTHING))

    def load(self, item):
        _, result, pointer, is_pointer, line = item
        slot = self.p.slot(pointer)
        if slot is not None:
            if is_pointer:
                self.set(result, self.stored(slot))
            return
        self.use(pointer, line, "reads through")
        if is_pointer and pointer is not None and pointer[0] != "@":
            place = self.p.of(pointer)
            if place[1] and place[1][-1] in self.library.inside:
                self.set(result, self.value(pointer))
            elif place[1] or place[0] and place[0][0] == "parameter":
                self.values[result] = self.taken(place, line)

    def store(self, item):
        _, value, pointer, line, is_pointer, _ = item
        slot = self.p.slot(pointer)
        if slot is None:
            self.use(pointer, line, "writes through")
            if is_pointer:
                self.let_go(pointer, line)
                self.fill(pointer)
                self.keep(self.value(value), pointer, line)
        elif is_pointer:
            new = self.value(value)
            if any(loan[3] for loan in new) and self.trusts(line):
                new = frozenset((*loan[:3], None) for loan in new)
            self.slots[slot] = together(self.slots.get(slot, NOTHING), new) if self.p.moved(pointer) else new

    def let_go(self, pointer, line):
        """A field gets another pointer, so what it had is for whoever has that now."""
        place = self.p.of(pointer)
        if not place[1] or place[1][-1] not in self.owned or self.p.moved(pointer) or self.summary.noted:
            return
        places = self.through(place)

        # Keep the old allocation identifiable until it is freed.
        # Two fields (e.g. keys and IDs) may point into the same one.
        def detach(loan):
            if loan[0] == "place" and loan[1] in places and loan[3] is None:
                return ("detached", (loan[1], line), loan[2], None)
            return loan

        self.change(detach)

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
        if name in self.library.frees:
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
        for place, mask in list(summary.reads.items()):
            self.read(place, mask, item, called)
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
        for place in summary.always:
            index = place[0][1]
            if index < len(arguments) and not self.p.moved(arguments[index]):
                slot = self.p.slot(arguments[index])
                root, path = self.p.of(arguments[index])
                if slot is not None:
                    path = slot[1] + place[1]
                    self.slots = {s: v for s, v in self.slots.items() if s[0] != slot[0] or s[1] is None or s[1][: len(path)] != path}
                elif root and root[0] == "parameter":
                    self.replace((root, path + place[1]))
        for index in summary.resets:
            slot = self.p.slot(arguments[index])
            if slot is not None and not slot[1] and not self.p.moved(arguments[index]):
                self.slots = {s: v for s, v in self.slots.items() if s[0] != slot[0]}
        for index in summary.frees:
            if index < len(arguments):
                self.free(arguments[index], line, called)

        def known(kind, what, gone=False, mask=0):
            how = (line, called)
            if kind == "argument":
                lost = mask and self.places_for(mask, item)
                return frozenset(
                    (*loan[:3], how) if loan[0] == "place" and loan[3] is None and (gone or lost and self.sets.meets(loan[1], lost))
                    else ("argument", loan[1], loan[2] | lost, loan[3] or (how if gone else None)) if loan[0] == "argument" else loan
                    for loan in (given[what] if what < len(given) else NOTHING)
                )
            places = self.places_of(what, item)
            result = frozenset(("place", place, line, how if gone else None) for place in places)
            # A helper can return a slice of a pointer passed in a local
            # struct. Follow the field back to the loan stored there.
            for root, path in places:
                if root and root[0] == "local":
                    loans = self.stored((root[1], path))
                    if gone:
                        loans = frozenset((*loan[:3], loan[3] or how) for loan in loans)
                    result = together(result, loans)
            return result

        for (kind, what), index, path, gone, mask in summary.keeps:
            if index >= len(arguments):
                continue
            if gone and self.trusts(line):
                gone = False
            slot = self.p.slot(arguments[index])
            if slot is not None:
                kept = (slot[0], slot[1] + path if path else None)
                self.slots[kept] = together(self.slots.get(kept, NOTHING), known(kind, what, gone, mask))
            else:
                self.keep(known(kind, what, gone, mask), arguments[index], line, path)
        for index, field in () if summary.escapes and self.trusts(line) else summary.escapes:
            for loan in known("argument", index):
                if loan[0] == "address":
                    continue
                if loan[0] == "argument":
                    self.add("escapes", {(loan[1], field)})
                elif not self.related(field, loan[1]):
                    self.report(line, f"{called} leaves a pointer into {shown(loan[1])} in {field}")
        self.swap(summary.swaps)
        return NOTHING if summary.gives else NOTHING.union(*(known(kind, what, False, mask) for kind, what, mask in summary.returns))

    def read(self, place, mask, item, called):
        """What is called uses the pointer that it finds in a place."""
        arguments, line = item[3], item[4]
        (_, index, *_), path = place
        if index >= len(arguments):
            return
        slot = self.p.slot(arguments[index])
        root, start = self.p.of(arguments[index])
        how = f"passes to {called}, which uses it,"
        if slot is not None:
            held = [(slot[0], slot[1] + path), (slot[0], None)]
        else:
            held = [(("kept", root[1]), start + path)] if root and root[0] == "parameter" else []
            for known in self.places_of(place, item):
                if self.left(known):
                    self.note(self.summary.reads, known, self.killed | self.places_for(mask, item), line, True)
        for name in held:
            loans = [loan for loan in self.slots.get(name, NOTHING) if loan[0] != "address"]
            if loans:
                self.use_loans(loans, line, how, self.places_for(mask, item), called)

    def leave(self, item):
        _, register, line, _ = item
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
                self.add("returns", {(loan[0], loan[1], loan[2] if loan[0] == "argument" else 0)})
        for (holder, path), value in self.slots.items():
            if holder[0] == "kept":
                self.add("keeps", {
                    ((loan[0], loan[1]), holder[1], path, loan[3] is not None, loan[2] if loan[0] == "argument" else 0)
                    for loan in value if loan[0] in ("place", "argument")
                })
        self.ways = self.filled if self.ways is None else self.ways & self.filled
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


# ---- R code while a writer has pointers into R's vectors ----

# A value is named by how it was reached: a root, and from there the fields,
# '[]' for an element and '*' for what a pointer has. Roots are
#   ("parameter", index), ("local", register), ("value", register of a call or
#   an element), ("global", name) and, for a caller, ("return",).
# A fact is the name of an object that is known to run no code of a package
# when it is asked for its length or its elements: it is not ALTREP.


# the steps of a path that are not through memory of the library
OF_AN_OBJECT = ("data1", "data2", "attributes")

# what gives the same object each time that the same one is asked
AGAIN = {"@rws_runtime.r_R_altrep_data1": "data1", "@rws_runtime.r_R_altrep_data2": "data2"}


class Names:
    def __init__(self, function):
        self.function = function
        self.known = {}
        self.parameter = {p: i for i, p in enumerate(function.params) if p}

    def of(self, register):
        """The name of a value, or None for a constant."""
        if register is None:
            return None
        if register[0] == "@":
            return (("global", register[1:]), ())
        if register not in self.known:
            self.known[register] = (("value", register), ())  # while it is being worked out
            self.known[register] = self.find(register)
        return self.known[register]

    def find(self, register):
        own = (("value", register), ())
        if register in self.parameter:
            return (("parameter", self.parameter[register]), ())
        item = self.function.defs.get(register)
        if item is None:
            return own
        if item[0] == "alloca":
            return (("local", register), ())
        if item[0] == "address":
            base = self.of(item[2])
            moved = ("[]",) if item[4] or not item[3] else ()
            return base and further(further(base, moved), (item[3],) if item[3] else ())
        if item[0] == "choice" and len(item[2]) == 1:
            return self.of(item[2][0])
        if item[0] == "call" and item[3]:
            asked = self.function.defs.get(item[2])
            what = asked and asked[0] == "load" and AGAIN.get(asked[2])
            base = self.of(item[3][0]) if what else None
            return (base[0], base[1] + (what,)) if base else own
        if item[0] == "load":
            place = self.of(item[2])
            if place is None or "[]" in place[1] or len(place[1]) > 8:
                return own
            if place[0][0] == "local" and not place[1]:
                given = self.function.stores[place[0][1]]
                if len(given) == 1 and given[0]:
                    value = self.of(given[0])
                    if value and value[0][0] in ("parameter", "value") and not value[1]:
                        return value
            return (place[0], place[1] + ("*",))
        return own

    def origin(self, name):
        """What a variable or an element was given, where that is one thing."""
        root, path = name
        if root[0] == "local" and path[:1] == ("*",):
            given = self.function.stores[root[1]]
            source = self.of(given[0]) if len(given) == 1 else None
        elif root[0] == "value":
            item = self.function.defs.get(root[1])
            source = self.of(item[2]) if item and item[0] == "load" else None
            source = source and (source[0], source[1] + ("*",))
            path = ("*",) + path
        else:
            return None
        return source and source != name and further(source, path[1:]) or None


def further(name, path):
    """What a path leads to from a value. An element of an element is only another one."""
    root, start = name
    return (root, start + (path[1:] if start[-1:] == ("[]",) == path[:1] else path))


NO_FACTS = frozenset()
ANSWERS = "while a writer can have pointers into R's vectors"


class Point:
    """What is known where something is lent, or where nothing is."""

    __slots__ = ("facts", "tests", "types", "some", "twins")

    def __init__(self, facts=NO_FACTS, tests=None, types=None, some=None, twins=None):
        self.facts = facts
        self.tests = tests or {}  # a truth value -> the facts if it is true, and if it is false
        self.types = types or {}  # a number -> the object that TYPEOF() gave it for
        self.some = some or {}  # a pointer -> the facts if it is not NULL
        self.twins = twins or {}  # a variable -> what it was given, while both are as they were

    def __eq__(self, other):
        return other is not None and all(getattr(self, n) == getattr(other, n) for n in self.__slots__)

    def copy(self):
        return Point(self.facts, dict(self.tests), dict(self.types), dict(self.some), dict(self.twins))

    def forget(self, gone):
        """Drop each fact that 'gone' is true of."""
        self.facts = frozenset(f for f in self.facts if not gone(f))
        self.tests = {k: tuple(s and frozenset(f for f in s if not gone(f)) for s in v) for k, v in self.tests.items()}
        self.types = {k: name for k, name in self.types.items() if not gone(name)}
        self.some = {k: v and frozenset(f for f in v if not gone(f)) for k, v in self.some.items() if not gone(k)}
        self.twins = {k: v for k, v in self.twins.items() if not gone(k) and not gone(v)}


def either(a, b):
    """What is known where one of two facts sets holds. None is of what cannot be."""
    return b if a is None else a if b is None else a & b


def meet(a, b):
    if a is None or b is None:
        return a or b
    tests = {k: (either(v[0], b.tests[k][0]), either(v[1], b.tests[k][1])) for k, v in a.tests.items() if k in b.tests}
    types = {k: name for k, name in a.types.items() if b.types.get(k) == name}
    some = {k: either(v, b.some[k]) for k, v in a.some.items() if k in b.some}
    return Point(a.facts & b.facts, tests, types, some, {k: v for k, v in a.twins.items() if b.twins.get(k) == v})


class Callbacks:
    def __init__(self, library, places):
        self.library = library
        self.places = places
        self.names = {k: Names(f) for k, f in library.functions.items()}
        self.lends, self.settles, self.promises = {}, set(), set()
        for name, notes in library.notes.items():
            for note in notes:
                kind, _, text = note.partition(":")
                for key in library.by_name.get(name, ()):
                    if kind == "lends":
                        self.lends[key] = self.parameter(key, text)
                    elif kind == "settles":
                        self.settles.add(key)
                    elif kind == "plain":
                        self.promises.add(key)
        self.lent = {key: set() for key in library.functions}  # parameters that it leaves with something
        self.writes = self.written()
        # by whether anything is lent when a function is entered:
        self.ends = defaultdict(lambda: {False: None, True: None})  # what holds when it returns
        self.needs = defaultdict(dict)  # what must be no ALTREP object, and what asks it
        self.sites = defaultdict(set)  # (line, what is wrong there)
        self.enters = defaultdict(set)  # (function, whether anything is lent, line)
        self.leaned = defaultdict(set)  # what is trusted that was needed
        self.used = set()
        self.reports = set()
        self.entered = {}

    def parameter(self, key, name):
        index = self.library.functions[key].param_names.get(name)
        if index is None:
            raise SystemExit(f"{key}() has no parameter '{name}', which its note names")
        return index

    def written(self):
        """The fields that each function, or what it calls, can store a pointer in."""
        library = self.library
        own = {}
        for key, function in library.functions.items():
            own[key] = fields = set()
            for block in function.order:
                for item in function.blocks[block]:
                    if item[0] == "store" and item[4]:
                        path = (self.names[key].of(item[2]) or (None, ()))[1]
                        fields |= set(path[-1:]) - {"*", "[]"}
                    elif item[0] in ("copy", "touch"):
                        struct = self.places[key].struct(item[1])
                        fields |= {f"{struct}.{m}" for m, _, pointer in library.structs.get(struct, ()) if pointer}

        def visit(key):
            before = len(own[key])
            for block in library.functions[key].order:
                for item in library.functions[key].blocks[block]:
                    if item[0] == "call":
                        for target in library.calls[id(item)]:
                            own[key] |= own[target[1]] if target[0] == "library" else set()
                        for other, _, _ in library.handed[id(item)]:
                            own[key] |= own[other]
            return len(own[key]) != before

        settle(library, visit)
        return own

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

    # -- one function, entered with something lent or with nothing

    def run(self):
        def visit(key):
            if key in self.settles:
                first = self.ends[key, True][False] is None
                self.ends[key, True][False] = self.ends[key, False][False] = Point()
                return first
            changed = False
            for lent in (False, True):
                before = (dict(self.ends[key, lent]), dict(self.needs[key, lent]), set(self.lent[key]))
                self.function(key, lent)
                changed |= before != (self.ends[key, lent], self.needs[key, lent], self.lent[key])
            return changed

        settle(self.library, visit)
        self.report()

    def function(self, key, lent):
        self.key, self.f, self.n, self.start = key, self.library.functions[key], self.names[key], lent
        self.needs[key, lent], self.sites[key, lent], self.enters[key, lent] = {}, set(), set()
        self.leaned[key, lent] = set()
        self.ends[key, lent] = {False: None, True: None}
        f = self.f
        place = {name: i for i, name in enumerate(f.order)}
        states = {f.order[0]: {lent: Point(), not lent: None}}
        waiting = [0]
        while waiting:
            block = f.order[heapq.heappop(waiting)]
            for target, state in self.block(block, states[block]):
                old = states.get(target, {False: None, True: None})
                new = {k: meet(old[k], state[k]) for k in (False, True)}
                if target not in states or new != old:
                    states[target] = new
                    if place[target] not in waiting:
                        heapq.heappush(waiting, place[target])

    def block(self, block, state):
        """Follow a block. Yields what holds on each way out of it."""
        self.state = {k: p and p.copy() for k, p in state.items()}
        branch = None
        items = self.f.blocks[block]
        for at, item in enumerate(items):
            kind = item[0]
            if kind == "call":
                if at + 1 == len(items) or items[at + 1][0] != "unreachable":
                    self.call(item)
            elif kind in ("branch", "switch"):
                branch = item
            elif kind == "ret":
                self.leave(item)
            elif kind in ("load", "store", "copy", "touch", "same", "null", "equals", "choice", "new"):
                for point in self.state.values():
                    if point is not None:
                        getattr(self, kind)(point, item)
        for target in dict.fromkeys(self.f.successors.get(block, ())):
            out = {k: p and p.copy() for k, p in self.state.items()}
            if branch and branch[0] == "switch":
                numbers = branch[2].get(target)
                for k, point in out.items():
                    name = point and point.types.get(("value", branch[1]))
                    if name and numbers and target != self.f.successors[block][0] and not numbers & VECTORS:
                        out[k] = Point(point.facts | {name}, point.tests, point.types, point.some, point.twins)
            elif branch and branch[2] != branch[3]:
                test = ("value", branch[1])
                variable, negated = self.tested(items, branch[1])
                for k, point in out.items():
                    if point is not None and test in point.tests:
                        facts = point.tests[test][0 if target == branch[2] else 1]
                        out[k] = facts if facts is None else Point(point.facts | facts, point.tests, point.types, point.some, point.twins)
                    if out[k] is not None and variable:
                        facts = out[k].facts
                        out[k].tests[variable] = (facts, None) if (target == branch[2]) != negated else (None, facts)
            for point in out.values():
                if point is not None:
                    self.spread(point)
            for item in self.f.blocks[target]:
                if item[0] == "choice" and item[3]:
                    self.arrive(out, item, block)
            yield target, out

    def tested(self, items, register):
        """The variable that a truth value was just read from, if any, and whether it is the opposite."""
        negated = False
        for item in reversed(items):
            if item[0] == "same" and item[1] == register:
                register, negated = item[2], negated != item[3]
            elif item[0] == "load" and item[1] == register:
                place = self.n.of(item[2])
                return (place if place and place[0][0] == "local" and not place[1] else None), negated
            elif item[0] in ("store", "call", "copy", "touch"):
                break
        return None, False

    @staticmethod
    def spread(point):
        """What is known of one of two variables that are the same is known of the other."""
        for one, other in point.twins.items():
            if (one in point.facts) != (other in point.facts):
                point.facts |= {one, other}

    def arrive(self, out, item, block):
        """What a choice between values is, where it is made by the way that led there."""
        result, name = item[1], (("value", item[1]), ())
        value = item[2][item[3].index(block)] if block in item[3] else None
        for point in out.values():
            if point is None:
                continue
            point.forget(lambda f: f[0] == name[0])
            if value is True or value is False:
                point.tests["value", result] = (point.facts, None) if value else (None, point.facts)
            elif item[4]:
                found = point.tests.get(("value", value), (NO_FACTS, NO_FACTS))
                point.tests["value", result] = tuple(s if s is None else s | point.facts for s in found)
            else:
                self.give(point, name, value)

    def give(self, point, name, register):
        """'name' now has the value of a register."""
        source = self.n.of(register)
        if self.plain(point, source):
            point.facts |= {name}
        # None if it is NULL, and so cannot fail to be
        point.some[name] = None if source is None else point.facts | (point.some.get(source) or NO_FACTS)
        if source:
            size = len(source[1])
            point.facts |= {
                (name[0], name[1] + path[size:]) for root, path in point.facts if root == source[0] and path[:size] == source[1]
            }

    def plain(self, point, name):
        """Whether an object is known to be no ALTREP object, or is NULL."""
        if name is None or name in point.facts:
            return True
        root, path = name
        if root[0] == "global" and path in ((), ("*",)) and root[1].startswith("rws_runtime.r_R_"):
            return True
        origin = self.n.origin(name)
        if any(where and self.never(where[1]) for where in (name, origin)):
            return True
        return origin is not None and "[]" in origin[1] and origin in point.facts

    def never(self, path):
        """Whether a path ends with what a field that is marked RWS_PLAIN has, or has in its elements."""
        fields = [p for p in path if p != "[]"]
        depth = 0
        while fields and fields[-1] == "*":
            fields.pop()
            depth += 1
        return bool(fields) and fields[-1] in self.library.never and depth == self.library.depths[fields[-1]]

    # -- instructions

    def load(self, point, item):
        _, result, pointer, is_pointer, _ = item
        name = (("value", result), ())
        if is_pointer:
            if self.n.of(result) == name:  # an element, and another one each time
                universal = self.plain(point, name) and self.n.origin(name) is not None
                point.forget(lambda f: f[0] == name[0])
                if universal:
                    point.facts |= {name}
        else:
            place = self.n.of(pointer)
            for known in (point.tests, point.types):
                known.pop(name[0], None)
                if place and place in known:
                    known[name[0]] = known[place]

    def store(self, point, item):
        _, value, pointer, line, is_pointer, constant = item
        place = self.n.of(pointer)
        if place is None:
            return
        root, path = place
        fields = [p for p in path if p != "[]"]
        if is_pointer and fields and fields[-1] in self.library.never:
            asked = (f"kept in {fields[-1]}, which is marked RWS_PLAIN", self.f.file, line)
            given = self.n.of(value)
            if given:
                given = further(given, ("[]", "*") * (self.library.depths[fields[-1]] - 1))
            self.need(point, given, asked, line, self.f.trust(line))
        if not is_pointer:
            if constant is not None:
                point.tests[place] = (point.facts, None) if constant else (None, point.facts)
            elif ("value", value) in point.tests:
                point.tests[place] = tuple(s if s is None else s | point.facts for s in point.tests["value", value])
            else:
                point.tests.pop(place, None)
            point.types.pop(place, None)
            if ("value", value) in point.types:
                point.types[place] = point.types["value", value]
            return
        held = path + ("*",)
        if "[]" in path:
            if not self.plain(point, self.n.of(value)):
                point.forget(lambda f: f == (root, held))
            return
        kept, source = point.copy(), self.n.of(value)
        fields = {p for p in path[-1:] if p != "*"}

        def gone(fact):
            return fact[0] == root and fact[1][: len(held)] == held or not fields.isdisjoint(fact[1])

        point.forget(gone)
        if self.plain(kept, source):
            point.facts |= {(root, held)}
        if source:
            size = len(source[1])
            point.facts |= {(root, held + p[size:]) for r, p in kept.facts if r == source[0] and p[:size] == source[1]}
        if root[0] == "local":
            some = kept.some.get(source) or NO_FACTS
            point.some[root, held] = source and point.facts | {f for f in some if not gone(f)}
            if source and source[0] != root:
                point.twins[root, held] = source

    def copy(self, point, item):
        _, dest, source, _ = item
        to, origin = self.n.of(dest), self.n.of(source)
        struct = self.places[self.key].struct(dest) or self.places[self.key].struct(source)
        fields = {f"{struct}.{m}" for m, _, _ in self.library.structs.get(struct, ())}
        new = set()
        if to and origin:
            size = len(origin[1])
            new = {(to[0], to[1] + p[size:]) for r, p in point.facts if r == origin[0] and p[:size] == origin[1] and len(p) > size}
        if to:
            point.forget(lambda f: f[0] == to[0] and f[1][: len(to[1])] == to[1] or to[0][0] != "local" and not fields.isdisjoint(f[1]))
        point.facts |= new

    def touch(self, point, item):
        to = self.n.of(item[1])
        if to:
            point.forget(lambda f: f[0] == to[0] and f[1][: len(to[1])] == to[1])

    def new(self, point, item):
        point.forget(lambda f: f[0] == ("local", item[1]))
        for test in [t for t in point.tests if t[0] == ("local", item[1])]:
            del point.tests[test]

    def same(self, point, item):
        _, result, value, negated = item
        found = point.tests.get(("value", value))
        point.tests.pop(("value", result), None)
        if found:
            point.tests["value", result] = found[::-1] if negated else found
        if ("value", value) in point.types:
            point.types["value", result] = point.types["value", value]

    def equals(self, point, item):
        _, result, value, equal, number = item
        point.tests.pop(("value", result), None)
        name = point.types.get(("value", value))
        if name:
            facts = frozenset([name]) if number not in VECTORS else NO_FACTS
            point.tests["value", result] = (facts, NO_FACTS) if equal else (NO_FACTS, facts)
        elif number == 0 and ("value", value) in point.tests:
            found = point.tests["value", value]
            point.tests["value", result] = found[::-1] if equal else found

    def null(self, point, item):
        _, result, value, equal = item
        name = self.n.of(value)
        facts, some = frozenset([name]) if name else NO_FACTS, point.some.get(name) or NO_FACTS
        point.tests["value", result] = (facts, some) if equal else (some, facts)

    def choice(self, point, item):
        if len(item[2]) > 1 and not item[3] and all(self.plain(point, self.n.of(v)) for v in item[2]):
            point.facts |= {(("value", item[1]), ())}

    # -- calls

    def call(self, item):
        _, result, target, arguments, line, _, _ = item
        library = self.library
        if target[1:] in STATEMENTS - {TRUSTED}:
            self.claim(item)
            return
        targets = library.calls[id(item)]
        trusted = self.f.trust(line)
        own = self.n.of(result) if result else (("value", None), ())
        after = {False: None, True: None}
        reached = False
        for lent, point in self.state.items():
            if point is None:
                continue
            if own == (("value", result), ()):
                point.forget(lambda f: f[0] == own[0])
                point.tests.pop(own[0], None)
                point.types.pop(own[0], None)
            for target in targets:
                if target[0] == "library":
                    reached = True
                    out = self.enter(target[1], item, lent, point, own, trusted)
                    after = {k: meet(after[k], out[k]) for k in after}
                elif target[0] == "R":
                    self.ask(target, item, lent, point, own, trusted)
            if not any(t[0] == "library" for t in targets):
                self.hand_out(point, arguments)
                after[lent] = meet(after[lent], point)
        self.state = after
        for key, called, always in library.handed[id(item)]:
            before = self.state
            self.state = {False: None, True: None}
            for lent, point in before.items():
                if point is None:
                    continue
                out = self.enter(key, called, lent, point.copy(), None, trusted)
                if not always:
                    out[lent] = meet(out[lent], point)
                self.state = {k: meet(self.state[k], out[k]) for k in out}

    def hand_out(self, point, arguments):
        """What the library does not have can write to what it is given a pointer to."""
        given = [self.n.of(a) for a in arguments if a]

        def written(fact):
            for root, path in filter(None, given):
                rest = fact[1][len(path):] if fact[0] == root and fact[1][: len(path)] == path else ()
                if rest and rest[0] not in OF_AN_OBJECT:
                    return True
            return False

        point.forget(written)

    def claim(self, item):
        """A statement about an object: see rws-borrows.h."""
        kind, line = item[2][1:], item[4]
        name = self.n.of(item[3][0])
        for lent, point in self.state.items():
            if point is None or name is None:
                continue
            if kind == KNOWN_PLAIN:
                self.need(point, name, ("said to be known not to be", self.f.file, line), line, None)
                continue
            told = further(name, ("attributes",)) if kind == ATTRIBUTES_ASK else name
            if self.plain(point, told):
                continue
            if kind == TRUSTED_PLAIN:
                point.facts |= {told, further(told, ("[]", "*"))}
            elif self.plain(point, self.n.of(item[3][1])):
                point.facts |= {told}
            else:
                continue
            if lent:
                self.leaned[self.key, self.start].add((self.f.file, line, item[6]))
            self.spread(point)

    def wrong(self, line, message, trusted):
        if trusted:
            self.leaned[self.key, self.start].add(trusted)
        else:
            self.sites[self.key, self.start].add((line, message))

    def ask(self, target, item, lent, point, own, trusted):
        """A call of one of R's entry points."""
        _, effect, name = target
        arguments, line = item[3], item[4]
        if lent and effect == "code":
            self.wrong(line, f"runs R code through {name} {ANSWERS}", trusted)
        elif lent and effect == "altrep":
            for asked in self.library.asks.get(name, (None,)):
                index, attributes = asked or (None, False)
                if index is None:
                    self.wrong(line, f"can run the code of a package through {name}, which asks what the object has, {ANSWERS}", trusted)
                elif index < len(arguments):
                    asked = (f"asked through {name}() {ANSWERS}", self.f.file, line)
                    given = self.n.of(arguments[index])
                    self.need(point, further(given, ("attributes",)) if given and attributes else given, asked, line, trusted)
        if name in self.library.plain:
            point.facts |= {own}
        if name == "STRING_PTR_RO":
            point.facts |= {(own[0], ("[]", "*"))}
        if name == "any_attrib" and self.n.of(arguments[0]):
            point.tests[own[0]] = (NO_FACTS, frozenset([further(self.n.of(arguments[0]), ("attributes",))]))
        if name in ("ALTREP", "TYPEOF") and self.n.of(arguments[0]):
            asked = self.n.of(arguments[0])
            if name == "ALTREP":
                point.tests[own[0]] = (NO_FACTS, frozenset([asked]))
            else:
                point.types[own[0]] = asked
        if name == "Rf_protect":
            self.give(point, own, arguments[0])
        if name.startswith("R_set_altrep_data"):
            point.forget(lambda f: not {"data1", "data2"}.isdisjoint(f[1]))

    def need(self, point, name, asked, line, trusted):
        """Something is asked that has to be no ALTREP object."""
        if self.plain(point, name):
            return
        if trusted:
            self.leaned[self.key, self.start].add(trusted)
            return
        for _ in range(6):
            root, path = name
            if root[0] == "parameter" and not any(p.split(".", 1)[0] in SINGLE for p in path) and len(path) <= 6:
                self.needs[self.key, self.start].setdefault((root[1], path), asked)
                return
            name = self.n.origin(name)
            if name is None:
                break
            if name in point.facts:
                return
        how, file, asked_at = asked
        if (file, asked_at) == (self.f.file, line):
            message = f"what may be an ALTREP object is {how}"
        else:
            message = f"hands over what may be an ALTREP object, which is {how}, at {file}:{asked_at}"
        self.sites[self.key, self.start].add((line, message))

    def enter(self, key, item, lent, point, own, trusted):
        """What holds after a call of a function of the library."""
        arguments, line = item[3], item[4]
        given = [self.n.of(a) for a in arguments]
        if not (trusted and lent):
            self.enters[self.key, self.start].add((key, lent, line))
        elif key in self.asking:
            self.leaned[self.key, self.start].add(trusted)
        for (index, path), asked in self.needs[key, lent].items():
            if index < len(given) and given[index]:
                self.need(point, further(given[index], path), asked, line, trusted)

        lends = False
        for index in {self.lends[key]} if key in self.lends else self.lent[key]:
            holder = self.holder(self.key, item, index)
            if holder is True:
                lends = True
            elif holder is not None:
                self.lent[self.key].add(holder)

        written = self.writes[key]
        variables = {g[0] for g in given if g and g[0][0] == "local" and not g[1]}
        base = point.copy()
        base.forget(lambda f: not written.isdisjoint(f[1]) or f[0] in variables and f[1][:1] == ("*",))
        for test in [t for t in base.tests if t[0] in variables]:
            del base.tests[test]

        def here(name):
            root, path = name
            if root == ("return",):
                return own and (own[0], path)
            base = given[root[1]] if root[1] < len(given) else None
            return base and further(base, path)

        out = {False: None, True: None}
        for after, end in self.ends[key, lent].items():
            if end is None:
                continue
            new = base.copy()
            new.facts |= {n for n in map(here, end.facts) if n}
            if own:
                told = tuple(s if s is None else frozenset(n for n in map(here, s) if n) for s in end.tests.get("return", (NO_FACTS, NO_FACTS)))
                if ("return",) in end.some:
                    some = end.some["return",]
                    new.some[own] = some and frozenset(n for n in map(here, some) if n)
                new.tests[own[0]] = told
            state = after or lends or key in self.lends and lent
            out[state] = meet(out[state], new)
        return out

    def leave(self, item):
        _, register, _, truth = item
        end = self.ends[self.key, self.start]
        for lent, point in self.state.items():
            if point is None:
                continue
            facts = {f for f in point.facts if f[0][0] == "parameter"}
            name = self.n.of(register) if register else None
            if register and self.key in self.promises:
                asked = (f"returned by {self.f.name}(), which is marked RWS_PLAIN", self.f.file, item[2])
                self.need(point, name, asked, item[2], None)
                facts.add((("return",), ()))
            if register and self.plain(point, name):
                facts.add((("return",), ()))
            if name:
                size = len(name[1])
                facts |= {(("return",), p[size:]) for r, p in point.facts if r == name[0] and p[:size] == name[1]}
            tests = {}
            if truth and ("value", truth) in point.tests:
                tests["return"] = tuple(
                    s if s is None else frozenset(f for f in s | point.facts if f[0][0] == "parameter")
                    for s in point.tests["value", truth]
                )
            some = {}
            if name in point.some:
                held = point.some[name]
                some["return",] = held and frozenset(f for f in held if f[0][0] == "parameter")
            end[lent] = meet(end[lent], Point(frozenset(facts), tests, None, some))

    # -- everything that can be reached

    @property
    def asking(self):
        """The functions that a trusted statement could be about."""
        if self._asking is None:
            library, found = self.library, set()

            def visit(key):
                if key in found:
                    return False
                for calls in library.functions[key].blocks.values():
                    for item in calls:
                        if item[0] == "call" and (
                            any(t[0] == "R" and t[1] != "quiet" or t[0] == "library" and t[1] in found for t in library.calls[id(item)])
                            or any(other in found for other, _, _ in library.handed[id(item)])
                        ):
                            found.add(key)
                            return True
                return False

            settle(library, visit)
            self._asking = found
        return self._asking

    _asking = None

    def report(self):
        waiting = [(key, False) for key in self.library.functions]
        while waiting:
            key, lent = waiting.pop()
            for other, inside, line in self.enters[key, lent]:
                if inside and (other, True) not in self.entered and other not in self.settles:
                    self.entered[other, True] = (key, lent, line)
                    waiting.append((other, True))
        self.used = set().union(*(found for at, found in self.leaned.items() if not at[1] or at in self.entered))
        for (key, lent), needed in list(self.needs.items()):
            if not lent and not self.library.callers[key]:
                function = self.library.functions[key]
                for how, file, line in needed.values():
                    own = file == function.file and function.line <= line <= function.last
                    message = f"what a caller gives {function.name}() may be an ALTREP object, and is {how}"
                    self.sites[key, lent].add((line, message) if own else (function.line, f"{message}, at {file}:{line}"))
        for (key, lent), found in self.sites.items():
            if lent and (key, True) not in self.entered:
                continue
            trail, at = "", (key, lent)
            for _ in range(8):
                if at in self.entered:
                    caller, before, line = self.entered[at]
                    function = self.library.functions[caller]
                    trail += f"\n    called by {function.name}() at {function.file}:{line}"
                    at = (caller, before)
            for line, message in found:
                self.reports.add((self.library.functions[key].file, line, message + trail))


# ---- putting it together ----


def read_effects(path):
    """What each entry point can do, by its name, and what else is known of some."""
    effects, hands, asks, plain, harmless, frees = {}, {}, {}, set(), set(), set()
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        words = line.split("#", 1)[0].split()
        if not words:
            continue
        kind, *names = words
        if kind in ("code", "quiet"):
            effects.update((name, kind) for name in names)
        elif kind == "altrep":
            for name, given in re.findall(r"([\w.]+)\(([\d,*@]+)\)", " ".join(names)):
                effects[name] = kind
                asks[name] = tuple(None if g == "*" else (int(g.rstrip("@")), "@" in g) for g in given.split(","))
        elif kind == "plain":
            plain |= set(names)
        elif kind == "harmless":
            harmless |= set(names)
        elif kind == "frees":
            frees |= set(names)
        elif kind == "hands":
            turns = []
            for turn in names[1:]:
                index, maybe, given = re.fullmatch(r"(\d+)(\??)\(([-\d,]*)\)", turn).groups()
                turns.append((int(index), not maybe, tuple(int(g) if g != "-" else None for g in given.split(","))))
            hands[names[0]] = turns
        else:
            raise SystemExit(f"{path}: unknown effect '{kind}'")
    return effects, hands, asks, plain, harmless, frees


def trusts(library):
    found = {(f.file, line, reason) for f in library.functions.values() for line, _, reason in f.trusted}
    for f in library.functions.values():
        for items in f.blocks.values():
            claims = [i for i in items if i[0] == "call" and i[2][1:] in (TRUSTED_PLAIN, ASKS_ONLY, ATTRIBUTES_ASK)]
            found |= {(f.file, i[4], i[6]) for i in claims}
    return found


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


def examine(modules, effects, stats=False, rules=("loans", "callbacks")):
    """The same for sources that are already read, by one of the two rules or both."""
    library = Library(modules, effects)
    loans = Loans(library)
    callbacks = Callbacks(library, loans.places)
    reports = set(library.problems)
    for file, line, name in library.unknown:
        reports.add((file, line, f"{name}() calls through a pointer that nothing was found for"))
    if "loans" in rules:
        loans.run()
        reports |= loans.reports
    if "callbacks" in rules:
        callbacks.run()
        reports |= callbacks.reports
    if len(rules) == 2:
        for file, line, reason in trusts(library) - loans.used - callbacks.used:
            reports.add((file, line, f"nothing here needs to be trusted: \"{reason}\""))
    if stats:
        blocks = sum(len(f.order) for f in library.functions.values())
        calls = [t for v in library.calls.values() for t in v if t[0] == "R"]
        lent = {key for key, _ in callbacks.entered}
        print(f"{len(library.functions)} functions, {blocks} blocks, {len(calls)} calls into R")
        print(f"{len(callbacks.asking)} functions can run R code, and {len(lent & callbacks.asking)} of them are called with something lent")
        print(f"{len(loans.owned)} fields own memory, {len(library.into)} point into it, {len(trusts(library))} calls are trusted")
        print(f"{sum(t[1] == 'altrep' for t in calls)} calls can run the methods of an ALTREP object")
    return sorted(reports)


def library_sources(root):
    """All but Zstandard, which is not ours to annotate, and calls nothing of R's."""
    listed = (root / "cmake" / "sources.txt").read_text(encoding="utf-8").split()
    return [root / s for s in listed if not s.endswith("rws-zstd.c")]


def library_flags(root, more=""):
    return ["-std=gnu99", f"-I{root / 'inst' / 'include'}", *more.split()]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--clang", default=os.environ.get("CLANG", "clang"))
    parser.add_argument("--flags", default="", help="more flags for clang, as to read the sources for another system")
    parser.add_argument("--stats", action="store_true")
    options = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    effects = read_effects(root / "tools" / "borrows-r.txt")
    reports = check(library_sources(root), library_flags(root, options.flags), effects, options.clang, options.stats)
    for file, line, message in reports:
        print(f"{file}:{line}: {message}")
    print(f"{len(reports)} reported" if reports else "nothing to report")
    return 1 if reports else 0


if __name__ == "__main__":
    sys.exit(main())
