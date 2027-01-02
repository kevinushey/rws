//! Track offsets through pointer arithmetic, phi nodes, and local
//! storage. A slot gets shadow storage only when its address cannot escape.
use super::*;

pub(super) fn address(rest: &str) -> Result<(&str, &str, &str)> {
    let c = rx!(
        r#"^(?:inbounds |nuw |nusw |inrange\([^)]*\) )*\(?([\[{<].*?[\]}>]|[^,]+), ptr (%[-\w.]+|@(?:"[^"]*"|[-\w.$?]+)|null|getelementptr .*\))((?:, i\d+ [-%\w.]+)*)\)?$"#
    )
        .captures(rest).context("unsupported getelementptr")?;
    Ok(c.extract::<3>().1.into())
}

pub(super) fn store_parts(rest: &str) -> Result<(&str, &str, &str)> {
    let (_, [kind, value, to]) =
        rx!(r"^(?:volatile |atomic )*([\[{<].*?[\]}>]|\S+) (.+), ptr (.+?)(?:, align.*)?$")
            .captures(rest)
            .context("unsupported store")?
            .extract();
    Ok((kind, value, to))
}

fn loaded(rest: &str) -> Option<&str> {
    rx!(r", ptr (.+?)(?:, align.*)?$")
        .captures(rest)?
        .get(1)
        .map(|s| s.as_str())
}

fn base(rest: &str) -> Option<&str> {
    rx!(r", ptr (%[-\w.]+)")
        .captures(rest)?
        .get(1)
        .map(|s| s.as_str())
}

impl<'a> Body<'a> {
    pub(super) fn inspect(&mut self) -> Result<()> {
        let mut saved = Map::default();
        let mut extended = Map::default();
        let mut first = true;
        for (at, &line) in self.lines.iter().enumerate() {
            first &= label(line).is_none();
            // Clang spills a Boolean parameter to an i8 local. Its
            // declaration still names the original i1 argument.
            if let Some(c) = rx!(r"^\s+(%[-\w.]+) = zext i1 (%[-\w.]+) to i8\b").captures(line) {
                let (_, [to, from]) = c.extract();
                extended.insert(to, from);
            }
            if let Some(c) = rx!(r"^\s+store \S+ (%[-\w.]+), ptr (%[-\w.]+)").captures(line) {
                let (_, [value, ptr]) = c.extract();
                let value = extended.get(value).copied().unwrap_or(value);
                if self.params.iter().any(|arg| last(arg) == value) {
                    saved.entry(ptr).or_insert(value);
                }
            }
            if let Some(c) = rx!(r"#dbg_declare\(ptr (%[-\w.]+), (!\d+)").captures(line) {
                let (_, [ptr, var]) = c.extract();
                let info = &self.module.info;
                if info.number(var, "arg") != 0 {
                    let r = saved.get(ptr).copied().unwrap_or(ptr);
                    self.names.insert(
                        r,
                        (
                            info.get(var, "name"),
                            info.parameter(info.get(var, "type"), line),
                        ),
                    );
                }
            }
            let Some((result, op, rest)) = parts(line) else {
                continue;
            };
            let rest = clean(rest);
            if !result.is_empty() {
                self.defs.insert(result, (op, rest.to_string()));
                if first && matches!(op, "call" | "load") {
                    self.early.insert(result.to_owned(), at);
                }
            }
            if op == "store" {
                let (ty, value, to) = store_parts(&rest)?;
                if ty == "ptr" {
                    self.stored
                        .entry(to.to_owned())
                        .or_default()
                        .push(value.to_owned());
                    if let Some(root) = self.root(value).map(str::to_owned) {
                        self.loose.insert(root.clone());
                        self.escapes.insert(root);
                    }
                }
            } else if op == "call" && rest.contains("@llvm.lifetime.start") {
                if let Some(c) = rx!(r"\((?:i64 \d+, )?ptr (%[-\w.]+)\)").captures(&rest) {
                    self.scoped.insert(c[1].to_owned());
                }
            } else if matches!(op, "call" | "tail" | "ret" | "phi" | "select")
                && !rest.contains("@llvm.")
            {
                for c in rx!(r"ptr [^%@,()]*(%[-\w.]+)").captures_iter(&rest) {
                    if let Some(root) = self.root(&c[1]).map(str::to_owned) {
                        if !matches!(op, "call" | "tail") {
                            self.loose.insert(root.clone());
                        }
                        self.escapes.insert(root);
                    }
                }
                if let Some(c) = rx!(
                    r"@rws_each_below\(ptr (?:noundef )?(%[-\w.]+), .*?, i64 (?:noundef )?(\d+)\)"
                )
                .captures(&rest)
                {
                    self.local_elements(&c[1], c[2].parse()?)?;
                }
            }
        }
        for (&r, (op, rest)) in &self.defs {
            if *op == "alloca" && rx!(r"^\[\d+ x ptr\]").is_match(rest) && !self.escapes.contains(r)
            {
                self.arrays.insert(r.into());
            }
        }
        if self.arrays.is_empty() {
            return Ok(());
        }
        for &line in self.lines {
            let (ptr, init) = if let Some(c) =
                rx!(r"@llvm\.mem\w+\.[\w.]+\(ptr [^%@,()]*(%[-\w.]+), (.*)\)").captures(line)
            {
                let (_, [ptr, init]) = c.extract();
                (ptr, init)
            } else if !line.trim_start().starts_with("store ptr ") {
                let Some(c) = rx!(r"^\s+store \S+ .+, ptr (%[-\w.]+)").captures(line) else {
                    continue;
                };
                (c.get(1).unwrap().as_str(), "")
            } else {
                continue;
            };
            let Some(array) = self
                .root(ptr)
                .filter(|a| self.arrays.contains(*a))
                .map(str::to_owned)
            else {
                continue;
            };
            let count = self.defs[array.as_str()].1[1..]
                .split(' ')
                .next()
                .unwrap()
                .parse::<usize>()?;
            if ptr != array || !init.starts_with(&format!("i8 0, i64 {},", 8 * count)) {
                self.arrays.remove(&array);
            }
        }
        Ok(())
    }

