//! Translate branches to alternative sets of constraints. At a join,
//! only facts from dominating blocks hold on every incoming path.
use super::*;

// Count each alternative and each row in it. Even an empty alternative
// takes space, and a single alternative can double in length at each `and`.
const EXPANSION: usize = 4096;

// One unconstrained alternative covers every path. Keeping just the first
// few alternatives could prove a reachable block impossible. Apply the limit
// while expanding, before caching the result or calling the solver.
fn collect_ways(limits: &Limits, ways: impl Iterator<Item = Rows>) -> Ways {
    let mut room = EXPANSION;
    let mut result = vec![];
    for way in ways {
        if way.len() >= room {
            limits.hit("branch expansion");
            return vec![vec![]];
        }
        room -= 1 + way.len();
        result.push(way);
    }
    result
}

pub(super) fn cross(limits: &Limits, a: &Ways, b: &Ways) -> Ways {
    collect_ways(
        limits,
        a.iter()
            .flat_map(|x| b.iter().map(move |y| x.iter().chain(y).cloned().collect())),
    )
}

// The register that an atom is about, where it is none itself.
fn origin(name: &str) -> &str {
    match crate::ir::field_of(name) {
        Some((register, _, _)) => register,
        None => name.trim_start_matches('/'),
    }
}

// The width and the register that a call of a bit count such as
// "@llvm.cttz.i" is of.
pub(super) fn counted<'a>(text: &'a str, name: &str) -> Option<(u32, &'a str)> {
    let rest = &text[text.find(name)? + name.len()..];
    let (bits, rest) = rest.split_once('(')?;
    let first = crate::ir::split_arguments(&rest[..rest.rfind(')')?]).next()?;
    let operand = first.rsplit(' ').next().filter(|x| x.starts_with('%'))?;
    Some((bits.parse().ok()?, operand))
}

fn compare(test: &str, p: &Poly, q: &Poly) -> Poly {
    let diff = if matches!(test, "ugt" | "uge") {
        p.minus(q)
    } else {
        q.minus(p)
    };
    if matches!(test, "ult" | "ugt") {
        diff.offset(-1)
    } else {
        diff
    }
}

impl<'a> Proof<'a> {
    pub(super) fn condition(&mut self, r: &'a str, truth: bool, depth: usize) -> Ways {
        if matches!(r, "true" | "false") {
            return if (r == "true") == truth {
                vec![vec![]]
            } else {
                vec![]
            };
        }
        let Answer::Ways(w) = self.once(Key::Condition(r, truth), depth, |s| {
            Answer::Ways(s.ways(r, truth, depth))
        }) else {
            unreachable!()
        };
        w
    }

