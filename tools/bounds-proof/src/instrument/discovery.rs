//! Propose a length in the scope where a pointer is introduced. These
//! guesses only ever enter a private trial copy of the library's notes.
use super::*;
use std::fmt;

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Origin {
    Parameter(String, String),
    Field(String, String),
    Result(String),
}

impl fmt::Display for Origin {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Parameter(key, arg) => write!(f, "{key}() parameter {arg}"),
            Self::Field(tag, name) => write!(f, "{tag}.{name}"),
            Self::Result(key) => write!(f, "{key}() result"),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub(crate) struct Candidate {
    origin: Origin,
    size: String,
}

impl fmt::Display for Candidate {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let n = &self.size;
        match &self.origin {
            Origin::Parameter(key, arg) => write!(f, "{key}() RWS_TAKES({arg}, {n})"),
            Origin::Field(..) => write!(f, "{} RWS_HAS({n})", self.origin),
            Origin::Result(key) => write!(f, "{key}() RWS_RETURNS({n})"),
        }
    }
}

impl Candidate {
    pub(crate) fn apply(&self, library: &mut Library) {
        let n = &self.size;
        match &self.origin {
            Origin::Parameter(key, arg) => {
                library
                    .functions
                    .entry(key.clone())
                    .or_default()
                    .insert(format!("takes:{arg}={n}"));
            }
            Origin::Field(..) => {
                library
                    .fields
                    .entry(self.origin.to_string())
                    .or_default()
                    .insert(format!("has:{n}"));
            }
            Origin::Result(key) => {
                library
                    .functions
                    .entry(key.clone())
                    .or_default()
                    .insert(format!("returns:{n}"));
            }
        }
    }
}

impl Origin {
    pub(crate) fn candidates(&self, library: &Library, module: &Module) -> Vec<Candidate> {
        let (name, pointer, sizes): (&str, &Type, Vec<_>) = match self {
            Self::Parameter(key, _) | Self::Result(key) => {
                let Some(sig) = library.signatures.get(key) else {
                    return vec![];
                };
                let notes = library.functions.get(key).into_iter().flatten();
                let (name, ty) = match self {
                    Self::Parameter(_, arg) => {
                        if notes
                            .filter_map(|s| s.strip_prefix("takes:"))
                            .any(|s| s.split_once('=').is_some_and(|(n, _)| n.trim() == arg))
                        {
                            return vec![];
                        }
                        let Some((name, ty)) = sig.params.iter().find(|(n, _)| n == arg) else {
                            return vec![];
                        };
                        (name.as_str(), ty)
                    }
                    _ => {
                        if notes.into_iter().any(|s| s.starts_with("returns:")) {
                            return vec![];
                        }
                        ("", &sig.result)
                    }
                };
                (
                    name,
                    ty,
                    sig.params
                        .iter()
                        .filter(|(_, t)| t.unsigned)
                        .map(|(n, _)| n.as_str())
                        .collect(),
                )
            }
            Self::Field(tag, field) => {
                if library.fields.get(&self.to_string()).is_some_and(|notes| {
                    notes
                        .iter()
                        .any(|s| s.starts_with("has:") || s.starts_with("until:"))
                }) {
                    return vec![];
                }
                let fields = module.info.fields(tag);
                let Some((name, ty)) = fields.iter().find(|(n, _)| *n == field) else {
                    return vec![];
                };
                (
                    *name,
                    ty,
                    fields
                        .iter()
                        .filter(|(_, t)| t.unsigned)
                        .map(|(n, _)| *n)
                        .collect(),
                )
            }
        };
        // A struct parameter is usually a single reader or writer, but
        // fields often point to a whole array of entries or table slots.
        if pointer.bytes.is_none() || (pointer.composite && !matches!(self, Self::Field(..))) {
            return vec![];
        }
        let mut sizes: Vec<_> = sizes
            .into_iter()
            .filter(|&n| {
                matches!(
                    n,
                    "n" | "size"
                        | "length"
                        | "count"
                        | "capacity"
                        | "rows"
                        | "columns"
                        | "bytes"
                        | "room"
                        | "bound"
                ) || n == format!("n_{name}")
                    || ["size", "length", "count", "capacity", "room"]
                        .iter()
                        .any(|suffix| n == format!("{name}_{suffix}"))
            })
            .collect();
        // Prefer a named companion (e.g. spans and n_spans). Keep the
        // other alternatives for independent trials on ambiguous shapes.
        sizes.sort_by_key(|n| !n.contains('_'));
        sizes
            .into_iter()
            .map(|size| Candidate {
                origin: self.clone(),
                size: size.into(),
            })
            .collect()
    }
}
