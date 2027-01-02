//! Recover exact expressions where unsigned arithmetic cannot wrap.
//! For everything else use a fresh variable and any safe range bounds.
use super::*;
use crate::ir::{field_name, field_of, low_bits};

pub(super) fn maximum(bits: u32) -> Poly {
    Poly::constant(&Int::pow2(bits) - &Int::ONE)
}

impl<'a> Proof<'a> {
    pub(super) fn value(&mut self, r: &'a str, bits: u32, depth: usize) -> Poly {
        if let Some(n) = Int::unsigned(r, bits) {
            return Poly::constant(n);
        }
        let code = self.code;
        if let Some(p) = self.layers.iter().rev().find_map(|l| l.values.get(r)) {
            return p.clone();
        }
        let itself = var(code.atom(r));
        if !code.defs.contains_key(r) {
            return itself;
        }
        let key = Key::Value(r);
        if self.busy.contains(&key) {
            self.met.insert(key);
            return itself;
        }
        if depth > DEPTH || self.late {
            return itself;
        }
        let Answer::Value(result) = self.once(key, depth, |s| {
            s.busy.insert(key);
            let value = s.worked_out(r, depth);
            s.busy.remove(&key);
            Answer::Value(value)
        }) else {
            unreachable!()
        };
        if self.busy.is_empty() || result != itself {
            self.layer().values.insert(r, result.clone());
        }
        result
    }

    // The sum or product that llvm.uadd.with.overflow or
    // llvm.umul.with.overflow works out, as it is before it wraps, and
    // the bits that it has to fit.
    pub(super) fn overflowing(&mut self, r: &'a str, depth: usize) -> Option<(Poly, u32)> {
        let call = self.code.defs.get(r)?;
        let product = match call.op {
            "umul.ov" => true,
            "uadd.ov" => false,
            _ => return None,
        };
        let (x, y, bits) = (call.args[0], call.args[1], call.bits);
        let a = self.value(x, bits, depth);
        let b = self.value(y, bits, depth);
        let exact = if product {
            a.times(&b, self.limits)?
        } else {
            a.plus(&b)
        };
        Some((exact, bits))
    }

