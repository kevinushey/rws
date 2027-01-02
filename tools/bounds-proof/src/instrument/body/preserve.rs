//! Prove a field untouched before optimization flattens member addresses
//! into byte offsets. If the field is addressed, or the object escapes,
//! leave the ordinary entry/return comparison to Clang and the prover.
use super::*;

// The last step describes the register being followed. Storing a
// pointer in a local pushes a slot, loading it pops that slot. A
// pointer saved in a local struct goes through one extra member.
#[derive(Clone, Copy, Eq, PartialEq, Hash)]
enum Step<'a> {
    Member(&'a str, Option<usize>),
    Slot,
    Other(&'a str, usize),
}

// Only the two constant indices of a direct member access. A cast to a
// different struct, or pointer arithmetic on the object, needs more proof.
fn member(expr: &str) -> Option<(&str, &str, usize)> {
    let (_, [ty, base, index]) = rx!(
        r"^getelementptr inbounds (?:nuw )?%(struct\.[-\w.]+), ptr (%[-\w.]+), i32 0, i32 (\d+)$"
    )
    .captures(expr)?
    .extract();
    Some((ty, base, index.parse().ok()?))
}

// A source address can feed a load or a copy, including after an
// array subscript. Neither changes the object being followed.
fn read_only(v: &str, expr: &str) -> bool {
    if expr.starts_with("load ") {
        return expr.contains(&format!(", ptr {v},"));
    }
    if expr.starts_with("call void @llvm.memcpy.") {
        let Ok((_, begin, end)) = function(expr) else {
            return false;
        };
        let mut args = crate::ir::split_arguments(&expr[begin..end]).map(last);
        return args.next() != Some(v) && args.next() == Some(v);
    }
    false
}

impl Body<'_> {
    // An indirect store or copy can obscure the size on one path to a
    // join. Keep a parameter's size_t fields in SSA when all uses in
    // this function and its helpers leave those dimensions unchanged.
    pub(super) fn entry_lengths(&mut self) -> Result<()> {
        for arg in 0..self.params.len() {
            let param = self.params[arg];
            if !param.starts_with("ptr ") || param.contains("sret(") {
                continue;
            }
            let reg = last(param);
            let Some((_, ty)) = self.names.get(reg) else {
                continue;
            };
            let structure = ty.structure.clone();
            let Some(dimensions) = self.dimensions.get(&structure).cloned() else {
                continue;
            };
            if ty.constant || self.steady.contains_key(reg) || !ty.composite {
                continue;
            }
            let Some(writes) = self.writes(self.name, arg, &structure).cloned() else {
                continue;
            };
            let fields = self.module.info.fields(&structure);
            for (i, &(name, _)) in fields.iter().enumerate() {
                if writes.contains(&i)
                    || !dimensions.contains(name)
                    || !self.used[&structure].contains(name)
                    || self.member(&structure, i)? != "i64"
                {
                    continue;
                }
                // Optional parameters need not be dereferenced on every path.
                let field = self.emit(format!(
                    "getelementptr %{structure}, ptr {reg}, i32 0, i32 {i}"
                ));
                let null = self.emit(format!("icmp eq ptr {reg}, null"));
                let at = self.emit(format!("select i1 {null}, ptr @rws.absent, ptr {field}"));
                let value = self.emit(format!("load i64, ptr {at}"));
                self.lengths
                    .insert((reg.into(), structure.clone(), i), value);
            }
        }
        Ok(())
    }

    pub(super) fn untouched(&self, text: &str) -> bool {
        self.trace_field(text).is_some()
    }

    fn within_member(&self, kind: &str, v: &str, expr: &str) -> Option<()> {
        if expr.starts_with(&format!("load {kind}, ptr {v},")) {
            return Some(());
        }
        if let Some(store) = expr.strip_prefix("store ") {
            let (target, _, addr) = pointers::store_parts(store).ok()?;
            return (target == kind && addr == v).then_some(());
        }
        let ty = kind.strip_prefix('%')?;
        if let Some((structure, base, _)) = member(expr) {
            return (structure == ty && base == v).then_some(());
        }
        if !expr.starts_with("call ") {
            return None;
        }
        let (name, begin, end) = function(expr).ok()?;
        let args: Vec<_> = crate::ir::split_arguments(&expr[begin..end]).collect();
        let sig = self.signature(name)?;
        let mut passed = false;
        for (i, arg) in args.iter().enumerate().filter(|(_, a)| last(a) == v) {
            let j = (i + sig.params.len()).checked_sub(args.len())?;
            if !arg.starts_with("ptr ") || sig.params.get(j)?.1.structure != ty {
                return None;
            }
            passed = true;
        }
        passed.then_some(())
    }

    fn trace_field(&self, text: &str) -> Option<()> {
        let (param, field) = text.split_once('.')?;
        let (&reg, (_, ty)) = self.names.iter().find(|(_, p)| p.0 == param)?;
        let arg = self.params.iter().position(|p| last(p) == reg)?;
        let index = self
            .module
            .info
            .fields(&ty.structure)
            .iter()
            .position(|p| p.0 == field)?;
        let writes = self.trace_writes(self.name, arg, &ty.structure, Some(field))?;
        (!writes.contains(&index)).then_some(())
    }

    // Trace a visible callee once per struct argument, not once per field
    // at each call. An escape or unrecognized use leaves every field open.
    pub(super) fn writes(
        &mut self,
        name: &str,
        arg: usize,
        structure: &str,
    ) -> Option<&Set<usize>> {
        if !self.module.definitions.contains_key(name) {
            return None;
        }
        let key = (name.to_owned(), arg, structure.to_owned());
        if !self.output.writes.contains_key(&key) {
            let result = self.trace_writes(name, arg, structure, None);
            self.output.writes.insert(key.clone(), result);
        }
        self.output.writes[&key].as_ref()
    }

    fn trace_writes(
        &self,
        name: &str,
        arg: usize,
        structure: &str,
        field: Option<&str>,
    ) -> Option<Set<usize>> {
        use Step::*;
        let mut writes = Set::default();
        let mut calls = vec![(name, arg, vec![Member(structure, None)])];
        let mut checked = Set::default();
        while let Some((name, arg, path)) = calls.pop() {
            if !checked.insert((name, arg, path.clone())) {
                continue;
            }
            let start = *self.module.definitions.get(name)?;
            let lines = &self.module.lines[start..];
            let (_, begin, end) = function(lines[0]).ok()?;
            let reg = last(crate::ir::split_arguments(&lines[0][begin..end]).nth(arg)?);

            if !rx!(r"^%[-\w.]+$").is_match(reg) {
                return None;
            }
            let mut uses = Map::default();
            let mut defs = Map::default();
            for line in lines.iter().skip(1).take_while(|s| **s != "}") {
                let line = line.trim();
                if line.starts_with('#') || line.starts_with("call void @llvm.lifetime.") {
                    continue;
                }
                let line = line.split(", !dbg").next()?;
                let (r, expr) = line.split_once(" = ").unwrap_or(("", line));
                defs.insert(r, expr);
                for v in rx!(r"%[-\w.]+").find_iter(expr) {
                    uses.entry(v.as_str())
                        .or_insert_with(Vec::new)
                        .push((r, expr));
                }
            }

            // Follow all uses, including both sides of joins. A local
            // pointer slot or a member of a local helper struct can
            // carry the object on to another call.
            let mut todo = vec![(reg, path)];
            let mut seen = Set::default();
            while let Some((v, path)) = todo.pop() {
                if !seen.insert((v, path.clone())) {
                    continue;
                }
                let step = *path.last()?;
                for &(r, expr) in uses.get(v).into_iter().flatten() {
                    if expr.starts_with("icmp ") {
                        continue;
                    }
                    if step == Slot {
                        if expr.starts_with("store ptr ")
                            && expr.split(", ").nth(1)? == format!("ptr {v}")
                        {
                            continue;
                        }
                        if expr.strip_prefix("load ptr, ptr ")?.split(',').next()? == v {
                            todo.push((r, path[..path.len() - 1].to_vec()));
                            continue;
                        }
                        return None;
                    }
                    if expr.starts_with(&format!("store ptr {v}, ")) {
                        let (_, _, dst) =
                            pointers::store_parts(expr.strip_prefix("store ")?).ok()?;
                        if path.len() > 2 {
                            return None;
                        }
                        let dest = *defs.get(dst)?;
                        let mut next = path.clone();
                        if dest.starts_with("alloca ptr,") {
                            next.push(Slot);
                            todo.push((dst, next));
                        } else {
                            let (ty, obj, index) = member(dest)?;
                            if path.len() != 1
                                || !defs.get(obj)?.starts_with(&format!("alloca %{ty},"))
                            {
                                return None;
                            }
                            next.push(Member(ty, Some(index)));
                            todo.push((obj, next));
                        }
                        continue;
                    }
                    if let Other(kind, index) = step {
                        // Taking &p->first is not enough to prove that a
                        // byte copy or a cast stays within that member.
                        if expr.starts_with("call ptr @llvm.ptr.annotation.") {
                            todo.push((r, path.clone()));
                        } else if read_only(v, expr)
                            || expr.starts_with("getelementptr ")
                                && uses.get(r).is_some_and(|refs| {
                                    refs.iter().all(|(_, use_)| read_only(r, use_))
                                })
                        {
                            continue;
                        } else {
                            self.within_member(kind, v, expr)?;
                            writes.insert(index);
                        }
                        continue;
                    }
                    if let Some((structure, base, i)) = member(expr) {
                        let Member(expected, target) = step else {
                            return None;
                        };
                        if base != v || structure != expected {
                            return None;
                        }
                        if Some(i) == target {
                            let mut next = path.clone();
                            *next.last_mut()? = Slot;
                            todo.push((r, next));
                        } else if path.len() == 1 {
                            let (_, other) = self.module.info.fields(structure).get(i)?;
                            if other.composite && other.structure == structure {
                                return None;
                            }
                            let kind = self.member(structure, i).ok()?;
                            todo.push((r, vec![Other(kind, i)]));
                        }
                        continue;
                    }
                    // Clang may zero the local holder or its tail padding.
                    // Neither writes through the pointer held there.
                    if path.len() == 2 {
                        let zeroes = |s: &str, ptr: &str| {
                            s.starts_with("call void @llvm.memset.")
                                && s.contains(&format!(" {ptr}, i8 0,"))
                        };
                        if zeroes(expr, v)
                            || expr.starts_with(&format!("getelementptr i8, ptr {v}, "))
                                && uses.get(r)?.iter().all(|(_, s)| zeroes(s, r))
                        {
                            continue;
                        }
                    }
                    if !expr.starts_with("call ") {
                        return None;
                    }
                    let (callee, begin, end) = function(expr).ok()?;
                    let args: Vec<_> = crate::ir::split_arguments(&expr[begin..end]).collect();
                    let mut passed = false;
                    for (i, a) in args.iter().enumerate().filter(|(_, a)| last(a) == v) {
                        if !a.starts_with("ptr ") {
                            return None;
                        }
                        passed = true;
                        if self.module.definitions.contains_key(callee) {
                            calls.push((callee, i, path.clone()));
                        } else {
                            let sig = self.signature(callee)?;
                            if path.len() != 1 || sig.params.len() != args.len() {
                                return None;
                            }
                            let (p, actual) = &sig.params[i];
                            if actual.structure != structure
                                || !(actual.constant
                                    || field.is_some_and(|f| {
                                        self.notes(callee).contains(&format!("preserves:{p}.{f}"))
                                    }))
                            {
                                return None;
                            }
                        }
                    }
                    if !passed {
                        return None;
                    }
                }
            }
        }
        Some(writes)
    }
}