    fn ways(&mut self, r: &'a str, truth: bool, depth: usize) -> Ways {
        let limits = self.limits;
        let c = self.code;
        let symbolic = || {
            let v = var(c.atom(r));
            vec![vec![if truth { v.offset(-1) } else { v.neg() }]]
        };
        let Some(ins) = c.defs.get(r) else {
            return symbolic();
        };
        let p = &ins.args;
        // Clang may test a boolean with either trunc to i1 or a
        // comparison of its low bit to zero. Use the same bit for
        // both tests on this path, whichever one comes first.
        if ins.op == "trunc" && ins.dest == 1 && p[0].starts_with('%') {
            for (&other, op) in &c.defs {
                if op.op == "and"
                    && op.args[0] == p[0]
                    && op.args[1] == "1"
                    && c.leads(c.home[other], c.home[r])
                {
                    let bit = self.value(other, op.bits, depth);
                    return vec![vec![if truth { bit.offset(-1) } else { bit.neg() }]];
                }
            }
        }
        if ins.op == "icmp" && matches!(p[0], "eq" | "ne") && p[2] == "0" {
            if let Some(mask) = c
                .defs
                .get(p[1])
                .filter(|m| m.op == "and" && m.args[1] == "1" && m.args[0].starts_with('%'))
            {
                for (&other, op) in &c.defs {
                    if op.op == "trunc"
                        && op.dest == 1
                        && op.args[0] == mask.args[0]
                        && c.leads(c.home[other], c.home[r])
                    {
                        return self.condition(other, truth == (p[0] == "ne"), depth);
                    }
                }
            }
        }
        if ins.op == "part" && p[1] == "1" {
            if let Some((exact, bits)) = self.overflowing(p[0], depth) {
                let most = values::maximum(bits);
                return vec![vec![if truth {
                    exact.minus(&most).offset(-1)
                } else {
                    most.minus(&exact)
                }]];
            }
        }
        if ins.bits == 1 {
            let both = match ins.op {
                "select" if p[2] == "false" => Some((true, p[0], p[1])),
                "select" if p[1] == "true" => Some((false, p[0], p[2])),
                "and" | "or" if ins.flags.is_empty() => Some((ins.op == "and", p[0], p[1])),
                "select" => {
                    let yes = cross(
                        limits,
                        &self.condition(p[0], true, depth),
                        &self.condition(p[1], truth, depth),
                    );
                    let no = cross(
                        limits,
                        &self.condition(p[0], false, depth),
                        &self.condition(p[2], truth, depth),
                    );
                    return collect_ways(limits, yes.into_iter().chain(no));
                }
                "xor" if p[1] == "true" => return self.condition(p[0], !truth, depth),
                "phi" if !c.loops.contains_key(c.home[r]) && depth <= DEPTH => {
                    let home = c.home[r];
                    let incoming = ins
                        .incoming()
                        .filter(|&(_, before)| c.above.contains_key(before));
                    let ways = incoming.flat_map(|(value, before)| {
                        let facts = self.since(Some(c.above[home]), before, depth + 1);
                        let more = self.settled(facts);
                        let here: Rows = more
                            .iter()
                            .filter(|w| w.len() == 1)
                            .flat_map(|w| &w[0])
                            .cloned()
                            .collect();
                        let ways = cross(
                            limits,
                            &self.condition(value, truth, depth + 1),
                            &self.edge(before, home, depth + 1),
                        );
                        ways.into_iter().map(move |mut way| {
                            way.extend_from_slice(&here);
                            way
                        })
                    });
                    return collect_ways(limits, ways);
                }
                _ => None,
            };
            if let Some((and, a, b)) = both {
                let (one, other) = (
                    self.condition(a, truth, depth),
                    self.condition(b, truth, depth),
                );
                if and == truth {
                    return cross(limits, &one, &other);
                }
                return collect_ways(limits, one.into_iter().chain(other));
            }
        }
        if ins.op != "icmp" {
            return symbolic();
        }
        let bits = ins.bits;
        let (x, y) = (self.value(p[1], bits, depth), self.value(p[2], bits, depth));
        let mut test = if truth {
            p[0]
        } else {
            match p[0] {
                "eq" => "ne",
                "ne" => "eq",
                "ult" => "uge",
                "uge" => "ult",
                "ule" => "ugt",
                "ugt" => "ule",
                "slt" => "sge",
                "sge" => "slt",
                "sle" => "sgt",
                "sgt" => "sle",
                _ => return symbolic(),
            }
        };
        // A choice of two values, one of them a constant, that is or
        // is not a constant: the condition of the choice says which
        // value was compared. A pointer that is null where a flag is
        // set is tested in place of the flag.
        let chosen = c
            .defs
            .get(p[1])
            .filter(|s| s.op == "select" && s.bits == bits && matches!(test, "eq" | "ne"));
        if let (Some(select), Some(k)) = (chosen, y.value()) {
            let arms = [
                (true, self.value(select.args[1], bits, depth)),
                (false, self.value(select.args[2], bits, depth)),
            ];
            if arms.iter().any(|(_, v)| v.value().is_some()) {
                let ways = arms.into_iter().flat_map(|(taken, v)| {
                    let same = v.value().map(|n| n == k);
                    let rows: Ways = match (same, test) {
                        (Some(same), _) if same == (test == "eq") => vec![vec![]],
                        (Some(_), _) => vec![],
                        (None, "eq") => {
                            vec![vec![v.minus(&y), y.minus(&v), x.minus(&y), y.minus(&x)]]
                        }
                        (None, _) if y.is_zero() => {
                            vec![vec![v.offset(-1), x.clone().offset(-1)]]
                        }
                        (None, _) => {
                            vec![vec![compare("ult", &v, &y)], vec![compare("ugt", &v, &y)]]
                        }
                    };
                    cross(limits, &self.condition(select.args[0], taken, depth), &rows)
                });
                return collect_ways(limits, ways);
            }
        }
        // A rotated unsigned comparison tests one interval. For
        // (x - start) < length, decide which side wraps at zero.
        if matches!(test, "ult" | "uge") {
            if let Some(add) = c.defs.get(p[1]).filter(|op| op.op == "add") {
                if let (Some(offset), Some(limit)) =
                    (Int::unsigned(add.args[1], bits), Int::unsigned(p[2], bits))
                {
                    if offset >= Int::pow2(bits - 1) {
                        let value = self.value(add.args[0], bits, depth);
                        let start = &Int::pow2(bits) - &offset;
                        let wraps = limit >= offset;
                        let (lo, hi) = if wraps {
                            (&limit - &offset, start)
                        } else {
                            (start.clone(), &start + &limit)
                        };
                        let (lo, hi) = (Poly::constant(lo), Poly::constant(hi));
                        return if (test == "ult") == wraps {
                            vec![
                                vec![compare("ult", &value, &lo)],
                                vec![compare("uge", &value, &hi)],
                            ]
                        } else {
                            vec![vec![
                                compare("uge", &value, &lo),
                                compare("ult", &value, &hi),
                            ]]
                        };
                    }
                }
            }
        }
        if test.starts_with('s') {
            let half = Poly::constant(Int::pow2(bits - 1));
            let high = half.clone().offset(-1);
            if y.value().is_some_and(|n| *n >= half.at) {
                if test == "sgt" && y.at == &Int::pow2(bits) - &Int::ONE {
                    return vec![vec![high.minus(&x)]];
                }
                if matches!(test, "sgt" | "sge") {
                    return vec![vec![]];
                }
                return vec![vec![x.minus(&half)]];
            }
            if y.is_zero() && matches!(test, "slt" | "sge") {
                return vec![vec![if test == "slt" {
                    x.minus(&half)
                } else {
                    high.minus(&x)
                }]];
            }
            test = match test {
                "slt" => "ult",
                "sle" => "ule",
                "sgt" => "ugt",
                "sge" => "uge",
                _ => return symbolic(),
            };
            if ins.flags.is_empty() {
                let block = c.home[r];
                let a = self.holds(&high.minus(&x), block, depth + 1);
                let b = self.holds(&high.minus(&y), block, depth + 1);
                if !a || !b {
                    if b && matches!(test, "ugt" | "uge") {
                        return vec![vec![high.minus(&x), compare(test, &x, &y)]];
                    }
                    if a && matches!(test, "ult" | "ule") {
                        return vec![vec![high.minus(&y), compare(test, &x, &y)]];
                    }
                    return vec![vec![]];
                }
            }
        }
        match test {
            "eq" => self.equals(p[1], &x, &y, depth),
            "ne" => vec![vec![compare("ult", &x, &y)], vec![compare("ugt", &x, &y)]],
            "ult" | "ugt" | "ule" | "uge" => vec![vec![compare(test, &x, &y)]],
            _ => symbolic(),
        }
    }