    fn worked_out(&mut self, r: &'a str, depth: usize) -> Poly {
        let c = self.code;
        let ins = &c.defs[r];
        let (op, flags, bits, p) = (ins.op, ins.flags, ins.bits, &ins.args);
        let home = c.home[r];
        let itself = || var(c.atom(r));
        let nuw = flags.contains("nuw");
        match op {
            "add" | "sub" | "mul" | "shl" | "or" if op != "or" || flags.contains("disjoint") => {
                let a = self.value(p[0], bits, depth);
                let mut b = self.value(p[1], bits, depth);
                let by = Int::unsigned(p[1], bits);
                if op == "or" {
                    return a.plus(&b);
                }
                let mut sub = op == "sub";
                let mut exact = nuw;
                if op == "shl" {
                    let Some(n) = by.and_then(|x| x.as_u32()).filter(|n| *n < bits) else {
                        if c.defs
                            .get(p[0])
                            .is_some_and(|v| v.op == "lshr" && v.args[1] == p[1])
                        {
                            return itself();
                        }
                        // When the selected shifts are k and k + 1, the
                        // multiplier is 2^k times (1 + shift - k).
                        if let Some(choice) = c.defs.get(p[1]).filter(|s| s.op == "select") {
                            if let (Ok(x), Ok(y)) =
                                (choice.args[1].parse::<u32>(), choice.args[2].parse::<u32>())
                            {
                                if nuw && x.max(y) < bits && x.abs_diff(y) == 1 {
                                    let k = x.min(y);
                                    return a
                                        .times(&b.offset(1 - i128::from(k)), self.limits)
                                        .map_or_else(itself, |p| p.scale(&Int::pow2(k)));
                                }
                            }
                        }
                        // A table with 1 << k entries of w bytes takes w << k
                        // bytes, provided that the latter shift loses no bits.
                        if nuw && p[1].starts_with('%') && a.value().is_some() {
                            for &earlier in &c.blocks[home].defs {
                                if earlier == r {
                                    break;
                                }
                                let unit = &c.defs[earlier];
                                if unit.op == "shl" && unit.bits == bits && unit.args == ["1", p[1]]
                                {
                                    return a
                                        .times(&var(c.atom(earlier)), self.limits)
                                        .unwrap_or_else(itself);
                                }
                            }
                        }
                        return itself();
                    };
                    b = Poly::constant(Int::pow2(n));
                } else if op == "add" {
                    // Clang can subtract a byte offset as base + index * -stride.
                    // Only the final difference has to fit, since both
                    // operations are modulo the same power of two.
                    for (factor, base) in [(p[0], &b), (p[1], &a)] {
                        let Some(mul) = c.defs.get(factor) else {
                            continue;
                        };
                        if mul.op != "mul" || mul.bits != bits {
                            continue;
                        }
                        if let Some(n) =
                            Int::unsigned(mul.args[1], bits).filter(|n| *n >= Int::pow2(bits - 1))
                        {
                            let index = self.value(mul.args[0], bits, depth);
                            let difference = base.minus(&index.scale(&(&Int::pow2(bits) - &n)));
                            if self.holds(&difference, home, depth + 1) {
                                return difference;
                            }
                        }
                    }
                    if let Some(n) = by.filter(|n| *n >= Int::pow2(bits - 1)) {
                        sub = true;
                        b = Poly::constant(&Int::pow2(bits) - &n);
                        exact = false;
                    }
                }
                let value = if sub {
                    a.minus(&b)
                } else if op == "add" {
                    a.plus(&b)
                } else {
                    let Some(product) = a.times(&b, self.limits) else {
                        return itself();
                    };
                    product
                };
                if exact
                    || value
                        .value()
                        .is_some_and(|n| *n >= Int::ZERO && *n < Int::pow2(bits))
                {
                    return value;
                }
                let goal = if sub {
                    value.clone()
                } else {
                    maximum(bits).minus(&value)
                };
                if self.holds(&goal, home, depth + 1) {
                    return value;
                }
            }
            "element" => {
                let index = ins.dest;
                let size = Int::Small(ins.size.into());
                let base = self.value(p[0], 64, depth);
                if let Some(v) = Int::unsigned(p[1], index).filter(|n| *n >= Int::pow2(index - 1)) {
                    let back = &(&Int::pow2(index) - &v) * &size;
                    let exact = base.minus(&Poly::constant(back));
                    if flags.contains("inbounds") || self.holds(&exact, home, depth + 1) {
                        return exact;
                    }
                } else {
                    let by = self.value(p[1], index, depth);
                    if nuw
                        || flags.contains("inbounds")
                            && self.holds(&maximum(63).minus(&by), home, depth + 1)
                    {
                        return base.add_scaled(&by, &size);
                    }
                }
            }
            "part" if p[1] == "0" => {
                if let Some((exact, _)) = self.overflowing(p[0], depth) {
                    if self.holds(&maximum(bits).minus(&exact), home, depth + 1) {
                        return exact;
                    }
                }
            }
            "zext" | "freeze" | "reload" => return self.value(p[0], bits, depth),
            // Clang can leave a second test of divisibility in the same block.
            // Use the first remainder only for exactly the same SSA operands.
            "urem" if p.iter().all(|s| s.starts_with('%')) => {
                for &earlier in &c.blocks[home].defs {
                    if earlier == r {
                        break;
                    }
                    let other = &c.defs[earlier];
                    if other.op == "urem" && other.bits == bits && other.args == *p {
                        return var(c.atom(earlier));
                    }
                }
            }
            "and" => {
                if let Some(by) = Int::unsigned(p[1], bits) {
                    // Clang can also clear high bits it knows are zero.
                    let alignment = (&Int::pow2(bits) - &by).power_of_two().or_else(|| {
                        let low = by.as_u64()?.trailing_zeros();
                        if low == 0 || low >= bits {
                            return None;
                        }
                        let high = (&by + &Int::pow2(low)).power_of_two()?;
                        let x = self.value(p[0], bits, depth);
                        self.bounded(&maximum(high).minus(&x), home).then_some(low)
                    });
                    if let Some(shift) = alignment {
                        // An aligned value is the corresponding shifted quotient times its alignment.
                        for (&other, t) in &c.defs {
                            if t.op == "lshr"
                                && t.bits == bits
                                && t.args[0] == p[0]
                                && t.args[1].parse::<u32>() == Ok(shift)
                                && c.leads(c.home[other], home)
                            {
                                return var(c.atom(other)).scale(&Int::pow2(shift));
                            }
                        }
                    }
                    // Each run of bits that the mask keeps is a number of
                    // its own, whatever else is masked of the same register.
                    if let Some(kept) = Self::masked(c, p[0], bits, &by) {
                        return kept;
                    }
                }
            }
            "xor" if Int::unsigned(p[1], bits).as_ref() == maximum(bits).value() => {
                return maximum(bits).minus(&self.value(p[0], bits, depth));
            }
            "sext" | "trunc" => {
                let inner = self.value(p[0], bits, depth);
                let (safe, room) = if op == "sext" {
                    (flags.contains("nneg"), bits - 1)
                } else {
                    (nuw, ins.dest)
                };
                if safe || self.holds(&maximum(room).minus(&inner), home, depth + 1) {
                    return inner;
                }
            }
            _ => (),
        }
        itself()
    }

