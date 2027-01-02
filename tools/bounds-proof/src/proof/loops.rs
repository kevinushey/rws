//! Guess invariants from induction variables and comparisons. A guess
//! assumes arithmetic does not wrap. It is only used after a separate
//! induction proof with the actual wrapping semantics.
use super::*;

const CLAIMS: usize = 8;
const TRIES: usize = 80;

impl<'a> Proof<'a> {
    // With 'moved', a value that the loop continues with stands for the
    // phi that receives it.
    fn guess(&self, r: &str, bits: u32, seen: &[&str], moved: &Moved) -> Poly {
        if let Some(n) = Int::unsigned(r, bits) {
            return Poly::constant(n);
        }
        let c = self.code;
        if let Some(&phi) = moved.get(r) {
            return var(phi);
        }
        let itself = || var(c.atom(r));
        let Some(ins) = c.defs.get(r) else {
            return itself();
        };
        if seen.contains(&r) || seen.len() > 12 {
            return itself();
        }
        let mut seen = seen.to_vec();
        seen.push(r);
        let (bits, p) = (ins.bits, &ins.args);
        let arg = |i: usize| self.guess(p[i], bits, &seen, moved);
        match ins.op {
            "zext" | "sext" | "trunc" | "freeze" => arg(0),
            "element" => {
                let by = match Int::unsigned(p[1], ins.dest) {
                    Some(v) if v >= Int::pow2(ins.dest - 1) => {
                        Poly::constant(&v - &Int::pow2(ins.dest))
                    }
                    _ => self.guess(p[1], ins.dest, &seen, moved),
                };
                arg(0).add_scaled(&by, &Int::Small(ins.size.into()))
            }
            "add" => {
                if let Some(v) = Int::unsigned(p[1], bits).filter(|n| *n >= Int::pow2(bits - 1)) {
                    arg(0).plus(&Poly::constant(&v - &Int::pow2(bits)))
                } else {
                    arg(0).plus(&arg(1))
                }
            }
            "sub" => arg(0).minus(&arg(1)),
            "mul" => arg(0).times(&arg(1), self.limits).unwrap_or_else(itself),
            "or" if ins.flags.contains("disjoint") => arg(0).plus(&arg(1)),
            "shl" => match Int::unsigned(p[1], bits).and_then(|v| v.as_u32()) {
                Some(n) if n < bits => arg(0).scale(&Int::pow2(n)),
                _ => itself(),
            },
            _ => itself(),
        }
    }

