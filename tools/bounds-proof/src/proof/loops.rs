//! Guess invariants from induction variables and comparisons. A guess
//! assumes arithmetic does not wrap. It is only used after a separate
//! induction proof with the actual wrapping semantics.
use super::*;

impl<'a> Proof<'a> {
    fn guess(&self, r: &str, bits: u32, seen: &[&str]) -> Poly {
        if let Some(n) = Int::unsigned(r, bits) {
            return Poly::constant(n);
        }
        let c = self.code;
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
        let arg = |i: usize| self.guess(p[i], bits, &seen);
        match ins.op {
            "zext" | "sext" | "trunc" | "freeze" => arg(0),
            "element" => {
                let by = match Int::unsigned(p[1], ins.dest) {
                    Some(v) if v >= Int::pow2(ins.dest - 1) => {
                        Poly::constant(&v - &Int::pow2(ins.dest))
                    }
                    _ => self.guess(p[1], ins.dest, &seen),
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
            "mul" => arg(0).times(&arg(1)),
            "or" if ins.flags.contains("disjoint") => arg(0).plus(&arg(1)),
            "shl" => match Int::unsigned(p[1], bits).and_then(|v| v.as_u32()) {
                Some(n) if n < bits => arg(0).scale(&Int::pow2(n)),
                _ => itself(),
            },
            _ => itself(),
        }
    }

    pub(super) fn stays(&mut self, head: &'a str, depth: usize) -> Rows {
        if let Some(rows) = self.supposed.get(head) {
            return rows.clone();
        }
        if let Some(rows) = self.layers.iter().rev().find_map(|l| l.stays.get(head)) {
            return rows.clone();
        }
        if depth > DEPTH || self.supposed.len() >= LOOPS || self.late {
            return vec![];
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

        let after = |proof: &mut Self, p: &Poly, before: &'a str, step: bool| {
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
            proof.reaches(&p.replace(&values), before, head)
        };
        self.suppose(head, &[], under);
        let limit = self.shift_limit(head, &phis, turns);
        let mut candidates = self.tries(head, &enter, &phis, turns, !limit.is_empty());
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
                self.suppose(head, &[], under);
                // The first pass may have retained just the direct
                // guards. Keep them if a retry finds different bounds.
                proved = std::mem::replace(&mut candidates, guesses.clone());
            }
            let check = |proof: &mut Self, p: &Poly, edges: &[&'a str], step| {
                let reserved = proof.work.saturating_sub(allowance);
                proof.work -= reserved;
                let ok = !proof.late && edges.iter().all(|&b| after(proof, p, b, step));
                proof.work += reserved;
                ok
            };
            candidates.retain(|p| check(self, p, &enter, false));
            // Removing an assumption may invalidate another candidate.
            while !candidates.is_empty() {
                self.suppose(head, &candidates, under);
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

        for row in proved {
            if !candidates.contains(&row) {
                candidates.push(row);
            }
        }
        candidates.extend(limit);
        if let Some(rows) = self.doubling(head, &enter) {
            candidates.extend(rows);
        }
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

    fn suppose(&mut self, head: &'a str, candidates: &[Poly], under: usize) {
        self.layers.truncate(under);
        self.layers.push(Layer::default());
        self.supposed.insert(head, candidates.to_vec());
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
        let mut add = |p: Poly| {
            if found.len() == 80 {
                return;
            }
            if let Some(p) = p.tight() {
                if p.len() < 8 && p.atoms().any(|a| names.contains(&a)) && seen.insert(p.clone()) {
                    found.push(p);
                }
            }
        };
        let mut starts = Values::default();
        let mut steps = Values::default();
        let mut counts = var(turns);
        for &r in phis {
            let a = c.atom(r);
            let itself = var(a);
            let ins = &c.defs[r];
            let guess = |b: &str| self.guess(ins.incoming_value(b), ins.bits, &[]);
            for b in enter {
                let start = guess(b);
                add(itself.minus(&start));
                add(start.minus(&itself));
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
            }
        }
        let mut by_turns = Values::default();
        if enter.len() == 1 {
            // Express each constant-step variable in terms of a common
            // iteration counter, and relate pairs directly.
            for &r in phis {
                let a = c.atom(r);
                if let Some(step) = steps.get(&a) {
                    let value = starts[&a].plus(&step.times(&counts));
                    let line = var(a).minus(&value);
                    add(line.clone());
                    add(line.neg());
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
                let diff = self.guess(op.args[2], op.bits, &[]).minus(&self.guess(
                    op.args[1],
                    op.bits,
                    &[],
                ));
                let mut kept = diff.clone();
                std::rc::Rc::make_mut(&mut kept.terms)
                    .retain(|(m, _)| !m.iter().copied().any(varies));
                for p in [
                    &diff,
                    &kept,
                    &diff.replace(&by_turns),
                    &kept.replace(&by_turns),
                ] {
                    if !p.atoms().any(|a| names.contains(&a)) || p.atoms().any(varies) {
                        continue;
                    }
                    for mut q in [p.clone(), p.neg()] {
                        if q.at != Int::ZERO {
                            exact.extend([q.clone(), q.clone().offset(-1)]);
                        }
                        q.at = Int::ZERO;
                        add(q.clone());
                        add(q.offset(-1));
                    }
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
                        (Some(i), Some(j)) => j.times(&x).minus(&i.times(&y)),
                        _ => x.minus(&y),
                    };
                    add(line.clone());
                    add(line.neg());
                }
            }
        }
        for p in exact {
            add(p);
        }
        found
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn direct_guard_without_solver_budget() {
        let body = include_str!("../../tests/fixtures/countdown.ll").replace("icmp ne", "icmp ugt");
        let code = Code::new(&body, "entry");
        let mut proof = Proof::new(&code);
        proof.work = 0;
        let positive = var(code.atom("%j")).offset(-1);
        assert!(proof.reaches(&positive, "step", "loop"));
        assert!(!proof.reaches(&positive, "step", "done"));
        assert!(!proof.reaches(&positive.offset(-1), "step", "loop"));
    }
}
