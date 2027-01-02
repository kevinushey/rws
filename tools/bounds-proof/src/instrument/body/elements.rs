//! Unsigned element bounds travel with typed array addresses, independently
//! of the number of bytes available through those addresses.
use super::*;
use notes::Lookup;

#[derive(Clone, PartialEq)]
pub(super) struct Array {
    pub(super) kind: String,
    pub(super) limit: Limit,
}

#[derive(Clone, PartialEq)]
pub(super) enum Limit {
    // A local note can be reached conditionally or repeatedly.
    Slot(String),
    Value(String),
    // The base may have changed since the address was taken.
    Ids {
        address: String,
        span: String,
    },
    // What a pointer field held when 'pointer' was read from it, with a
    // bound that names other fields. The bound may have grown since, and
    // the field may hold another array by now: see held.rs.
    Held {
        base: String,
        structure: String,
        field: String,
        pointer: String,
    },
    // The address might point into several arrays. No read assumption,
    // and any write through it needs a separate proof.
    Mixed,
}

pub(super) fn integer(kind: &str) -> Option<&str> {
    rx!(r"^(?:\[\d+ x )*(i(?:8|16|32|64))\]*$")
        .captures(kind)?
        .get(1)
        .map(|m| m.as_str())
}

fn below(notes: &Notes) -> impl Iterator<Item = (&str, &str)> {
    notes
        .iter()
        .filter_map(|s| s.strip_prefix("below:")?.split_once('='))
}

pub(super) fn element_type(width: u64) -> Result<String> {
    ensure!(
        matches!(width, 1 | 2 | 4 | 8),
        "unsupported integer element width"
    );
    Ok(format!("i{}", width * 8))
}