    // Keep the connection to the original tag when an edge tests
    // its masked value but a contract refers to the tag itself.
    fn equal(&mut self, r: &'a str, x: &Poly, y: &Poly, depth: usize) -> Rows {
        let mut rows = vec![x.minus(y), y.minus(x)];
        if let Some(op) = self.code.defs.get(r).filter(|op| op.op == "and") {
            if let Some(mask) = Int::unsigned(op.args[1], op.bits) {
                // y <= original <= y + the bits the mask cleared.
                let cleared = Poly::constant(&Int::pow2(op.bits) - &mask).offset(-1);
                let original = self.value(op.args[0], op.bits, depth);
                rows.push(original.minus(y));
                rows.push(y.plus(&cleared).minus(&original));
            }
        }
        rows
    }

    fn equals(&mut self, r: &'a str, x: &Poly, y: &Poly, depth: usize) -> Ways {
        let rows = vec![self.equal(r, x, y, depth)];
        match self.single_bit(r, y, depth) {
            Some(bit) => cross(self.limits, &rows, &bit),
            None => rows,
        }
    }

    // What a count of trailing zeros that is k says of the number
    // counted: it is two to the k where it has one bit set, and a
    // count of its bits that is not 1 otherwise. Clang tests a width
    // for 1, 2, 4, ..., 32 in this way. The count of bits is of the
    // same number wherever the zeros are counted, being made before.
    fn single_bit(&mut self, r: &'a str, y: &Poly, depth: usize) -> Option<Ways> {
        let c = self.code;
        let (bits, x) = counted(c.defs.get(r)?.text, "@llvm.cttz.i")?;
        let k = y.value()?.as_u32().filter(|k| *k < bits)?;
        let home = c.home[r];
        let count = c.defs.iter().find_map(|(&count, op)| {
            let same = counted(op.text, "@llvm.ctpop.i") == Some((bits, x));
            (same && c.leads(c.home[count], home)).then_some(count)
        })?;
        let one = var(c.atom(count)).offset(-1);
        let power = self
            .value(x, bits, depth)
            .minus(&Poly::constant(Int::pow2(k)));
        let mut ways = vec![vec![power.clone(), power.neg()]];
        if !(self.holds(&one, home, depth + 1) && self.holds(&one.neg(), home, depth + 1)) {
            ways.extend([vec![one.neg().offset(-1)], vec![one.offset(-1)]]);
        }
        Some(ways)
    }

