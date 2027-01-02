//! Which fields a call can change, going by the type that a field is
//! written as. A field counts as written by a function when the function,
//! or anything that it calls, stores to that member of that struct type,
//! copies over a struct that holds it, or is handed the field's address.
use super::*;
use std::sync::{Arc, OnceLock};

// A struct's name without what LLVM adds to tell two of a name apart, and a
// member's index in the LLVM type.
pub(super) type Field = (String, usize);

pub(super) fn plain(structure: &str) -> &str {
    let name = tag(structure);
    match name.rsplit_once('.') {
        Some((head, tail)) if !tail.is_empty() && tail.bytes().all(|b| b.is_ascii_digit()) => head,
        _ => name,
    }
}

#[derive(Clone, PartialEq, Eq, Hash)]
enum Target {
    // memory of the function's own
    Local,
    // a member of a struct that is not the function's own, or what is in it
    Field(String, usize),
    // a struct of this type
    Struct(String),
    Param(usize),
    // a function by name, and one that nothing names
    Named(String),
    Code,
    // what is taken to be a buffer of numbers
    Plain,
}

#[derive(Clone)]
enum Callee {
    Direct(String),
    Indirect(usize),
    Outside,
}

#[derive(Clone)]
pub(super) struct Site {
    callee: Callee,
    arguments: usize,
    // the address of a field, or a struct, given as this argument
    lends: Vec<(Field, usize)>,
    passes: Vec<(String, usize)>,
    // functions that the callee is handed, and may call
    hands: Vec<String>,
    // whether it is handed a function that nothing names
    anything: bool,
    // whether the function can return once it has come here
    returns: bool,
}

#[derive(Clone, Default)]
struct Sink {
    escapes: bool,
    passed: Vec<(String, usize, usize)>,
}

#[derive(Clone, Default)]
struct Summary {
    writes: Set<Field>,
    whole: Set<String>,
    calls: Set<String>,
    indirect: Set<usize>,
    sites: Map<usize, Site>,
    sinks: Vec<Sink>,
    exposed: Set<Field>,
    // the structs that the function names, whatever it does with them
    names: Set<String>,
    parameters: usize,
    variadic: bool,
    // whether the first parameter is where the result goes
    returned: bool,
}

#[derive(Default)]
struct Closure {
    ids: Map<Field, usize>,
    written: Map<String, Vec<u64>>,
    indirect: Map<usize, Vec<u64>>,
    // by any function that a pointer may be to
    anything: Vec<u64>,
    exposed: Vec<u64>,
    given: Map<String, Map<usize, Vec<u64>>>,
}

#[derive(Clone, Default)]
pub(super) struct Effects {
    functions: Map<String, Summary>,
    layouts: Map<String, Set<Field>>,
    taken: Set<String>,
    closure: Arc<OnceLock<Closure>>,
}

fn has(bits: &[u64], i: usize) -> bool {
    bits.get(i / 64).is_some_and(|w| w >> (i % 64) & 1 == 1)
}

fn set(bits: &mut Vec<u64>, i: usize) {
    if bits.len() <= i / 64 {
        bits.resize(i / 64 + 1, 0);
    }
    bits[i / 64] |= 1 << (i % 64);
}

fn join(to: &mut Vec<u64>, from: &[u64]) -> bool {
    if to.len() < from.len() {
        to.resize(from.len(), 0);
    }
    let mut changed = false;
    for (a, b) in to.iter_mut().zip(from) {
        changed |= *b & !*a != 0;
        *a |= *b;
    }
    changed
}

// The struct that an aggregate member is, or is an array of.
fn aggregate(kind: &str) -> Option<&str> {
    let mut kind = kind.trim();
    while let Some(inner) = kind.strip_prefix('[') {
        kind = inner.split_once(" x ")?.1.strip_suffix(']')?;
    }
    kind.strip_prefix('%')
}

fn last(text: &str) -> &str {
    text.rsplit(' ').next().unwrap()
}

fn parts(line: &str) -> Option<(&str, &str, &str)> {
    let m = rx!(r"^\s+(?:(%[-\w.]+) = )?(\w+) ?(.*)").captures(line)?;
    Some((
        m.get(1).map_or("", |v| v.as_str()),
        m.get(2)?.as_str(),
        m.get(3)?.as_str(),
    ))
}

fn value(arg: &str) -> &str {
    let attrs = rx!(
        r"^ptr (?:(?:noundef|nonnull|align \d+|noalias|readonly|writable|dead_on_unwind|captures\(\w+\)|sret\(.+?\)|byval\(.+?\)) )*"
    );
    &arg[attrs.find(arg).map_or(0, |m| m.end())..]
}