    pub(super) fn stays(&mut self, head: &'a str, depth: usize) -> Facts {
        if let Some(rows) = self.supposed.get(head) {
            return rows.clone();
        }
        if let Some(rows) = self.layers.iter().rev().find_map(|l| l.stays.get(head)) {
            return rows.clone();
        }
        let c = self.code;
        let info = &c.loops[head];
        let phis: Vec<_> = c.blocks[head]
            .defs
            .iter()
            .copied()
            .filter(|r| c.defs[r].op == "phi" && c.defs[r].bits != 1)
            .collect();
        if phis.is_empty() {
            return vec![];
        }
        // These need no search, and so no limit on it.
        let fixed = self.multiples(head, &phis);
        if depth > DEPTH || self.supposed.len() >= LOOPS || self.late {
            return fixed;
        }
        let enter: Vec<_> = c.blocks[head]
            .incoming
            .iter()
            .copied()
            .filter(|b| !info.back.contains(b))
            .collect();
        let turns = c.atom(&format!("#{head}"));
        let differences: Vec<_> = c
            .order
            .iter()
            .filter(|n| info.inside.contains(*n))
            .flat_map(|n| &c.blocks[n].defs)
            .copied()
            .filter(|r| {
                c.defs[r].text.starts_with("sub i64 ") || c.defs[r].text.starts_with("sub nsw i64 ")
            })
            .collect();
        let work = std::mem::replace(&mut self.work, WORK);
        let busy = std::mem::take(&mut self.busy);
        let met = std::mem::take(&mut self.met);
        let under = self.layers.len();

        let after = |proof: &mut Self, ways: &Ways, before: &'a str, step: bool| {
            let mut values = Values::default();
            for &r in &phis {
                let op = &c.defs[r];
                let incoming = op.incoming_value(before);
                let value = proof.value(incoming, op.bits, 1);
                let value = if step {
                    proof.countdown(incoming, value, before, head)
                } else {
                    value
                };
                values.insert(c.atom(r), value);
            }
            values.insert(turns, if step { var(turns).offset(1) } else { num(0) });
            if let [way] = ways.as_slice() {
                if let [p] = way.as_slice() {
                    return p
                        .replace(&values, proof.limits)
                        .is_some_and(|goal| proof.reaches(&goal, before, head));
                }
            }
            let ways: Option<Ways> = ways
                .iter()
                .map(|way| {
                    way.iter()
                        .map(|p| p.replace(&values, proof.limits))
                        .collect()
                })
                .collect();
            ways.is_some_and(|ways| proof.reaches_one(&ways, before, head))
        };
        self.suppose(head, &[], &fixed, under);
        let limit = self.shift_limit(head, &phis, turns);
        let divided = self.division_limit(head, &phis, &enter, turns);
        let moved = self.moved(head, &phis);
        let mut candidates: Facts = self
            .tries(
                head,
                &enter,
                &phis,
                turns,
                !limit.is_empty() || divided.is_some(),
                &moved,
            )
            .into_iter()
            .map(|p| Rc::new(vec![vec![p]]))
            .collect();
        candidates.extend(self.claims(head, &phis, &moved));
        // A single speculative relationship can exhaust the budget
        // before we even try the induction variable. If that happens,
        // start over with a small allowance for each candidate.
        let guesses = candidates.clone();
        let mut proved = vec![];
        for allowance in [WORK, 16] {
            if allowance != WORK {
                if self.work != 0 || self.late {
                    break;
                }
                self.work = WORK;
                self.suppose(head, &[], &fixed, under);
                // The first pass may have retained just the direct
                // guards. Keep them if a retry finds different bounds.
                proved = std::mem::replace(&mut candidates, guesses.clone());
            }
            let check = |proof: &mut Self, ways: &Ways, edges: &[&'a str], step| {
                let reserved = proof.work.saturating_sub(allowance);
                proof.work -= reserved;
                let ok = !proof.late && edges.iter().all(|&b| after(proof, ways, b, step));
                proof.work += reserved;
                ok
            };
            candidates.retain(|p| check(self, p, &enter, false));
            // Removing an assumption may invalidate another candidate.
            while !candidates.is_empty() {
                self.suppose(head, &candidates, &fixed, under);
                for &r in &differences {
                    self.value(r, 64, 1);
                }
                let n = candidates.len();
                candidates.retain(|p| check(self, p, &info.back, true));
                if n == candidates.len() {
                    break;
                }
            }
        }