    pub(super) fn def(&self, r: &str) -> (&str, &str) {
        self.defs
            .get(r)
            .map_or(("", ""), |(op, rest)| (*op, rest.as_str()))
    }

    pub(super) fn root<'b>(&'b self, mut register: &'b str) -> Option<&'b str> {
        for _ in 0..60 {
            let (op, rest) = self.def(register);
            match op {
                "alloca" => return Some(register),
                "getelementptr" => register = base(rest)?,
                _ => return None,
            }
        }
        None
    }

    pub(super) fn variable(&self, register: &str) -> Option<&str> {
        let (mut op, mut rest) = self.def(register);
        for _ in 0..60 {
            if !matches!(op, "getelementptr" | "load") {
                return None;
            }
            let r = base(rest)?;
            if op == "load" {
                return (self.def(r).0 == "alloca").then_some(r);
            }
            (op, rest) = self.def(r);
        }
        None
    }

    fn moved(&mut self, r: &str) -> Result<bool> {
        if let Some(&m) = self.moving.get(r) {
            return Ok(m);
        }
        self.moving.insert(r.into(), false);
        let Some((op, rest)) = self.defs.get(r).cloned() else {
            return Ok(false);
        };
        let mut moved = false;
        match op {
            "getelementptr" => {
                let (_, base, steps) = address(&rest)?;
                let first = steps.split(", ").nth(1).context("missing pointer index")?;
                moved = last(first) != "0" || self.moved(base)?;
            }
            "load" => {
                if let Some(values) = loaded(&rest).and_then(|a| self.stored.get(a)).cloned() {
                    for value in values {
                        if self.moved(&value)? {
                            moved = true;
                            break;
                        }
                    }
                }
            }
            "phi" | "select" => {
                for m in rx!(r"%[-\w.]+").find_iter(&rest) {
                    if self.defs.contains_key(m.as_str()) && self.moved(m.as_str())? {
                        moved = true;
                        break;
                    }
                }
            }
            _ => (),
        }
        self.moving.insert(r.into(), moved);
        Ok(moved)
    }

    pub(super) fn kept(&self, address: &str) -> bool {
        let (op, rest) = self.def(address);
        op == "alloca" && rest.starts_with("ptr") && !self.escapes.contains(address)
            || self.root(address).is_some_and(|a| self.arrays.contains(a))
    }

    pub(super) fn keeps(&mut self, address: &str, part: &str) -> String {
        let Some(array) = self.root(address).filter(|a| self.arrays.contains(*a)) else {
            return beside(address, part);
        };
        let slot = beside(array, part);
        let [offset, _] = self.bounds(address);
        self.emit(format!("getelementptr i8, ptr {slot}, i64 {offset}"))
    }

    pub(super) fn same(&self, register: &str) -> String {
        let mut r = register;
        for _ in 0..20 {
            let ("load", rest) = self.def(r) else { break };
            let Some(address) = loaded(rest).filter(|p| self.kept(p)) else {
                break;
            };
            let Some([value]) = self.stored.get(address).map(Vec::as_slice) else {
                break;
            };
            r = value;
        }
        r.to_owned()
    }