    // What a mask leaves of an operand, as the fields of the register
    // that the operand is bits of.
    fn masked(c: &'a Code<'a>, operand: &'a str, bits: u32, mask: &Int) -> Option<Poly> {
        if !(2..=64).contains(&bits) {
            return None;
        }
        // Bits that `or disjoint` sets are not bits of its operand, or
        // the result is poison, so the mask keeps a sum of the two.
        let (operand, set) = c.apart(operand, bits);
        let (register, shift, length) = c.view(operand, bits);
        let at = c.fields.get(register)?;
        let mut result = num((set & mask.as_u64()?) as i128);
        let mask = (mask.as_u64()? & low_bits(length)) << shift;
        for f in at.windows(2) {
            let field = low_bits(f[1]) & !low_bits(f[0]);
            if mask & field == field {
                let part = var(c.atom(&field_name(register, f[0], f[1] - 1)));
                result = result.plus(&part.scale(&Int::pow2(f[0] - shift)));
            } else if mask & field != 0 {
                return None;
            }
        }
        Some(result)
    }

    pub(super) fn beside(&mut self, r: &'a str) -> Rows {
        if let Some(v) = self.layers.iter().rev().find_map(|l| l.beside.get(r)) {
            return v.clone();
        }
        let key = Key::Beside(r);
        if !self.busy.insert(key) {
            self.met.insert(key);
            return vec![];
        }
        let result = self.bounds(r);
        self.layer().beside.insert(r, result.clone());
        self.busy.remove(&key);
        result
    }

    pub(super) fn around(&mut self, r: &'a str) -> Atoms {
        if let Some(v) = self.layers.iter().rev().find_map(|l| l.around.get(r)) {
            return v.clone();
        }
        let found: Atoms = self.beside(r).iter().flat_map(Poly::atoms).collect();
        if !self.busy.contains(&Key::Beside(r)) {
            self.layer().around.insert(r, found.clone());
        }
        found
    }

