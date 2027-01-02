//! Propagate pointer sizes across calls. Internal functions use private
//! globals to pass offsets and sizes in both directions.
use super::*;
use notes::{initializers, takes, Lookup};

fn elements(name: &str) -> Option<u64> {
    Some(match name {
        "INTEGER" | "INTEGER_RO" | "LOGICAL" | "LOGICAL_RO" => 4,
        "REAL" | "REAL_RO" | "STRING_PTR_RO" | "STRING_PTR" | "VECTOR_PTR_RO" => 8,
        "COMPLEX" | "COMPLEX_RO" => 16,
        "RAW" | "RAW_RO" => 1,
        _ => return None,
    })
}

// Pointer constants such as getelementptr and inttoptr can span multiple tokens.
pub(super) fn argument_value(arg: &str) -> &str {
    if !arg.starts_with("ptr ") {
        return last(arg);
    }
    let attrs = rx!(
        r"^ptr (?:(?:noundef|nonnull|align \d+|noalias|readonly|writable|dead_on_unwind|captures\(\w+\)|sret\(.+?\)|byval\(.+?\)) )*"
    );
    &arg[attrs.find(arg).map_or(0, |m| m.end())..]
}

// The arguments of a call that the parameters of the function name. A
// variadic call has more, which no note can say anything of.
fn named<'a, 'b>(prefix: &str, args: &'b [&'a str]) -> &'b [&'a str] {
    let Some(types) = prefix.trim_end().strip_suffix("...)") else {
        return args;
    };
    let types = &types[types.rfind('(').map_or(0, |at| at + 1)..];
    let fixed = crate::ir::split_arguments(types).count();
    &args[..fixed.min(args.len())]
}

pub(super) fn position(sig: &Signature, name: &str, count: usize) -> Result<(usize, usize)> {
    let i = sig
        .params
        .iter()
        .position(|p| p.0 == name)
        .with_context(|| format!("unknown parameter {name}"))?;
    Ok((
        i,
        (count + i)
            .checked_sub(sig.params.len())
            .context("missing argument")?,
    ))
}