    // Every object a pointer may be to, where a local pointer was set
    // more than once or the value comes through a join. A call that is
    // given `steps`, set to `&blocks` on one path, is given `blocks`.
    pub(super) fn may_be(&self, pointer: &str) -> Set<String> {
        let mut found = Set::default();
        let mut seen = Set::default();
        let mut todo = vec![pointer.to_owned()];
        while let Some(r) = todo.pop() {
            let r = self.same(&r);
            if seen.len() > 64 || !seen.insert(r.clone()) {
                continue;
            }
            let (op, rest) = self.def(&r);
            let through: Vec<String> = match op {
                "load" => loaded(rest)
                    .and_then(|address| self.stored.get(address))
                    .cloned()
                    .unwrap_or_default(),
                "phi" | "select" => rx!(r"%[-\w.]+")
                    .find_iter(rest)
                    .map(|m| m.as_str().to_owned())
                    .filter(|v| {
                        self.defs.contains_key(v.as_str()) || self.names.contains_key(v.as_str())
                    })
                    .collect(),
                _ => vec![],
            };
            found.insert(r);
            todo.extend(through);
        }
        found
    }

    pub(super) fn one(&self, pointer: &str, size: &str) -> bool {
        let mut r = pointer;
        for _ in 0..20 {
            if let Some(&bytes) = self.single.get(r) {
                return size.parse::<u64>().is_ok_and(|n| n <= bytes);
            }
            let ("load", rest) = self.def(r) else { break };
            let Some(address) = loaded(rest).filter(|p| self.kept(p)) else {
                break;
            };
            let Some(values) = self.stored.get(address) else {
                break;
            };
            if !values.iter().all(|v| v == &values[0]) {
                break;
            }
            r = &values[0];
        }
        false
    }

    fn global(&mut self, symbol: &str) -> String {
        match self.module.globals.get(symbol) {
            Some(kind) => Self::bytes(kind),
            None => self.unknown(),
        }
    }

    pub(super) fn bounds(&mut self, operand: &str) -> Bounds {
        let operand = operand.trim();
        if let Some(at) = self.size.get(operand) {
            return at.clone();
        }
        if matches!(operand, "null" | "undef" | "poison") {
            return range("0");
        }
        if operand.starts_with('@') {
            return range(self.global(operand));
        }
        if let Some(rest) = operand.strip_prefix("getelementptr ") {
            if let Ok((_, base, _)) = address(rest) {
                if base.starts_with('@') {
                    let offset = self.emit(format!(
                        "sub i64 ptrtoint (ptr {operand} to i64), ptrtoint (ptr {base} to i64)"
                    ));
                    return [offset, self.global(base)];
                }
            }
        }
        range(self.unknown())
    }

