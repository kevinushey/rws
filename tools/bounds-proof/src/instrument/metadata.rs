//! Read Clang's debug metadata before stripping it from the instrumented
//! module. Only type descriptions, never module-local metadata IDs, cross
//! the boundary between translation units.
use super::*;

#[derive(Clone, Default, Debug)]
pub(super) struct Type {
    pub bytes: Option<u64>,
    pub indirect: Option<usize>,
    pub composite: bool,
    pub structure: String,
    pub signed: bool,
    pub unsigned: bool,
    pub boolean: bool,
    pub constant: bool,
    // a pointer to a function
    pub code: bool,
}

#[derive(Clone, Default)]
pub(super) struct Signature {
    pub params: Vec<(String, Type)>,
    pub result: Type,
}

pub(super) struct DebugInfo<'a> {
    nodes: IndexMap<&'a str, &'a str>,
    fields: Map<&'a str, Vec<(&'a str, Type)>>,
    pub runtime_offsets: Map<usize, &'a str>,
}

fn attr<'a>(node: &'a str, key: &str) -> &'a str {
    for (at, _) in node.match_indices(key) {
        if at > 0 && !matches!(node.as_bytes()[at - 1], b' ' | b'(') {
            continue;
        }
        if let Some(value) = node[at + key.len()..].strip_prefix(": ") {
            if let Some(s) = value.strip_prefix('"') {
                return s.split('"').next().unwrap();
            }
            return value.split([',', ')']).next().unwrap();
        }
    }
    ""
}

fn ids(text: &str) -> impl Iterator<Item = &str> {
    rx!(r"!\d+").find_iter(text).map(|m| m.as_str())
}

pub(super) fn tag(name: &str) -> &str {
    let name = name.trim_matches('"');
    name.strip_prefix("struct.")
        .or_else(|| name.strip_prefix("union."))
        .unwrap_or(name)
}

impl<'a> DebugInfo<'a> {
    pub fn new(lines: &[&'a str]) -> Self {
        let nodes = lines
            .iter()
            .filter(|s| s.starts_with('!') && s.as_bytes().get(1).is_some_and(u8::is_ascii_digit))
            .filter_map(|l| l.split_once(" = "))
            .map(|(id, node)| (id, node.trim_start_matches("distinct ")))
            .collect();
        let mut info = Self {
            nodes,
            fields: Map::default(),
            runtime_offsets: Map::default(),
        };
        for (&id, &node) in &info.nodes {
            let name = attr(node, "name");
            if name.is_empty() || info.fields.contains_key(name) {
                continue;
            }
            let base = attr(node, "baseType");
            let target = if node.starts_with("!DICompositeType(") && node.contains("elements:") {
                id
            } else if node.starts_with("!DIDerivedType(tag: DW_TAG_typedef")
                && info.node(base).starts_with("!DICompositeType(")
                && info.get(base, "name").is_empty()
            {
                base
            } else {
                continue;
            };
            let listed = info.node(info.get(target, "elements"));
            if name == "rws_runtime" {
                for m in ids(listed) {
                    let bits = info.number(m, "offset");
                    if bits % 8 == 0 {
                        info.runtime_offsets.insert(bits / 8, info.get(m, "name"));
                    }
                }
            }
            let fields = ids(listed)
                .map(|m| (info.get(m, "name"), info.describe(info.get(m, "baseType"))))
                .collect();
            info.fields.insert(name, fields);
        }
        info
    }

    pub fn fields(&self, structure: &str) -> &[(&'a str, Type)] {
        self.fields.get(tag(structure)).map_or(&[], Vec::as_slice)
    }

    fn node(&self, id: &str) -> &'a str {
        self.nodes.get(id).copied().unwrap_or("")
    }

    pub fn get(&self, id: &str, key: &str) -> &'a str {
        attr(self.node(id), key)
    }

    pub fn number(&self, id: &str, key: &str) -> usize {
        self.get(id, key).parse().unwrap_or(0)
    }