struct Scan<'a, 'm> {
    module: &'m Module<'a>,
    params: Vec<&'a str>,
    kinds: Vec<Option<String>>,
    // the parameters that are pointers to functions
    codes: Vec<bool>,
    defs: Map<&'a str, (&'a str, &'a str)>,
    slots: Map<&'a str, Vec<&'a str>>,
    // local pointers that something else than a store may set
    open: Set<&'a str>,
    declared: Map<&'a str, String>,
    pointers: Set<&'a str>,
    results: &'m Map<&'a str, Target>,
    seen: Map<&'a str, Vec<Target>>,
    contents: Map<&'a str, Vec<Target>>,
    // whether the function can return from the line in hand: what is
    // written on the way to an error is not there after a call
    live: bool,
    summary: Summary,
}

// For each line, whether the function can come to a return from it.
fn returning(body: &[&str]) -> Vec<bool> {
    let (blocks, next) = super::body::across::successors(body);
    let mut can = vec![false; next.len()];
    for (line, &block) in body.iter().zip(&blocks) {
        if line.starts_with("  ret ") {
            can[block] = true;
        }
    }
    loop {
        let mut changed = false;
        for (block, list) in next.iter().enumerate() {
            if !can[block] && list.iter().any(|&to| can[to]) {
                can[block] = true;
                changed = true;
            }
        }
        if !changed {
            break;
        }
    }
    blocks.iter().map(|&block| can[block]).collect()
}

fn cut(line: &str) -> &str {
    line.split(", !").next().unwrap()
}