    // A lookup can advance a counter on just one of several nested
    // paths. Follow the joins without splitting every path. All leaves
    // must use the same iteration's counter, with at most one increment.
    fn counter(&self, r: &'a str) -> Option<&'a str> {
        let c = self.code;
        let mut todo = vec![r];
        let mut seen = Set::default();
        let mut base = None;
        while let Some(v) = todo.pop() {
            if !seen.insert(v) {
                continue;
            }
            if seen.len() > 32 {
                return None;
            }
            let ins = c.defs.get(v)?;
            let old = match ins.op {
                "phi" if c.loops.contains_key(c.home[v]) => v,
                "phi" => {
                    todo.extend(ins.incoming().map(|(x, _)| x));
                    continue;
                }
                "select" => {
                    todo.extend_from_slice(&ins.args[1..]);
                    continue;
                }
                "add" if ins.args[1] == "1" => ins.args[0],
                _ => return None,
            };
            if base.replace(old).is_some_and(|other| other != old) {
                return None;
            }
        }
        let base = base?;
        let head = *c.home.get(base)?;
        (base != r
            && c.defs[base].op == "phi"
            && c.loops.contains_key(head)
            && seen
                .iter()
                .all(|v| c.above.contains_key(c.home[v]) && c.leads(head, c.home[v])))
        .then_some(base)
    }

    // Whether a bound of a register holds where it is set, with a
    // little work of its own: the proof that asked keeps what it has.
    pub(super) fn bounded(&mut self, goal: &Poly, home: &'a str) -> bool {
        let work = std::mem::replace(&mut self.work, 32);
        let answer = self.holds(goal, home, 1);
        self.work = work;
        answer
    }

    fn bounds(&mut self, r: &'a str) -> Rows {
        let c = self.code;
        let itself = var(c.atom(r));
        let Some(ins) = c.defs.get(r) else {
            // A field is less than two to the number of its bits, and
            // all the fields of a register make it up.
            if let Some((register, low, high)) = field_of(r) {
                if let Some(at) = c.fields.get(register) {
                    let mut total = num(0);
                    for f in at.windows(2) {
                        let part = var(c.atom(&field_name(register, f[0], f[1] - 1)));
                        total = total.plus(&part.scale(&Int::pow2(f[0])));
                    }
                    let (&register, &wide) = c.wide.get_key_value(register).unwrap();
                    let sum = total.minus(&self.value(register, wide, 0));
                    return vec![
                        maximum(high - low + 1).minus(&itself),
                        sum.clone(),
                        sum.neg(),
                    ];
                }
            }
            // A row that says no more than that a register is not
            // negative only takes the place of others.
            let Some(&(l, h)) = c.ranges.get(r) else {
                return vec![maximum(64).minus(&itself)];
            };
            let mut out = vec![num(h - 1).minus(&itself)];
            if l > 0 {
                out.push(itself.offset(-l));
            }
            return out;
        };
        let (op, p) = (ins.op, &ins.args);
        let bits = match op {
            "zext" | "sext" | "trunc" => ins.dest,
            "icmp" => 1,
            _ => ins.bits,
        };
        let mut out = vec![maximum(bits).minus(&itself)];
        let exact = (op == "and").then(|| self.value(r, bits, 0));
        let limits = self.limits;
        let mut of = |i: usize| self.value(p[i], ins.bits, 0);
        match op {
            // Even if a matrix offset wraps, it cannot exceed the
            // full product plus the row. A sum loses at most one
            // modulus, and a difference can only gain one.
            "mul" => {
                if let Some(product) = of(0).times(&of(1), limits) {
                    out.push(product.minus(&itself));
                }
            }
            "add" => {
                let lost = of(0).plus(&of(1)).minus(&itself);
                out.push(Poly::constant(Int::pow2(bits)).minus(&lost));
                out.push(lost);
            }
            "sub" => out.push(itself.plus(&of(1)).minus(&of(0))),
            "shl" => {
                // Bits lost to wrapping can only reduce the unsigned product.
                if let Some(n) = Int::unsigned(p[1], bits)
                    .and_then(|x| x.as_u32())
                    .filter(|n| *n < bits)
                {
                    out.push(of(0).scale(&Int::pow2(n)).minus(&itself));
                } else if let Some(n) = Int::unsigned(p[0], bits) {
                    // A constant shifted by at most s places is at
                    // most the constant shifted by s, and at least
                    // the constant, where that loses no bits.
                    let by = of(1);
                    let home = c.home[r];
                    let most = self.least(bits - 1, home, |s| num(s.into()).minus(&by));
                    let shifted = most.map(|s| &n * &Int::pow2(s));
                    if let Some(shifted) = shifted.filter(|m| *m < Int::pow2(bits)) {
                        out.extend([
                            Poly::constant(shifted).minus(&itself),
                            itself.minus(&Poly::constant(n)),
                        ]);
                    }
                }
                // Shifting right then left by the same amount clears low bits.
                if let Some(right) = c.defs.get(p[0]).filter(|s| {
                    s.op == "lshr" && s.bits == bits && s.args[1] == p[1] && p[1].starts_with('%')
                }) {
                    out.push(self.value(right.args[0], bits, 0).minus(&itself));
                }
            }
            "udiv" | "lshr" | "sdiv" | "ashr" => {
                let by = if matches!(op, "udiv" | "sdiv") {
                    Some(of(1))
                } else {
                    Int::unsigned(p[1], bits)
                        .and_then(|n| n.as_u32())
                        .filter(|&s| s < bits)
                        .map(|shift| Poly::constant(Int::pow2(shift)))
                };
                let divided = of(0);
                // A signed division and shift are the unsigned ones of
                // a number that is not negative as signed, by a
                // constant that is not either. Of a negative number
                // nothing is said.
                let half = maximum(bits - 1);
                let plain = matches!(op, "udiv" | "lshr")
                    || by
                        .as_ref()
                        .is_some_and(|by| by.value().is_some_and(|n| *n <= half.at))
                        && self.bounded(&half.minus(&divided), c.home[r]);
                if !plain {
                } else if let Some(by) = by {
                    let Some(whole) = itself.times(&by, limits) else {
                        return out;
                    };
                    out.push(divided.minus(&whole));
                    out.push(whole.plus(&by).offset(-1).minus(&divided));
                    // A product of x and y divided by a constant c. The
                    // register is x * y at most, as a wrap only takes
                    // from it, and y is not negative: so x <= c - 1 gives
                    // c * quotient <= x * y <= (c - 1) * y, and x <= c
                    // gives quotient <= y. Rows of the solver do not
                    // multiply a bound of x by y - 8, say.
                    let product = c.defs.get(p[0]).filter(|m| m.op == "mul" && m.bits == bits);
                    if let (Some(n), Some(mul)) = (by.value().cloned(), product) {
                        let x = self.value(mul.args[0], bits, 0);
                        let y = self.value(mul.args[1], bits, 0);
                        let plain = x.value().is_none() && y.value().is_none();
                        if plain {
                            let home = c.home[r];
                            for (x, y) in [(&x, &y), (&y, &x)] {
                                let below = by.minus(x).offset(-1);
                                if self.bounded(&below, home) {
                                    out.push(y.scale(&(&n - &Int::ONE)).minus(&whole));
                                } else if self.bounded(&below.offset(1), home) {
                                    out.push(y.minus(&itself));
                                }
                            }
                        }
                    }
                } else {
                    out.push(divided.minus(&itself));
                    // With a variable shift, shifting all ones by the
                    // same amount gives the largest possible result.
                    if p[1].starts_with('%') && p[0] != "-1" {
                        for (&mask, other) in &c.defs {
                            if other.op == "lshr"
                                && other.flags.is_empty()
                                && other.bits == bits
                                && other.args[0] == "-1"
                                && other.args[1] == p[1]
                                && c.leads(c.home[mask], c.home[r])
                            {
                                out.push(var(c.atom(mask)).minus(&itself));
                            }
                        }
                    }
                }
            }
            "urem" | "and" | "umin" => {
                let mut by = of(1);
                // A masked register can be asked about by its own name
                // where it was worked out to be something else.
                if let Some(exact) = exact.filter(|e| *e != itself) {
                    out.extend([itself.minus(&exact), exact.minus(&itself)]);
                }
                let mask = op == "and"
                    && by
                        .value()
                        .is_some_and(|n| (n + &Int::ONE).power_of_two().is_some());
                if mask {
                    by = by.offset(1);
                }
                let remainder = mask || op == "urem";
                out.push(by.minus(&itself).offset(if remainder { -1 } else { 0 }));
                out.push(of(0).minus(&itself));
                // Rounding down by masking can remove at most the
                // cleared bits, even when no shifted quotient is present.
                if op == "and" && !mask {
                    if let Some(n) = by.value() {
                        out.push(
                            itself
                                .plus(&maximum(bits))
                                .minus(&Poly::constant(n.clone()))
                                .minus(&of(0)),
                        );
                    }
                }
                if remainder {
                    let quotient = c
                        .quotients
                        .get(&(bits, p[0], p[1]))
                        .filter(|&&q| op == "urem" && c.leads(c.home[q], c.home[r]));
                    let id = quotient.map_or_else(|| c.atom(&format!("/{r}")), |q| c.atom(q));
                    if let Some(product) = var(id).times(&by, limits) {
                        let exact = of(0).minus(&itself).minus(&product);
                        out.extend([exact.clone(), exact.neg()]);
                    }
                }
            }
            "umax" => out.extend([itself.minus(&of(0)), itself.minus(&of(1))]),
            // As signed, a number below half the modulus is itself and
            // one from there on is negative. So of two numbers below
            // the half, the signed minimum and maximum are the unsigned
            // ones. With a constant c below the half: the minimum is
            // the other number unless that is between c and the half,
            // and is c then, so it is never more than the other
            // number; the maximum is c for a negative number and for
            // one below c, and the number otherwise, so it is c at
            // least and below the half.
            "smin" | "smax" => {
                let (x, y) = (of(0), of(1));
                let half = maximum(bits - 1);
                let home = c.home[r];
                let small = |p: &Poly| p.value().is_some_and(|n| *n <= half.at);
                let both = [&x, &y]
                    .into_iter()
                    .all(|p| small(p) || self.bounded(&half.minus(p), home));
                for (p, q) in [(&x, &y), (&y, &x)] {
                    if op == "smin" && (both || small(q)) {
                        out.push(p.minus(&itself));
                    }
                    if op == "smax" && (both || small(p)) {
                        out.extend([itself.minus(p), half.minus(&itself)]);
                    }
                }
            }
            // max(a - b, 0) is between a - b and a. Saturating
            // addition, like bitwise OR, is between max(a,b) and a+b.
            "usub.sat" => {
                let a = of(0);
                out.extend([a.minus(&itself), itself.plus(&of(1)).minus(&a)]);
            }
            "or" | "uadd.sat" => out.extend([
                itself.minus(&of(0)),
                itself.minus(&of(1)),
                of(0).plus(&of(1)).minus(&itself),
            ]),
            "trunc" => out.push(of(0).minus(&itself)),
            "select" => {
                let (a, b) = (of(1), of(2));
                if let (Some(x), Some(y)) = (a.value(), b.value()) {
                    let (low, high) = if x <= y { (a, b) } else { (b, a) };
                    out.extend([itself.minus(&low), high.minus(&itself)]);
                }
            }
            _ => (),
        }
        // Unsigned wrap can only make the result smaller.
        if matches!(op, "phi" | "select") {
            if let Some(base) = self.counter(r) {
                out.push(var(c.atom(base)).offset(1).minus(&itself));
            }
        }
        // Unsigned division by the same power of two preserves order.
        // Use only shifts already evaluated on every path here.
        if op == "lshr" && p[1].starts_with('%') {
            let x = self.value(p[0], bits, 0);
            let home = c.home[r];
            out.push(x.minus(&itself));
            for (&earlier, other) in &c.defs {
                if earlier == r {
                    break;
                }
                if other.op != "lshr"
                    || other.bits != bits
                    || other.args[1] != p[1]
                    || !c.leads(c.home[earlier], home)
                {
                    continue;
                }
                let y = self.value(other.args[0], bits, 0);
                let shifted = var(c.atom(earlier));
                if self.bounded(&x.minus(&y), home) {
                    out.push(itself.minus(&shifted));
                }
                if self.bounded(&y.minus(&x), home) {
                    out.push(shifted.minus(&itself));
                }
            }
        }
        // Reuse the capacity in a byte count or the high bits of a hash.
        // Clang may widen the exponent after computing width - exponent.
        if matches!(op, "shl" | "lshr") && p[1].starts_with('%') {
            let shift = self.unextended(p[1]);
            for &head in &c.order {
                let Some((slots, exp, _)) = self.table_test(head) else {
                    continue;
                };
                if r == slots || c.defs[slots].bits != bits || !c.leads(head, c.home[r]) {
                    continue;
                }
                let capacity = var(c.atom(slots));
                if op == "shl" && shift == exp {
                    if let Some(by) = Int::unsigned(p[0], bits) {
                        out.push(capacity.scale(&by).minus(&itself));
                    }
                } else if op == "lshr"
                    && c.defs.get(shift).is_some_and(|sub| {
                        sub.op == "sub"
                            && sub.args[0].parse::<u32>() == Ok(bits)
                            && self.unextended(sub.args[1]) == exp
                    })
                {
                    out.push(capacity.offset(-1).minus(&itself));
                }
            }
        }
        // A number below two to the j has all but its low j bits 0.
        if let Some((width, x)) = super::facts::counted(ins.text, "@llvm.ctlz.i") {
            let x = self.value(x, width, 0);
            let home = c.home[r];
            let low = self.least(width, home, |j| maximum(j).minus(&x));
            if let Some(j) = low.filter(|j| *j < width) {
                out.push(itself.clone().offset(i128::from(j) - i128::from(width)));
            }
        }
        if let Some((l, h)) = ins.range {
            out.extend([itself.clone().offset(-l), num(h - 1).minus(&itself)]);
        }
        out
    }

    // The least n up to 'most' at which what 'goal' gives is shown not
    // to be negative, for a goal that holds from some n on.
    fn least(&mut self, most: u32, home: &'a str, goal: impl Fn(u32) -> Poly) -> Option<u32> {
        if !self.bounded(&goal(most), home) {
            return None;
        }
        let (mut low, mut high) = (0, most);
        while low < high {
            let middle = (low + high) / 2;
            if self.bounded(&goal(middle), home) {
                high = middle;
            } else {
                low = middle + 1;
            }
        }
        Some(high)
    }
}