    pub fn line(&self, text: &str) -> usize {
        let mut at = debug_id(text);
        while !self.get(at, "inlinedAt").is_empty() {
            at = self.get(at, "inlinedAt");
        }
        self.number(at, "line")
    }

    fn strip<'b>(&'b self, mut id: &'b str) -> &'b str {
        while rx!(r"^!DIDerivedType\(tag: DW_TAG_(typedef|const_type|volatile_type|restrict_type)")
            .is_match(self.node(id))
        {
            id = self.get(id, "baseType");
        }
        id
    }

    fn pointee(&self, id: &str) -> &'a str {
        let mut node = self.node(id);
        for _ in 0..12 {
            if node.starts_with("!DICompositeType(") && !node.contains("DW_TAG_array_type") {
                return attr(node, "name");
            }
            if !node.starts_with("!DIDerivedType(") && !node.starts_with("!DICompositeType(") {
                break;
            }
            let id = attr(node, "baseType");
            let base = self.node(id);
            if node.contains("DW_TAG_typedef") && base.starts_with("!DICompositeType(") {
                let name = attr(base, "name");
                return if name.is_empty() {
                    attr(node, "name")
                } else {
                    name
                };
            }
            node = base;
        }
        ""
    }

    pub fn parameter(&self, id: &str, line: &str) -> Type {
        let mut ty = self.describe(id);
        // On arm64 a large struct passed by value is an ordinary IR
        // pointer to the argument copy, with no byval attribute.
        let object = self.strip(id);
        if line.contains("!DIExpression(DW_OP_deref)")
            && self
                .node(object)
                .starts_with("!DICompositeType(tag: DW_TAG_structure_type,")
        {
            ty.indirect = Some(self.number(object, "size") / 8);
        }
        ty
    }

    pub fn describe(&self, id: &str) -> Type {
        let node = self.node(self.strip(id));
        let pointer = node.contains("DW_TAG_pointer_type");
        let base = attr(node, "baseType");
        let to = self.strip(base);
        let object = self.node(to);
        Type {
            indirect: None,
            bytes: pointer.then(|| (self.number(to, "size") as u64 / 8).max(1)),
            composite: pointer
                && object.starts_with("!DICompositeType(")
                && !object.contains("array_type"),
            structure: format!("struct.{}", self.pointee(id)),
            signed: node.contains("DW_ATE_signed"),
            unsigned: node.contains("DW_ATE_unsigned"),
            boolean: node.contains("DW_ATE_boolean"),
            constant: pointer && self.node(base).contains("DW_TAG_const_type"),
            code: pointer && object.starts_with("!DISubroutineType("),
        }
    }

    pub fn signatures(&self) -> impl Iterator<Item = (&'a str, Signature)> + '_ {
        self.nodes
            .values()
            .filter(|n| n.starts_with("!DISubprogram(") && n.contains("retainedNodes:"))
            .map(|&node| {
                let types = self.node(self.get(attr(node, "type"), "types"));
                let result = rx!(r"!\d+|null")
                    .find(types)
                    .map_or_else(Type::default, |m| self.describe(m.as_str()));
                let mut args: Vec<_> = ids(self.node(attr(node, "retainedNodes")))
                    .filter_map(|arg| {
                        let index = self.number(arg, "arg");
                        (index != 0).then(|| {
                            (
                                index,
                                (
                                    self.get(arg, "name").to_owned(),
                                    self.describe(self.get(arg, "type")),
                                ),
                            )
                        })
                    })
                    .collect();
                args.sort_by_key(|a| a.0);
                let params = args.into_iter().map(|(_, p)| p).collect();
                (attr(node, "name"), Signature { params, result })
            })
    }
}

pub(super) fn debug_id(text: &str) -> &str {
    rx!(r"!dbg (!\d+)")
        .captures(text)
        .map_or("", |c| c.get(1).unwrap().as_str())
}