impl<'a> Scan<'a, '_> {
    fn member(&self, structure: &str, index: usize) -> Option<&'a str> {
        let body = self.module.bodies.get(format!("%{structure}").as_str())?;
        members(body).ok()?.get(index).copied()
    }

    // The member that an address is of, however it was come by.
    fn field_of(&self, mut address: &'a str) -> Option<(&'a str, usize)> {
        for _ in 0..8 {
            let (op, rest) = *self.defs.get(address)?;
            if op == "call" && rest.contains("@llvm.ptr.annotation") {
                address = rx!(r"\(ptr (%[-\w.]+)").captures(rest)?.get(1)?.as_str();
                continue;
            }
            if op != "getelementptr" {
                return None;
            }
            let c = rx!(r#"^inbounds (?:nuw )?%("?[-\w.]+"?), ptr %[-\w.]+, i32 0, i32 (\d+)$"#)
                .captures(rest)?;
            return Some((c.get(1)?.as_str(), c[2].parse().ok()?));
        }
        None
    }

    fn pointee(&self, structure: &str, index: usize) -> Target {
        match self.module.info.fields(plain(structure)).get(index) {
            Some((_, ty)) if ty.composite && ty.structure != "struct." => {
                Target::Struct(ty.structure.clone())
            }
            Some((_, ty)) if ty.code => Target::Code,
            _ => Target::Plain,
        }
    }

    fn resolve(&mut self, v: &'a str, depth: u32) -> Vec<Target> {
        let v = v.trim();
        if let Some(k) = self.params.iter().position(|p| *p == v) {
            return vec![if self.codes[k] {
                Target::Code
            } else {
                Target::Param(k)
            }];
        }
        if let Some(symbol) = rx!(r#"^@(?:"[^"]*"|[-\w.$?]+)$"#).find(v) {
            let Some(kind) = self.module.globals.get(symbol.as_str()).copied() else {
                return vec![Target::Named(self.module.key(bare(symbol.as_str())))];
            };
            return vec![match aggregate(kind) {
                Some(s) => Target::Struct(s.to_owned()),
                None => Target::Plain,
            }];
        }
        if !v.starts_with('%') {
            // a constant address: every member it names, and the global
            let mut found = vec![];
            for c in rx!(r#"%("?(?:struct|union)\.[-\w.]+"?), ptr [^,]+, i32 0, i32 (\d+)"#)
                .captures_iter(v)
            {
                if let Ok(i) = c[2].parse() {
                    found.push(Target::Field(c[1].to_owned(), i));
                }
            }
            for c in rx!(r#"ptr (@(?:"[^"]*"|[-\w.$?]+))"#).captures_iter(v) {
                let kind = self.module.globals.get(&c[1]).copied();
                if let Some(s) = kind.and_then(aggregate) {
                    found.push(Target::Struct(s.to_owned()));
                }
            }
            if found.is_empty() {
                found.push(Target::Plain);
            }
            return found;
        }
        if let Some(known) = self.seen.get(v) {
            return known.clone();
        }
        if depth > 40 {
            return vec![Target::Plain];
        }
        let found = self.resolve_new(v, depth);
        self.seen.insert(v, found.clone());
        found
    }

    // What each local pointer may be to. One is come to through itself
    // where a loop steps it, and through another that it was set from,
    // so go round until nothing more is found.
    fn fill(&mut self) {
        let slots: Vec<(&'a str, Vec<&'a str>)> =
            self.slots.iter().map(|(k, v)| (*k, v.clone())).collect();
        for (slot, values) in &slots {
            let declared = self.declared.get(slot);
            let mut found = vec![];
            if values.is_empty() || self.open.contains(slot) {
                found.push(match declared {
                    Some(s) => Target::Struct(s.clone()),
                    None if self.pointers.contains(slot) => Target::Code,
                    None => Target::Plain,
                });
            }
            self.contents.insert(slot, found);
        }
        for _ in 0..64 {
            let mut grew = false;
            self.seen.clear();
            for (slot, values) in &slots {
                let declared = self.declared.get(slot).cloned();
                let mut found = self.contents[slot].clone();
                let mut add = |t: Target| {
                    if !found.contains(&t) {
                        found.push(t);
                        grew = true;
                    }
                };
                for value in values {
                    for t in self.resolve(value, 0) {
                        // what a variable is declared to point to, where
                        // nothing else says what that is
                        let untyped = match t {
                            Target::Plain => true,
                            Target::Param(k) => self.kinds[k].is_none(),
                            _ => false,
                        };
                        if let Some(s) = declared.as_ref().filter(|_| untyped) {
                            add(Target::Struct(s.clone()));
                        }
                        if t != Target::Plain || declared.is_none() {
                            add(t);
                        }
                    }
                }
                self.contents.insert(slot, found);
            }
            if !grew {
                break;
            }
        }
        self.seen.clear();
    }

    fn resolve_new(&mut self, v: &'a str, depth: u32) -> Vec<Target> {
        let Some(&(op, rest)) = self.defs.get(v) else {
            return vec![Target::Plain];
        };
        let mut found = vec![];
        let mut add = |t: Target| {
            if !found.contains(&t) {
                found.push(t);
            }
        };
        match op {
            "alloca" => add(Target::Local),
            "getelementptr" => {
                let Some(c) = rx!(
                    r#"^(?:inbounds |nuw |nusw |inrange\([^)]*\) )*([\[{<].*?[\]}>]|[^,]+), ptr (%[-\w.]+|@(?:"[^"]*"|[-\w.$?]+)|null|getelementptr .*\))((?:, i\d+ [-%\w.]+)*)$"#
                )
                .captures(rest) else {
                    return vec![Target::Plain];
                };
                let (mut kind, base, steps) = (
                    c.get(1).unwrap().as_str(),
                    c.get(2).unwrap().as_str(),
                    c.get(3).unwrap().as_str(),
                );
                let inner = self.resolve(base, depth + 1);
                let mut last = None;
                let mut element = None;
                for (i, index) in steps.split(", ").skip(1).enumerate() {
                    let x = index.rsplit(' ').next().unwrap();
                    if i == 0 {
                        if x != "0" {
                            element = aggregate(kind).filter(|s| kind == format!("%{s}"));
                        }
                        continue;
                    }
                    if let Some(inner) = kind.strip_prefix('[') {
                        kind = inner
                            .split_once(" x ")
                            .and_then(|s| s.1.strip_suffix(']'))
                            .unwrap_or("i8");
                        continue;
                    }
                    let Ok(n) = x.parse::<usize>() else {
                        return vec![Target::Plain];
                    };
                    if let Some(s) = kind.strip_prefix('%') {
                        last = Some((s, n));
                    }
                    let body = self.module.bodies.get(kind).copied().unwrap_or(kind);
                    match members(body).ok().and_then(|m| m.get(n).copied()) {
                        Some(next) => kind = next,
                        None => return vec![Target::Plain],
                    }
                }
                // A member is that member whatever the pointer came from,
                // unless it is only ever to the function's own memory.
                let away = inner.is_empty() || inner.iter().any(|t| *t != Target::Local);
                match (last, element) {
                    (Some((s, i)), _) if away => add(Target::Field(s.to_owned(), i)),
                    (None, Some(s)) if away => add(Target::Struct(s.to_owned())),
                    _ => (),
                }
                for t in inner {
                    if t == Target::Local || last.is_none() {
                        add(t);
                    }
                }
            }
            "call" if rest.contains("@llvm.ptr.annotation") => {
                if let Some(c) = rx!(r"\(ptr (%[-\w.]+)").captures(rest) {
                    return self.resolve(c.get(1).unwrap().as_str(), depth + 1);
                }
                add(Target::Plain);
            }
            "load" => {
                let Some(c) = rx!(r"^ptr, ptr (.+?)(?:, align.*)?$").captures(rest) else {
                    return vec![Target::Plain];
                };
                let address = c.get(1).unwrap().as_str();
                if self.slots.contains_key(address) {
                    return self.contents.get(address).cloned().unwrap_or_default();
                } else if let Some((s, i)) = self.field_of(address) {
                    add(self.pointee(s, i));
                } else if address.contains('@') && !address.contains("@rws_r") {
                    // a variable of the library's that may hold a function
                    add(Target::Code);
                } else {
                    add(Target::Plain);
                }
            }
            "phi" | "select" => {
                for m in rx!(r"ptr (%[-\w.]+)|\[ (%[-\w.]+),")
                    .captures_iter(rest)
                    .filter_map(|c| c.get(1).or(c.get(2)))
                {
                    for t in self.resolve(m.as_str(), depth + 1) {
                        add(t);
                    }
                }
                for m in rx!(r#"(?:ptr |\[ )(@(?:"[^"]*"|[-\w.$?]+))"#).captures_iter(rest) {
                    for t in self.resolve(m.get(1).unwrap().as_str(), depth + 1) {
                        add(t);
                    }
                }
                if rx!(r"\bnull\b|getelementptr").is_match(rest) {
                    add(Target::Plain);
                }
            }
            "call" => {
                let name = rx!(r#"(@(?:"[^"]*"|[-\w.$?]+))\("#)
                    .captures(rest)
                    .map(|c| bare(c.get(1).unwrap().as_str()));
                add(match name.and_then(|n| self.results.get(n)) {
                    Some(t) => t.clone(),
                    None => Target::Plain,
                });
            }
            _ => add(Target::Plain),
        }
        found
    }

    fn kind_of(&self, k: usize) -> Option<&String> {
        self.kinds.get(k).and_then(Option::as_ref)
    }

    // A store to this address, or a copy over what is there.
    fn written(&mut self, address: &'a str) {
        if !self.live {
            return;
        }
        for t in self.resolve(address, 0) {
            match t {
                Target::Field(s, i) => {
                    if let Some(inner) = self.member(&s, i).and_then(aggregate) {
                        self.summary.whole.insert(plain(inner).to_owned());
                    }
                    self.summary.writes.insert((plain(&s).to_owned(), i));
                }
                Target::Struct(s) => {
                    self.summary.whole.insert(plain(&s).to_owned());
                }
                Target::Param(k) => {
                    if let Some(s) = self.kind_of(k).cloned() {
                        self.summary.whole.insert(plain(&s).to_owned());
                    }
                }
                Target::Local | Target::Plain | Target::Named(_) | Target::Code => (),
            }
        }
    }

    // A pointer that is kept where it may be used after the function.
    fn kept(&mut self, v: &'a str) {
        for t in self.resolve(v, 0) {
            match t {
                Target::Field(s, i) => {
                    self.summary.exposed.insert((plain(&s).to_owned(), i));
                }
                Target::Param(k) => self.summary.sinks[k].escapes = true,
                _ => (),
            }
        }
    }

    fn call(&mut self, index: usize, rest: &'a str) {
        let Some(found) = rx!(r#"(@(?:"[^"]*"|[-\w.$?]+)|%[-\w.]+)\("#).captures(rest) else {
            return;
        };
        let target = found.get(1).unwrap();
        if rest[..target.start()].contains(" asm ") {
            return;
        }
        let Some(end) = crate::ir::closing(rest, target.end()) else {
            return;
        };
        let args: Vec<&'a str> = crate::ir::split_arguments(&rest[target.end() + 1..end]).collect();
        let mut hands = vec![];
        let callee = if target.as_str().starts_with('@') {
            let name = bare(target.as_str());
            if name.starts_with("llvm.") {
                if ["llvm.memcpy", "llvm.memmove", "llvm.memset"]
                    .iter()
                    .any(|s| name.starts_with(s))
                {
                    if let Some(to) = args.first() {
                        self.written(value(to));
                    }
                }
                return;
            }
            if matches!(
                name,
                "rws_bound"
                    | "rws_trusted_bound"
                    | "rws_room"
                    | "rws_each_below"
                    | "rws_checked_at"
                    | "rws_table_bound"
            ) {
                return;
            }
            let key = self.module.key(name);
            if self.live {
                self.summary.calls.insert(key.clone());
            }
            Callee::Direct(key)
        } else if self
            .defs
            .get(target.as_str())
            .is_some_and(|(op, rest)| *op == "load" && rest.contains("@rws_r"))
        {
            Callee::Outside
        } else {
            // through a pointer that is only ever to functions by name
            let targets = self.resolve(target.as_str(), 0);
            let named: Option<Vec<String>> = targets
                .into_iter()
                .map(|t| match t {
                    Target::Named(key) => Some(key),
                    _ => None,
                })
                .collect();
            match named.filter(|list| !list.is_empty()) {
                Some(list) => {
                    hands = list;
                    Callee::Outside
                }
                None => {
                    if self.live {
                        self.summary.indirect.insert(args.len());
                    }
                    Callee::Indirect(args.len())
                }
            }
        };
        if self.live {
            self.summary.calls.extend(hands.iter().cloned());
        }
        let mut site = Site {
            callee,
            arguments: args.len(),
            lends: vec![],
            passes: vec![],
            hands,
            anything: false,
            returns: self.live,
        };
        for (j, arg) in args.iter().enumerate() {
            if !arg.starts_with("ptr") {
                continue;
            }
            let v = value(arg);
            if arg.contains("sret(") {
                self.written(v);
                continue;
            }
            for t in self.resolve(v, 0) {
                match t {
                    Target::Field(s, i) => match self.member(&s, i).and_then(aggregate) {
                        Some(inner) => site.passes.push((plain(inner).to_owned(), j)),
                        None => site.lends.push(((plain(&s).to_owned(), i), j)),
                    },
                    Target::Struct(s) => site.passes.push((plain(&s).to_owned(), j)),
                    Target::Param(k) => {
                        match &site.callee {
                            Callee::Direct(key) => {
                                self.summary.sinks[k]
                                    .passed
                                    .push((key.clone(), j, args.len()));
                            }
                            _ => self.summary.sinks[k].escapes = true,
                        }
                        if let Some(s) = self.kind_of(k) {
                            site.passes.push((plain(s).to_owned(), j));
                        }
                    }
                    // a function that the callee may call
                    Target::Named(key) => {
                        if self.live {
                            self.summary.calls.insert(key.clone());
                        }
                        site.hands.push(key);
                    }
                    Target::Code => site.anything = true,
                    Target::Local | Target::Plain => (),
                }
            }
        }
        self.summary.sites.insert(index, site);
    }
}

impl<'a> Module<'a> {
    // Every member of a struct, and of the structs that it holds.
    fn layout(&self, structure: &str, into: &mut Set<Field>, depth: u32) {
        let Some(body) = self.bodies.get(format!("%{structure}").as_str()) else {
            return;
        };
        let Ok(listed) = members(body) else {
            return;
        };
        for (i, kind) in listed.into_iter().enumerate() {
            into.insert((plain(structure).to_owned(), i));
            if let Some(inner) = aggregate(kind).filter(|_| depth < 12) {
                self.layout(inner, into, depth + 1);
            }
        }
    }

    // A function named anywhere but where it is called may be called
    // through a pointer.
    fn named(&self, text: &str, taken: &mut Set<String>) {
        for c in rx!(r#"(@(?:"[^"]*"|[-\w.$?]+))(\()?"#).captures_iter(text) {
            let name = c.get(1).unwrap().as_str();
            if c.get(2).is_none() && !name.starts_with("@.") && !name.starts_with("@llvm.") {
                taken.insert(self.key(bare(name)));
            }
        }
    }

    pub(super) fn effects(&self, effects: &mut Effects) {
        for name in self.bodies.keys() {
            let structure = &name[1..];
            let mut fields = Set::default();
            self.layout(structure, &mut fields, 0);
            effects
                .layouts
                .entry(plain(structure).to_owned())
                .or_default()
                .extend(fields);
        }
        let results: Map<&str, Target> = self
            .info
            .signatures()
            .filter_map(|(name, sig)| {
                let result = sig.result;
                if result.composite && result.structure != "struct." {
                    Some((name, Target::Struct(result.structure)))
                } else {
                    result.code.then_some((name, Target::Code))
                }
            })
            .collect();
        let mut at = 0;
        while at < self.lines.len() {
            let line = self.lines[at];
            at += 1;
            if !line.starts_with("define ") {
                if line.starts_with('@') && !line.starts_with("@llvm.") {
                    self.named(line, &mut effects.taken);
                }
                continue;
            }
            let Ok((name, begin, end)) = function(line) else {
                continue;
            };
            let first = at;
            while at < self.lines.len() && self.lines[at] != "}" {
                at += 1;
            }
            let body = &self.lines[first..at];
            let all: Vec<&str> = crate::ir::split_arguments(&line[begin..end]).collect();
            let listed: Vec<&str> = all.iter().copied().filter(|p| *p != "...").collect();
            let mut scan = Scan {
                module: self,
                params: listed.iter().map(|p| last(p)).collect(),
                kinds: vec![None; listed.len()],
                codes: vec![false; listed.len()],
                defs: Map::default(),
                slots: Map::default(),
                open: Set::default(),
                declared: Map::default(),
                pointers: Set::default(),
                results: &results,
                seen: Map::default(),
                contents: Map::default(),
                live: true,
                summary: Summary {
                    sinks: vec![Sink::default(); listed.len()],
                    parameters: listed.len(),
                    variadic: all.len() != listed.len(),
                    returned: listed.first().is_some_and(|p| p.contains("sret(")),
                    ..Summary::default()
                },
            };
            for (k, p) in listed.iter().enumerate() {
                if let Some(c) = rx!(r#"\b(?:sret|byval)\(%("?[-\w.]+"?)\)"#).captures(p) {
                    scan.kinds[k] = Some(c[1].to_owned());
                }
            }
            let mut homes: Map<&str, usize> = Map::default();
            for &raw in body {
                if let Some(c) =
                    rx!(r"#dbg_declare\(ptr (%[-\w.]+), (!\d+), (!DIExpression\([^)]*\))")
                        .captures(raw)
                {
                    let (_, [ptr, var, expression]) = c.extract();
                    let ty = self.info.describe(self.info.get(var, "type"));
                    let names = ty.structure != "struct.";
                    if names && (ty.composite || expression.contains("DW_OP_deref")) {
                        scan.declared.insert(ptr, ty.structure);
                    } else if ty.code {
                        scan.pointers.insert(ptr);
                    }
                    continue;
                }
                let Some((r, op, rest)) = parts(cut(raw)) else {
                    continue;
                };
                if !r.is_empty() {
                    scan.defs.insert(r, (op, rest));
                    if op == "alloca" && first_type(rest) == "ptr" {
                        scan.slots.insert(r, vec![]);
                    }
                }
                // Where a local pointer is used other than to load it or
                // to store to it, something else may set it.
                let mut own = "";
                match op {
                    "store" => {
                        if let Some(c) =
                            rx!(r"^ptr (.+), ptr (%[-\w.]+)(?:, align.*)?$").captures(rest)
                        {
                            let (_, [v, to]) = c.extract();
                            if let Some(values) = scan.slots.get_mut(to) {
                                values.push(v);
                                if let Some(k) = scan.params.iter().position(|p| *p == v) {
                                    homes.entry(to).or_insert(k);
                                }
                                if scan.slots.contains_key(v) {
                                    scan.open.insert(v);
                                }
                                continue;
                            }
                        }
                    }
                    "load" => {
                        if let Some(c) = rx!(r"^\S+, ptr (%[-\w.]+)(?:,|$)").captures(rest) {
                            own = c.get(1).unwrap().as_str();
                        }
                    }
                    "alloca" => continue,
                    _ => (),
                }
                if rest.contains('%') && !rest.contains("@llvm.lifetime") {
                    for m in rx!(r"%[-\w.]+").find_iter(rest) {
                        if m.as_str() != own && scan.slots.contains_key(m.as_str()) {
                            scan.open.insert(m.as_str());
                        }
                    }
                }
            }
            for (&slot, &k) in &homes {
                scan.codes[k] = scan.pointers.contains(slot);
            }
            for (slot, k) in homes {
                if let Some(s) = scan.declared.get(slot) {
                    scan.kinds[k].get_or_insert_with(|| s.clone());
                }
            }
            scan.fill();
            let returning = returning(body);
            for (index, &raw) in body.iter().enumerate() {
                let line = cut(raw);
                let Some((_, op, rest)) = parts(line) else {
                    continue;
                };
                scan.live = returning[index];
                if rest.contains('@') {
                    self.named(rest, &mut effects.taken);
                }
                for c in rx!(r#"%"?((?:struct|union)\.[-\w.]+)"#).captures_iter(rest) {
                    scan.summary.names.insert(plain(&c[1]).to_owned());
                }
                match op {
                    "store" => {
                        // at the commas that are in no constant expression
                        let mut operands = crate::ir::split_arguments(rest);
                        let (Some(stored), Some(to)) = (operands.next(), operands.next()) else {
                            continue;
                        };
                        let stored = stored
                            .trim_start_matches("atomic ")
                            .trim_start_matches("volatile ");
                        let Some(to) = to.strip_prefix("ptr ") else {
                            continue;
                        };
                        let kind = first_type(stored);
                        scan.written(to);
                        if kind == "ptr" && !scan.slots.contains_key(to) {
                            scan.kept(stored[kind.len()..].trim());
                        }
                    }
                    "ret" => {
                        if let Some(v) = rest.strip_prefix("ptr ") {
                            scan.kept(v);
                        }
                    }
                    "call" => scan.call(index, rest),
                    _ => (),
                }
            }
            effects.functions.insert(self.key(name), scan.summary);
        }
    }
}

impl Effects {
    fn defined(&self, callee: &Callee) -> bool {
        matches!(callee, Callee::Direct(key) if self.functions.contains_key(key))
    }

    fn closure(&self, signatures: &Map<String, Signature>) -> &Closure {
        self.closure.get_or_init(|| self.close(signatures))
    }

    fn close(&self, signatures: &Map<String, Signature>) -> Closure {
        let mut c = Closure::default();
        let id = |c: &mut Closure, f: &Field| {
            let n = c.ids.len();
            *c.ids.entry(f.clone()).or_insert(n)
        };
        // A pointer parameter that a function keeps, itself or by a callee.
        let mut captured: Set<(&str, usize)> = Set::default();
        loop {
            let before = captured.len();
            for (key, f) in &self.functions {
                for (k, sink) in f.sinks.iter().enumerate() {
                    let kept = sink.escapes
                        || sink.passed.iter().any(|(callee, j, _)| {
                            match self.functions.get(callee) {
                                Some(g) => {
                                    *j >= g.parameters || captured.contains(&(callee.as_str(), *j))
                                }
                                None => true,
                            }
                        });
                    if kept {
                        captured.insert((key.as_str(), k));
                    }
                }
            }
            if captured.len() == before {
                break;
            }
        }
        let mut own: Map<&str, Vec<u64>> = Map::default();
        let whole = |c: &mut Closure, bits: &mut Vec<u64>, s: &str| {
            for f in self.layouts.get(s).into_iter().flatten() {
                let n = {
                    let n = c.ids.len();
                    *c.ids.entry(f.clone()).or_insert(n)
                };
                set(bits, n);
            }
        };
        for (key, f) in &self.functions {
            let mut bits = vec![];
            for w in &f.writes {
                let n = id(&mut c, w);
                set(&mut bits, n);
            }
            for s in &f.whole {
                whole(&mut c, &mut bits, s);
            }
            for w in &f.exposed {
                let n = id(&mut c, w);
                set(&mut c.exposed, n);
            }
            for (&index, site) in &f.sites {
                let mut given = vec![];
                let (sig, callee) = match &site.callee {
                    Callee::Direct(k) => (signatures.get(k), self.functions.get(k)),
                    _ => (None, None),
                };
                // The parameter that an argument is, where the two are
                // known to line up: as many of each, but for a result
                // that is returned through the first.
                let parameter = |j: usize| {
                    let (sig, g) = (sig?, callee?);
                    let shift = usize::from(g.returned);
                    if g.parameters != site.arguments || g.parameters != sig.params.len() + shift {
                        return None;
                    }
                    sig.params.get(j.checked_sub(shift)?).map(|p| &p.1)
                };
                for (field, j) in &site.lends {
                    let n = id(&mut c, field);
                    // only a function of the library's is seen not to keep it
                    let keeps = match (&site.callee, callee) {
                        (Callee::Direct(k), Some(g)) => {
                            *j >= g.parameters || captured.contains(&(k.as_str(), *j))
                        }
                        _ => true,
                    };
                    if keeps {
                        set(&mut c.exposed, n);
                    }
                    if !parameter(*j).is_some_and(|ty| ty.constant) {
                        set(&mut given, n);
                    }
                }
                for (s, j) in &site.passes {
                    let typed =
                        parameter(*j).is_some_and(|ty| ty.constant || plain(&ty.structure) == s);
                    if !typed {
                        whole(&mut c, &mut given, s);
                    }
                }
                if site.returns {
                    join(&mut bits, &given);
                }
                c.given.entry(key.clone()).or_default().insert(index, given);
            }
            own.insert(key.as_str(), bits);
        }
        // What a call through a pointer may reach: any function of the
        // library that is named other than to call it, and takes as many.
        let counts: Set<usize> = self
            .functions
            .values()
            .flat_map(|f| f.indirect.iter().copied())
            .collect();
        let mut through: Map<usize, Vec<&str>> = Map::default();
        let mut pointed = vec![];
        for key in &self.taken {
            let Some(f) = self.functions.get(key) else {
                continue;
            };
            pointed.push(key.as_str());
            for &n in &counts {
                if f.parameters == n || f.variadic && f.parameters <= n {
                    through.entry(n).or_default().push(key);
                }
            }
        }
        // A function that hands one that nothing names to a function
        // outside the library may have any of them called.
        let any: Set<&str> = self
            .functions
            .iter()
            .filter(|(_, f)| {
                f.sites
                    .values()
                    .any(|site| site.anything && site.returns && !self.defined(&site.callee))
            })
            .map(|(key, _)| key.as_str())
            .collect();
        let keys: Vec<&str> = self.functions.keys().map(String::as_str).collect();
        let mut written = own;
        loop {
            let mut changed = false;
            for &key in &keys {
                let f = &self.functions[key];
                let mut bits = std::mem::take(written.get_mut(key).unwrap());
                let all = any.contains(key).then_some(&pointed);
                let callees = f
                    .calls
                    .iter()
                    .map(String::as_str)
                    .chain(
                        f.indirect
                            .iter()
                            .flat_map(|n| through.get(n).into_iter().flatten().copied()),
                    )
                    .chain(all.into_iter().flatten().copied());
                for callee in callees {
                    if callee != key {
                        if let Some(more) = written.get(callee) {
                            changed |= join(&mut bits, more);
                        }
                    }
                }
                *written.get_mut(key).unwrap() = bits;
            }
            if !changed {
                break;
            }
        }
        for key in &pointed {
            join(&mut c.anything, &written[key]);
        }
        // A function may call what it is handed.
        for (key, f) in &self.functions {
            for (index, site) in &f.sites {
                if let Some(given) = c.given.get_mut(key).and_then(|g| g.get_mut(index)) {
                    for hand in &site.hands {
                        if let Some(more) = written.get(hand.as_str()) {
                            join(given, more);
                        }
                    }
                    if site.anything && !self.defined(&site.callee) {
                        join(given, &c.anything);
                    }
                }
            }
        }
        for (n, list) in &through {
            let mut bits = vec![];
            for key in list {
                join(&mut bits, &written[key]);
            }
            c.indirect.insert(*n, bits);
        }
        c.written = written
            .into_iter()
            .map(|(k, bits)| (k.to_owned(), bits))
            .collect();
        c
    }
}

impl Effects {
    // Whether a struct of one type is, or holds, a struct of another.
    fn holds(&self, outer: &str, structure: &str) -> bool {
        outer == structure
            || self
                .layouts
                .get(outer)
                .is_some_and(|all| all.iter().any(|(s, _)| s == structure))
    }

    // Whether a function, or one that it can come to, names a struct that
    // is or holds one of this type. Unlike what a function writes, this
    // counts what is on the way to an error as well: a read there is as
    // much a read.
    fn names(&self, key: &str, structure: &str, seen: &mut Set<String>) -> bool {
        if !seen.insert(key.to_owned()) {
            return false;
        }
        let Some(f) = self.functions.get(key) else {
            return false;
        };
        f.names.iter().any(|s| self.holds(s, structure))
            || f.sites
                .values()
                .any(|site| self.site_names(site, structure, seen))
    }

    fn site_names(&self, site: &Site, structure: &str, seen: &mut Set<String>) -> bool {
        let through = |n: usize, seen: &mut Set<String>| {
            self.taken.iter().any(|key| {
                self.functions.get(key).is_some_and(|f| {
                    (f.parameters == n || f.variadic && f.parameters <= n)
                        && self.names(key, structure, seen)
                })
            })
        };
        let all = |seen: &mut Set<String>| {
            self.taken
                .iter()
                .any(|key| self.names(key, structure, seen))
        };
        match &site.callee {
            Callee::Direct(key) if self.names(key, structure, seen) => return true,
            Callee::Indirect(n) if through(*n, seen) => return true,
            _ => (),
        }
        site.hands
            .iter()
            .any(|key| self.names(key, structure, seen))
            || site.anything && all(seen)
    }
}

// What the call at one line of a function can change.
pub(super) struct Call<'a> {
    closure: &'a Closure,
    given: Option<&'a Vec<u64>>,
    written: Option<&'a Vec<u64>>,
}

impl Call<'_> {
    // Whether the call leaves this member as it is, in every struct of
    // that type.
    pub(super) fn leaves(&self, structure: &str, i: usize) -> bool {
        let Some(&n) = self.closure.ids.get(&(plain(structure).to_owned(), i)) else {
            // nothing in the library writes it, or takes its address
            return true;
        };
        !has(&self.closure.exposed, n)
            && !self.given.is_some_and(|bits| has(bits, n))
            && !self.written.is_some_and(|bits| has(bits, n))
    }
}

