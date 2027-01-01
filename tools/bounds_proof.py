"""Proves that a test in optimized LLVM IR cannot fail: see bounds.md.

bounds.py has clang take out the tests that it can prove. This looks at
what is left. Each ends in a block that calls @rws.unproved.N(), and the
proof is that what has to hold on the way there cannot all be so.

Numbers are polynomials over the registers that are not worked out from
others, with whole coefficients, as {monomial: coefficient}. A monomial is a
sorted tuple of registers, and () is the constant. A constraint is a
polynomial that is not negative. A register stands for its unsigned value, and
what it was made of is only put in its place where that is shown not to wrap.
"""

import re
from collections import defaultdict
from itertools import combinations, product
from math import gcd

from borrows import closing, extent, split_arguments

LOCAL = r'%(?:"[^"]*"|[-\w.$]+)'
LABEL = re.compile(r'^("[^"]*"|[-\w.$]+):')

# What an instruction or a symbol has in the metadata, which is left out.
ATTACHED = re.compile(r",? ![\w.]+ !\d+")

ELEMENT = re.compile(r"getelementptr ((?:inbounds |nuw |nusw )*)([^,\[{%]+|\[.*?\]+), ptr (\S+), (i\d+) (\S+)$")
SIZES = {"i8": 1, "i16": 2, "i32": 4, "i64": 8, "double": 8, "ptr": 8, "float": 4}

# how much is tried before a test counts as not proved
ROUNDS = 4  # of looking for constraints that have to do with what is asked
LIMIT = 120  # constraints at once
WORK = 400  # looks for a contradiction, for each test and for each loop
CASES = 24  # ways that a test can fail, or that numbers can differ
DEPTH = 3  # proofs that another proof asks for


# ---- polynomials ----


def plus(p, q, k=1):
    result = dict(p)
    for m, c in q.items():
        total = result.get(m, 0) + k * c
        if total:
            result[m] = total
        else:
            result.pop(m, None)
    return result


def times(p, q):
    result = {}
    for (m, c), (n, d) in product(p.items(), q.items()):
        key = tuple(sorted(m + n))
        total = result.get(key, 0) + c * d
        if total:
            result[key] = total
        else:
            result.pop(key, None)
    return result


def number(c):
    return {(): c} if c else {}


def constant(p):
    """The number that a polynomial is, or None."""
    return p.get((), 0) if all(m == () for m in p) else None


def atoms(p):
    return {a for m in p for a in m}


NEVER = {(): -1}