    pub(super) fn edge(&mut self, name: &'a str, other: &'a str, depth: usize) -> Ways {
        match &self.code.blocks[name].end {
            End::If(cond, yes, no) if yes != no => {
                return self.condition(cond, other == *yes, depth)
            }
            End::Switch {
                bits,
                value,
                default,
                cases,
            } => {
                let x = self.value(value, *bits, depth);
                let limits = self.limits;
                let matching = cases.iter().filter(|(_, to)| *to == other);
                let mut ways = collect_ways(
                    limits,
                    matching.flat_map(|(n, _)| {
                        self.equals(value, &x, &Poly::constant(n.clone()), depth)
                    }),
                );
                if other != *default {
                    return ways;
                }
                if ways.is_empty() && cases.len() <= CASES / 4 {
                    let mut listed: Vec<_> = cases.iter().map(|(n, _)| n.clone()).collect();
                    listed.sort();
                    listed.push(Int::pow2(*bits));
                    let mut low = Int::ZERO;
                    for b in listed {
                        if b > low {
                            ways.push(vec![
                                x.minus(&Poly::constant(low)),
                                Poly::constant(b.clone()).offset(-1).minus(&x),
                            ]);
                        }
                        low = &b + &Int::ONE;
                    }
                    return ways;
                }
            }
            _ => (),
        }
        vec![vec![]]
    }

    fn since(&mut self, above: Option<&'a str>, mut name: &'a str, depth: usize) -> Facts {
        let c = self.code;
        let mut result = vec![];
        while Some(name) != above {
            let block = &c.blocks[name];
            for cond in &block.assumed {
                result.push(Rc::new(self.condition(cond, true, depth)));
            }
            for &(bits, by) in &block.nonzero {
                result.push(Rc::new(vec![vec![self.value(by, bits, depth).offset(-1)]]));
            }
            let info = c.loops.get(name);
            if info.is_some() {
                result.extend(self.stays(name, depth));
            }
            if name == c.order[0] {
                break;
            }
            let mut before = block
                .incoming
                .iter()
                .copied()
                .filter(|b| info.is_none_or(|lp| !lp.back.contains(b)));
            if let (Some(b), None) = (before.next(), before.next()) {
                let mut ways = self.edge(b, name, depth);
                if let Some(lp) = info {
                    let turns = c.atom(&format!("#{name}"));
                    // Only loop-invariant facts survive the entry edge.
                    for way in &mut ways {
                        way.retain(|p| {
                            !p.atoms().any(|a| {
                                a == turns
                                    || c.home
                                        .get(origin(c.name(a)))
                                        .is_some_and(|v| lp.inside.contains(v))
                            })
                        });
                    }
                }
                result.push(Rc::new(ways));
            }
            name = c.above[name];
        }
        result.retain(|w| w.len() != 1 || !w[0].is_empty());
        result
    }

    pub(super) fn facts(&mut self, block: &'a str, depth: usize) -> Rc<Facts> {
        if let Some(v) = self.layers.iter().rev().find_map(|l| l.facts.get(block)) {
            return v.clone();
        }
        let key = Key::Facts(block);
        if self.busy.contains(&key) {
            self.met.insert(key);
            return Rc::default();
        }
        let Answer::Facts(result) = self.once(key, depth, |s| {
            s.busy.insert(key);
            let facts = s.since(None, block, depth);
            let result = s.settled(facts);
            s.busy.remove(&key);
            Answer::Facts(Rc::new(result))
        }) else {
            unreachable!()
        };
        if self.busy.is_empty() {
            self.layer().facts.insert(block, result.clone());
        }
        result
    }