impl Library {
    // Whether the call at one line of a function may read one member of
    // a struct of this type: it is handed such a struct, or the address of
    // one of its members, the address of that member is kept somewhere, or
    // what is called names the struct. A function outside the library is
    // taken to read only what it is handed, as it is taken to write only
    // that.
    pub(super) fn reads(&self, function: &str, index: usize, structure: &str, i: usize) -> bool {
        let structure = plain(structure);
        let effects = &self.effects;
        let Some(site) = effects
            .functions
            .get(function)
            .and_then(|f| f.sites.get(&index))
        else {
            return true;
        };
        let closure = effects.closure(&self.signatures);
        let kept = closure
            .ids
            .get(&(structure.to_owned(), i))
            .is_some_and(|&n| has(&closure.exposed, n));
        kept || site.lends.iter().any(|((s, _), _)| s == structure)
            || site.passes.iter().any(|(s, _)| effects.holds(s, structure))
            || effects.site_names(site, structure, &mut Set::default())
    }

    pub(super) fn effects(&self, function: &str, index: usize) -> Option<Call<'_>> {
        let site = self.effects.functions.get(function)?.sites.get(&index)?;
        let closure = self.effects.closure(&self.signatures);
        Some(Call {
            closure,
            given: closure.given.get(function).and_then(|g| g.get(&index)),
            written: match &site.callee {
                Callee::Direct(k) => closure.written.get(k),
                Callee::Indirect(count) => closure.indirect.get(count),
                Callee::Outside => None,
            },
        })
    }
}