def tight(p):
    """The same constraint on whole numbers, in its smallest terms.

    None if it always holds, as every number is at least 0, and NEVER if it cannot."""
    at = p.get((), 0)
    divisor, above, below = 0, False, False
    for m, c in p.items():
        if m:
            divisor = gcd(divisor, c)
            above, below = above or c > 0, below or c < 0
    if not below and at >= 0:
        return None
    if not above and at < 0:
        return NEVER
    if divisor > 1:
        p = {m: c // divisor for m, c in p.items()}  # down, for the constant
        if not p.get((), 1):
            del p[()]
    return p


def contradicts(constraints):
    """Whether no whole numbers, none of them negative, meet all the constraints.

    True is certain. False is also what it says where it gave up."""
    lines = {}  # a constraint without its constant -> the least constant

    def keep(p, into):
        p = tight(p)
        if p is None:
            return True
        if p is NEVER:
            return False
        at = p.get((), 0)
        key = frozenset((m, c) for m, c in p.items() if m)
        if at < into.get(key, at + 1):
            into[key] = at
            other = into.get(frozenset((m, -c) for m, c in key))
            if other is not None and other + at < 0:
                return False
        return True

    for p in constraints:
        if not keep(p, lines):
            return True
    while True:
        # what is equal to something goes out first, and brings nothing with it
        same = None
        for key, at in lines.items():
            if lines.get(frozenset((m, -c) for m, c in key)) == -at:
                one = min((m for m, c in key if abs(c) == 1), key=len, default=None)
                if one is not None:
                    same = key, at, one
                    break
        if same:
            key, at, one = same
            p = {**dict(key), **({(): at} if at else {})}
            c = p.pop(one)
            instead = {m: -d * c for m, d in p.items()}  # as c is 1 or -1
            after = {}
            # it is at least 0 itself
            if not keep(instead, after):
                return True
            for other, least in lines.items():
                q = {**dict(other), **({(): least} if least else {})}
                by = q.pop(one, 0)
                if by:
                    q = plus(q, instead, by)
                if not keep(q, after):
                    return True
            lines = after
            continue
        above, below = defaultdict(list), defaultdict(list)
        for key, at in lines.items():
            for m, c in key:
                (above if c > 0 else below)[m].append(key)
        variables = above.keys() | below.keys()
        if not variables:
            return False
        # each is at least 0, which is one more for it to be above
        best = min(variables, key=lambda m: ((len(above[m]) + 1) * len(below[m]) - len(above[m]) - len(below[m]), m))
        after = {}
        for key, at in lines.items():
            if all(m != best for m, _ in key):
                after[key] = at
        for low in below[best]:
            under = {**dict(low), **({(): lines[low]} if lines[low] else {})}
            b = -under.pop(best)
            if not keep(under, after):
                return True
            for high in above[best]:
                over = {**dict(high), **({(): lines[high]} if lines[high] else {})}
                a = over.pop(best)
                if not keep(plus({m: c * b for m, c in over.items()}, under, a), after):
                    return True
        if len(after) > LIMIT:
            return False
        lines = after


# ---- the code ----


class Code:
    """A function: its blocks, and what each register is."""

    def __init__(self, text):
        self.defs, self.blocks, self.home = {}, {}, {}
        self.assumed, self.ends = defaultdict(list), {}
        self.into, self.out = defaultdict(list), defaultdict(list)
        lines = text.split("\n")
        block, waiting = None, None
        for line in lines[1:]:
            line = line.split(" ; preds")[0].rstrip() if " ; preds" in line else line
            line = ATTACHED.sub("", line)
            label = LABEL.match(line)
            if label:
                block = label.group(1)
                self.blocks[block] = []
                continue
            line = line.strip()
            if not line or line == "}":
                continue
            if block is None:
                # the first has no label, and the number after the last parameter's
                start = re.search(r"@(?:\"[^\"]*\"|[-\w.$]+)\(", lines[0]).end() - 1
                block = str(len(re.findall(r"%\d+(?=,|$)", lines[0][start + 1:closing(lines[0], start)])))
                self.blocks[block] = []
            if waiting is not None:
                if line == "]":
                    waiting = None
                else:
                    value, to = re.match(r"i\d+ (-?\d+), label %(.+)$", line).groups()
                    waiting.append((int(value), to))
                continue
            found = re.match(r"(?:(" + LOCAL + r") = )?(.*)", line)
            result, rest = found.groups()
            self.blocks[block].append((result, rest))
            if result:
                self.defs[result], self.home[result] = rest, block
            if rest.startswith("switch"):
                value, other = re.match(r"switch (i\d+ \S+), label %(\S+) \[", rest).groups()
                waiting = []
                self.ends[block] = ("switch", value, other, waiting)
                if rest.endswith("]"):
                    waiting = None
            elif rest.startswith("br i1"):
                condition, yes, no = re.match(r"br i1 (\S+), label %(.+?), label %(\S+)", rest).groups()
                self.ends[block] = ("if", condition, yes, no)
            elif rest.startswith("br label"):
                self.ends[block] = ("to", re.match(r"br label %(\S+)", rest).group(1))
            elif "@llvm.assume(i1 " in rest:
                self.assumed[block].append(re.search(r"@llvm\.assume\(i1 (?:noundef )?(\S+?)\)", rest).group(1))
        self.first = next(iter(self.blocks))
        for name in self.blocks:
            end = self.ends.get(name)
            last = self.blocks[name][-1][1]
            if end is None and not re.match(r"(ret|unreachable)\b", last):
                raise SystemExit(f"cannot read where '{last[:200]}' goes")
            to = [] if end is None else [end[1]] if end[0] == "to" else list(end[2:4]) if end[0] == "if" else [end[2], *(t for _, t in end[3])]
            for other in dict.fromkeys(to):
                # without it, what it goes to would be taken to be never come to
                if other not in self.blocks:
                    raise SystemExit(f"cannot read where '{last[:200]}' goes")
                self.out[name].append(other)
                self.into[other].append(name)
        self.order()

    def order(self):
        """Which blocks each way to a block goes through, and the loops."""
        post, seen, stack = [], {self.first}, [(self.first, iter(self.out[self.first]))]
        while stack:
            name, left = stack[-1]
            for other in left:
                if other not in seen:
                    seen.add(other)
                    stack.append((other, iter(self.out[other])))
                    break
            else:
                post.append(name)
                stack.pop()
        place = {name: i for i, name in enumerate(reversed(post))}
        self.place = place
        above = {self.first: self.first}
        changed = True
        while changed:
            changed = False
            for name in list(place)[1:] if next(iter(place)) == self.first else sorted(place, key=place.get)[1:]:
                new = None
                for other in self.into[name]:
                    if other not in above:
                        continue
                    if new is None:
                        new = other
                        continue
                    a, b = new, other
                    while a != b:
                        while place[a] > place[b]:
                            a = above[a]
                        while place[b] > place[a]:
                            b = above[b]
                    new = a
                if above.get(name) != new:
                    above[name] = new
                    changed = True
        self.above = above
        self.loops = {}
        for name in place:
            back = [o for o in self.into[name] if o in place and self.leads(name, o)]
            if back:
                inside, todo = {name}, [b for b in back if b != name]
                while todo:
                    other = todo.pop()
                    if other not in inside:
                        inside.add(other)
                        todo += [o for o in self.into[other] if o in place]
                self.loops[name] = (inside, back)

    def leads(self, name, other):
        """Whether each way to 'other' goes through 'name'."""
        while other != name and other != self.above[other]:
            other = self.above[other]
        return other == name


def whole(text, bits):
    """A constant as an unsigned number."""
    return {"true": 1, "false": 0, "null": 0}.get(text, int(text) % (1 << bits) if re.fullmatch(r"-?\d+", text) else None)


class Proof:
    """Proofs about one function."""

    def __init__(self, text):
        self.code = Code(text)
        self.layers = [{}]  # what was worked out, on top of what is supposed for the moment
        self.supposed = {}  # the head of a loop -> what is supposed to hold there
        self.busy = set()
        self.left_to_do = WORK

    def contradicts(self, constraints):
        if self.left_to_do <= 0:
            return False
        self.left_to_do -= 1
        return contradicts(constraints)

    # -- what was worked out

    def known(self, key):
        for layer in reversed(self.layers):
            if key in layer:
                return layer[key]
        return None

    def note(self, key, value):
        self.layers[-1][key] = value
        return value

    # -- registers

    def read(self, text):
        """(operation, flags, type, operands) of a register."""
        found = re.match(r"(add|sub|mul|shl|lshr|ashr|udiv|sdiv|urem|srem|and|or|xor) ((?:nuw |nsw |exact |disjoint )*)(i\d+) (\S+), (\S+)$", text)
        if found:
            return found.group(1), found.group(2), found.group(3), found.groups()[3:]
        found = re.match(r"(zext|sext|trunc|freeze) ((?:nneg |nuw |nsw )*)(i\d+) (\S+)(?: to (i\d+))?$", text)
        if found:
            return found.group(1), found.group(2), found.group(3), (found.group(4), found.group(5))
        found = ELEMENT.match(text)
        if found:
            size = SIZES.get(found.group(2)) or self.size_of(found.group(2))
            if size:
                return "element", found.group(1), "ptr", (found.group(3), found.group(5), str(size), found.group(4))
        found = re.match(r"select i1 (\S+), (i\d+|ptr) (\S+), (?:i\d+|ptr) (\S+)$", text)
        if found:
            return "select", "", found.group(2), (found.group(1), found.group(3), found.group(4))
        found = re.match(r"phi (i\d+|ptr) (.*)$", text)
        if found:
            return "phi", "", found.group(1), re.findall(r"\[ (\S+), %(\"[^\"]*\"|\S+) \]", found.group(2))
        found = re.match(r"(?:tail |musttail |notail )?call .*?(i\d+) @llvm\.(umin|umax|smin|smax|abs)\.i\d+\((.*)\)", text)
        if found:
            return found.group(2), "", found.group(1), tuple(a.split(" ")[-1] for a in split_arguments(found.group(3)))
        found = re.match(r"icmp (samesign )?(\w+) (\S+) (\S+), (\S+)$", text)
        if found:
            return "icmp", found.group(1) or "", found.group(3), (found.group(2), found.group(4), found.group(5))
        found = re.match(r"ptrtoint ptr (\S+) to i64$", text)
        if found:
            return "freeze", "", "i64", (found.group(1), None)
        found = re.match(r"(?:load|(?:tail )?call|extractvalue|ptrtoint|fptoui|fptosi).*", text)
        kind = re.search(r"\bto (i\d+)$|^load (?:volatile |atomic )*(i\d+)|call .*?\b(i\d+) [@%]", text)
        return "other", "", next((g for g in kind.groups() if g), "i64") if kind else "i64", ()

    @staticmethod
    def size_of(kind):
        try:
            return extent(kind)[0]
        except (SystemExit, RecursionError):
            return None

    def bits(self, kind):
        return int(kind[1:]) if kind.startswith("i") and kind[1:].isdigit() else 64

    def value(self, operand, bits, depth=0):
        """What an operand is, as a polynomial."""
        constant_ = whole(operand, bits)
        if constant_ is not None:
            return number(constant_)
        if not operand.startswith("%"):
            return {(operand,): 1}
        found = self.known(("value", operand))
        if found is not None:
            return found
        itself = {(operand,): 1}
        text = self.code.defs.get(operand)
        if text is None:
            return itself
        if operand in self.busy or depth > DEPTH:
            return itself
        self.busy.add(operand)
        try:
            result = self.worked_out(operand, text, depth)
        finally:
            self.busy.discard(operand)
        if not self.busy or result is not itself and result != itself:
            self.note(("value", operand), result)
        return result

    def worked_out(self, register, text, depth):
        op, flags, kind, parts = self.read(text)
        bits = self.bits(kind)
        itself = {(register,): 1}
        block = self.code.home[register]
        if op in ("add", "sub", "mul", "shl") or op == "or" and "disjoint" in flags:
            a, b = (self.value(p, bits, depth) for p in parts)
            by = whole(parts[1], bits)
            if op == "shl":
                if by is None or by >= bits:
                    return itself
                op, b = "mul", number(1 << by)
            if op == "or":
                return plus(a, b)
            if op == "add" and by is not None and by >= 1 << (bits - 1):
                op, b = "sub", number((1 << bits) - by)
                flags = flags.replace("nuw ", "")
            exact = plus(a, b) if op == "add" else plus(a, b, -1) if op == "sub" else times(a, b)
            if "nuw" in flags or constant(exact) is not None and 0 <= constant(exact) < 1 << bits:
                return exact
            goal = exact if op == "sub" else plus(number((1 << bits) - 1), exact, -1)
            return exact if self.holds(goal, block, depth + 1) else itself
        if op == "element":
            base, by, size, kind = parts
            step = whole(by, self.bits(kind))
            if step is not None and step >= 1 << (self.bits(kind) - 1):
                back = ((1 << self.bits(kind)) - step) * int(size)
                exact = plus(self.value(base, 64, depth), number(-back))
                return exact if "inbounds" in flags or self.holds(exact, block, depth + 1) else itself
            by = self.value(by, self.bits(kind), depth)
            exact = plus(self.value(base, 64, depth), times(by, number(int(size))))
            if "nuw" in flags or "inbounds" in flags and self.holds(plus(number((1 << 63) - 1), by, -1), block, depth + 1):
                return exact
            return itself
        if op in ("zext", "freeze"):
            return self.value(parts[0], bits, depth)
        if op == "sext":
            inner = self.value(parts[0], bits, depth)
            if "nneg" in flags or self.holds(plus(number((1 << (bits - 1)) - 1), inner, -1), block, depth + 1):
                return inner
            return itself
        if op == "trunc":
            inner, room = self.value(parts[0], bits, depth), self.bits(parts[1])
            if "nuw" in flags or self.holds(plus(number((1 << room) - 1), inner, -1), block, depth + 1):
                return inner
            return itself
        return itself

    def beside(self, register):
        """What always holds of a register that is not worked out from others."""
        found = self.known(("beside", register))
        if found is not None:
            return found
        self.note(("beside", register), [])  # while it is worked out
        text = self.code.defs.get(register)
        itself = {(register,): 1}
        if text is None:
            return self.note(("beside", register), [plus(number((1 << 64) - 1), itself, -1)])
        op, flags, kind, parts = self.read(text)
        bits = self.bits(parts[1]) if op in ("zext", "sext", "trunc") else self.bits(kind)
        result = [plus(number((1 << bits) - 1), itself, -1)]

        def of(i, width=None):
            return self.value(parts[i], width or self.bits(kind))

        if op in ("udiv", "lshr", "urem", "and", "umin", "umax", "trunc", "or", "select"):
            if op == "udiv" or op == "lshr" and whole(parts[1], bits) is not None:
                by = of(1) if op == "udiv" else number(1 << whole(parts[1], bits))
                whole_part = times(itself, by)
                result += [plus(of(0), whole_part, -1), plus(plus(plus(whole_part, by), number(-1)), of(0), -1)]
            elif op == "lshr":
                result.append(plus(of(0), itself, -1))
            elif op == "urem":
                result += [plus(plus(of(1), number(-1)), itself, -1), plus(of(0), itself, -1)]
                # what is taken from it is so many times the other
                times_ = {("/" + register,): 1}
                exact = plus(plus(of(0), itself, -1), times(times_, of(1)), -1)
                result += [exact, {m: -c for m, c in exact.items()}]
            elif op in ("and", "umin"):
                result += [plus(of(0), itself, -1), plus(of(1), itself, -1)]
            elif op == "umax":
                result += [plus(itself, of(0), -1), plus(itself, of(1), -1)]
            elif op == "or":
                result += [plus(itself, of(0), -1), plus(itself, of(1), -1), plus(plus(of(0), of(1)), itself, -1)]
            elif op == "trunc":
                result.append(plus(of(0), itself, -1))
            elif op == "select":
                a, b = constant(of(1)), constant(of(2))
                if a is not None and b is not None:
                    result += [plus(itself, number(-min(a, b))), plus(number(max(a, b)), itself, -1)]
        found = re.search(r"\brange\(i\d+ (-?\d+), (-?\d+)\)", text)
        if found and 0 <= int(found.group(1)) < int(found.group(2)):
            result += [plus(itself, number(-int(found.group(1)))), plus(number(int(found.group(2)) - 1), itself, -1)]
        return self.note(("beside", register), result)

    # -- conditions

    def condition(self, register, truth, depth=0):
        """The ways in which a condition can be so: lists of constraints."""
        if register in ("true", "false"):
            return [[]] if (register == "true") == truth else []
        text = self.code.defs.get(register, "")
        found = re.match(r"(and|or) i1 (\S+), (\S+)$", text) or re.match(r"select i1 (\S+), i1 (\S+), i1 (\S+)$", text)
        if found and text.startswith("select"):
            a, b, c = found.groups()
            if c == "false":
                found = ("and", a, b)
            elif b == "true":
                found = ("or", a, c)
            else:
                both = [x + y for x in self.condition(a, True, depth) for y in self.condition(b, truth, depth)]
                return both + [x + y for x in self.condition(a, False, depth) for y in self.condition(c, truth, depth)]
        elif found:
            found = found.groups()
        if found:
            op, a, b = found
            one, other = self.condition(a, truth, depth), self.condition(b, truth, depth)
            if (op == "and") == truth:
                return [x + y for x in one for y in other]
            return one + other
        found = re.match(r"xor i1 (\S+), true$", text)
        if found:
            return self.condition(found.group(1), not truth, depth)
        if not text.startswith("icmp"):
            # something that is asked about again, as what a function returned
            return [[{(register,): 1, (): -1}]] if truth else [[{(register,): -1}]]
        op, same, kind, parts = self.read(text)
        if op != "icmp":
            return [[{(register,): 1, (): -1}]] if truth else [[{(register,): -1}]]  # of more than one number at once, or of an address that is a constant
        test, a, b = parts
        bits = self.bits(kind)
        p, q = self.value(a, bits, depth), self.value(b, bits, depth)
        if not truth:
            test = {"eq": "ne", "ne": "eq", "ult": "uge", "uge": "ult", "ule": "ugt", "ugt": "ule", "slt": "sge", "sge": "slt", "sle": "sgt", "sgt": "sle"}[test]
        if test.startswith("s"):
            half = 1 << (bits - 1)
            if constant(q) is not None and constant(q) >= half:  # a negative constant
                least = constant(q) - (1 << bits)
                if least == -1 and test == "sgt":
                    return [[plus(number(half - 1), p, -1)]]
                if test in ("sgt", "sge"):
                    return [[]]
                return [[plus(p, number(-half))]]
            if constant(q) == 0 and test in ("slt", "sge"):
                return [[plus(p, number(-half))]] if test == "slt" else [[plus(number(half - 1), p, -1)]]
            if not same:
                block = self.code.home[register]
                small = [self.holds(plus(number(half - 1), x, -1), block, depth + 1) for x in (p, q)]
                if not all(small):
                    # one that is negative is less than one that is not
                    if small[1] and test in ("sgt", "sge"):
                        return [[plus(number(half - 1), p, -1), self.compare("u" + test[1:], p, q)]]
                    if small[0] and test in ("slt", "sle"):
                        return [[plus(number(half - 1), q, -1), self.compare("u" + test[1:], p, q)]]
                    return [[]]
            test = "u" + test[1:]
        if test == "eq":
            return [[plus(p, q, -1), plus(q, p, -1)]]
        if test == "ne":
            return [[self.compare("ult", p, q)], [self.compare("ugt", p, q)]]
        return [[self.compare(test, p, q)]]

    @staticmethod
    def compare(test, p, q):
        if test in ("ugt", "uge"):
            p, q = q, p
        return plus(plus(q, p, -1), number(-1 if test in ("ult", "ugt") else 0))

    def edge(self, name, other, depth=0):
        """The ways in which a block can go on to another."""
        end = self.code.ends[name]
        if end[0] == "if" and end[2] != end[3]:
            return self.condition(end[1], other == end[2], depth)
        if end[0] == "switch":
            kind, operand = end[1].split(" ")
            value = self.value(operand, self.bits(kind), depth)
            ways = [[plus(value, number(-(v % (1 << self.bits(kind))))), plus(number(v % (1 << self.bits(kind))), value, -1)] for v, to in end[3] if to == other]
            if other != end[2]:
                return ways
        return [[]]

    def facts(self, block, depth=0):
        """What holds in a block: a list of lists of ways, one of each of which is so."""
        found = self.known(("facts", block))
        if found is not None:
            return found
        key = ("facts", block)
        if key in self.busy:
            return []
        self.busy.add(key)
        try:
            result, name = [], block
            while True:
                result += [self.condition(c, True, depth) for c in self.code.assumed[name]]
                if name in self.code.loops:
                    result += [[[p]] for p in self.stays(name, depth)]
                before = self.code.into[name]
                if name == self.code.first:
                    break
                if len(before) == 1:
                    result.append(self.edge(before[0], name, depth))
                name = self.code.above[name]
        finally:
            self.busy.discard(key)
        result = self.settled([ways for ways in result if ways != [[]]])
        if not self.busy:
            self.note(key, result)
        return result

    def settled(self, facts):
        """The same facts, without the ways that the others leave no room for."""
        certain = [ways[0] for ways in facts if len(ways) == 1]
        open_ = [ways for ways in facts if len(ways) > 1]
        for ways in open_:
            # what a number is at least, or at most, in each of the ways
            for sign in (1, -1):
                bounds = [{m[0]: -p.get((), 0) for p in way for m, c in p.items() if len(m) == 1 and c == sign and set(p) <= {m, ()}} for way in ways]
                for a in sorted(set.intersection(*map(set, bounds))):
                    certain.append([plus({(a,): sign}, number(-min(b[a] for b in bounds)))])
        for _ in range(3):
            left = []
            for ways in open_:
                about = {a for way in ways for p in way for a in atoms(p)}
                near = [p for group in certain for p in group if atoms(p) & about]
                near += [p for a in sorted(about) if a.startswith("%") for p in self.beside(a)]
                ways = [way for way in ways if not contradicts(near + way)]
                if len(ways) == 1:
                    certain.append(ways[0])
                elif all(ways):
                    left.append(ways)  # also if none is left, as then nothing comes here
            if len(left) == len(open_):
                break
            open_ = left
        return [[group] for group in certain] + open_

    # -- proofs

    def holds(self, goal, block, depth=0, more=()):
        """Whether a polynomial is never negative in a block."""
        value = constant(goal)
        if value is not None:
            return value >= 0
        if all(c >= 0 for c in goal.values()):
            return True
        if depth > DEPTH:
            return False
        return self.impossible([[[plus(number(-1), goal, -1)]], *more], self.facts(block, depth), block, depth)

    def impossible(self, asked, facts, block, depth):
        """Whether what is asked about cannot be so along with the facts."""
        for ways in product(*asked):
            if not self.one(sum(ways, []), facts, block, depth):
                return False
        return True

    def one(self, asked, facts, block, depth):
        certain = [ways[0] for ways in facts if len(ways) == 1]
        open_ = [ways for ways in facts if len(ways) != 1]
        if any(not ways for ways in open_):
            return True  # there is no way here
        chosen, about, used = list(asked), set(), set()
        for p in asked:
            about |= atoms(p)
        done = set()
        for _ in range(ROUNDS):
            before = len(chosen)
            for a in sorted(about - done):
                done.add(a)
                if a.startswith("%"):
                    for p in self.beside(a):
                        chosen.append(p)
            fresh = set()
            for i, group in enumerate(certain):
                for p in group:
                    if i not in used and atoms(p) & about:
                        used.add(i)
                        chosen += group
                        fresh |= set().union(*map(atoms, group))
            for p in chosen[before:]:
                fresh |= atoms(p)
            if fresh <= about:
                break
            about |= fresh
        chosen += self.products(chosen)
        if self.contradicts(chosen):
            return True
        # one of the ways in which something else is so, each in turn
        first = {a for p in asked for a in atoms(p)}
        near = [w for w in open_ if any(atoms(p) & about for g in w for p in g)]
        near = sorted(near, key=lambda w: (not any(atoms(p) & first for g in w for p in g), len(w)))[:5]
        for count in (1, 2):
            if len(near) >= count:
                for picked in combinations(near, count):
                    size = 1
                    for w in picked:
                        size *= len(w)
                    if size <= CASES and all(self.contradicts(chosen + extra + self.products(chosen + extra)) for g in product(*picked) for extra in [sum(g, [])]):
                        return True
        return self.by_cases(asked, facts, about, block, depth)

    def products(self, chosen):
        """What follows for the monomials of two registers that are there."""
        pairs = {m for p in chosen for m in p if len(m) > 1}
        result = []
        if not pairs:
            return result
        lines = [p for p in chosen if p and max(map(len, p)) == 1]
        for m in sorted(pairs)[:12]:
            for i, a in enumerate(m):
                rest = m[:i] + m[i + 1:]
                for p in lines:
                    if (a,) in p and len(p) <= 6 and abs(p.get((), 0)) < 1 << 62:
                        result.append(times(p, {rest: 1}))
        return result[:LIMIT // 2]

    def by_cases(self, asked, facts, about, block, depth):
        """By each way that a block where ways meet was come to."""
        if depth >= DEPTH:
            return False
        tried = set()
        for a in sorted(about):
            text = self.code.defs.get(a, "")
            if not text.startswith(("phi i", "phi ptr")):
                continue
            home = self.code.home[a]
            if home in tried or home in self.code.loops or len(self.code.into[home]) > 6 or not self.code.leads(home, block):
                continue
            tried.add(home)
            if len(tried) > 2:
                break
            together = [r for r, t in self.code.blocks[home] if r and t.startswith(("phi i", "phi ptr"))]
            if all(self.came(before, home, together, asked, facts, block, depth) for before in self.code.into[home]):
                return True
        for a in sorted(about):
            op = self.read(self.code.defs[a]) if a in self.code.defs else ("",)
            if op[0] in ("select", "umin", "umax") and a not in tried and len(tried) < 3:
                tried.add(a)
                bits = self.bits(op[2])
                if op[0] == "select":
                    ways = [(op[3][1], self.condition(op[3][0], True, depth)), (op[3][2], self.condition(op[3][0], False, depth))]
                else:
                    x, y = (self.value(p, bits, depth) for p in op[3])
                    less = plus(y, x, -1) if op[0] == "umin" else plus(x, y, -1)
                    ways = [(op[3][0], [[less]]), (op[3][1], [[{m: -c for m, c in less.items()}]])]
                if all(self.put([a], [v], asked, facts + [w], block, depth) for v, w in ways):
                    return True
        return False

    def came(self, before, home, together, asked, facts, block, depth):
        given = []
        for register in together:
            edges = dict((b, v) for v, b in self.read(self.code.defs[register])[3])
            given.append(edges[before])
        more = self.facts(before, depth + 1) + [self.edge(before, home, depth + 1)]
        return self.put(together, given, asked, facts + [w for w in more if w != [[]]], block, depth)

    def put(self, registers, given, asked, facts, block, depth):
        """The same with something else in the place of some registers."""
        bits = [self.bits(self.read(self.code.defs[r])[2]) for r in registers]
        values = {r: self.value(g, b, depth) for r, g, b in zip(registers, given, bits)}
        changed = [[[replace(p, values) for p in g] for g in ways] for ways in facts]
        also = [[[p for r, v in values.items() for p in (plus({(r,): 1}, v, -1), plus(v, {(r,): 1}, -1))]]]
        return self.one([replace(p, values) for p in asked], changed + also, block, depth + 1)

    # -- loops

    def guess(self, operand, bits, seen=()):
        """What an operand would be if nothing wrapped, for something to try."""
        value = whole(operand, bits)
        if value is not None:
            return number(value)
        text = self.code.defs.get(operand)
        if text is None or operand in seen or len(seen) > 12:
            return {(operand,): 1}
        op, flags, kind, parts = self.read(text)
        bits, seen = self.bits(kind), (*seen, operand)
        if op in ("zext", "sext", "trunc", "freeze"):
            return self.guess(parts[0], bits, seen)
        if op == "element":
            by = whole(parts[1], self.bits(parts[3]))
            by = self.guess(parts[1], self.bits(parts[3]), seen) if by is None else number(by - (1 << self.bits(parts[3])) if by >> (self.bits(parts[3]) - 1) else by)
            return plus(self.guess(parts[0], 64, seen), times(by, number(int(parts[2]))))
        by = whole(parts[1], bits) if op in ("add", "sub", "mul", "shl", "or") else None
        if op == "add" and by is not None and by >= 1 << (bits - 1):
            return plus(self.guess(parts[0], bits, seen), number(by - (1 << bits)))
        if op in ("add", "sub", "mul") or op == "or" and "disjoint" in flags:
            a, b = self.guess(parts[0], bits, seen), self.guess(parts[1], bits, seen)
            return times(a, b) if op == "mul" else plus(a, b, -1 if op == "sub" else 1)
        if op == "shl" and by is not None and by < bits:
            return times(self.guess(parts[0], bits, seen), number(1 << by))
        return {(operand,): 1}

    def stays(self, head, depth):
        """What holds each time that the head of a loop is come to."""
        if head in self.supposed:
            return self.supposed[head]
        found = self.known(("stays", head))
        if found is not None:
            return found
        inside, back = self.code.loops[head]
        phis = [(r, *self.read(t)[2:]) for r, t in self.code.blocks[head] if r and t.startswith(("phi i", "phi ptr"))]
        phis = [(r, self.bits(k), dict((b, v) for v, b in edges)) for r, k, edges in phis if k != "i1"]
        if not phis or depth > DEPTH:
            return []
        enter = [b for b in self.code.into[head] if b not in back]
        # how many times the loop was gone through, which is no register
        turns = "#" + head
        tries = self.tries(head, inside, back, enter, phis, turns)

        def after(p, before, suppose):
            """A constraint on the registers as they are once 'before' has gone on to the head."""
            values = {r: self.value(edges[before], bits, 1) for r, bits, edges in phis}
            values[turns] = {(turns,): 1, (): 1} if suppose else {}
            return replace(p, values)

        before_, self.left_to_do = self.left_to_do, WORK
        self.layers.append({})
        self.supposed[head] = []
        tries = [p for p in tries if all(self.reaches(after(p, b, False), b, head) for b in enter)]
        self.layers.pop()
        while tries:
            self.supposed[head] = tries
            self.layers.append({})
            kept = [p for p in tries if all(self.reaches(after(p, b, True), b, head) for b in back)]
            self.layers.pop()
            if len(kept) == len(tries):
                break
            tries = kept
        self.left_to_do = before_
        del self.supposed[head]
        if not self.supposed and not self.busy - {("facts", head)}:
            self.layers[0]["stays", head] = tries
        return self.note(("stays", head), tries)

    def reaches(self, goal, before, head):
        """Whether something holds on the way from a block to the head of a loop."""
        value = constant(goal)
        if value is not None:
            return value >= 0
        asked = [[[plus(number(-1), goal, -1)]], self.edge(before, head, 1)]
        return self.impossible(asked, self.facts(before, 1), before, 2)

    def tries(self, head, inside, back, enter, phis, turns):
        """What could hold at the head of a loop, to be looked into."""
        names = {r for r, _, _ in phis} | {turns}
        fixed = lambda p: all(a not in names and self.code.home.get(a) not in inside for a in atoms(p))
        found = {}

        def add(p):
            p = tight(p) if p else None
            if p and atoms(p) & names and len(p) < 8:
                found.setdefault(frozenset(p.items()), p)

        starts = {r: [self.guess(edges[b], bits) for b in enter] for r, bits, edges in phis}
        steps = {}
        for r, bits, edges in phis:
            itself = {(r,): 1}
            for start in starts[r]:
                add(plus(itself, start, -1))
                add(plus(start, itself, -1))
            by = [plus(self.guess(edges[b], bits), itself, -1) for b in back]
            if all(fixed(p) for p in by) and all(p == by[0] for p in by):
                steps[r] = by[0]
        by_turns = {}  # a register that goes on by so much each time, by how many times that was
        for r, step in steps.items():
            if len(enter) == 1:
                by_turns[r] = plus(starts[r][0], times(step, {(turns,): 1}))
                line = plus({(r,): 1}, by_turns[r], -1)
                add(line)
                add({m: -c for m, c in line.items()})
        for r, bits, edges in phis:
            for s, _, _ in phis:
                if r >= s or len(enter) != 1:
                    continue
                # both go on by so much each time, or one is what the other was
                if r in steps and s in steps:
                    line = plus(times(steps[s], plus({(r,): 1}, starts[r][0], -1)), times(steps[r], plus({(s,): 1}, starts[s][0], -1)), -1)
                else:
                    line = plus(plus({(r,): 1}, {(s,): 1}, -1), plus(starts[r][0], starts[s][0], -1), -1)
                add(line)
                add({m: -c for m, c in line.items()})
        # what is tested in the loop, without what changes in it
        for name in inside | set(enter):
            for register, text in self.code.blocks[name]:
                if not text.startswith("icmp"):
                    continue
                op, _, kind, parts = self.read(text)
                if op != "icmp":
                    continue
                test, a, b = parts
                difference = plus(self.guess(b, self.bits(kind)), self.guess(a, self.bits(kind)), -1)
                kept = {m: c for m, c in difference.items() if all(x in names or self.code.home.get(x) not in inside for x in m)}
                for p in (difference, kept, replace(difference, by_turns), replace(kept, by_turns)):
                    if not atoms(p) & names or any(x not in names and self.code.home.get(x) in inside for x in atoms(p)):
                        continue
                    bare_ = {m: c for m, c in p.items() if m}
                    for sign in (1, -1):
                        q = {m: sign * c for m, c in bare_.items()}
                        add(q)
                        add(plus(q, number(-1)))
                        at = sign * p.get((), 0)
                        if at:
                            add(plus(q, number(at)))
                            add(plus(q, number(at - 1)))
        return list(found.values())[:80]

    # -- the tests

    def unproved(self, asked=None, known=()):
        """The numbers of the tests that may fail, but for those known to."""
        left = set()
        for name, lines in self.code.blocks.items():
            for _, text in lines:
                found = re.search(r"@rws\.unproved\.(\d+)\(\)", text)
                if not found or name not in self.code.place:
                    continue
                n = int(found.group(1))
                if n not in known and n not in left and (asked is None or n in asked) and not self.never(name):
                    left.add(n)
        return left

    def differences(self, asked, facts):
        """What differences are that may wrap for all that is known where they are made, but do not here."""
        certain = [p for ways in facts if len(ways) == 1 for p in ways[0]]
        result = []
        for a in sorted({a for way in [*asked, certain] for p in way for a in atoms(p)}):
            found = re.match(r"sub (?:nsw )?i64 (\S+), (\S+)$", self.code.defs.get(a, ""))
            if not found:
                continue
            p, q = (self.value(o, 64) for o in found.groups())
            exact = plus(p, q, -1)
            near = [f for f in certain if atoms(f) & (atoms(p) | atoms(q))]
            if contradicts([*near, plus(number(-1), exact, -1)]):
                result.append([[plus({(a,): 1}, exact, -1), plus(exact, {(a,): 1}, -1)]])
        return result

    def never(self, name):
        """Whether nothing ever comes to a block."""
        if name == self.code.first:
            return False
        for before in self.code.into[name]:
            if before not in self.code.place:
                continue
            self.busy.clear()
            self.left_to_do = WORK
            ways = self.edge(before, name)
            facts = self.facts(before)
            if not self.impossible([ways], facts + self.differences(ways, facts), before, 0):
                return False
        return True


def replace(p, values):
    """A polynomial with others in the place of some registers."""
    if not any(a in values for m in p for a in m):
        return p
    result = {}
    for m, c in p.items():
        part = number(c)
        for a in m:
            part = times(part, values.get(a, {(a,): 1}))
        result = plus(result, part)
    return result


def unproved(text, asked=None):
    """The numbers of the tests in a module that may fail, of those asked about."""
    left = set()
    for found in re.finditer(r"^define .*?^\}", text, re.M | re.S):
        body = found.group(0)
        here = {int(n) for n in re.findall(r"@rws\.unproved\.(\d+)\(\)", body)} - left
        if here if asked is None else here & asked:
            left |= Proof(body).unproved(asked, left)
    return left