    // Extract common one-variable bounds, then remove alternatives
    // contradicted by facts already known for those variables.
    fn settled(&mut self, facts: Facts) -> Facts {
        let mut certain = Vec::new();
        let mut open = Vec::new();
        for ways in facts {
            if ways.len() == 1 {
                certain.push(ways);
            } else if !ways.is_empty() {
                open.push(ways);
            }
        }
        for ways in &open {
            for sign in [1, -1] {
                // Intersect bounds as we go, keeping at most one map
                // besides the current alternative. A later bound for the
                // same atom in one alternative supersedes an earlier one.
                let bounds = |way: &Rows| -> Map<Atom, Int> {
                    way.iter()
                        .filter_map(|p| {
                            if let [(m, c)] = p.terms.as_slice() {
                                if m.len() == 1 && *c == Int::Small(sign) {
                                    return Some((m[0], -&p.at));
                                }
                            }
                            None
                        })
                        .collect()
                };
                let mut common = bounds(&ways[0]);
                for way in &ways[1..] {
                    if common.is_empty() {
                        break;
                    }
                    let here = bounds(way);
                    common.retain(|a, least| {
                        let Some(value) = here.get(a) else {
                            return false;
                        };
                        if value < least {
                            *least = value.clone();
                        }
                        true
                    });
                }
                for a in common.keys().copied().collect::<Atoms>() {
                    let bound = var(a)
                        .scale(&Int::Small(sign))
                        .plus(&Poly::constant(-&common[&a]));
                    certain.push(Rc::new(vec![vec![bound]]));
                }
            }
        }
        for _ in 0..3 {
            let mut left = vec![];
            for ways in &open {
                let about: Atoms = ways.iter().flatten().flat_map(Poly::atoms).collect();
                let mut near: Rows = certain
                    .iter()
                    .flat_map(|w| &w[0])
                    .filter(|p| p.atoms().any(|a| about.contains(&a)))
                    .cloned()
                    .collect();
                for a in about {
                    let r = self.code.name(a);
                    if r.starts_with('%') {
                        near.extend(self.beside(r));
                    }
                }
                let mut remaining = vec![];
                for way in ways.iter() {
                    let size = near.len();
                    near.extend_from_slice(way);
                    let keep = !self.answer(&near, false);
                    near.truncate(size);
                    if self.late {
                        return vec![];
                    }
                    if keep {
                        remaining.push(way);
                    }
                }
                if remaining.len() == 1 {
                    certain.push(Rc::new(vec![remaining[0].clone()]));
                } else if remaining.iter().all(|w| !w.is_empty()) {
                    if remaining.len() == ways.len() {
                        left.push(ways.clone());
                    } else {
                        left.push(Rc::new(remaining.into_iter().cloned().collect()));
                    }
                }
            }
            // A pass counts only if it settles a group. Even if some
            // alternatives were eliminated, retain the previous set when
            // the number of open groups did not change.
            if left.len() == open.len() {
                break;
            }
            open = left;
        }
        certain.extend(open);
        certain
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn case_facts_leave_the_cached_groups_intact() {
        let body = include_str!("../../tests/fixtures/countdown.ll");
        let code = Code::new(body, "entry");
        let limits = Limits::default();
        let mut proof = Proof::new(&code, &limits);
        let cached = proof.facts("entry", 0);
        let mut branch = proof.facts("entry", 0);
        assert!(Rc::ptr_eq(&cached, &branch));
        let groups = Rc::make_mut(&mut branch);
        assert!(Rc::ptr_eq(&groups[0], &cached[0]));
        Rc::make_mut(&mut groups[0]).clear();
        assert!(!proof.facts("entry", 0)[0].is_empty());
    }

    #[test]
    fn large_branch_product() {
        // Each comparison gives two ways. Only the last of the 65,536
        // combinations is possible, since x is unsigned.
        let body = include_str!("../../tests/fixtures/branch-product.ll");
        let code = Code::new(body, "entry");
        let limits = &Limits::default();
        let mut proof = Proof::new(&code, limits);
        let ways = proof.condition("%e", true, 0);
        assert_eq!(ways.len(), 1);
        assert!(ways[0].is_empty());
        assert!(!proof.never("fail"));
        assert!(limits.0.borrow().contains("branch expansion"));
    }

    #[test]
    fn expansion_counts_both_alternatives_and_rows() {
        let limits = &Limits::default();
        let empty = vec![Rows::new()];
        let many = vec![Rows::new(); EXPANSION];
        assert_eq!(cross(limits, &many, &empty).len(), EXPANSION);
        assert_eq!(cross(limits, &many, &vec![Rows::new(); 2]), empty);

        let wide = vec![vec![num(1); EXPANSION / 2]];
        assert_eq!(cross(limits, &wide, &wide), empty);
        assert!(cross(limits, &wide, &vec![]).is_empty());
    }
}