    // Classify a subscript by its arithmetic before optimization. For
    // base + row * stride + column, prefer the product to the final add.
    fn subscript(&self, r: &str, depth: u8) -> Option<&'static str> {
        if depth == 0 || !r.starts_with('%') {
            return None;
        }
        let (op, rest) = self.def(r);
        let children = || {
            rx!(r"%[-\w.]+")
                .find_iter(rest)
                .filter_map(|child| self.subscript(child.as_str(), depth - 1))
                .next()
        };
        match op {
            "zext" | "sext" | "trunc" => children(),
            "add" | "sub" => children().or(Some("sum or difference")),
            "and" | "or" | "shl" | "ashr" | "lshr" => Some("bit mask or shift"),
            "udiv" | "sdiv" | "urem" | "srem" => Some("quotient or remainder"),
            "mul" if last(rest).starts_with('%') => Some("variable stride"),
            "mul" => Some("constant stride"),
            _ => None,
        }
    }

    // For reports only. Stop at ambiguous local flows instead of
    // attributing an access to a buffer on just one incoming path.
    pub(super) fn trace_pointer(&mut self, address: &str) {
        if !self.output.trace {
            return;
        }
        let mut r = self.same(address);
        for _ in 0..20 {
            let origin = if let Some(&(name, _)) = self.names.get(r.as_str()) {
                Origin::Parameter(self.module.key(self.name), name.into())
            } else {
                match self.def(&r) {
                    ("getelementptr", rest) => {
                        let Some(p) = base(rest) else { return };
                        r = self.same(p);
                        if let Some(kind) = self.subscript(last(rest), 5) {
                            self.output.indices.insert(self.output.checks.len(), kind);
                        }
                        continue;
                    }
                    ("load", rest) => {
                        let Some((_, ty, i)) = loaded(rest).and_then(|p| self.field_of(p)) else {
                            return;
                        };
                        let Some((field, _)) = self.module.info.fields(&ty).get(i) else {
                            return;
                        };
                        Origin::Field(tag(&ty).into(), (*field).into())
                    }
                    ("call", rest) => {
                        let Some(c) = rx!(r"@([-\w.]+)\(").captures(rest) else {
                            return;
                        };
                        let name = &c[1];
                        if name.starts_with("llvm.") {
                            return;
                        }
                        Origin::Result(self.module.key(name))
                    }
                    _ => return,
                }
            };
            self.output.origins.insert(self.output.checks.len(), origin);
            break;
        }
    }

    pub(super) fn access(&mut self, address: &str, kind: &str, what: &str) {
        if self.root(address) == Some(address) || address.starts_with('@') {
            return;
        }
        // A field accessed in the entry block is reached on every path
        // to a subsequent call, so its struct parameter cannot be null.
        if self.block.is_empty() {
            if let Some((base, _, _)) = self.field_of(address) {
                self.accessed.insert(self.same(&base));
            }
        }
        let size = Self::bytes(kind);
        if !self.one(address, &size) {
            self.trace_pointer(address);
            let at = self.bounds(address);
            self.test(at, &size, what, None);
        }
    }

    pub(super) fn alloca(&mut self, line: &str, r: &str, rest: &str) {
        self.out.push(line.into());
        let kind = first_type(rest);
        self.size.insert(r.into(), range(Self::bytes(kind)));
        let noted = kind
            .strip_prefix('%')
            .filter(|s| self.here.iter().any(|(b, t)| b == r && t == s));
        if let Some(structure) = noted {
            self.follow(r, structure);
        }
        if kind == "ptr" && !self.escapes.contains(r) || self.arrays.contains(r) {
            for part in ["o", "n"] {
                self.out.push(format!(
                    "  {} = alloca {}",
                    beside(r, part),
                    kind.replace("ptr", "i64")
                ));
            }
        }
    }

    pub(super) fn gep(&mut self, line: &str, r: &str, rest: &str) -> Result<()> {
        self.out.push(line.into());
        let (mut kind, base, steps) = address(rest)?;
        // A partial aggregate initializer can use a different literal
        // layout with no named field addresses.
        if kind.starts_with('{') || kind.starts_with("<{") {
            self.check_container(base);
        }
        let [mut offset, mut extent] = self.bounds(base);
        for (i, index) in steps.split(", ").skip(1).enumerate() {
            let (ty, x) = index.split_once(' ').context("missing pointer index")?;
            if i != 0 && !kind.starts_with('[') {
                if self.moved(base)? {
                    self.trace_pointer(base);
                    self.test(
                        [offset, extent],
                        &Self::bytes(kind),
                        "takes a field of",
                        None,
                    );
                }
                let body = self.module.bodies.get(kind).copied().unwrap_or(kind);
                kind = *members(body)?
                    .get(x.parse::<usize>()?)
                    .context("unknown field")?;
                offset = "0".into();
                extent = Self::bytes(kind);
                continue;
            }
            if i != 0 {
                kind = kind
                    .strip_suffix(']')
                    .and_then(|s| s.split_once(" x "))
                    .context("invalid array type")?
                    .1;
            }
            let value = self.wide(ty, x, true);
            if i == 0 && value == "0" {
                continue;
            }
            let size = Self::bytes(kind);
            let by = if let Ok(n) = size.parse() {
                self.times(value, n, false)
            } else {
                self.emit(format!("mul i64 {value}, {size}"))
            };
            offset = self.plus(offset, by);
        }
        if kind.starts_with('[') {
            self.field_elements(r, kind)?;
        }
        self.held_address(r, kind);
        self.size.insert(r.into(), [offset, extent]);
        Ok(())
    }

    pub(super) fn phi(&mut self, line: &str, r: &str, rest: &str) {
        self.out.push(line.into());
        if rest.starts_with("ptr") {
            let names = [beside(r, "phi.o"), beside(r, "phi.n")];
            for (part, name) in names.iter().enumerate() {
                let values: Vec<_> = rx!(r#"\[ (.+?), (%[-\w."]+) \]"#)
                    .captures_iter(rest)
                    .map(|c| format!("[ <{part} {}>, {} ]", &c[1], &c[2]))
                    .collect();
                self.out
                    .push(format!("  {name} = phi i64 {}", values.join(", ")));
            }
            self.size.insert(r.into(), names);
        }
    }

    pub(super) fn select(&mut self, line: &str, r: &str, rest: &str) {
        self.out.push(line.into());
        if let Some(c) = rx!(r"^(i1 \S+), ptr (.+), ptr (.+)$").captures(rest) {
            let [o1, n1] = self.bounds(&c[2]);
            let [o2, n2] = self.bounds(&c[3]);
            let at = self.emit(format!("select {}, i64 {o1}, i64 {o2}", &c[1]));
            let n = self.emit(format!("select {}, i64 {n1}, i64 {n2}", &c[1]));
            self.size.insert(r.into(), [at, n]);
        }
    }
}
