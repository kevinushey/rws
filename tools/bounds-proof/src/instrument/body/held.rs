//! An element bound on an array that a pointer field holds. The bound is
//! a constant, or is made of other fields of the struct, and then holds as
//! those are now: it may only go up while the field holds an array, so that
//! what was set under a lower bound stays under it. What is put in the
//! field is new memory that nothing was put in, or an array that was filled
//! under a note of its own here.
use super::*;
use elements::{element_type, Array, Limit};
use notes::Lookup;

// Where the pointer that a field is set to comes from.
enum Origin {
    Null,
    // The call that made it, which nothing else here was given the result of.
    New(String),
    // A local array or pointer with a note on each element, by its register.
    Filled(String),
    Unknown,
}

fn names(text: &str) -> impl Iterator<Item = &str> {
    rx!(r"[A-Za-z_]\w*").find_iter(text).map(|m| m.as_str())
}

impl<'a> Body<'a> {
    fn held_text(&self, structure: &str, field: &str) -> Option<&'a str> {
        self.field_notes(structure, field)
            .iter()
            .find_map(|n| n.strip_prefix("elements:"))
    }

    fn held_field(&self, address: &str) -> Option<(String, String, &'a str, &'a Type)> {
        let (base, structure, index) = self.field_of(address)?;
        let (field, ty) = self.module.info.fields(&structure).get(index)?;
        let pointer = self.member(&structure, index).ok()? == "ptr";
        (pointer && self.held_text(&structure, field).is_some())
            .then_some((base, structure, *field, ty))
    }

    // Whether this is the address of a pointer field with a note on each
    // element of what it points to.
    pub(super) fn holds(&self, address: &str) -> bool {
        self.held_field(address).is_some()
    }

    // The fields that a bound names have to be numbers without a sign:
    // a store to one is compared as it is read.
    fn varies(&self, structure: &str, text: &str) -> Result<bool> {
        let listed = self.module.info.fields(structure);
        let mut any = false;
        for name in names(text) {
            if let Some(i) = listed.iter().position(|f| f.0 == name) {
                let kind = self.member(structure, i)?;
                ensure!(
                    rx!(r"^i(8|16|32|64)$").is_match(kind) && !listed[i].1.signed,
                    "an element bound names {name}, which is not an unsigned number"
                );
                any = true;
            }
        }
        Ok(any)
    }

    pub(super) fn held_elements(&mut self, address: &str, r: &str) -> Result<()> {
        let Some((base, structure, field, ty)) = self.held_field(address) else {
            return Ok(());
        };
        let text = self.held_text(&structure, field).unwrap();
        let kind = element_type(ty.bytes.context("expected a pointer to integers")?)?;
        let limit = if self.varies(&structure, text)? {
            Limit::Held {
                base,
                structure,
                field: field.into(),
                pointer: r.into(),
            }
        } else {
            let bound = self.expression(text, Lookup::Constant, false)?;
            ensure!(
                bound.parse::<u64>().is_ok_and(|n| n > 0),
                "expected a positive constant element bound on {field}"
            );
            Limit::Value(bound)
        };
        self.elements.insert(r.into(), Array { kind, limit });
        Ok(())
    }

    // The bound as the fields are now, or as they are once the store
    // that is being looked at has set 'change'.
    pub(super) fn held_bound(
        &mut self,
        base: &str,
        structure: &str,
        field: &str,
        change: Option<(&str, &str, &str)>,
    ) -> Result<String> {
        let text = self
            .held_text(structure, field)
            .context("missing element bound")?;
        let scope = match change {
            Some((name, kind, value)) => Lookup::Field {
                base,
                structure,
                field: name,
                change: Some((kind, value)),
            },
            None => Lookup::Field {
                base,
                structure,
                field,
                change: None,
            },
        };
        self.expression(text, scope, false)
    }

    // Whether the field holds another array than it did when 'pointer'
    // was read from it. The bound of now says nothing of that one.
    pub(super) fn held_elsewhere(
        &mut self,
        base: &str,
        structure: &str,
        field: &str,
        pointer: &str,
    ) -> Result<String> {
        let now = self.read_field(base, structure, field)?;
        let was = self.emit(format!("ptrtoint ptr {pointer} to i64"));
        Ok(self.emit(format!("icmp ne i64 {now}, {was}")))
    }

    // The address of a field is used to read and to set the field, and
    // for nothing else that could set it where nothing looks.
    fn direct(&mut self, r: &str, depth: u8) -> bool {
        self.uses(r).into_iter().all(|i| {
            let Some((result, op, rest)) = parts(self.lines[i]) else {
                return false;
            };
            let rest = clean(rest);
            match op {
                "load" => {
                    rest.contains(&format!(", ptr {r},")) || rest.ends_with(&format!(", ptr {r}"))
                }
                "store" => {
                    pointers::store_parts(&rest).is_ok_and(|(_, value, to)| to == r && value != r)
                }
                "call" if rest.contains("@llvm.ptr.annotation.") && depth > 0 => {
                    let result = result.to_owned();
                    self.direct(&result, depth - 1)
                }
                _ => false,
            }
        })
    }

    // The address of a member was taken: of a struct, which a copy could
    // then go over, or of a field that a note on each element is about.
    pub(super) fn held_address(&mut self, r: &str, kind: &str) {
        if let Some(structure) = kind.strip_prefix('%') {
            self.typed.insert(r.into(), structure.into());
        }
        let Some((_, structure, index)) = self.field_of(r) else {
            return;
        };
        let listed = self.module.info.fields(&structure);
        let Some(&(field, _)) = listed.get(index) else {
            return;
        };
        let about = listed.iter().enumerate().any(|(i, &(other, _))| {
            self.member(&structure, i).is_ok_and(|m| m == "ptr")
                && self
                    .held_text(&structure, other)
                    .is_some_and(|text| other == field || names(text).any(|n| n == field))
        });
        if about && !self.direct(r, 4) {
            self.escape();
        }
    }

    // The struct that an address is to, if it has a pointer field with a
    // note on each element, and whether a bound there names other fields.
    fn held_struct(&self, address: &str) -> Option<(String, bool)> {
        let at = self.same(address);
        let structure = self
            .here
            .iter()
            .find(|(r, _)| *r == at)
            .map(|(_, structure)| structure)
            .or_else(|| self.typed.get(&at))?;
        let listed = self.module.info.fields(structure);
        let mut varies = None;
        for (i, &(field, _)) in listed.iter().enumerate() {
            let Some(text) = self.held_text(structure, field) else {
                continue;
            };
            if self.member(structure, i).is_ok_and(|m| m == "ptr") {
                let named = names(text).any(|n| listed.iter().any(|f| f.0 == n));
                varies = Some(varies.unwrap_or(false) || named);
            }
        }
        Some((structure.clone(), varies?))
    }

    // A copy made of the struct would hold the array too, with a bound
    // of its own that could go up.
    pub(super) fn copied_out(&mut self, from: &str) {
        if self.held_struct(from).is_some() {
            self.escape();
        }
    }

    // Zeros over all of the struct leave a field that holds nothing.
    // Over part of it they could lower the bound and leave the array.
    pub(super) fn zeroed(&mut self, to: &str, size: &str) {
        let Some((structure, true)) = self.held_struct(to) else {
            return;
        };
        let end = self.emit(format!("getelementptr %{structure}, ptr null, i32 1"));
        let whole = self.emit(format!("ptrtoint ptr {end} to i64"));
        let part = self.emit(format!("urem i64 {size}, {whole}"));
        let ok = self.emit(format!("icmp eq i64 {part}, 0"));
        self.claim(
            &ok,
            "clears part of a struct whose fields bound each element of an array, and so reaches",
        );
    }

    fn uses(&mut self, r: &str) -> Vec<usize> {
        if self.uses.is_none() {
            let mut uses: Map<String, Vec<usize>> = Map::default();
            for (i, line) in self.lines.iter().enumerate() {
                let Some((_, _, rest)) = parts(line) else {
                    continue;
                };
                let rest = clean(rest);
                for m in rx!(r"%[-\w.]+").find_iter(&rest) {
                    uses.entry(m.as_str().to_owned()).or_default().push(i);
                }
            }
            self.uses = Some(uses);
        }
        self.uses
            .as_ref()
            .and_then(|uses| uses.get(r))
            .cloned()
            .unwrap_or_default()
    }

    // Whether nothing here could have put anything where 'r' points:
    // it is only compared, freed, kept in a local that is only used so,
    // and put in one field with a note on each element. 'noted' is a local
    // with a note of its own, whose uses are looked at as they come.
    fn unfilled(&mut self, r: &str, noted: Option<&str>, depth: u8) -> bool {
        let mut fields = 0;
        self.unused(r, noted, &mut fields, depth) && fields <= 1
    }

    fn unused(&mut self, r: &str, noted: Option<&str>, fields: &mut usize, depth: u8) -> bool {
        if depth == 0 {
            return false;
        }
        for i in self.uses(r) {
            let Some((result, op, rest)) = parts(self.lines[i]) else {
                return false;
            };
            let rest = clean(rest).into_owned();
            let fine = match op {
                "icmp" => true,
                "call" => rest.contains("@free("),
                "phi" | "select" => self.unused(result, noted, fields, depth - 1),
                "store" => {
                    let Ok((kind, value, to)) = pointers::store_parts(&rest) else {
                        return false;
                    };
                    if kind != "ptr" || value != r {
                        false
                    } else if Some(to) == noted {
                        true
                    } else if self.holds(to) {
                        // Two fields would each let the other's elements be
                        // set under a bound that is not its own.
                        *fields += 1;
                        true
                    } else if self.kept(to) && self.def(to).0 == "alloca" {
                        let to = to.to_owned();
                        self.uses(&to)
                            .into_iter()
                            .all(|j| match parts(self.lines[j]) {
                                Some((loaded, "load", _)) => {
                                    let loaded = loaded.to_owned();
                                    self.unused(&loaded, noted, fields, depth - 1)
                                }
                                Some((_, "store", _)) => true,
                                Some((_, "call", rest)) => rest.contains("@llvm.lifetime."),
                                _ => false,
                            })
                    } else {
                        false
                    }
                }
                _ => false,
            };
            if !fine {
                return false;
            }
        }
        true
    }

    fn origins(&mut self, value: &str, found: &mut Vec<Origin>, depth: u8) {
        if value == "null" {
            found.push(Origin::Null);
            return;
        }
        if matches!(
            self.elements.get(value).map(|a| &a.limit),
            Some(Limit::Slot(_))
        ) {
            found.push(Origin::Filled(value.into()));
            return;
        }
        let v = self.same(value);
        let (op, rest) = self.def(&v);
        let rest = rest.to_owned();
        match op {
            "call" => {
                let new = self.allocator(&v).is_some();
                found.push(if new && self.unfilled(&v, None, 6) {
                    Origin::New(v)
                } else {
                    Origin::Unknown
                });
            }
            "phi" | "select" if depth > 0 => {
                let pattern = if op == "phi" {
                    rx!(r"\[ ([^,\]]+), %")
                } else {
                    rx!(r", ptr ([^,]+)")
                };
                let operands: Vec<String> = pattern
                    .captures_iter(&rest)
                    .map(|c| c[1].trim().to_owned())
                    .collect();
                if operands.len() < 2 {
                    found.push(Origin::Unknown);
                }
                for operand in operands {
                    self.origins(&operand, found, depth - 1);
                }
            }
            _ => found.push(Origin::Unknown),
        }
    }

    fn allocator(&self, r: &str) -> Option<&str> {
        let (op, rest) = self.def(r);
        let name = rx!(r"@([-\w.]+)\(").captures(rest)?.get(1)?.as_str();
        (op == "call"
            && (matches!(name, "malloc" | "calloc" | "realloc")
                || self.notes(name).contains("new")))
        .then_some(name)
    }

    // What a local with a note on each element was made from: a local
    // array, or new memory that only the local was used to fill. Gives
    // whether it may have been filled with zeros, which no note looks at.
    fn filled(&mut self, r: &str) -> Option<bool> {
        let var = self.local_array(r)?.to_owned();
        let mut zeroed = self.lines.iter().any(|line| {
            rx!(r"@llvm\.memset\.[\w.]+\(ptr [^%@,()]*(%[-\w.]+), i8 0,")
                .captures(line)
                .is_some_and(|c| {
                    self.variable(&c[1]) == Some(&var) || self.root(&c[1]) == Some(&var)
                })
        });
        if self.def(&var).1.starts_with('[') {
            return Some(zeroed);
        }
        let [value] = self.stored.get(&var).map(Vec::as_slice)? else {
            return None;
        };
        let value = value.clone();
        zeroed |= self.allocator(&value)? == "calloc";
        self.unfilled(&value, Some(&var), 6).then_some(zeroed)
    }

    // A pointer field with a note on each element is set. What was in
    // the array that it is set to is not looked at again, so nothing
    // may have been put there but under a note that says no more.
    pub(super) fn hold(
        &mut self,
        base: &str,
        structure: &str,
        field: &str,
        value: &str,
    ) -> Result<()> {
        let mut found = vec![];
        self.origins(value, &mut found, 4);
        if found.iter().all(|o| matches!(o, Origin::Null)) {
            return Ok(());
        }
        let text = self.held_text(structure, field).unwrap();
        let bound = if self.varies(structure, text)? {
            self.held_bound(base, structure, field, None)?
        } else {
            self.expression(text, Lookup::Constant, false)?
        };
        let mut ok = "true".to_owned();
        for origin in found {
            let fine = match origin {
                Origin::Null => continue,
                Origin::Unknown => "false".into(),
                Origin::New(call) => {
                    let rest = self.def(&call).1.to_owned();
                    if rest.contains("@calloc(") {
                        // Every element is zero from the start.
                        self.emit(format!("icmp ne i64 {bound}, 0"))
                    } else if let Some(c) =
                        rx!(r"@realloc\(ptr [^%@,()]*(%[-\w.]+|null),").captures(&rest)
                    {
                        // What it moves was in this field, under this bound.
                        let now = self.read_field(base, structure, field)?;
                        let moved = self.wide("ptr", &c[1], false);
                        let same = self.emit(format!("icmp eq i64 {moved}, {now}"));
                        let none = self.emit(format!("icmp eq i64 {moved}, 0"));
                        self.emit(format!("or i1 {same}, {none}"))
                    } else if rest.contains("@realloc(") {
                        "false".into()
                    } else {
                        continue;
                    }
                }
                Origin::Filled(r) => {
                    let kind = self.elements[&r].kind.clone();
                    let Limit::Slot(slot) = self.elements[&r].limit.clone() else {
                        unreachable!()
                    };
                    let Some(zeroed) = self.filled(&r) else {
                        ok = "false".into();
                        continue;
                    };
                    let width = self
                        .module
                        .info
                        .fields(structure)
                        .iter()
                        .find(|f| f.0 == field)
                        .and_then(|f| f.1.bytes)
                        .context("expected a pointer to integers")?;
                    ensure!(
                        element_type(width)? == kind,
                        "an array of another width is put in {field}"
                    );
                    // What was set through the local is below what the
                    // note there says, at the most. A zero is only below
                    // a bound that is not zero.
                    let most = self.emit(format!("load i64, ptr {slot}"));
                    let mut fits = self.emit(format!("icmp ule i64 {most}, {bound}"));
                    if zeroed {
                        let some = self.emit(format!("icmp ne i64 {bound}, 0"));
                        fits = self.emit(format!("and i1 {fits}, {some}"));
                    }
                    // From here on the array is the field's: the bound there
                    // can go up, which the local's does not follow.
                    self.out.push(format!("  store i64 0, ptr {slot}"));
                    fits
                }
            };
            ok = if ok == "true" {
                fine
            } else {
                self.emit(format!("and i1 {ok}, {fine}"))
            };
        }
        if ok != "true" {
            self.claim(
                &ok,
                &format!("puts in {field} an array that the note on each element may not hold for, and so reaches"),
            );
        }
        Ok(())
    }

    // A field that the bound of 'other' names is set. Elements that were
    // set under the bound of before have to be under the new one.
    pub(super) fn raise(
        &mut self,
        base: &str,
        structure: &str,
        other: &str,
        change: (&str, &str, &str),
        local: Option<&String>,
    ) -> Result<()> {
        let old = self.held_bound(base, structure, other, None)?;
        let new = self.held_bound(base, structure, other, Some(change))?;
        let array = self.read_field(base, structure, other)?;
        let keeps = self.emit(format!("icmp uge i64 {new}, {old}"));
        let none = self.emit(format!("icmp eq i64 {array}, 0"));
        let mut ok = self.emit(format!("or i1 {keeps}, {none}"));
        if let Some(local) = local {
            let unset = self.unset(local, "", other, "");
            ok = self.emit(format!("or i1 {ok}, {unset}"));
        }
        self.claim(
            &ok,
            &format!("lowers what each element of {other} is below, and so reaches"),
        );
        Ok(())
    }

    // A callee works with the bound as it is at the call. Whatever else
    // it is given, the bound has to be the same once it returns: it cannot
    // have gone down and up again while the field held the array.
    pub(super) fn lend(&mut self, name: &str, ptr: &str, bound: &str) {
        if let Some(Limit::Held {
            base,
            structure,
            field,
            ..
        }) = self.elements.get(ptr).map(|a| a.limit.clone())
        {
            self.lent
                .push((name.into(), base, structure, field, bound.into()));
        }
    }

    pub(super) fn taken_back(&mut self) -> Result<()> {
        for (name, base, structure, field, before) in std::mem::take(&mut self.lent) {
            let after = self.held_bound(&base, &structure, &field, None)?;
            let ok = self.emit(format!("icmp eq i64 {after}, {before}"));
            self.claim(
                &ok,
                &format!(
                    "lets {name}() change what each element of {field} is below, and so reaches"
                ),
            );
        }
        Ok(())
    }
}