impl Body<'_> {
    // A conditional allocation has the requested length only if
    // both arms are ordinary vector types.
    fn vector_type(&self, value: &str) -> bool {
        let ordinary = |v: &str| matches!(v, "10" | "13" | "14" | "15" | "16" | "19" | "20" | "24");
        if ordinary(value) {
            return true;
        }
        let ("select", rest) = self.def(value) else {
            return false;
        };
        rx!(r"^i1 %[-\w.]+, i32 (\d+), i32 (\d+)$")
            .captures(rest)
            .is_some_and(|m| ordinary(&m[1]) && ordinary(&m[2]))
    }

    fn hand(&mut self, name: &str, index: &str, part: &str) -> String {
        let key = format!("rws.hand.{name}.{index}.{part}");
        self.output.passed.insert(key.clone());
        key
    }

    pub(super) fn pass(&mut self, name: &str, index: &str, ptr: &str) {
        for (part, n) in ["o", "n"].into_iter().zip(self.bounds(ptr)) {
            let slot = self.hand(name, index, part);
            self.out.push(format!("  store i64 {n}, ptr @{slot}"));
        }
    }

    pub(super) fn receive(&mut self, name: &str, index: &str) -> Bounds {
        ["o", "n"].map(|part| {
            let slot = self.hand(name, index, part);
            self.emit(format!("load i64, ptr @{slot}"))
        })
    }

    pub(super) fn kind(&mut self, arg: &str) -> String {
        self.emit(format!("call i32 @rws.typeof({arg})"))
    }

    // How many bytes each element of a vector of R's has, by its type.
    // Where the type is none of these, there is still a byte for each:
    // DATAPTR_RO() returns for nothing smaller.
    fn each(&mut self, arg: &str) -> String {
        let kind = self.kind(arg);
        let mut each = "1".to_owned();
        for (bytes, kinds) in [(4, &[10, 13][..]), (16, &[15]), (8, &[14, 16, 19, 20])] {
            let mut any = String::new();
            for k in kinds {
                let is = self.emit(format!("icmp eq i32 {kind}, {k}"));
                any = if any.is_empty() {
                    is
                } else {
                    self.emit(format!("or i1 {any}, {is}"))
                };
            }
            each = self.emit(format!("select i1 {any}, i64 {bytes}, i64 {each}"));
        }
        each
    }

    pub(super) fn length(&mut self, arg: &str) -> String {
        let n = self.emit(format!("call i64 @rws.xlength({arg})"));
        self.at_most(&n, 1 << 52);
        n
    }

    // Let Clang fold each concrete row of a constant table. A claim
    // on one indexed entry needs both the universal check and the index.
    fn table_bound(&mut self, ptr: &str, text: &str) -> Result<()> {
        let (op, rest) = self.def(ptr);
        let rest = rest.to_owned();
        ensure!(op == "getelementptr", "expected an indexed table");
        let (_, [n, ty, table, index]) = rx!(
            r"^inbounds (?:nuw )?\[(\d+) x %(struct\.[-\w.]+)\], ptr (@[-\w.]+), i64 0, i64 (%[-\w.]+)$"
        )
        .captures(&rest)
        .context("expected an indexed struct table")?
        .extract();
        let n = n.parse::<usize>()?;
        let symbol = format!("{table} = ");
        let array = format!(" constant [{n} x ");
        ensure!(
            self.module
                .lines
                .iter()
                .any(|l| l.starts_with(&symbol) && l.contains(&array)),
            "expected a constant table"
        );
        let symbol = format!("{text} = ");
        let claim = self
            .module
            .lines
            .iter()
            .find(|l| l.starts_with(&symbol))
            .and_then(|l| l.split_once(" c\""))
            .and_then(|(_, s)| s.split_once("\\00\""))
            .context("expected a table relation")?
            .0;
        let inside = self.emit(format!("icmp ult i64 {index}, {n}"));
        self.claim(&inside, "indexes past the end of a table, and so reaches");
        let relation = |s: &mut Self, base: &str| {
            s.condition(
                claim,
                Lookup::Field {
                    base,
                    structure: ty,
                    field: "",
                    change: None,
                },
                false,
            )
        };
        self.output.tables.insert(table.into());
        let rows = format!("@rws.rows.{}", bare(table));
        let mut all = "true".to_owned();
        for i in 0..n {
            let row = self.emit(format!("getelementptr %{ty}, ptr {rows}, i64 {i}"));
            let ok = relation(self, &row)?;
            all = self.emit(format!("and i1 {all}, {ok}"));
        }
        self.claim(
            &all,
            "says what may not hold for every table entry, and so reaches",
        );
        let n = self.output.checks.len();
        if !matches!(self.pass, Pass::Reach) && !self.pass.skip(n - 2) && !self.pass.skip(n - 1) {
            let ok = relation(self, ptr)?;
            self.assume(ok);
        }
        Ok(())
    }

    // A call through a pointer may be to any function of that type that
    // something takes the address of. It has to give each what that takes
    // and requires. Nothing that they ensure is relied on.
    fn through(&mut self, prefix: &str, args: &[&str]) -> Result<()> {
        if prefix.trim_end().ends_with(')') {
            return Ok(());
        }
        let shape = shape(prefix, args.iter().copied());
        let Some(keys) = self.lib.pointed.get(&shape) else {
            return Ok(());
        };
        let mut seen = Set::default();
        for key in keys {
            let Some(notes) = self.lib.functions.get(key) else {
                continue;
            };
            let name = key.rsplit(':').next().unwrap();
            let sig = self.lib.signatures.get(key);
            for note in notes {
                let Some((kind, text)) = note.split_once(':') else {
                    continue;
                };
                if !matches!(kind, "requires" | "takes" | "below") {
                    continue;
                }
                // Several functions of one type mostly take the same.
                let names: Vec<_> = sig.map_or(vec![], |s| s.params.iter().map(|p| &p.0).collect());
                let same =
                    rx!(r"[A-Za-z_]\w*").replace_all(note, |c: &regex::Captures| {
                        match names.iter().position(|n| *n == &c[0]) {
                            Some(i) => format!("${i}"),
                            None => c[0].to_owned(),
                        }
                    });
                if !seen.insert(same.into_owned()) {
                    continue;
                }
                let checked = match (sig, kind) {
                    (Some(sig), "requires") => self
                        .checked_condition(text, Lookup::Call(sig, args))
                        .map(|ok| {
                            self.claim(
                                &ok,
                                &format!("calls what may be {name}(), through a pointer, where what it requires is not so, and so reaches"),
                            );
                        }),
                    (Some(sig), "takes") => self.given_enough(name, sig, args, text),
                    _ => Err(anyhow::anyhow!("a bound on each element")),
                };
                if checked.is_err() {
                    self.claim(
                        "false",
                        &format!("calls what may be {name}(), through a pointer, where its note '{note}' cannot be read, and so reaches"),
                    );
                }
            }
        }
        Ok(())
    }

    fn given_enough(
        &mut self,
        name: &str,
        sig: &Signature,
        args: &[&str],
        note: &str,
    ) -> Result<()> {
        let (param, text) = note.split_once('=').context("missing size")?;
        let (pos, i) = position(sig, param.trim(), args.len())?;
        let n = self.checked_size(text, Lookup::Call(sig, args))?;
        let width = sig.params[pos].1.bytes.unwrap_or(1);
        let ptr = argument_value(args[i]);
        if n != "0" && ptr != "null" && !(n == "1" && self.one(ptr, &width.to_string())) {
            let null = self.emit(format!("icmp eq ptr {ptr}, null"));
            self.trace_pointer(ptr);
            let at = self.bounds(ptr);
            self.test_elements(
                at,
                &n,
                width,
                &format!("gives what may be {name}(), through a pointer, less than it takes of '{param}', or"),
                Some(&null),
            );
        }
        Ok(())
    }

    pub(super) fn call(&mut self, line: &str, r: &str, rest: &str) -> Result<()> {
        let Some(found) = rx!(r#"(@(?:"[^"]*"|[-\w.$?]+)|%[-\w.]+)\("#).captures(rest) else {
            self.out.push(line.into());
            return Ok(());
        };
        let target = found.get(1).unwrap();
        let prefix = &rest[..target.start()];
        if prefix.contains(" asm ") {
            self.out.push(line.into());
            return Ok(());
        }
        let end = crate::ir::closing(rest, target.end()).context("unbalanced call")?;
        let text = &rest[target.end() + 1..end];
        let args: Vec<_> = crate::ir::split_arguments(text).collect();
        let named = named(prefix, &args);
        let name = if target.as_str().starts_with('@') {
            bare(target.as_str()).to_owned()
        } else {
            self.runtime
                .get(target.as_str())
                .cloned()
                .unwrap_or_default()
        };
        let name = name.as_str();
        if name.is_empty() {
            self.through(prefix, named)?;
        }
        let pointers: Vec<_> = args
            .iter()
            .enumerate()
            .filter(|(_, a)| a.starts_with("ptr"))
            .map(|(i, a)| (i, argument_value(a)))
            .collect();
        self.pass_elements(name, named, &pointers)?;
        // What realloc() returns has what the array had, and may be the
        // same array: a store through it is looked at as one through that.
        if name == "realloc" {
            if let Some(array) = pointers
                .first()
                .and_then(|p| self.elements.get(p.1))
                .cloned()
            {
                self.elements.insert(r.into(), array);
            }
        }
        if name.starts_with("llvm.ptr.annotation") {
            let ptr = pointers[0].1;
            if let Some(array) = self.elements.get(ptr).cloned() {
                self.elements.insert(r.into(), array);
            }
            self.out
                .push(format!("  {r} = getelementptr i8, ptr {ptr}, i64 0"));
            let at = self.bounds(ptr);
            self.size.insert(r.into(), at);
            return Ok(());
        }
        if name.starts_with("llvm.var.annotation") || name.starts_with("llvm.lifetime.") {
            if name.starts_with("llvm.lifetime.start") {
                self.begin(pointers[0].1);
            }
            return Ok(());
        }
        if name.starts_with("llvm.") {
            if ["llvm.memcpy", "llvm.memmove", "llvm.memset"]
                .iter()
                .any(|s| name.starts_with(s))
            {
                let size = last(args[2]);
                for &(i, p) in &pointers {
                    if size != "0" && !self.one(p, size) {
                        self.trace_pointer(p);
                        let at = self.bounds(p);
                        self.test(at, size, if i == 0 { "writes" } else { "reads" }, None);
                    }
                    if i == 0 && self.arrays.contains(p) {
                        for part in ["o", "n"] {
                            self.out.push(line.replacen(
                                &format!("{p},"),
                                &format!("{},", beside(p, part)),
                                1,
                            ));
                        }
                    }
                }
            }
            self.out.push(line.into());
            if !name.starts_with("llvm.mem") {
                return Ok(());
            }
            self.written(pointers[0].1);
            if let Some(&(_, from)) = pointers.get(1) {
                self.copied(from);
            }
            return Ok(());
        }
        // memcmp() may read all of both, wherever they first differ.
        if name == "memcmp" && args.len() == 3 && pointers.len() == 2 {
            let size = last(args[2]);
            for &(_, p) in &pointers {
                if size != "0" && !self.one(p, size) {
                    self.trace_pointer(p);
                    let at = self.bounds(p);
                    self.test(at, size, "reads", None);
                }
            }
        }
        match name {
            "rws_table_bound" => return self.table_bound(pointers[0].1, pointers[1].1),
            "rws_room" => {
                let [offset, extent] = self.bounds(pointers[0].1);
                self.out.push(format!("  {r} = sub i64 {extent}, {offset}"));
                let inside = self.emit(format!("icmp ule i64 {offset}, {extent}"));
                self.rooms.push((self.block.clone(), inside));
                return Ok(());
            }
            "rws_bound" | "rws_trusted_bound" => {
                let mut so = last(args[0]).to_owned();
                for (block, inside) in std::mem::take(&mut self.rooms) {
                    ensure!(
                        block == self.block,
                        "RWS_ROOM() with && or ||, which takes a note of its own"
                    );
                    so = self.emit(format!("and i1 {so}, {inside}"));
                }
                if name == "rws_trusted_bound" {
                    self.assume(so);
                } else {
                    self.claim(&so, "says what may not be so, and so reaches");
                }
                return Ok(());
            }
            "rws_each_below" => {
                let kept = beside(
                    self.local_array(pointers[0].1)
                        .context("missing local array or pointer")?,
                    "each",
                );
                let most = last(args[1]);
                let before = self.emit(format!("load i64, ptr {kept}"));
                let ok = self.emit(format!("icmp uge i64 {most}, {before}"));
                self.claim(&ok, "says less of each element than it did, and so reaches");
                self.out.push(format!("  store i64 {most}, ptr {kept}"));
                return Ok(());
            }
            _ => (),
        }
        if self.module.internal.contains(name) {
            for &(i, ptr) in &pointers {
                self.pass(name, &i.to_string(), ptr);
            }
        }
        let notes = self.notes(name);
        let mut initialized = Set::default();
        let mut incoming = Map::default();
        let sig = self.signature(name);
        if !notes.is_empty() {
            let sig = sig.with_context(|| {
                format!("the parameters of {name}() are not known, which has a note")
            })?;
            let lookup = Lookup::Call(sig, named);
            for (param, field) in initializers(notes) {
                let (_, i) = position(sig, param, named.len())?;
                let ptr = pointers
                    .iter()
                    .find(|p| p.0 == i)
                    .context("initializer requires a pointer")?
                    .1;
                let base = self.same(ptr);
                let key = (base.clone(), field.into());
                if self.return_storage != Some(base.as_str())
                    && self.params.iter().any(|p| last(p) == base)
                    && !self.initializes.contains(&key)
                {
                    self.claim(
                        "false",
                        &format!("lets {name}() change {field}, which is fixed, and so reaches"),
                    );
                }
                initialized.insert(key);
            }
            for note in notes {
                if let Some(text) = note.strip_prefix("preserves:") {
                    incoming.insert(text, self.expression(text, lookup, false)?);
                }
                if let Some(text) = note.strip_prefix("requires:") {
                    let ok = self.checked_condition(text, lookup)?;
                    self.claim(
                        &ok,
                        &format!("calls {name}() where what it requires is not so, and so reaches"),
                    );
                }
            }
            for (param, text) in takes(notes) {
                let (pos, i) = position(sig, param, named.len())?;
                let n = self.checked_size(text, lookup)?;
                let width = sig.params[pos].1.bytes.unwrap_or(1);
                let ptr = argument_value(args[i]);
                if n != "0" && ptr != "null" && !(n == "1" && self.one(ptr, &width.to_string())) {
                    let null = self.emit(format!("icmp eq ptr {ptr}, null"));
                    self.trace_pointer(ptr);
                    let at = self.bounds(ptr);
                    self.test_elements(
                        at,
                        &n,
                        width,
                        &format!("gives {name}() less than it takes of '{param}', or"),
                        Some(&null),
                    );
                }
            }
        }
        if matches!(name, "XLENGTH" | "LENGTH" | "Rf_xlength" | "Rf_length") && !r.is_empty() {
            let n = self.length(args[0]);
            let ty = rx!(r"\b(i32|i64)\b")
                .find_iter(prefix)
                .last()
                .context("unknown length type")?
                .as_str();
            if ty != "i64" {
                // R raises an error and does not return an int for a
                // vector that has more elements than an int can hold.
                self.at_most(&n, i32::MAX as u64);
            }
            self.out.push(if ty == "i64" {
                format!("  {r} = add i64 {n}, 0")
            } else {
                format!("  {r} = trunc i64 {n} to i32")
            });
            return Ok(());
        }
        if name == "TYPEOF" && !r.is_empty() && prefix.trim_end().ends_with("i32") {
            self.out
                .push(format!("  {r} = call i32 @rws.typeof({})", args[0]));
            return Ok(());
        }
        let mut read = Set::default();
        if let Some(sig) = sig {
            for (i, (param, ty)) in sig.params.iter().enumerate() {
                if ty.constant || notes.contains(&format!("steady:{param}")) {
                    if let Some(j) = (named.len() + i).checked_sub(sig.params.len()) {
                        read.insert(j);
                    }
                }
            }
        }
        for &(i, ptr) in &pointers {
            if read.contains(&i) {
                self.whole(
                    ptr,
                    &format!("gives {name}() a struct before its fields are set, and so reaches"),
                );
            }
        }
        let writable: Vec<_> = pointers
            .into_iter()
            .filter(|p| !read.contains(&p.0))
            .collect();
        let mut saved = self.unchanged(name, &args, &writable, &initialized)?;
        saved.extend(self.across(name)?);
        if name == "Rf_protect" && args.len() == 1 && args[0].starts_with("ptr ") {
            // PROTECT returns the very same vector, with the same length.
            self.out
                .push(line.replacen(text, &text.replacen("ptr ", "ptr returned ", 1), 1));
        } else if read.is_empty() {
            self.out.push(line.into());
        } else {
            let marked = args
                .iter()
                .enumerate()
                .map(|(i, a)| {
                    if let Some(ptr) = a.strip_prefix("ptr ").filter(|_| read.contains(&i)) {
                        format!("ptr readonly nocapture {ptr}")
                    } else {
                        a.to_string()
                    }
                })
                .collect::<Vec<_>>()
                .join(", ");
            self.out.push(line.replacen(text, &marked, 1));
        }
        self.out.extend(saved);
        self.given(&writable);
        self.taken_back()?;
        if let Some(sig) = sig {
            let lookup = Lookup::Call(sig, named);
            for note in notes {
                let Some((kind, text)) = note.split_once(':') else {
                    continue;
                };
                match kind {
                    "preserves" => {
                        let after = self.expression(text, lookup, false)?;
                        let ok = self.emit(format!("icmp eq i64 {after}, {}", incoming[text]));
                        self.assume(ok);
                    }
                    "ensures" | "iftrue" => {
                        let structure = &sig.result.structure;
                        let kind_of = last(prefix.trim_end());
                        if Self::of_result(text)? && !structure.is_empty() && kind_of == "ptr" {
                            // the callee showed that it returns one
                            let there = self.emit(format!("icmp ne ptr {r}, null"));
                            self.assume(there);
                            self.result = Some((r.to_owned(), structure.clone(), false));
                        }
                        if !r.is_empty() {
                            self.returned = Some((kind_of.into(), r.into(), sig.result.signed));
                        }
                        let ok = self.given_condition(text, lookup);
                        self.result = None;
                        self.returned = None;
                        let (mut ok, wrapped) = ok?;
                        if kind == "iftrue" {
                            let so = self.nonzero(kind_of, r)?;
                            ok = self.emit(format!("select i1 {so}, i1 {ok}, i1 true"));
                            let not = self.emit(format!("xor i1 {so}, true"));
                            self.exact(wrapped, Some(&not));
                        } else {
                            self.exact(wrapped, None);
                        }
                        self.assume(ok);
                    }
                    "given" => {
                        let (_, i) = position(sig, text, named.len())?;
                        let given = argument_value(named[i]);
                        ensure!(
                            named[i].starts_with("ptr ") && last(prefix.trim_end()) == "ptr",
                            "RWS_RETURNS_GIVEN() of what is not a pointer"
                        );
                        if !r.is_empty() {
                            let same = self.emit(format!("icmp eq ptr {r}, {given}"));
                            self.assume(same);
                            let at = self.bounds(given);
                            self.size.insert(r.into(), at);
                        }
                    }
                    "advance" => {
                        let ok = self.advance_limit(last(prefix.trim_end()), r, text, lookup)?;
                        self.assume(ok);
                    }
                    "limit" | "minimum" => {
                        let ok = self.result_limit(
                            last(prefix.trim_end()),
                            r,
                            text,
                            lookup,
                            kind == "minimum",
                        )?;
                        self.assume(ok);
                    }
                    "returns" => {
                        let (n, wrapped) = self.given_expression(text, lookup)?;
                        let none = self.emit(format!("icmp eq ptr {r}, null"));
                        self.exact(wrapped, Some(&none));
                        let width = self.back(name);
                        self.at_most(&n, MOST / width);
                        let at = range(self.times(n, width, true));
                        self.size.insert(r.into(), at);
                    }
                    _ => (),
                }
            }
        }
        // strlen stops at a byte in the same object. Only refine a
        // fresh unknown extent. A note may describe just a prefix.
        if name == "strlen" && !r.is_empty() && args.len() == 1 && last(prefix.trim_end()) == "i64"
        {
            self.at_most(r, MOST - 1);
            if args[0].starts_with("ptr ") {
                let ptr = last(args[0]);
                if let Some([offset, extent]) = self.size.get(&self.same(ptr)) {
                    if offset == "0" && self.unknowns.contains(extent) {
                        let within = self.emit(format!("icmp ult i64 {r}, {extent}"));
                        self.assume(within);
                    }
                }
            }
        }
        // fread counts complete elements, even when an element has more
        // than one byte. readlinkat counts bytes and can also return -1.
        if !r.is_empty() && args.len() == 4 && last(prefix.trim_end()) == "i64" {
            let limit = match name {
                "fread" => Some(2),
                "readlinkat" => Some(3),
                _ => None,
            };
            if let Some(arg) = limit.filter(|&i| args[i].starts_with("i64 ")) {
                let mut ok = self.emit(format!("icmp ule i64 {r}, {}", last(args[arg])));
                if name == "readlinkat" {
                    let error = self.emit(format!("icmp eq i64 {r}, -1"));
                    ok = self.emit(format!("or i1 {error}, {ok}"));
                }
                self.assume(ok);
            }
        }
        if r.is_empty() || self.size.contains_key(r) || !rx!(r"\bptr\b").is_match(prefix) {
            return Ok(());
        }
        // R allocates these vector types with exactly the requested
        // length. See rws-r.h.
        if name == "Rf_allocVector"
            && args.len() == 2
            && args[1].starts_with("i64 ")
            && self.vector_type(last(args[0]))
        {
            let n = self.length(&format!("ptr {r}"));
            let ok = self.emit(format!("icmp eq i64 {n}, {}", last(args[1])));
            self.assume(ok);
        }
        let at = if let Some(bytes) = elements(name) {
            let n = self.length(args[0]);
            range(self.times(n, bytes, false))
        } else if name == "DATAPTR_RO" && args.len() == 1 {
            let n = self.length(args[0]);
            let each = self.each(args[0]);
            range(self.emit(format!("mul nuw i64 {n}, {each}")))
        } else if name == "R_CHAR" && args.len() == 1 {
            // A string of R's ends with a zero byte after its LENGTH() bytes.
            let n = self.length(args[0]);
            range(self.emit(format!("add nuw i64 {n}, 1")))
        } else if matches!(name, "__error" | "__errno_location" | "_errno") && args.is_empty() {
            // errno is a single C int on the supported targets.
            range("4")
        } else if matches!(name, "malloc" | "realloc" | "calloc") {
            // What is asked for is only known to be no more than an object
            // can have where it was given: a request for more returns NULL.
            let (n, fits) = if name == "calloc" {
                let (count, each) = (last(args[0]), last(args[1]));
                let n = self.emit(format!("mul i64 {count}, {each}"));
                // calloc() returns NULL where the product does not fit, so
                // that the product is what there is.
                let none = self.emit(format!("icmp eq i64 {each}, 0"));
                let by = self.emit(format!("select i1 {none}, i64 1, i64 {each}"));
                let most = self.emit(format!("udiv i64 {MOST}, {by}"));
                let few = self.emit(format!("icmp ule i64 {count}, {most}"));
                (n, self.emit(format!("or i1 {none}, {few}")))
            } else {
                let n = last(args[usize::from(name == "realloc")]).to_owned();
                let fits = self.emit(format!("icmp ule i64 {n}, {MOST}"));
                (n, fits)
            };
            let null = self.emit(format!("icmp eq ptr {r}, null"));
            let ok = self.emit(format!("select i1 {null}, i1 true, i1 {fits}"));
            self.assume(ok);
            range(n)
        } else if self.module.internal.contains(name) {
            self.receive(name, "back")
        } else {
            range(self.unknown())
        };
        self.size.insert(r.into(), at);
        Ok(())
    }

    // Save fields of structs the callee cannot write, and fixed fields
    // of structs it can write, except the ones it initializes. Restore
    // the values explicitly after the call, including uninitialized ones.
    fn unchanged(
        &mut self,
        name: &str,
        args: &[&str],
        pointers: &[(usize, &str)],
        initialized: &Set<FieldKey>,
    ) -> Result<Vec<String>> {
        if name.is_empty()
            || name == "free"
            || name.starts_with("rws.")
            || self.line == 0 && pointers.is_empty()
        {
            return Ok(vec![]);
        }
        let mut given: Map<_, Vec<_>> = Map::default();
        for &(arg, ptr) in pointers {
            for base in self.may_be(ptr) {
                given.entry(base).or_default().push(arg);
            }
        }
        // grow(&w->buffer, &w->capacity, ...) can change those fields
        // even though it never receives w itself.
        let mut borrowed = Set::default();
        let mut lent = vec![];
        for &(_, ptr) in pointers {
            if let Some((base, ty, index)) = self.field_of(&self.same(ptr)) {
                if let Ok(kind) = self.member(&ty, index) {
                    if kind == "ptr" || rx!(r"^i(8|16|32|64)$").is_match(kind) {
                        lent.push((kind, ptr));
                    }
                }
                borrowed.insert((self.same(&base), ty, index));
            }
        }
        let returned: Set<_> = pointers
            .iter()
            .filter(|p| args[p.0].contains("sret("))
            .map(|p| self.same(p.1))
            .collect();
        let mut saved = vec![];
        for (base, structure) in self.here.clone() {
            if returned.contains(&base)
                || self.reached.get(&base).is_some_and(|&at| at >= self.index)
            {
                continue;
            }
            // For a writable argument infer just the fields that size
            // buffers. Every occurrence of the object must preserve them.
            let mut preserved = self.dimensions.get(&structure).cloned().unwrap_or_default();
            if let Some(args) = given.get(&base) {
                let fields = self.module.info.fields(&structure);
                for &arg in args {
                    if preserved.is_empty() {
                        break;
                    }
                    let Some(writes) = self.writes(name, arg, &structure) else {
                        preserved.clear();
                        break;
                    };
                    for &i in writes {
                        preserved.remove(fields[i].0);
                    }
                }
            }
            for (i, &(field, _)) in self.module.info.fields(&structure).iter().enumerate() {
                if initialized.contains(&(base.clone(), field.to_owned()))
                    || borrowed.contains(&(base.clone(), structure.clone(), i))
                {
                    continue;
                }
                let used = self.used.get(&structure).is_some_and(|s| s.contains(field));
                if self.field_notes(&structure, field).contains("fixed")
                    || used && (!given.contains_key(&base) || preserved.contains(field))
                {
                    let kind = self.member(&structure, i)?;
                    if kind == "ptr" || rx!(r"^i\d+$").is_match(kind) {
                        let mut address = self.emit(format!(
                            "getelementptr %{structure}, ptr {base}, i32 0, i32 {i}"
                        ));
                        // Saving a field cannot make an optional parameter
                        // non-null on a path that never dereferences it.
                        if (self.names.contains_key(base.as_str())
                            || self.reached.contains_key(&base))
                            && !self.accessed.contains(&base)
                        {
                            ensure!(
                                kind == "ptr" || kind[1..].parse::<u32>()? <= 64,
                                "field too wide to save"
                            );
                            let null = self.emit(format!("icmp eq ptr {base}, null"));
                            address = self
                                .emit(format!("select i1 {null}, ptr @rws.absent, ptr {address}"));
                        }
                        let before = self.emit(format!("load {kind}, ptr {address}"));
                        saved.push(format!("  store {kind} {before}, ptr {address}"));
                    }
                }
            }
        }
        // Storing back what the call cannot have changed changes nothing.
        // Clang cannot tell that of a field that the call was lent and has
        // set, where it cannot tell the two structs apart: say so.
        if !saved.is_empty() {
            lent.sort();
            lent.dedup();
            for (kind, ptr) in lent {
                self.count += 3;
                let [set, now, same] = [2, 1, 0].map(|i| format!("%rws.v.{}", self.count - i));
                saved.insert(0, format!("  {set} = load {kind}, ptr {ptr}"));
                saved.push(format!("  {now} = load {kind}, ptr {ptr}"));
                saved.push(format!("  {same} = icmp eq {kind} {now}, {set}"));
                saved.push(format!("  call void @llvm.assume(i1 {same})"));
            }
        }
        Ok(saved)
    }
}
