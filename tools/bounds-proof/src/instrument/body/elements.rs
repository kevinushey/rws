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
    // The source is checked from left to right. Only a callee with a
    // proven prefix can use this on a read.
    Range {
        pointer: String,
        base: u64,
        count: String,
        checking: bool,
    },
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

fn ranges<'a>(
    notes: &'a Notes,
    prefix: &'a str,
) -> impl Iterator<Item = (&'a str, &'a str, &'a str)> {
    notes.iter().filter_map(move |s| {
        let (param, text) = s.strip_prefix(prefix)?.split_once('=')?;
        let (base, n) = text.split_once(':')?;
        Some((param, base, n))
    })
}

fn length<'a>(notes: &'a Notes, param: &str) -> Result<&'a str> {
    let mut sizes = notes::takes(notes).filter(|(p, _)| *p == param);
    let (_, size) = sizes.next().context("a checked range needs RWS_TAKES")?;
    ensure!(sizes.next().is_none(), "two lengths for a checked range");
    Ok(size)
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
        let notes = self.notes(self.name);
        for checking in [true, false] {
            let prefix = if checking { "checking:" } else { "range:" };
            for (param, first, n) in ranges(notes, prefix) {
                let (&r, (_, ty)) = self
                    .names
                    .iter()
                    .find(|(_, p)| p.0 == param)
                    .with_context(|| format!("unknown parameter {param}"))?;
                ensure!(ty.constant, "a checked range must be read-only");
                let kind = element_type(ty.bytes.context("expected an integer pointer")?)?;
                length(notes, param)?;
                ensure!(
                    rx!(r"^\w+$").is_match(n),
                    "expected an element count or a constant"
                );
                let count = self.expression(n, Lookup::Parameters, false)?;
                let base = first.parse::<u64>()?;
                ensure!(base <= 1, "expected a zero or one-based range");
                let limit = Limit::Range {
                    pointer: r.into(),
                    base,
                    count,
                    checking,
                };
                ensure!(
                    self.elements
                        .insert(r.into(), Array { kind, limit })
                        .is_none(),
                    "duplicate element bound on {param}"
                );
                if checking {
                    let through = beside(r, "through");
                    let valid = beside(r, "valid");
                    self.out.push(format!("  {through} = alloca i64"));
                    self.out.push(format!("  store i64 0, ptr {through}"));
                    self.out.push(format!("  {valid} = alloca i1"));
                    self.out.push(format!("  store i1 true, ptr {valid}"));
                }
            }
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

    fn in_range(&mut self, kind: &str, raw: &str, base: u64, count: &str) -> String {
        let relative = self.emit(format!("sub {kind} {raw}, {base}"));
        let index = self.wide(kind, &relative, false);
        let fits = self.emit(format!("icmp ult i64 {index}, {count}"));
        if base == 0 {
            return fits;
        }
        // The subtraction is in element width. A wider count might
        // include the wrapped result of subtracting one from zero.
        let nonzero = self.emit(format!("icmp ne {kind} {raw}, 0"));
        self.emit(format!("and i1 {nonzero}, {fits}"))
    }

    // The running flag may defer rejecting a whole block until its end.
    // It cannot become true again if any earlier element failed.
    pub(super) fn checked_at(&mut self, p: &str, i: &str, valid: &str) -> Result<()> {
        let pointer = self.same(p);
        let Some(Array {
            kind,
            limit:
                Limit::Range {
                    base,
                    count,
                    checking: true,
                    pointer: source,
                },
        }) = self.elements.get(&pointer).cloned()
        else {
            bail!("expected the array of RWS_CHECKS_RANGE");
        };
        ensure!(
            pointer == source,
            "expected an unshifted array in RWS_CHECKED_AT"
        );
        let through = beside(&pointer, "through");
        let flag = beside(&pointer, "valid");
        let before = self.emit(format!("load i64, ptr {through}"));
        let follows = self.emit(format!("icmp eq i64 {before}, {i}"));
        self.claim(
            &follows,
            "skips an element while checking a range, and so reaches",
        );
        let next = self.emit(format!("add i64 {i}, 1"));
        let width = u64::from(kind[1..].parse::<u32>()? / 8);
        let [offset, extent] = self.bounds(&pointer);
        ensure!(offset == "0", "expected a range starting at offset zero");
        let slots = self.emit(format!("udiv i64 {extent}, {width}"));
        let inside = self.emit(format!("icmp ult i64 {i}, {slots}"));
        let present = self.emit(format!("icmp ne ptr {pointer}, null"));
        let readable = self.emit(format!("and i1 {inside}, {present}"));
        self.claim(&inside, "checks elements of");
        // The instrumentation itself reads the element. Guard that load
        // even in passes where the preceding claim is left out.
        let addr = self.emit(format!("getelementptr {kind}, ptr {pointer}, i64 {i}"));
        let safe = self.emit(format!("select i1 {readable}, ptr {addr}, ptr @rws.absent"));
        let value = self.emit(format!("load {kind}, ptr {safe}, align 1"));
        let here = if base == 1 && kind != "i64" {
            // Match the validator's single unsigned comparison even when
            // its count is passed in a wider type. Saturating at the
            // largest element value keeps zero out of the accepted set.
            let max = (1u64 << (width * 8)) - 1;
            let fits = self.emit(format!("icmp ule i64 {count}, {max}"));
            let narrow = self.emit(format!("trunc i64 {count} to {kind}"));
            let top = self.emit(format!("select i1 {fits}, {kind} {narrow}, {kind} -1"));
            let index = self.emit(format!("sub {kind} {value}, 1"));
            self.emit(format!("icmp ult {kind} {index}, {top}"))
        } else {
            self.in_range(&kind, &value, base, &count)
        };
        let here = self.emit(format!("select i1 {present}, i1 {here}, i1 true"));
        let was = self.emit(format!("load i1, ptr {flag}"));
        let both = self.emit(format!("and i1 {was}, {here}"));
        let ok = self.emit(format!("select i1 {valid}, i1 {both}, i1 true"));
        self.claim(&ok, "accepts an element outside its range, and so reaches");
        self.out.push(format!("  store i64 {next}, ptr {through}"));
        self.out.push(format!("  store i1 {valid}, ptr {flag}"));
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
            Limit::Range { .. } | Limit::Mixed => return None,
        })
    }

    pub(super) fn read_element(&mut self, address: &str, kind: &str, value: &str) {
        if let Some(Array {
            kind: ty,
            limit:
                Limit::Range {
                    base,
                    count,
                    checking: false,
                    ..
                },
        }) = self.elements.get(address)
        {
            if ty == kind {
                let (base, count) = (*base, count.clone());
                let width = Self::bytes(kind);
                let [offset, extent] = self.bounds(address);
                let rem = self.emit(format!("urem i64 {offset}, {width}"));
                let aligned = self.emit(format!("icmp eq i64 {rem}, 0"));
                let inside = self.emit(format!("icmp ult i64 {offset}, {extent}"));
                let whole = self.emit(format!("and i1 {inside}, {aligned}"));
                let ok = self.in_range(kind, value, base, &count);
                let guarded = self.emit(format!("select i1 {whole}, i1 {ok}, i1 true"));
                self.assume(guarded);
            }
        } else if let Some((most, unknown)) = self.limit(address, kind) {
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
            .is_some_and(|a| matches!(a.limit, Limit::Mixed | Limit::Range { .. }))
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

    fn below_at_call(
        &mut self,
        name: &str,
        ptr: &str,
        kind: &str,
        text: &str,
        lookup: Lookup<'_>,
        constant: bool,
    ) -> Result<String> {
        let Some((actual, unknown)) = self.limit(ptr, kind) else {
            return Ok("false".into());
        };
        let expected = self.expression(text, lookup, false)?;
        // A writer can both rely on the bound and write up to it.
        let cmp = if constant { "ule" } else { "eq" };
        let fits = self.emit(format!("icmp {cmp} i64 {actual}, {expected}"));
        self.lend(name, ptr, &actual);
        Ok(match unknown {
            Some(unknown) => self.emit(format!("select i1 {unknown}, i1 false, i1 {fits}")),
            None => fits,
        })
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
        if self.elements.is_empty()
            && below(notes).next().is_none()
            && ranges(notes, "range:").next().is_none()
        {
            return Ok(());
        }
        if name == "rws_checked_at"
            || name == "rws_each_below"
            || name.starts_with("llvm.lifetime.")
            || name.starts_with("llvm.ptr.annotation.")
        {
            return Ok(());
        }
        let mut checked = Set::default();
        for (param, first, n) in ranges(notes, "range:") {
            let sig = self
                .signature(name)
                .context("missing signature for checked range")?;
            let (pos, i) = calls::position(sig, param, args.len())?;
            let ty = &sig.params[pos].1;
            let ptr = calls::argument_value(args[i]);
            let kind = element_type(ty.bytes.context("expected an integer pointer")?)?;
            let length = length(notes, param)?;
            let lookup = Lookup::Call(sig, args);
            let first = first.parse::<u64>()?;
            let mut ok = "false".to_owned();
            if let Some(Array {
                kind: actual,
                limit:
                    Limit::Range {
                        pointer,
                        base,
                        count,
                        checking,
                    },
            }) = self.elements.get(ptr).cloned()
            {
                if actual == kind && ty.constant && self.same(ptr) == pointer && base == first {
                    let (checked, valid) = if checking {
                        let through = beside(&pointer, "through");
                        let flag = beside(&pointer, "valid");
                        let checked = self.emit(format!("load i64, ptr {through}"));
                        let valid = self.emit(format!("load i1, ptr {flag}"));
                        (checked, valid)
                    } else {
                        // Forward only the prefix received by this helper.
                        let [offset, extent] = self.bounds(&pointer);
                        ensure!(offset == "0", "expected a range starting at offset zero");
                        let width = Self::bytes(&kind);
                        let checked = self.emit(format!("udiv i64 {extent}, {width}"));
                        (checked, "true".into())
                    };
                    let need = self.checked_size(length, lookup)?;
                    let enough = self.emit(format!("icmp uge i64 {checked}, {need}"));
                    let expected = self.expression(n, lookup, false)?;
                    let fits = self.emit(format!("icmp ule i64 {count}, {expected}"));
                    let both = self.emit(format!("and i1 {enough}, {fits}"));
                    ok = self.emit(format!("and i1 {valid}, {both}"));
                }
            } else if first == 0 && ty.constant {
                // A bound on every element also holds for a prefix. The
                // ordinary length check covers the bytes of the prefix.
                ok = self.below_at_call(name, ptr, &kind, n, lookup, true)?;
            }
            self.claim(
                &ok,
                &format!("gives {name}() an unchecked range for '{param}', and so reaches"),
            );
            checked.insert(i);
        }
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
            let lookup = Lookup::Call(sig, args);
            let ok = self.below_at_call(name, ptr, &kind, text, lookup, ty.constant)?;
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
            if matches!(self.elements[ptr].limit, Limit::Range { .. }) {
                self.escape();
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
