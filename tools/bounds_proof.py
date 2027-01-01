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
import time
from collections import defaultdict
from functools import cache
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
WORK = 1000  # looks for a contradiction, for each test and for each loop
CASES = 24  # ways that a test can fail, or that numbers can differ
LOOPS = 2  # with something supposed about each at once
OVER = "over"  # stands for WORK being used up, among what was met
EXAMPLES = 40  # kept of numbers that met all of some constraints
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


def nonnegative_coefficients(p):
    return all(c >= 0 for c in p.values())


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


def meets(numbers, constraints):
    """Whether these meet all the constraints, with 0 for each monomial that is not among them."""
    for p in constraints:
        total = 0
        for m, c in p.items():
            total += c * numbers.get(m, 0) if m else c
        if total < 0:
            return False
    return True


def example(steps):
    """Numbers for what contradicts() eliminated, the last first, as each step says what the ones after leave for it."""
    numbers = {}
    for best, rows in reversed(steps):
        least, most = 0, None
        for p in rows:
            c = p[best]
            rest = sum(d * numbers.get(m, 0) if m else d for m, d in p.items() if m != best)
            if c > 0:
                least = max(least, -(rest // c))
            else:
                most = rest // -c if most is None else min(most, rest // -c)
        if most is not None and most < least:
            return None  # only a fraction would do
        numbers[best] = least
    return numbers


def contradicts(constraints, examples=None):
    """Whether no whole numbers, none of them negative, meet all the constraints.

    True is certain. False is also what it says where it gave up. Where it did not, numbers
    that meet them all are mostly found, and added to 'examples'."""
    steps = []  # what was eliminated, and the constraints that it was in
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
            if not at and all(c < 0 for _, c in key):
                # none is less than 0, so each of these is 0
                one = min(m for m, _ in key)
                same = frozenset([(one, 1)]), 0, one
                break
            if lines.get(frozenset((m, -c) for m, c in key)) == -at:
                one = min((m for m, c in key if abs(c) == 1), key=lambda m: (len(m), m), default=None)
                if one is not None:
                    same = key, at, one
                    break
        if same:
            key, at, one = same
            p = {**dict(key), **({(): at} if at else {})}
            c = p.pop(one)
            instead = {m: -d * c for m, d in p.items()}  # as c is 1 or -1
            steps.append((one, [{**instead, one: -1}, {**{m: -d for m, d in instead.items()}, one: 1}]))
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
            numbers = example(steps) if examples is not None else None
            if numbers is not None and meets(numbers, constraints):
                examples.insert(0, numbers)
            return False
        # each is at least 0, which is one more for it to be above
        best = min(variables, key=lambda m: ((len(above[m]) + 1) * len(below[m]) - len(above[m]) - len(below[m]), m))
        after = {}
        steps.append((best, [{**dict(key), (): lines[key]} for key in above[best] + below[best]]))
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
        self.assumed, self.divisors, self.ends = defaultdict(list), defaultdict(list), {}
        self.into, self.out = defaultdict(list), defaultdict(list)
        self.quotients = {}  # what is divided by what -> the register that it is in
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
            found = re.match(r"(udiv|urem) (?:exact )?(i\d+) (\S+), (%\S+)$", rest)
            if found:
                op, kind, a, b = found.groups()
                self.divisors[block].append((kind, b))
                if op == "udiv":
                    self.quotients.setdefault((kind, a, b), result)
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


class Late(Exception):
    """The time for a function is over."""


class Proof:
    """Proofs about one function."""

    def __init__(self, text):
        self.code = Code(text)
        self.split = {}  # what the proof at hand is by each case of, a block or a register -> the block that it is at
        self.layers = [{}]  # what was worked out, on top of what is supposed for the moment
        self.supposed = {}  # the head of a loop -> what is supposed to hold there
        self.busy = set()
        self.left_to_do = WORK
        self.answers, self.examples = {}, []
        self.until = float("inf")
        self.met = set()  # what was asked about and is being worked out, since the answer at hand was begun

    def contradicts(self, constraints, multiply=False):
        if self.left_to_do <= 0:
            self.met.add(OVER)
            return False
        self.left_to_do -= 1
        return self.answer(constraints, multiply)

    def answer(self, constraints, multiply=False):
        """Most are asked again and again, as what is supposed of a loop changes around them."""
        key = multiply, frozenset([frozenset(p.items()) for p in constraints])
        if time.monotonic() > self.until:
            raise Late
        if key not in self.answers:
            if multiply:
                constraints = constraints + self.products(constraints)
            self.answers[key] = not self.fits(constraints) and contradicts(constraints, self.examples)
            del self.examples[EXAMPLES:]
        return self.answers[key]

    def fits(self, constraints):
        """Whether numbers that met other constraints meet these. Most questions are close to one before."""
        for i, numbers in enumerate(self.examples):
            if meets(numbers, constraints):
                self.examples.insert(0, self.examples.pop(i))
                return True
        return False

    # -- what was worked out

    def known(self, key):
        for layer in reversed(self.layers):
            if key in layer:
                return layer[key]
        return None

    def note(self, key, value):
        self.layers[-1][key] = value
        return value

    def once(self, key, depth, find, own=None):
        """What 'find' gives, or what it gave before if it would not give more now.

        What is being worked out is not gone into again, so an answer can lack what
        came of that. It is as good as a new one while the same is being worked out."""
        answers = self.layers[-1].setdefault(("once", key), [])
        for met, least, result in answers:
            if least <= depth and met <= self.busy:
                self.met |= met
                return result
        outer, self.met = self.met, set()
        result = find()
        self.met.discard(own)
        if OVER not in self.met:
            answers.append((frozenset(self.met), depth, result))
        self.met |= outer
        return result

    # -- registers

    @staticmethod
    @cache
    def read(text):
        """(operation, flags, type, operands) of a register."""
        found = re.match(r"(add|sub|mul|shl|lshr|ashr|udiv|sdiv|urem|srem|and|or|xor) ((?:nuw |nsw |exact |disjoint )*)(i\d+) (\S+), (\S+)$", text)
        if found:
            return found.group(1), found.group(2), found.group(3), found.groups()[3:]
        found = re.match(r"(zext|sext|trunc|freeze) ((?:nneg |nuw |nsw )*)(i\d+) (\S+)(?: to (i\d+))?$", text)
        if found:
            return found.group(1), found.group(2), found.group(3), (found.group(4), found.group(5))
        found = ELEMENT.match(text)
        if found:
            size = SIZES.get(found.group(2)) or Proof.size_of(found.group(2))
            if size:
                return "element", found.group(1), "ptr", (found.group(3), found.group(5), str(size), found.group(4))
        found = re.match(r"select i1 (\S+), (i\d+|ptr) (\S+), (?:i\d+|ptr) (\S+)$", text)
        if found:
            return "select", "", found.group(2), (found.group(1), found.group(3), found.group(4))
        found = re.match(r"phi (i\d+|ptr) (.*)$", text)
        if found:
            return "phi", "", found.group(1), tuple(re.findall(r"\[ (.+?), %(\"[^\"]*\"|\S+) \]", found.group(2)))
        found = re.match(r"(?:tail |musttail |notail )?call .*?(i\d+) @llvm\.(umin|umax|smin|smax|abs|usub\.sat|uadd\.sat)\.i\d+\((.*)\)", text)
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
        if operand in self.busy:
            self.met.add(operand)
        if operand in self.busy or depth > DEPTH:
            return itself

        def find():
            self.busy.add(operand)
            try:
                return self.worked_out(operand, text, depth)
            finally:
                self.busy.discard(operand)

        result = self.once(("value", operand), depth, find, operand)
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
            if op == "add":
                # base + index * -stride, with both operations modulo 2^bits
                for factor, base in ((parts[0], b), (parts[1], a)):
                    mul, _, width, args = self.read(self.code.defs.get(factor, ""))
                    if mul == "mul" and width == kind:
                        n = whole(args[1], bits)
                        if n is not None and n >= 1 << (bits - 1):
                            difference = plus(base, times(self.value(args[0], bits, depth), number(n - (1 << bits))))
                            if self.holds(difference, block, depth + 1):
                                return difference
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
        if op == "and" and (by := whole(parts[1], bits)) is not None and (size := (1 << bits) - by) & size - 1 == 0:
            # without its lowest bits, which is so many times what the same is once shifted down
            for other, text in self.code.defs.items():
                if re.fullmatch(rf"lshr (?:exact )?{kind} {re.escape(parts[0])}, {size.bit_length() - 1}", text) and self.code.leads(self.code.home[other], block):
                    return times({(other,): 1}, number(size))
        if op == "xor" and whole(parts[1], bits) == (1 << bits) - 1:
            return plus(number((1 << bits) - 1), self.value(parts[0], bits, depth), -1)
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
        key = ("beside", register)
        if key in self.busy:
            self.met.add(key)
            return []
        self.busy.add(key)
        try:
            return self.note(key, self.bounds(register))
        finally:
            self.busy.discard(key)

    def around(self, register):
        """The registers in what always holds of one."""
        found = self.known(("around", register))
        if found is None:
            found = set().union(*map(atoms, self.beside(register)))
            if ("beside", register) not in self.busy:
                self.note(("around", register), found)
        return found

    def counter(self, register):
        """Every path keeps the same loop counter or adds one to it."""
        todo, seen, base = [register], set(), None
        while todo:
            r = todo.pop()
            if r in seen:
                continue
            seen.add(r)
            if len(seen) > 32 or r not in self.code.home:
                return
            op, _, _, parts = self.read(self.code.defs[r])
            if op == "phi" and self.code.home[r] in self.code.loops:
                if base is not None and base != r:
                    return
                base = r
            elif op == "phi":
                todo.extend(x for x, _ in parts)
            elif op == "select":
                todo.extend(parts[1:])
            elif op == "add" and parts[1] == "1":
                if base is not None and base != parts[0]:
                    return
                base = parts[0]
            else:
                return
        if base is None or base == register or not self.code.defs.get(base, "").startswith("phi "):
            return
        head = self.code.home[base]
        if head in self.code.loops and all(self.code.home[r] in self.code.above and self.code.leads(head, self.code.home[r]) for r in seen):
            return base

    def bounds(self, register):
        text = self.code.defs.get(register)
        itself = {(register,): 1}
        if text is None:
            return [plus(number((1 << 64) - 1), itself, -1)]
        op, flags, kind, parts = self.read(text)
        bits = self.bits(parts[1]) if op in ("zext", "sext", "trunc") else 1 if op == "icmp" else self.bits(kind)
        result = [plus(number((1 << bits) - 1), itself, -1)]

        def of(i, width=None):
            return self.value(parts[i], width or self.bits(kind))

        # A wrapped offset cannot exceed the full product plus the row.
        # A sum loses at most one modulus, a difference can only gain one.
        if op == "mul":
            result.append(plus(times(of(0), of(1)), itself, -1))
        elif op == "add":
            lost = plus(plus(of(0), of(1)), itself, -1)
            result += [plus(number(1 << bits), lost, -1), lost]
        elif op == "sub":
            result.append(plus(plus(itself, of(1)), of(0), -1))
        elif op == "shl":
            # Bits lost to wrapping can only reduce the unsigned product.
            shift = whole(parts[1], bits)
            if shift is not None and shift < bits:
                result.append(plus(times(of(0), number(1 << shift)), itself, -1))
        elif op in ("udiv", "lshr", "urem", "and", "umin", "umax", "trunc", "or", "select", "usub.sat", "uadd.sat"):
            if op == "udiv" or op == "lshr" and whole(parts[1], bits) is not None:
                by = of(1) if op == "udiv" else number(1 << whole(parts[1], bits))
                whole_part = times(itself, by)
                result += [plus(of(0), whole_part, -1), plus(plus(plus(whole_part, by), number(-1)), of(0), -1)]
            elif op == "lshr":
                result.append(plus(of(0), itself, -1))
                # The largest possible result shifts all ones by the same amount.
                if parts[1].startswith("%") and parts[0] != "-1":
                    for mask, instruction in self.code.defs.items():
                        if instruction == f"lshr {kind} -1, {parts[1]}" and self.code.leads(self.code.home[mask], self.code.home[register]):
                            result.append(plus({(mask,): 1}, itself, -1))
            elif op in ("urem", "and", "umin"):
                by = of(1)
                if op == "and" and constant(by) is not None and not constant(by) & constant(by) + 1:
                    op, by = "urem", plus(by, number(1))  # the lowest bits
                most = plus(by, number(1), -1) if op == "urem" else by
                result += [plus(most, itself, -1), plus(of(0), itself, -1)]
                if op == "and" and constant(by) is not None:
                    # Rounding down removes at most the cleared bits.
                    result.append(plus(plus(itself, number((1 << bits) - 1 - constant(by))), of(0), -1))
                if op == "urem":
                    # what is taken from it is so many times the other, which the code may have worked out itself
                    quotient = self.code.quotients.get((kind, parts[0], parts[1])) if text.startswith("urem") else None
                    if quotient is None or not self.code.leads(self.code.home[quotient], self.code.home[register]):
                        quotient = "/" + register
                    exact = plus(plus(of(0), itself, -1), times({(quotient,): 1}, by), -1)
                    result += [exact, {m: -c for m, c in exact.items()}]
            elif op == "umax":
                result += [plus(itself, of(0), -1), plus(itself, of(1), -1)]
            elif op == "usub.sat":
                result += [plus(of(0), itself, -1), plus(plus(itself, of(1)), of(0), -1)]
            elif op in ("or", "uadd.sat"):
                result += [plus(itself, of(0), -1), plus(itself, of(1), -1), plus(plus(of(0), of(1)), itself, -1)]
            elif op == "trunc":
                result.append(plus(of(0), itself, -1))
            elif op == "select":
                a, b = constant(of(1)), constant(of(2))
                if a is not None and b is not None:
                    result += [plus(itself, number(-min(a, b))), plus(number(max(a, b)), itself, -1)]
        if op in ("phi", "select") and (base := self.counter(register)):
            result.append(plus(plus({(base,): 1}, number(1)), itself, -1))
        # Reuse the loop's power of two in byte counts and hash slots.
        if op in ("shl", "lshr") and parts[1].startswith("%"):
            shift = self.unextended(parts[1])
            for head in self.code.loops:
                table = self.table_test(head)
                if not table:
                    continue
                slots, exponent, _, width = table
                if register == slots or width != bits or not self.code.leads(head, self.code.home[register]):
                    continue
                capacity = {(slots,): 1}
                if op == "shl" and shift == exponent:
                    by = whole(parts[0], bits)
                    if by is not None:
                        result.append(plus(times(capacity, number(by)), itself, -1))
                elif op == "lshr":
                    sub, _, _, args = self.read(self.code.defs.get(shift, ""))
                    if sub == "sub" and args[0] == str(bits) and self.unextended(args[1]) == exponent:
                        result.append(plus(plus(capacity, number(-1)), itself, -1))
        # Only a range before the callee describes the result. Arguments can have their own ranges.
        found = re.match(r"(?:tail |musttail |notail )?call (?:\w+ )*range\(i\d+ (-?\d+), (-?\d+)\)", text)
        if found and 0 <= int(found.group(1)) < int(found.group(2)):
            result += [plus(itself, number(-int(found.group(1)))), plus(number(int(found.group(2)) - 1), itself, -1)]
        return result

    # -- conditions

    def condition(self, register, truth, depth=0):
        """The ways in which a condition can be so: lists of constraints."""
        if register in ("true", "false"):
            return [[]] if (register == "true") == truth else []
        return self.once(("condition", register, truth), depth, lambda: self.ways(register, truth, depth))

    def ways(self, register, truth, depth):
        text = self.code.defs.get(register, "")
        # Match a branch on a flag with a dominating test of its low bit.
        if trunc := re.fullmatch(r"trunc (?:nuw |nsw )*i\d+ (%\S+) to i1", text):
            for other, expr in self.code.defs.items():
                if (expr.startswith("and ") and expr.endswith(" " + trunc[1] + ", 1")
                        and self.code.leads(self.code.home[other], self.code.home[register])):
                    return [[{(other,): 1, (): -1}]] if truth else [[{(other,): -1}]]
        # A test of the low bit can use an earlier truncation to i1.
        if test := re.fullmatch(r"icmp (?:samesign )?(eq|ne) i\d+ (%\S+), 0", text):
            mask = re.fullmatch(r"and i\d+ (%\S+), 1", self.code.defs.get(test[2], ""))
            if mask:
                for other, expr in self.code.defs.items():
                    if (expr.startswith("trunc ") and expr.endswith(" " + mask[1] + " to i1")
                            and self.code.leads(self.code.home[other], self.code.home[register])):
                        return self.condition(other, truth == (test[1] == "ne"), depth)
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
        if text.startswith("phi i1 ") and self.code.home[register] not in self.code.loops and depth <= DEPTH:
            # so it came from one of the blocks where that is so, along with what else holds there
            home, ways = self.code.home[register], []
            for value, before in self.read(text)[3]:
                if before not in self.code.place:
                    continue
                more = self.settled(self.since(self.code.above[home], before, depth + 1))
                here = [p for other in more if len(other) == 1 for p in other[0]]
                ways += [x + y + here for x in self.condition(value, truth, depth + 1) for y in self.edge(before, home, depth + 1)]
            return ways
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
        # Unsigned (x - start) < length, with or without wrapping at zero.
        if test in ("ult", "uge") and (limit := whole(b, bits)) is not None:
            op, _, _, args = self.read(self.code.defs.get(a, ""))
            if op == "add" and (offset := whole(args[1], bits)) is not None and 1 << (bits - 1) <= offset:
                value = self.value(args[0], bits, depth)
                start = (1 << bits) - offset
                wraps = limit >= offset
                lo, hi = (number(limit - offset), number(start)) if wraps else (number(start), number(start + limit))
                if (test == "ult") == wraps:
                    return [[self.compare("ult", value, lo)], [self.compare("uge", value, hi)]]
                return [[self.compare("uge", value, lo), self.compare("ult", value, hi)]]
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
            return [self.equal(a, p, q, depth)]
        if test == "ne":
            return [[self.compare("ult", p, q)], [self.compare("ugt", p, q)]]
        return [[self.compare(test, p, q)]]

    @staticmethod
    def compare(test, p, q):
        if test in ("ugt", "uge"):
            p, q = q, p
        return plus(plus(q, p, -1), number(-1 if test in ("ult", "ugt") else 0))

    def equal(self, register, p, q, depth):
        # Carry the original tag into tests of its masked value.
        rows = [plus(p, q, -1), plus(q, p, -1)]
        op, _, kind, args = self.read(self.code.defs.get(register, ""))
        if op == "and" and (mask := whole(args[1], self.bits(kind))) is not None:
            bits = self.bits(kind)
            original = self.value(args[0], bits, depth)
            cleared = number((1 << bits) - 1 - mask)
            rows += [plus(original, q, -1), plus(plus(q, cleared), original, -1)]
        return rows

    def edge(self, name, other, depth=0):
        """The ways in which a block can go on to another."""
        end = self.code.ends[name]
        if end[0] == "if" and end[2] != end[3]:
            return self.condition(end[1], other == end[2], depth)
        if end[0] == "switch":
            kind, operand = end[1].split(" ")
            value = self.value(operand, self.bits(kind), depth)
            ways = [self.equal(operand, value, number(v % (1 << self.bits(kind))), depth) for v, to in end[3] if to == other]
            if other != end[2]:
                return ways
            if not ways and len(end[3]) <= CASES // 4:
                # below the least of the numbers, between two of them, or above the most
                listed = sorted({v % (1 << self.bits(kind)) for v, _ in end[3]})
                between = zip([-1, *listed], [*listed, 1 << self.bits(kind)])
                return [[plus(value, number(-a - 1)), plus(number(b - 1), value, -1)] for a, b in between if b - a > 1]
        return [[]]

    def since(self, above, block, depth):
        """What came to hold on the way to a block from one that each way to it goes through."""
        result, name = [], block
        while name != above:
            result += [self.condition(c, True, depth) for c in self.code.assumed[name]]
            # nothing goes on after a division by 0, which is why clang drops what says that there is none
            result += [[[plus(self.value(by, self.bits(kind), depth), number(-1))]] for kind, by in self.code.divisors[name]]
            if name in self.code.loops:
                result += [[[p]] for p in self.stays(name, depth)]
            if name == self.code.first:
                break
            inside, back = self.code.loops.get(name, ((), ()))
            before = [b for b in self.code.into[name] if b not in back]
            if len(before) == 1:
                ways = self.edge(before[0], name, depth)
                if back:
                    # what a loop was gone into with is still so if it is about nothing that changes in it
                    ways = [[p for p in way if not any(self.code.home.get(a.lstrip("/")) in inside or a == "#" + name for a in atoms(p))] for way in ways]
                result.append(ways)
            name = self.code.above[name]
        return [ways for ways in result if ways != [[]]]

    def facts(self, block, depth=0):
        """What holds in a block: a list of lists of ways, one of each of which is so."""
        found = self.known(("facts", block))
        if found is not None:
            return found
        key = ("facts", block)
        if key in self.busy:
            self.met.add(key)
            return []

        def find():
            self.busy.add(key)
            try:
                return self.settled(self.since(None, block, depth))
            finally:
                self.busy.discard(key)

        result = self.once(key, depth, find, key)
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
                ways = [way for way in ways if not self.answer(near + way)]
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
        if nonnegative_coefficients(goal):
            return True
        if depth > DEPTH:
            return False
        return self.impossible([[[plus(number(-1), goal, -1)]], *more], self.facts(block, depth), block, depth)

    def impossible(self, asked, facts, block, depth):
        """Whether what is asked about cannot be so along with the facts."""
        split, self.split = self.split, {}
        try:
            return all(self.one(sum(ways, []), facts, block, depth) for ways in product(*asked))
        finally:
            self.split = split

    def one(self, asked, facts, block, depth):
        certain = [ways[0] for ways in facts if len(ways) == 1]
        open_ = [ways for ways in facts if len(ways) != 1]
        if any(not ways for ways in open_):
            return True  # there is no way here
        chosen, about, used, done = list(asked), set(), set(), set()
        for p in asked:
            about |= atoms(p)
        named = [set().union(*map(atoms, group)) for group in certain]
        self.gather(certain, named, False, chosen, about, used, done)
        close, close_about = chosen + self.products(chosen), set(about)
        if self.contradicts(close):
            return True
        if self.in_turn(asked, open_, certain, close, about):
            return True
        # a wider look takes more of what there is to do a proof with, so not for one within others
        before = len(chosen)
        if depth < 2:
            self.gather(certain, named, True, chosen, about, used, done)
        if len(chosen) > before:
            wide = chosen + self.products(chosen)
            if self.contradicts(wide) or self.in_turn(asked, open_, certain, wide, about):
                return True
        if self.by_cases(asked, facts, close_about, block, depth):
            return True
        # what one of several ways for it says can be what the ways into a block settle
        beside = {a for w in open_ if depth == 0 for a in set().union(*(atoms(p) for g in w for p in g)) if w and {b for g in w for p in g for b in atoms(p)} & close_about}
        return bool(beside - close_about) and self.by_cases(asked, facts, beside - close_about, block, depth)

    def in_turn(self, asked, open_, certain, chosen, about):
        """The same with one of the ways in which something else is so, each in turn."""
        first = {a for p in asked for a in atoms(p)}
        near = [w for w in open_ if any(atoms(p) & about for g in w for p in g)]
        near = sorted(near, key=lambda w: (not any(atoms(p) & first for g in w for p in g), len(w)))[:5]
        # A branch can establish the guard of the only conditional bound.
        if len(near) == 1 and len(open_) > 1:
            guard = {a for g in near[0] for p in g for a in atoms(p)} - about
            near += [w for w in open_ if w is not near[0] and any(atoms(p) & guard for g in w for p in g)][:4]
        for count in (1, 2):
            for picked in combinations(near, count):
                size = 1
                for w in picked:
                    size *= len(w)
                new = {a for w in picked for g in w for p in g for a in atoms(p)} - about
                also = [p for group in certain if new and len(group) == 1 and atoms(group[0]) <= new for p in group]
                ways = (chosen + also + sum(g, []) for g in product(*picked))
                if size <= CASES and all(self.contradicts(way, True) for way in ways):
                    return True
        return False

    def gather(self, certain, named, through, chosen, about, used, done):
        """Take in what has to do with what is asked about: what holds of the same registers, and then of those.

        With 'through', also what holds of a register that one of them went into."""
        for _ in range(ROUNDS):
            before = len(chosen)
            for a in sorted(about - done):
                done.add(a)
                if a.startswith("%"):
                    chosen += self.beside(a)
            fresh = set()
            for i, group in enumerate(certain):
                if i in used:
                    continue
                has = named[i]
                if not has.isdisjoint(about) or through and any(not self.around(a).isdisjoint(about) for a in sorted(has) if a.startswith("%")):
                    used.add(i)
                    chosen += group
                    fresh |= has
            for p in chosen[before:]:
                fresh |= atoms(p)
            if fresh <= about:
                break
            about |= fresh

    def products(self, chosen):
        """What follows for the monomials of two registers that are there."""
        pairs = {m for p in chosen for m in p if len(m) > 1}
        result, done = [], set()
        if not pairs:
            return result
        lines = [p for p in chosen if p and max(map(len, p)) == 1]
        for _ in range(2):
            for m in sorted(pairs - done)[:12]:
                done.add(m)
                for i, a in enumerate(m):
                    rest = m[:i] + m[i + 1:]
                    for p in lines:
                        if (a,) in p and len(p) <= 6 and abs(p.get((), 0)) < 1 << 31:
                            result.append(times(p, {rest: 1}))
            pairs = {m for p in result for m in p if len(m) > 1}  # and for those which came with these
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
            if home in tried or home in self.split or home in self.code.loops or len(self.code.into[home]) > 12:
                continue
            if not any(self.code.leads(home, name) for name in (block, *self.split.values())):
                continue
            tried.add(home)
            if len(tried) > 2:
                break
            together = [r for r, t in self.code.blocks[home] if r and t.startswith(("phi i", "phi ptr"))]
            if all(self.came(before, home, together, asked, facts, block, depth) for before in self.code.into[home]):
                return True
        for a in sorted(about):
            op = self.read(self.code.defs[a]) if a in self.code.defs else ("",)
            if op[0] in ("select", "umin", "umax") and a not in tried and a not in self.split and len(tried) < 3:
                tried.add(a)
                bits = self.bits(op[2])
                if op[0] == "select":
                    ways = [(op[3][1], self.condition(op[3][0], True, depth)), (op[3][2], self.condition(op[3][0], False, depth))]
                else:
                    x, y = (self.value(p, bits, depth) for p in op[3])
                    less = plus(y, x, -1) if op[0] == "umin" else plus(x, y, -1)
                    ways = [(op[3][0], [[less]]), (op[3][1], [[{m: -c for m, c in less.items()}]])]
                # what makes it one or the other is asked about too, as it may be what cannot be so here
                split, self.split = self.split, {**self.split, a: block}
                try:
                    if all(self.put([a], [v], asked + way, facts, block, depth) for v, w in ways for way in w):
                        return True
                finally:
                    self.split = split
        return False

    def came(self, before, home, together, asked, facts, block, depth):
        given = []
        for register in together:
            edges = dict((b, v) for v, b in self.read(self.code.defs[register])[3])
            given.append(edges[before])
        more = self.facts(before, depth + 1) + [self.edge(before, home, depth + 1)]
        if len(given) > 1:
            more += self.differences([], more, given)
        split, self.split = self.split, {**self.split, home: before}
        try:
            return self.put(together, given, asked, facts + [w for w in more if w != [[]]], block, depth)
        finally:
            self.split = split

    def put(self, registers, given, asked, facts, block, depth):
        """The same with something else in the place of some registers."""
        bits = [self.bits(self.read(self.code.defs[r])[2]) for r in registers]
        values = {r: self.value(g, b, depth) for r, g, b in zip(registers, given, bits)}
        changed = []
        for ways in facts:
            if any(a in values for g in ways for p in g for m in p for a in m):
                ways = [[replace(p, values) for p in g] for g in ways]
                # a number that is less than 0 is no way for it, and has no register to be found by
                ways = [g for g in ways if all((constant(p) or 0) >= 0 for p in g)]
            changed.append(ways)
        also = [[[p for r, v in values.items() for p in (plus({(r,): 1}, v, -1), plus(v, {(r,): 1}, -1))]]]
        # The selected sum or difference may wrap at its definition.
        # Only discard a possibility if the selected path rules it out.
        for r, g in zip(registers, given):
            if not self.code.defs[r].startswith("select "):
                continue
            op, _, kind, args = self.read(self.code.defs.get(g, ""))
            if op not in ("add", "sub") or values[r] != {(g,): 1}:
                continue
            width = self.bits(kind)
            sign = 1 if op == "add" else -1
            delta = plus(values[r], self.value(args[0], width, depth), -1)
            plain = plus(delta, self.value(args[1], width, depth), -sign)
            wrapped = plus(plain, number(sign << width))
            also.append([[plus({}, v, -1), v] for v in (plain, wrapped)])
        # what was chosen between before that is not a proof within this one
        again = any(self.code.defs.get(g, "").startswith("phi ") and self.code.home[g] not in self.code.loops for g in given)
        return self.one([replace(p, values) for p in asked], changed + also, block, depth + (not again))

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
        if depth > DEPTH or len(self.supposed) >= LOOPS:
            return []
        inside, back = self.code.loops[head]
        phis = [(r, *self.read(t)[2:]) for r, t in self.code.blocks[head] if r and t.startswith(("phi i", "phi ptr"))]
        phis = [(r, self.bits(k), dict((b, v) for v, b in edges)) for r, k, edges in phis if k != "i1"]
        if not phis:
            return []
        enter = [b for b in self.code.into[head] if b not in back]
        # how many times the loop was gone through, which is no register
        turns = "#" + head

        def incoming(r, bits, before):
            # A countdown can wrap on exit. It is enough that the
            # decrement fits on every path back to the loop header.
            value = self.value(r, bits, 1)
            if before in back and value == {(r,): 1}:
                op, _, _, args = self.read(self.code.defs.get(r, ""))
                if (op == "sub" or op == "add" and args[1].startswith("-")) and (n := whole(args[1], bits)) is not None:
                    step = n if op == "sub" else (1 << bits) - n
                    difference = plus(self.value(args[0], bits, 1), number(-step))
                    wraps = plus(number(-1), difference, -1)
                    if all(self.answer([*path, wraps]) for path in self.edge(before, head, 1)):
                        return difference
            return value

        def after(p, before, suppose):
            """A constraint on the registers as they are once 'before' has gone on to the head."""
            values = {r: incoming(edges[before], bits, before) for r, bits, edges in phis}
            values[turns] = {(turns,): 1, (): 1} if suppose else {}
            return replace(p, values)

        differences = [r for name in self.code.place if name in inside for r, t in self.code.blocks[name] if r and re.match(r"sub (?:nsw )?i64 ", t)]
        before_, self.left_to_do = self.left_to_do, WORK
        # what is being worked out elsewhere is no reason to do without it here: what is supposed ends this
        busy, self.busy, met, self.met = self.busy, set(), self.met, set()
        under = len(self.layers)
        self.suppose(head, [], under)
        limit = self.shift_limit(head, back, phis, turns)
        tries = self.tries(head, inside, back, enter, phis, turns, bool(limit))
        def check(p, edges, step, allowance):
            reserved = max(0, self.left_to_do - allowance)
            self.left_to_do -= reserved
            ok = all(self.reaches(after(p, b, step), b, head) for b in edges)
            self.left_to_do += reserved
            return ok

        # If one guess used up the loop's whole budget, try again
        # limiting how much each individual guess can spend.
        guesses = tries
        proved = []
        for allowance in (WORK, 16):
            if allowance != WORK:
                if self.left_to_do:
                    break
                proved = tries
                self.left_to_do = WORK
                self.suppose(head, [], under)
            tries = [p for p in guesses if check(p, enter, False, allowance)]
            # Removing an assumption may invalidate another candidate.
            while tries:
                self.suppose(head, tries, under, differences)
                kept = [p for p in tries if check(p, back, True, allowance)]
                if len(kept) == len(tries):
                    break
                tries = kept
        tries.extend(p for p in proved if p not in tries)
        tries.extend(limit)
        tries.extend(self.doubling(head, enter, back))
        del self.layers[under:]
        self.left_to_do, self.busy, self.met = before_, busy, met
        del self.supposed[head]
        if not self.supposed:
            self.layers[0]["stays", head] = tries
        return self.note(("stays", head), tries)

    def unextended(self, register):
        op, _, _, parts = self.read(self.code.defs.get(register, ""))
        return parts[0] if op == "zext" else register

    def table_test(self, head):
        end = self.code.ends.get(head)
        if not end or end[0] != "if" or end[2] != head or end[3] == head:
            return None
        test, _, _, parts = self.read(self.code.defs.get(end[1], ""))
        if test != "icmp" or parts[0] != "ult":
            return None
        slots, target = parts[1:]
        op, _, kind, args = self.read(self.code.defs.get(slots, ""))
        if op == "shl" and args[0] == "1" and self.code.home[slots] == head:
            return slots, self.unextended(args[1]), target, self.bits(kind)
        return None

    def doubling(self, head, enter, back):
        """The capacity starts within twice the target and only doubles while smaller."""
        table = self.table_test(head)
        if not table or not enter or back != [head]:
            return []
        slots, exponent, target, bits = table
        op, _, _, args = self.read(self.code.defs.get(exponent, ""))
        if op != "phi" or self.code.home[exponent] != head or self.code.home.get(target) == head:
            return []
        incoming = {block: v for v, block in args}
        step, _, _, parts = self.read(self.code.defs.get(incoming[head], ""))
        if step != "add" or parts != (exponent, "1"):
            return []
        bound = times(self.value(target, bits, 1), number(2))
        for before in enter:
            start = incoming[before]
            if not start.isdigit() or int(start) >= bits or not self.reaches(plus(bound, number(-1 << int(start))), before, head):
                return []
        capacity = {(slots,): 1}
        return [plus(capacity, number(-1)), plus(bound, capacity, -1)]

    def suppose(self, head, tries, under, differences=()):
        """Go on with what is supposed at the head of a loop, and without what came of anything else."""
        del self.layers[under:]
        self.layers.append({})
        self.supposed[head] = tries
        # what the differences in the loop are takes what is supposed, and is asked for where
        # there is no room left for a proof of its own
        for register in differences:
            self.value(register, 64, 1)

    def reaches(self, goal, before, head):
        """Whether something holds on the way from a block to the head of a loop."""
        value = constant(goal)
        if value is not None:
            return value >= 0
        edge = self.edge(before, head, 1)
        # A rotated loop may test the next index directly. This needs
        # no solver budget, even after trying other invariants.
        if all(any(nonnegative_coefficients(plus(goal, row, -1)) for row in path) for path in edge):
            return True
        asked = [[[plus(number(-1), goal, -1)]], edge]
        return self.impossible(asked, self.facts(before, 1), before, 2)

    def shift_limit(self, head, back, phis, turns):
        """Each back edge loses at least step bits and needs at least k + 1 bits left."""
        for r, bits, edges in phis:
            step = bits
            for b in back:
                op, _, _, args = self.read(self.code.defs.get(edges[b], ""))
                if op != "lshr" or args[0] != r or not args[1].isdigit() or not 0 < int(args[1]) < bits:
                    break
                step = min(step, int(args[1]))
            else:
                for k in (2 * step, step, 0):
                    if k < bits and all(self.reaches({(r,): 1, (): -(1 << k)}, b, head) for b in back):
                        n = (bits - k + step - 1) // step
                        left = {(): n, (turns,): -1}
                        # At turn n the guard must be false. Earlier the
                        # extra 2^bits makes this constraint vacuous.
                        last = plus({(r,): -1, (): (1 << k) - 1}, left, 1 << bits)
                        return [left, last]
        return []

    def tries(self, head, inside, back, enter, phis, turns, use_turns):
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
        counts = {(turns,): 1}
        for r, step in steps.items():
            if not use_turns and len(enter) == 1 and not starts[r][0] and step == number(1):
                counts = {(r,): 1}  # which says how many times that was itself
        for r, step in steps.items():
            if len(enter) == 1:
                by_turns[r] = plus(starts[r][0], times(step, counts))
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
        # what is tested in the loop, without what changes in it: first as it is, and then along with the
        # numbers in it, of which there are as many as there are accesses at offsets from the same place
        exact = []
        for name in (name for name in self.code.place if name in inside or name in enter):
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
                            exact += [plus(q, number(at)), plus(q, number(at - 1))]
        for p in exact:
            add(p)
        return list(found.values())[:80]

    # -- the tests

    def unproved(self, asked=None, known=(), seconds=float("inf")):
        """The numbers of the tests that may fail, but for those known to. What there is no time for may."""
        left, late = set(), False
        self.until = time.monotonic() + seconds
        for name, lines in self.code.blocks.items():
            for _, text in lines:
                found = re.search(r"@rws\.unproved\.(\d+)\(\)", text)
                if not found or name not in self.code.place:
                    continue
                n = int(found.group(1))
                if n in known or n in left or asked is not None and n not in asked:
                    continue
                try:
                    if late or not self.never(name):
                        left.add(n)
                except Late:
                    late = True
                    left.add(n)
        return left

    def differences(self, asked, facts, joined=None):
        """What differences are that may wrap for all that is known where they are made, but do not here."""
        certain = [p for ways in facts if len(ways) == 1 for p in ways[0]]
        result = []
        distances = defaultdict(list)
        targets = {a for way in asked for p in way for a in atoms(p)}
        for a in sorted(targets | {a for p in certain for a in atoms(p)}):
            found = re.match(r"(sub|add) (?:nsw )?i64 (\S+), (\S+)$", self.code.defs.get(a, ""))
            if not found:
                continue
            if joined is not None and not (found.group(2) in joined and found.group(3) in joined):
                continue
            p, q = self.value(found.group(2), 64), self.value(found.group(3), 64)
            if found.group(1) == "sub":
                distances[found.group(2)].append((a, q))
            # a sum that wraps is how clang takes something away
            exact = plus(p, q, -1) if found.group(1) == "sub" else plus(plus(p, q), number(-1 << 64))
            near = [f for f in certain if atoms(f) & (atoms(p) | atoms(q))]
            if self.answer([*near, plus(number(-1), exact, -1)]):
                result.append([[plus({(a,): 1}, exact, -1), plus(exact, {(a,): 1}, -1)]])
        # The distance to an end from the original base is at most
        # the offset plus the distance from the advanced pointer.
        # Both subtractions are modular. Require a nonnegative offset.
        for group in distances.values():
            for a, base in group:
                if a not in targets:
                    continue
                for b, start in group:
                    offset = plus(start, base, -1)
                    if a != b and nonnegative_coefficients(offset):
                        result.append([[plus(plus(offset, {(b,): 1}), {(a,): 1}, -1)]])
        return result

    def never(self, name):
        """Whether nothing ever comes to a block."""
        if name == self.code.first:
            return False
        for before in self.code.into[name]:
            if before not in self.code.place:
                continue
            self.busy.clear()
            self.met.clear()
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


def functions(text, asked=None):
    """The functions of a module that have a test, of those asked about."""
    for body in re.findall(r"^define .*?^\}", text, re.M | re.S):
        here = {int(n) for n in re.findall(r"@rws\.unproved\.(\d+)\(\)", body)}
        if here if asked is None else here & asked:
            yield body


def unproved(text, asked=None):
    """The numbers of the tests in a module that may fail, of those asked about."""
    left = set()
    for body in functions(text, asked):
        left |= Proof(body).unproved(asked, left)
    return left