impl Body<'_> {
    pub(super) fn local_array(&self, r: &str) -> Option<&str> {
        let (op, rest) = self.def(r);
        match op {
            "load" => self.variable(r),
            "getelementptr" => {
                let (_, base, steps) = pointers::address(rest).ok()?;
                if steps.split(", ").skip(1).any(|s| last(s) != "0") {
                    return None;
                }
                // The decay of a local array, not a pointer into another object.
                self.defs
                    .get_key_value(base)
                    .filter(|(_, (op, ty))| *op == "alloca" && ty.starts_with('['))
                    .map(|(&name, _)| name)
            }
            _ => None,
        }
    }

    pub(super) fn local_elements(&mut self, r: &str, width: u64) -> Result<()> {
        let var = self
            .local_array(r)
            .context("expected a local array or pointer in RWS_EACH_BELOW()")?;
        let ty = self.def(var).1.split(',').next().unwrap();
        let kind = if ty.starts_with('[') {
            integer(ty).context("expected an integer array")?.to_owned()
        } else {
            element_type(width)?
        };
        self.each.insert(var.to_owned(), kind);
        Ok(())
    }

    pub(super) fn begin_elements(&mut self) -> Result<()> {
        for (var, kind) in &self.each {
            let slot = beside(var, "each");
            if self.def(var).1.starts_with('[') {
                self.elements.insert(
                    var.clone(),
                    Array {
                        kind: kind.clone(),
                        limit: Limit::Slot(slot.clone()),
                    },
                );
            } else {
                ensure!(
                    self.kept(var) && self.stored.get(var).is_some_and(|v| v.len() == 1),
                    "RWS_EACH_BELOW() is for a local array or a pointer set once"
                );
            }
            self.out.push(format!("  {slot} = alloca i64"));
            self.out.push(format!("  store i64 0, ptr {slot}"));
        }
        for (param, text) in below(self.notes(self.name)) {
            let (&r, (_, ty)) = self
                .names
                .iter()
                .find(|(_, p)| p.0 == param)
                .with_context(|| format!("unknown parameter {param}"))?;
            let kind = element_type(ty.bytes.context("expected an integer pointer")?)?;
            let limit = Limit::Value(self.expression(text, Lookup::Parameters, false)?);
            ensure!(
                self.elements
                    .insert(r.into(), Array { kind, limit })
                    .is_none(),
                "duplicate element bound on {param}"
            );
        }
        Ok(())
    }

    fn id_span(&mut self, text: &str) -> Result<String> {
        let span = self.expression(text, Lookup::Constant, false)?;
        ensure!(
            span.parse::<u32>().is_ok_and(|n| n > 0),
            "expected a positive constant ID span"
        );
        Ok(span)
    }

    // A lower base would tighten the bound on every existing ID.
    // Permit it only immediately after clearing this entire array.
    pub(super) fn change_base(
        &mut self,
        object: &str,
        structure: &str,
        array: &str,
        text: &str,
        value: &str,
    ) -> Result<()> {
        let (base, span) = text.split_once('=').context("missing ID span")?;
        self.id_span(span)?;
        let index = self
            .module
            .info
            .fields(structure)
            .iter()
            .position(|p| p.0 == array)
            .unwrap();
        let kind = self.member(structure, index)?;
        let size = rx!(r"^\[([1-9]\d*) x i32\]$")
            .captures(kind)
            .context("expected an inline array of uint32_t IDs")?;
        let bytes = size[1]
            .parse::<u64>()?
            .checked_mul(4)
            .context("oversize array")?;
        let old = self.read_field(object, structure, base)?;
        let new = self.wide("i32", value, false);
        let mut ok = self.emit(format!("icmp uge i64 {new}, {old}"));
        for line in self.lines[..self.index].iter().rev() {
            let Some((_, op, rest)) = parts(line) else {
                break;
            };
            match op {
                "load" | "getelementptr" => continue,
                "call" if rest.contains("@llvm.ptr.annotation.") => continue,
                "call" => {
                    if let Some(m) = rx!(
                        r"^void @llvm\.memset\.p0\.i64\(ptr [^%@,()]*(%[-\w.]+), i8 0, i64 (\d+),"
                    )
                    .captures(rest)
                    {
                        if m[2].parse::<u64>()? == bytes {
                            let addr = self.emit(format!(
                                "getelementptr %{structure}, ptr {object}, i32 0, i32 {index}"
                            ));
                            let cleared = self.emit(format!("icmp eq ptr {addr}, {}", &m[1]));
                            ok = self.emit(format!("select i1 {cleared}, i1 true, i1 {ok}"));
                        }
                    }
                }
                _ => (),
            }
            break;
        }
        self.claim(
            &ok,
            &format!("lowers {base} past an ID in {array}, and so reaches"),
        );
        Ok(())
    }

    pub(super) fn field_elements(&mut self, r: &str, kind: &str) -> Result<()> {
        let Some((object, structure, index)) = self.field_of(r) else {
            return Ok(());
        };
        let Some(&(field, _)) = self.module.info.fields(&structure).get(index) else {
            return Ok(());
        };
        for note in self.field_notes(&structure, field) {
            if let Some(text) = note.strip_prefix("ids:") {
                let (base, text) = text.split_once('=').context("missing ID span")?;
                let span = self.id_span(text)?;
                let i = self
                    .module
                    .info
                    .fields(&structure)
                    .iter()
                    .position(|p| p.0 == base && p.1.unsigned)
                    .context("expected an unsigned ID base")?;
                ensure!(
                    self.member(&structure, i)? == "i32"
                        && rx!(r"^\[[1-9]\d* x i32\]$").is_match(kind),
                    "expected a uint32_t base and inline array of uint32_t IDs"
                );
                let address = self.emit(format!(
                    "getelementptr %{structure}, ptr {object}, i32 0, i32 {i}"
                ));
                let limit = Limit::Ids { address, span };
                ensure!(
                    self.elements
                        .insert(
                            r.into(),
                            Array {
                                kind: "i32".into(),
                                limit
                            }
                        )
                        .is_none(),
                    "duplicate element bound on {field}"
                );
            }
            if let Some(text) = note.strip_prefix("elements:") {
                let kind = integer(kind)
                    .context("expected an inline integer array")?
                    .into();
                let bound = self.expression(text, Lookup::Constant, false)?;
                ensure!(
                    bound.parse::<u64>().is_ok_and(|n| n > 0),
                    "expected a positive constant element bound on {field}"
                );
                let limit = Limit::Value(bound);
                ensure!(
                    self.elements
                        .insert(r.into(), Array { kind, limit })
                        .is_none(),
                    "duplicate element bound on {field}"
                );
            }
        }
        Ok(())
    }

    pub(super) fn load_elements(&mut self, slot: &str, r: &str) {
        if let Some(kind) = self.each.get(slot) {
            self.elements.insert(
                r.into(),
                Array {
                    kind: kind.clone(),
                    limit: Limit::Slot(beside(slot, "each")),
                },
            );
        } else if !self.elements.is_empty() && self.kept(slot) {
            if let Some([v]) = self.stored.get(slot).map(Vec::as_slice) {
                if let Some(array) = self.elements.get(v).cloned() {
                    self.elements.insert(r.into(), array);
                }
            }
        }
    }

    // The bound, and whether it says nothing here: a local note that has
    // not been come to, or a field that holds another array by now.
    pub(super) fn limit(&mut self, address: &str, kind: &str) -> Option<(String, Option<String>)> {
        let array = self.elements.get(address)?;
        if array.kind != kind {
            return None;
        }
        Some(match array.limit.clone() {
            Limit::Slot(slot) => {
                let most = self.emit(format!("load i64, ptr {slot}"));
                let unset = self.emit(format!("icmp eq i64 {most}, 0"));
                (most, Some(unset))
            }
            Limit::Value(value) => (value, None),
            Limit::Ids { address, span } => {
                let base = self.emit(format!("load i32, ptr {address}"));
                let n = self.wide("i32", &base, false);
                (self.plus(n, span), None)
            }
            Limit::Held {
                base,
                structure,
                field,
                pointer,
            } => {
                let most = self.held_bound(&base, &structure, &field, None).ok()?;
                let moved = self
                    .held_elsewhere(&base, &structure, &field, &pointer)
                    .ok()?;
                (most, Some(moved))
            }
            Limit::Mixed => return None,
        })
    }

    pub(super) fn read_element(&mut self, address: &str, kind: &str, value: &str) {
        if let Some((most, unknown)) = self.limit(address, kind) {
            let n = self.wide(kind, value, false);
            let under = self.emit(format!("icmp ult i64 {n}, {most}"));
            let ok = match unknown {
                Some(unknown) => self.emit(format!("select i1 {unknown}, i1 true, i1 {under}")),
                None => under,
            };
            self.assume(ok);
        }
    }

    pub(super) fn write_element(&mut self, address: &str, kind: &str, value: &str) {
        if self
            .elements
            .get(address)
            .is_some_and(|a| a.limit == Limit::Mixed)
        {
            self.escape();
        } else if let Some((most, _)) = self.limit(address, kind) {
            let n = self.wide(kind, value, false);
            let under = self.emit(format!("icmp ult i64 {n}, {most}"));
            self.claim(
                &under,
                "sets an element to more than the note on each says, and so reaches",
            );
        }
    }

    pub(super) fn escape(&mut self) {
        self.claim(
            "false",
            "uses what has a note on each element other than by element, and so reaches",
        );
    }

    // Preserve the element width through array decay and subscripting. Only
    // allow a pointer spill if every reload will have the same bound.
    pub(super) fn check_each(&mut self, result: &str, op: &str, rest: &str) -> Result<()> {
        if op == "icmp" || op == "call" && !rest.contains(" asm ") {
            return Ok(());
        }
        for r in rx!(r"%[-\w.]+").find_iter(rest).map(|m| m.as_str()) {
            let Some(array) = self.elements.get(r).cloned() else {
                continue;
            };
            match op {
                "phi" if rest.starts_with("ptr ") => {
                    // A branch cannot be inserted in a block's phi list.
                    // Keep only bounds that dominate the join.
                    let mut merged = array;
                    if matches!(merged.limit, Limit::Ids { .. } | Limit::Held { .. })
                        || matches!(&merged.limit, Limit::Value(v) if v.starts_with('%'))
                        || rx!(r"\[ (.+?), %")
                            .captures_iter(rest)
                            .any(|c| &c[1] != "null" && self.elements.get(&c[1]) != Some(&merged))
                    {
                        merged.limit = Limit::Mixed;
                    }
                    self.elements.insert(result.into(), merged);
                    break;
                }
                "getelementptr" => {
                    let (kind, base, _) = pointers::address(rest)?;
                    if base == r && integer(kind) == Some(&array.kind) {
                        self.elements.insert(result.into(), array);
                        continue;
                    }
                }
                "load" if rest.starts_with(&format!("{}, ptr {r},", array.kind)) => continue,
                "store" => {
                    let (kind, value, to) = pointers::store_parts(rest)?;
                    if kind == array.kind && to == r {
                        continue;
                    }
                    if kind == "ptr"
                        && value == r
                        && self.kept(to)
                        && self.def(to).0 == "alloca"
                        && !self.each.contains_key(to)
                        && self.stored.get(to).is_some_and(|v| v.len() == 1)
                    {
                        continue;
                    }
                    // What a field with a bound of its own is set to is
                    // looked at where the field is set.
                    if kind == "ptr" && value == r && self.holds(to) {
                        continue;
                    }
                }
                _ => (),
            }
            self.escape();
        }
        Ok(())
    }

    pub(super) fn check_container(&mut self, address: &str) {
        let dest = self.same(address);
        let noted = |structure: &str| {
            self.module.info.fields(structure).iter().any(|(field, _)| {
                self.field_notes(structure, field)
                    .iter()
                    .any(|n| n.starts_with("elements:") || n.starts_with("ids:"))
            })
        };
        if self
            .here
            .iter()
            .any(|(r, structure)| *r == dest && noted(structure))
            || self.typed.get(&dest).is_some_and(|s| noted(s))
        {
            self.escape();
        }
    }

    pub(super) fn pass_elements(
        &mut self,
        name: &str,
        args: &[&str],
        pointers: &[(usize, &str)],
    ) -> Result<()> {
        // A whole-object copy can bypass every field address, even in
        // a function which never subscripts the array itself.
        if name.starts_with("llvm.mem")
            && !pointers.is_empty()
            && !(name.starts_with("llvm.memset.") && last(args[1]) == "0")
        {
            self.check_container(pointers[0].1);
            if let Some(&(_, from)) = pointers.get(1) {
                self.copied_out(from);
            }
        } else if name.starts_with("llvm.memset.") {
            self.zeroed(pointers[0].1, last(args[2]));
        }
        let notes = self.notes(name);
        if self.elements.is_empty() && below(notes).next().is_none() {
            return Ok(());
        }
        if name == "rws_each_below"
            || name.starts_with("llvm.lifetime.")
            || name.starts_with("llvm.ptr.annotation.")
        {
            return Ok(());
        }
        let mut checked = Set::default();
        for (param, text) in below(notes) {
            let sig = self
                .signature(name)
                .context("missing signature for element bound")?;
            let (pos, i) = calls::position(sig, param, args.len())?;
            let ty = &sig.params[pos].1;
            let kind = element_type(ty.bytes.context("expected an integer pointer")?)?;
            let ptr = calls::argument_value(args[i]);
            checked.insert(i);
            if ptr == "null" {
                continue;
            }
            let ok = if let Some((actual, unknown)) = self.limit(ptr, &kind) {
                let expected = self.expression(text, Lookup::Call(sig, args), false)?;
                // A writer can both rely on the bound and write up to it.
                let cmp = if ty.constant { "ule" } else { "eq" };
                let fits = self.emit(format!("icmp {cmp} i64 {actual}, {expected}"));
                self.lend(name, ptr, &actual);
                match unknown {
                    Some(unknown) => self.emit(format!("select i1 {unknown}, i1 false, i1 {fits}")),
                    None => fits,
                }
            } else {
                "false".into()
            };
            self.claim(
                &ok,
                &format!("gives {name}() an unproved element bound for '{param}', and so reaches"),
            );
        }
        let copies = name.starts_with("llvm.memcpy.") || name.starts_with("llvm.memmove.");
        if copies && pointers.len() == 2 && self.elements.contains_key(pointers[0].1) {
            return self.copy_elements(pointers[0].1, pointers[1].1, last(args[2]));
        }
        for &(i, ptr) in pointers {
            if checked.contains(&i) || !self.elements.contains_key(ptr) {
                continue;
            }
            // Zeroing any of the bytes of an unsigned element cannot
            // increase it. This also covers zero initialization of a local
            // array before its first note.
            if name.starts_with("llvm.memset.")
                && i == 0
                && last(args[1]) == "0"
                && !matches!(self.elements[ptr].limit, Limit::Mixed)
            {
                let bound = match self.elements[ptr].limit.clone() {
                    Limit::Value(bound) => Some(bound),
                    Limit::Held {
                        base,
                        structure,
                        field,
                        ..
                    } => Some(self.held_bound(&base, &structure, &field, None)?),
                    _ => None,
                };
                if let Some(bound) = bound {
                    let ok = self.emit(format!("icmp ne i64 {bound}, 0"));
                    self.claim(
                        &ok,
                        "clears an array with a zero element bound, and so reaches",
                    );
                }
                continue;
            }
            // Reading the bytes of the elements changes none of them, and
            // free() is done with them. What realloc() returns is looked at
            // where it is put in a field.
            if copies && i == 1 || matches!(name, "free" | "realloc") && i == 0 {
                continue;
            }
            // As for the other field notes, a const input is read only.
            // Do not lose the bound via a returned pointer.
            if self.signature(name).is_some_and(|sig| {
                sig.result.bytes.is_none()
                    && sig.params.len() == args.len()
                    && sig.params.get(i).is_some_and(|p| p.1.constant)
            }) {
                continue;
            }
            self.escape();
        }
        Ok(())
    }

    // A copy of whole elements from an array with a bound that is no
    // more than the bound here. Part of an element over part of another
    // could make a number that neither was.
    fn copy_elements(&mut self, to: &str, from: &str, size: &str) -> Result<()> {
        let kind = self.elements[to].kind.clone();
        let width = u64::from(kind[1..].parse::<u32>()? / 8);
        let (Some((most, _)), Some((given, unknown))) =
            (self.limit(to, &kind), self.limit(from, &kind))
        else {
            self.escape();
            return Ok(());
        };
        let mut ok = self.emit(format!("icmp ule i64 {given}, {most}"));
        if let Some(unknown) = unknown {
            ok = self.emit(format!("select i1 {unknown}, i1 false, i1 {ok}"));
        }
        if width > 1 {
            let part = self.emit(format!("urem i64 {size}, {width}"));
            let whole = self.emit(format!("icmp eq i64 {part}, 0"));
            ok = self.emit(format!("and i1 {ok}, {whole}"));
        }
        self.claim(
            &ok,
            "copies over elements what the note on each may not hold for, and so reaches",
        );
        Ok(())
    }
}