        for ways in proved {
            if !candidates.contains(&ways) {
                candidates.push(ways);
            }
        }
        candidates.extend(limit.into_iter().map(|p| Rc::new(vec![vec![p]])));
        if let Some(rows) = self.doubling(head, &enter) {
            candidates.extend(rows.into_iter().map(|p| Rc::new(vec![vec![p]])));
        }
        candidates.extend(divided.map(Rc::new));
        candidates.extend(fixed);
        self.layers.truncate(under);
        self.work = work;
        self.busy = busy;
        self.met = met;
        self.supposed.remove(head);
        self.layer().stays.insert(head, candidates.clone());
        candidates
    }

    // A table doubles until it reaches a fixed target. After any back
    // edge its capacity is at most twice the target. Check the initial
    // capacity separately, since the loop might exit on its first test.
    fn doubling(&mut self, head: &'a str, enter: &[&'a str]) -> Option<Rows> {
        let c = self.code;
        let (slots, exp, target) = self.table_test(head)?;
        let phi = c.defs.get(exp)?;
        if phi.op != "phi"
            || c.home[exp] != head
            || enter.is_empty()
            || c.loops[head].back != [head]
            || c.home.get(target) == Some(&head)
        {
            return None;
        }
        let step = c.defs.get(phi.incoming_value(head))?;
        if step.op != "add" || step.args != [exp, "1"] {
            return None;
        }
        let bits = c.defs[slots].bits;
        let bound = self.value(target, bits, 1).scale(&Int::Small(2));
        for &before in enter {
            let start = phi.incoming_value(before).parse::<u32>().ok()?;
            if start >= bits
                || !self.reaches(
                    &bound.minus(&Poly::constant(Int::pow2(start))),
                    before,
                    head,
                )
            {
                return None;
            }
        }
        let capacity = var(c.atom(slots));
        Some(vec![capacity.clone().offset(-1), bound.minus(&capacity)])
    }

    // The branch consumes the shift, so a defined execution uses an
    // exponent smaller than the word width. Ignore unrelated shifts.
    pub(super) fn table_test(&self, head: &'a str) -> Option<(&'a str, &'a str, &'a str)> {
        let c = self.code;
        let End::If(test, yes, no) = c.blocks[head].end else {
            return None;
        };
        let cmp = c.defs.get(test)?;
        if yes != head || no == head || cmp.op != "icmp" || cmp.args[0] != "ult" {
            return None;
        }
        let unit = c.defs.get(cmp.args[1])?;
        if unit.op != "shl" || unit.args[0] != "1" || c.home[cmp.args[1]] != head {
            return None;
        }
        Some((cmp.args[1], self.unextended(unit.args[1]), cmp.args[2]))
    }

    pub(super) fn unextended(&self, r: &'a str) -> &'a str {
        self.code
            .defs
            .get(r)
            .filter(|op| op.op == "zext")
            .map_or(r, |op| op.args[0])
    }

    // A rotated loop tests the values it continues with. At such a
    // test, the value each back edge gives a phi is that phi's next.
    fn moved(&self, head: &str, phis: &[&'a str]) -> Moved<'a> {
        let c = self.code;
        let info = &c.loops[head];
        let mut moved = Moved::default();
        for &r in phis {
            let op = &c.defs[r];
            let v = op.incoming_value(info.back[0]);
            if info.back.iter().all(|b| op.incoming_value(b) == v)
                && c.home.get(v).is_some_and(|b| info.inside.contains(b))
            {
                moved.entry(v).or_insert(c.atom(r));
            }
        }
        for r in phis {
            moved.remove(r);
        }
        moved
    }

    fn suppose(
        &mut self,
        head: &'a str,
        candidates: &[Rc<Ways>],
        fixed: &[Rc<Ways>],
        under: usize,
    ) {
        self.layers.truncate(under);
        self.layers.push(Layer::default());
        self.supposed.insert(head, [candidates, fixed].concat());
    }

    // The power of two that a value is certainly a multiple of, as a
    // count of low bits that are zero. Sums, products and shifts keep
    // multiples of 2^k when they wrap, since 2^k divides 2^bits, and a
    // value cut to fewer than k bits is zero.
    fn low_zeros(&self, r: &str, known: &Map<&str, u32>, depth: usize) -> u32 {
        const ALL: u32 = 64;
        if let Ok(n) = r.parse::<i128>() {
            return if n == 0 { ALL } else { n.trailing_zeros() };
        }
        if let Some(&k) = known.get(r) {
            return k;
        }
        let Some(op) = self.code.defs.get(r).filter(|_| depth < 8) else {
            return 0;
        };
        let of = |i: usize| self.low_zeros(op.args[i], known, depth + 1);
        let by = || op.args[1].parse::<u32>().ok();
        match op.op {
            "zext" | "sext" | "trunc" | "freeze" => of(0),
            "add" | "sub" | "or" | "xor" => of(0).min(of(1)),
            "and" => of(0).max(of(1)),
            "mul" => (of(0) + of(1)).min(ALL),
            "shl" => by().map_or(0, |n| (of(0) + n).min(ALL)),
            "lshr" | "ashr" => by().map_or(0, |n| of(0).saturating_sub(n)),
            "select" => of(1).min(of(2)),
            "phi" => op
                .incoming()
                .map(|(v, _)| self.low_zeros(v, known, depth + 1))
                .min()
                .unwrap_or(0),
            _ => 0,
        }
    }

    // A counter that starts at a multiple of 2^k and only has
    // multiples of it added is one each time: `used += 4`, set back to
    // zero at 4096. With that, used != 4096 and used <= 4096 leave
    // used <= 4092. The multiple is the largest that the values the
    // phis start with allow and that every way back keeps, given that
    // all the phis have theirs.
    //
    // Only a counter that the loop tests for being equal to something
    // gets this. Elsewhere it would be one more equality for the search
    // to carry, and the solver would write each product of the counter
    // in terms of the quotient, which nothing else is known about.
    fn multiples(&mut self, head: &'a str, phis: &[&'a str]) -> Facts {
        if let Some(found) = self.multiples.get(head) {
            return found.clone();
        }
        let c = self.code;
        let info = &c.loops[head];
        // What the tests for equality in the loop are worked out from,
        // as far as the head of the loop or a few steps.
        let mut tested = Set::default();
        let mut from: Vec<(&str, usize)> = info
            .inside
            .iter()
            .flat_map(|b| &c.blocks[b].defs)
            .filter(|r| c.defs[*r].op == "icmp" && matches!(c.defs[*r].args[0], "eq" | "ne"))
            .map(|&r| (r, 0))
            .collect();
        // A switch is such a test of each of its values.
        for b in &info.inside {
            if let End::Switch { value, .. } = c.blocks[b].end {
                from.push((value, 0));
            }
        }
        while let Some((r, depth)) = from.pop() {
            let inside = c.home.get(r).is_some_and(|b| info.inside.contains(b));
            if !inside || !tested.insert(r) || phis.contains(&r) || depth == 6 {
                continue;
            }
            from.extend(c.defs[r].args.iter().map(|&v| (v, depth + 1)));
        }
        let none = Map::default();
        let mut known: Map<&str, u32> = Map::default();
        for &r in phis {
            let start = c.defs[r]
                .incoming()
                .filter(|(_, b)| !info.back.contains(b))
                .map(|(v, _)| self.low_zeros(v, &none, 0))
                .min()
                .unwrap_or(0);
            known.insert(r, start);
        }
        loop {
            let mut next = known.clone();
            for &r in phis {
                let kept = c.defs[r]
                    .incoming()
                    .filter(|(_, b)| info.back.contains(b))
                    .map(|(v, _)| self.low_zeros(v, &known, 0))
                    .min()
                    .unwrap_or(0);
                next.insert(r, kept.min(known[r]));
            }
            if next == known {
                break;
            }
            known = next;
        }

        let mut found = Facts::new();
        for &r in phis {
            // A value that is always zero says nothing new this way.
            let k = known[r];
            if k == 0 || k >= c.defs[r].bits.min(63) || !tested.contains(r) {
                continue;
            }
            let quotient = var(c.atom(&format!("/{r}")));
            let exact = var(c.atom(r)).minus(&quotient.scale(&Int::pow2(k)));
            found.push(Rc::new(vec![vec![exact.neg(), exact]]));
        }
        self.multiples.insert(head, found.clone());
        found
    }

    // A decrement can wrap on exit while remaining exact on the
    // back edge. Use the edge guard just for this incoming value.
    fn countdown(&mut self, r: &'a str, value: Poly, before: &'a str, head: &'a str) -> Poly {
        let Some(op) = self.code.defs.get(r) else {
            return value;
        };
        if !(op.op == "sub" || op.op == "add" && op.args[1].starts_with('-'))
            || value != var(self.code.atom(r))
        {
            return value;
        }
        let Some(n) = Int::unsigned(op.args[1], op.bits) else {
            return value;
        };
        let step = if op.op == "sub" {
            n
        } else {
            &Int::pow2(op.bits) - &n
        };
        let old = self.value(op.args[0], op.bits, 1);
        let difference = old.minus(&Poly::constant(step));
        let wraps = difference.neg().offset(-1);
        for mut path in self.edge(before, head, 1) {
            path.push(wraps.clone());
            if !self.answer(&path, false) {
                return value;
            }
        }
        difference
    }

    fn reaches(&mut self, goal: &Poly, before: &'a str, head: &'a str) -> bool {
        if let Some(v) = goal.value() {
            return *v >= Int::ZERO;
        }
        let edge = self.edge(before, head, 1);
        // A rotated loop often tests the next index directly. Keep
        // this bound even if other candidates spent the search budget.
        if edge.iter().all(|path| {
            path.iter()
                .any(|row| goal.minus(row).nonnegative_coefficients())
        }) {
            return true;
        }
        let asked = [vec![vec![goal.neg().offset(-1)]], edge];
        let facts = self.facts(before, 1);
        self.impossible(&asked, &facts, before, 2)
    }

    // The same for a candidate that is one of several things, whichever
    // it is: for it to fail, each of them has to.
    fn reaches_one(&mut self, ways: &Ways, before: &'a str, head: &'a str) -> bool {
        let mut asked = vec![];
        for way in ways {
            let rows: Rows = way
                .iter()
                .filter(|p| p.value().is_none_or(|n| *n < Int::ZERO))
                .cloned()
                .collect();
            if rows.is_empty() {
                return true;
            }
            if rows.iter().all(|p| p.value().is_none()) {
                asked.push(rows.iter().map(|p| vec![p.neg().offset(-1)]).collect());
            }
        }
        asked.push(self.edge(before, head, 1));
        let facts = self.facts(before, 1);
        self.impossible(&asked, &facts, before, 2)
    }

    // The ways for a condition to hold, with guess() for its operands.
    // None for more than a few ways, or for anything but unsigned
    // comparisons joined by and, or and not.
    fn says(&self, r: &str, truth: bool, moved: &Moved, depth: usize) -> Option<Ways> {
        if matches!(r, "true" | "false") {
            return Some(if (r == "true") == truth {
                vec![vec![]]
            } else {
                vec![]
            });
        }
        let ins = self.code.defs.get(r).filter(|_| depth <= 4)?;
        let p = &ins.args;
        let both = match ins.op {
            "xor" if ins.bits == 1 && p[1] == "true" => {
                return self.says(p[0], !truth, moved, depth + 1)
            }
            "select" if ins.bits == 1 && p[2] == "false" => Some((true, p[0], p[1])),
            "select" if ins.bits == 1 && p[1] == "true" => Some((false, p[0], p[2])),
            "and" | "or" if ins.bits == 1 && ins.flags.is_empty() => {
                Some((ins.op == "and", p[0], p[1]))
            }
            "icmp" => None,
            _ => return None,
        };
        if let Some((and, a, b)) = both {
            let (mut one, other) = (
                self.says(a, truth, moved, depth + 1)?,
                self.says(b, truth, moved, depth + 1)?,
            );
            let ways = if and == truth {
                facts::cross(self.limits, &one, &other)
            } else {
                one.extend(other);
                one
            };
            return (ways.len() <= 4).then_some(ways);
        }
        let test = if truth {
            p[0]
        } else {
            match p[0] {
                "eq" => "ne",
                "ne" => "eq",
                "ult" => "uge",
                "uge" => "ult",
                "ule" => "ugt",
                "ugt" => "ule",
                _ => return None,
            }
        };
        if matches!(test, "eq" | "ne") && p[2] == "0" {
            let ways = self.zero(p[1], ins.bits, test == "eq", moved, depth);
            return (ways.len() <= 4).then_some(ways);
        }
        let (x, y) = (
            self.guess(p[1], ins.bits, &[], moved),
            self.guess(p[2], ins.bits, &[], moved),
        );
        match test {
            "eq" => Some(vec![vec![x.minus(&y), y.minus(&x)]]),
            "ne" => Some(vec![
                vec![y.minus(&x).offset(-1)],
                vec![x.minus(&y).offset(-1)],
            ]),
            "ult" => Some(vec![vec![y.minus(&x).offset(-1)]]),
            "ule" => Some(vec![vec![y.minus(&x)]]),
            "ugt" => Some(vec![vec![x.minus(&y).offset(-1)]]),
            "uge" => Some(vec![vec![x.minus(&y)]]),
            _ => None,
        }
    }

    // The ways for a value to be zero, or not. Clang tests two values
    // at once as a | b, which is zero where both are.
    fn zero(&self, r: &str, bits: u32, truth: bool, moved: &Moved, depth: usize) -> Ways {
        let joined = self
            .code
            .defs
            .get(r)
            .filter(|op| op.op == "or" && depth <= 4 && !moved.contains_key(r));
        if let Some(op) = joined {
            let (mut one, other) = (
                self.zero(op.args[0], bits, truth, moved, depth + 1),
                self.zero(op.args[1], bits, truth, moved, depth + 1),
            );
            if truth {
                return facts::cross(self.limits, &one, &other);
            }
            one.extend(other);
            return one;
        }
        let p = self.guess(r, bits, &[], moved);
        vec![vec![if truth { p.neg() } else { p.offset(-1) }]]
    }

    // What a test in the loop requires of the values at its head, where
    // that is one thing or another: `depth > 0 || push != 0`. These
    // are candidates like those of tries(), which already has each
    // comparison by itself.
    fn claims(&self, head: &str, phis: &[&str], moved: &Moved) -> Facts {
        let c = self.code;
        let info = &c.loops[head];
        let names: Atoms = phis.iter().map(|r| c.atom(r)).collect();
        let varies = |a| {
            !names.contains(&a)
                && c.home
                    .get(c.name(a))
                    .is_some_and(|b| info.inside.contains(b))
        };
        let mut found = Facts::new();
        for name in c.order.iter().filter(|n| info.inside.contains(*n)) {
            let End::If(test, yes, no) = c.blocks[name].end else {
                continue;
            };
            let fails = [yes, no].map(|to| !c.blocks[to].tests.is_empty());
            if fails[0] == fails[1] {
                continue;
            }
            // As tested, and then as a test of the next values.
            let none = Moved::default();
            for given in [&none, moved]
                .into_iter()
                .take(1 + usize::from(!moved.is_empty()))
            {
                let mut ways = Ways::new();
                for way in self.says(test, fails[1], given, 0).unwrap_or_default() {
                    let rows: Vec<_> = way.iter().map(|p| p.clone().tight()).collect();
                    if rows.iter().flatten().any(|p| p.value().is_some()) {
                        continue;
                    }
                    ways.push(rows.into_iter().flatten().collect());
                }
                let about: Atoms = ways.iter().flatten().flat_map(Poly::atoms).collect();
                if ways.len() < 2
                    || ways.iter().any(Vec::is_empty)
                    || names.is_disjoint(&about)
                    || about.iter().copied().any(varies)
                    || found.iter().any(|w| **w == ways)
                {
                    continue;
                }
                found.push(Rc::new(ways));
                if found.len() == CLAIMS {
                    return found;
                }
            }
        }
        found
    }

    // Follow a choice of next values, but never through a phi from
    // the previous iteration of this loop or one that encloses it.
    fn next_values(&self, head: &str, r: &str) -> Option<Vec<&'a str>> {
        let c = self.code;
        let info = &c.loops[head];
        let ins = &c.defs[r];
        let mut choices = vec![];
        let mut from: Vec<&str> = info.back.iter().map(|b| ins.incoming_value(b)).collect();
        let mut seen = Set::default();
        while let Some(v) = from.pop() {
            if !seen.insert(v) {
                continue;
            }
            if seen.len() > 8 {
                return None;
            }
            let chosen = c.defs.get(v).filter(|_| {
                v != r
                    && c.home
                        .get(v)
                        .is_some_and(|b| info.inside.contains(b) && *b != head)
            });
            match chosen {
                Some(op) if op.op == "phi" => from.extend(op.incoming().map(|(x, _)| x)),
                Some(op) if op.op == "select" => from.extend([op.args[1], op.args[2]]),
                _ => choices.push(v),
            }
        }
        Some(choices)
    }

    // The least and the most that one turn adds to a phi whose next
    // value is chosen among several, each the phi and a constant.
    fn step_range(&self, head: &str, r: &str) -> Option<(Int, Int)> {
        let c = self.code;
        let itself = var(c.atom(r));
        let mut range: Option<(Int, Int)> = None;
        for v in self.next_values(head, r)? {
            let by = self
                .guess(v, c.defs[r].bits, &[], &Moved::default())
                .minus(&itself);
            let n = by.value()?.clone();
            range = Some(match range {
                None => (n.clone(), n),
                Some((low, high)) => (low.min(n.clone()), high.max(n)),
            });
        }
        range.filter(|(low, high)| low != high)
    }

    // A loop extracting digits may keep going to pad with zeros. If the
    // starting value is below d^n and every back edge divides it by at
    // least d, then from turn n-1 on the value is below d. This bounds
    // the number of significant digits without bounding the padding.
    fn division_limit(
        &mut self,
        head: &'a str,
        phis: &[&str],
        enter: &[&'a str],
        turns: Atom,
    ) -> Option<Ways> {
        let c = self.code;
        for &r in phis {
            let phi = &c.defs[r];
            if phi.bits > 64 || enter.is_empty() {
                continue;
            }
            let Some(choices) = self.next_values(head, r) else {
                continue;
            };
            // A padding path may set the next value directly to zero.
            // Any other alternative must be a quotient of this phi.
            let by = choices.into_iter().filter(|v| *v != "0").map(|v| {
                let op = c.defs.get(v)?;
                if op.op != "udiv" || op.flags.contains("exact") {
                    return None;
                }
                let x = op.args[0];
                if x != r
                    && !c
                        .defs
                        .get(x)
                        .is_some_and(|f| f.op == "freeze" && f.args[0] == r)
                {
                    return None;
                }
                Int::unsigned(op.args[1], phi.bits)?.as_u64()
            });
            // None sorts first, so a single unknown step rules this out.
            let Some(Some(d @ 2..)) = by.min() else {
                continue;
            };
            // d^bits always suffices. Only lower the exponent after
            // checking the tighter bound at every entry to the loop.
            let (mut low, mut high) = (1, phi.bits);
            while low < high {
                let n = (low + high) / 2;
                let bound = (d as u128).saturating_pow(n);
                if bound >= 1u128 << phi.bits
                    || enter.iter().all(|&b| {
                        let start = self.value(phi.incoming_value(b), phi.bits, 1);
                        self.reaches(&num(bound as i128 - 1).minus(&start), b, head)
                    })
                {
                    high = n;
                } else {
                    low = n + 1;
                }
            }
            return Some(vec![
                vec![num(high as i128 - 2).minus(&var(turns))],
                vec![num(d as i128 - 1).minus(&var(c.atom(r)))],
            ]);
        }
        None
    }

    // A logical shift on every back edge loses at least 'step' bits
    // each turn. If taking the edge requires the old value to be at
    // least 2^k, only ceil((bits - k) / step) edges are possible.
    // A rotated varint loop tests two groups of bits instead of one.
    fn shift_limit(&mut self, head: &'a str, phis: &[&str], turns: Atom) -> Rows {
        let c = self.code;
        let back = &c.loops[head].back;
        for &r in phis {
            let phi = &c.defs[r];
            let mut step = phi.bits;
            for &b in back {
                let shift = c.defs.get(phi.incoming_value(b)).and_then(|op| {
                    if op.op != "lshr" || op.args[0] != r {
                        return None;
                    }
                    op.args[1].parse::<u32>().ok().filter(|&n| n < phi.bits)
                });
                step = step.min(shift.unwrap_or(0));
                if step == 0 {
                    break;
                }
            }
            if step == 0 || step == phi.bits {
                continue;
            }
            for k in [2 * step, step, 0] {
                if k < phi.bits {
                    let guard = var(c.atom(r)).minus(&Poly::constant(Int::pow2(k)));
                    if back.iter().all(|&b| self.reaches(&guard, b, head)) {
                        let n = (phi.bits - k).div_ceil(step);
                        let left = num(n.into()).minus(&var(turns));
                        // At turn n the guard must be false, even if
                        // the next bounds check precedes the back edge.
                        // Earlier the extra 2^bits makes this vacuous.
                        let last = left.scale(&Int::pow2(phi.bits)).minus(&guard).offset(-1);
                        return vec![left, last];
                    }
                }
            }
        }
        vec![]
    }

    fn tries(
        &self,
        head: &str,
        enter: &[&str],
        phis: &[&str],
        turns: Atom,
        use_turns: bool,
        moved: &Moved,
    ) -> Rows {
        let c = self.code;
        let info = &c.loops[head];
        let mut names: Atoms = phis.iter().map(|r| c.atom(r)).collect();
        names.insert(turns);
        let inside = |a| {
            c.home
                .get(c.name(a))
                .is_some_and(|b| info.inside.contains(b))
        };
        let varies = |a| !names.contains(&a) && inside(a);
        let mut found = Rows::new();
        let mut seen = Set::default();
        // Stop the search as soon as the first TRIES distinct candidates
        // are known. In particular, skip any remaining pairs of phis.
        let mut add = |p: Poly| {
            if let Some(p) = p.tight() {
                if p.len() < 8 && p.atoms().any(|a| names.contains(&a)) && seen.insert(p.clone()) {
                    found.push(p);
                }
            }
            found.len() == TRIES
        };
        let none = Moved::default();
        let mut starts = Values::default();
        let mut steps = Values::default();
        let mut ranges = vec![];
        let mut counts = var(turns);
        for &r in phis {
            let a = c.atom(r);
            let itself = var(a);
            let ins = &c.defs[r];
            let guess = |b: &str| self.guess(ins.incoming_value(b), ins.bits, &[], &none);
            for b in enter {
                let start = guess(b);
                if add(itself.minus(&start)) || add(start.minus(&itself)) {
                    return found;
                }
                starts.insert(a, start);
            }
            let by: Vec<_> = info.back.iter().map(|b| guess(b).minus(&itself)).collect();
            if by
                .iter()
                .all(|p| *p == by[0] && p.atoms().all(|x| !names.contains(&x) && !inside(x)))
            {
                if !use_turns && enter.len() == 1 && starts[&a].is_zero() && by[0] == num(1) {
                    counts = itself;
                }
                steps.insert(a, by[0].clone());
            } else if let Some(range) = self.step_range(head, r) {
                ranges.push((a, range));
            }
        }
        let mut by_turns = Values::default();
        if enter.len() == 1 {
            // Express each constant-step variable in terms of a common
            // iteration counter, and relate pairs directly.
            for &r in phis {
                let a = c.atom(r);
                if let Some(step) = steps.get(&a) {
                    let Some(change) = step.times(&counts, self.limits) else {
                        continue;
                    };
                    let value = starts[&a].plus(&change);
                    let line = var(a).minus(&value);
                    if add(line.clone()) || add(line.neg()) {
                        return found;
                    }
                    by_turns.insert(a, value);
                }
            }
        }
        // Prefer simple loop tests before trying their precise offsets.
        let mut exact = vec![];
        for name in &c.order {
            if !info.inside.contains(name) && !enter.contains(name) {
                continue;
            }
            for r in &c.blocks[name].defs {
                let op = &c.defs[r];
                if op.op != "icmp" {
                    continue;
                }
                let diff = |moved| {
                    self.guess(op.args[2], op.bits, &[], moved)
                        .minus(&self.guess(op.args[1], op.bits, &[], moved))
                };
                let (diff, next) = (diff(&none), diff(moved));
                let mut kept = diff.clone();
                std::rc::Rc::make_mut(&mut kept.terms)
                    .retain(|(m, _)| !m.iter().copied().any(varies));
                for p in [
                    Some(&diff),
                    Some(&kept),
                    diff.replace(&by_turns, self.limits).as_ref(),
                    kept.replace(&by_turns, self.limits).as_ref(),
                    Some(&next),
                ]
                .into_iter()
                .flatten()
                {
                    if !p.atoms().any(|a| names.contains(&a)) || p.atoms().any(varies) {
                        continue;
                    }
                    for mut q in [p.clone(), p.neg()] {
                        if q.at != Int::ZERO {
                            exact.extend([q.clone(), q.clone().offset(-1)]);
                        }
                        q.at = Int::ZERO;
                        if add(q.clone()) || add(q.offset(-1)) {
                            return found;
                        }
                    }
                }
            }
        }
        // A counter that goes up by one of several constants is between
        // the least and the most of them each time: a count of what was
        // kept is at most the number of turns.
        if enter.len() == 1 {
            for (a, (low, high)) in ranges {
                let gone = var(a).minus(&starts[&a]);
                if add(gone.minus(&counts.scale(&low))) || add(counts.scale(&high).minus(&gone)) {
                    return found;
                }
            }
        }
        // The loop's own tests come before the pairs. Their number grows
        // with the square of the phis, and would otherwise fill the list.
        if enter.len() == 1 {
            for &r in phis {
                for &s in phis {
                    if r >= s {
                        continue;
                    }
                    let (a, b) = (c.atom(r), c.atom(s));
                    let x = var(a).minus(&starts[&a]);
                    let y = var(b).minus(&starts[&b]);
                    let line = match (steps.get(&a), steps.get(&b)) {
                        (Some(i), Some(j)) => {
                            let Some(left) = j.times(&x, self.limits) else {
                                continue;
                            };
                            let Some(right) = i.times(&y, self.limits) else {
                                continue;
                            };
                            left.minus(&right)
                        }
                        _ => x.minus(&y),
                    };
                    if add(line.clone()) || add(line.neg()) {
                        return found;
                    }
                }
            }
        }
        for p in exact {
            if add(p) {
                break;
            }
        }
        found
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keep_the_first_loop_candidates() {
        use std::fmt::Write;

        let mut body = String::from(
            r#"define void @many() {
entry:
  br label %loop
loop:
"#,
        );
        for i in 0..=TRIES / 2 {
            writeln!(body, "  %p{i} = phi i64 [ 1, %entry ], [ %p{i}, %back ]").unwrap();
        }
        for i in 1..=CLAIMS + 1 {
            writeln!(body, "  %test{i} = icmp ne i64 %p0, %p{i}").unwrap();
            writeln!(body, "  br i1 %test{i}, label %ok{i}, label %bad").unwrap();
            writeln!(body, "ok{i}:").unwrap();
        }
        body.push_str(
            r#"  br label %back
back:
  br label %loop
bad:
  call void @rws.unproved.1()
  unreachable
}"#,
        );
        let code = Code::new(&body, "entry");
        let limits = Limits::default();
        let proof = Proof::new(&code, &limits);
        let phis = &code.blocks["loop"].defs[..=TRIES / 2];
        let turns = code.atom("#loop");
        let moved = Moved::default();
        let tries = proof.tries("loop", &["entry"], phis, turns, false, &moved);
        assert_eq!(tries.len(), TRIES);
        for (pair, r) in tries.chunks_exact(2).zip(phis) {
            let p = var(code.atom(r)).offset(-1);
            assert_eq!(pair, [p.clone(), p.neg()]);
        }
        let claims = proof.claims("loop", phis, &moved);
        assert_eq!(claims.len(), CLAIMS);
        for (i, claim) in claims.iter().enumerate() {
            let r = format!("%test{}", i + 1);
            assert_eq!(**claim, proof.says(&r, true, &moved, 0).unwrap());
        }
    }

    #[test]
    fn direct_guard_without_solver_budget() {
        let body = include_str!("../../tests/fixtures/countdown.ll").replace("icmp ne", "icmp ugt");
        let code = Code::new(&body, "entry");
        let limits = Limits::default();
        let mut proof = Proof::new(&code, &limits);
        proof.work = 0;
        let positive = var(code.atom("%j")).offset(-1);
        assert!(proof.reaches(&positive, "step", "loop"));
        assert!(!proof.reaches(&positive, "step", "done"));
        assert!(!proof.reaches(&positive.offset(-1), "step", "loop"));
    }
}
