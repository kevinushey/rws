//! Bounds notes use a small expression language. Parse only its arithmetic,
//! comparisons, boolean operators, field accesses, and the few functions
//! of R's that say something of a vector.
use super::*;

#[derive(Debug, PartialEq)]
pub(super) enum Expr {
    Number(String),
    Name(Vec<String>),
    // sizeof a struct, which only the module can size
    Size(String),
    // XLENGTH(x) and the like, by the name that R has for it
    Call(String, Box<Expr>),
    // p[i], which only the note on an array of pointers has
    Index(Box<Expr>, Box<Expr>),
    Not(Box<Expr>),
    Binary(&'static str, Box<Expr>, Box<Expr>),
    Choice(Box<Expr>, Box<Expr>, Box<Expr>),
}

impl Expr {
    // Whether this is a truth value, and a number otherwise. C has no
    // such difference, and a note can use either where the other goes.
    pub(super) fn truth(&self) -> bool {
        match self {
            Self::Not(_) => true,
            Self::Binary(op, ..) => matches!(
                *op,
                "and" | "or" | "eq" | "ne" | "ult" | "ule" | "ugt" | "uge"
            ),
            Self::Choice(_, a, b) => a.truth() && b.truth(),
            _ => false,
        }
    }

    // Whether it has a sum, product or shift, which can wrap.
    pub(super) fn wraps(&self) -> bool {
        match self {
            Self::Number(_) | Self::Name(_) | Self::Size(_) => false,
            Self::Call(_, x) | Self::Not(x) => x.wraps(),
            Self::Index(x, y) => x.wraps() || y.wraps(),
            Self::Binary(op, x, y) => {
                matches!(*op, "add" | "mul" | "shl") || x.wraps() || y.wraps()
            }
            Self::Choice(which, x, y) => which.wraps() || x.wraps() || y.wraps(),
        }
    }

    // Every name in it, with the fields that follow it.
    pub(super) fn names<'a>(&'a self, found: &mut Vec<&'a [String]>) {
        match self {
            Self::Name(path) => found.push(path),
            Self::Call(_, x) | Self::Not(x) => x.names(found),
            Self::Binary(_, x, y) | Self::Index(x, y) => {
                x.names(found);
                y.names(found);
            }
            Self::Choice(c, x, y) => {
                c.names(found);
                x.names(found);
                y.names(found);
            }
            Self::Number(_) | Self::Size(_) => (),
        }
    }
}

fn operator(token: &str) -> Option<(u8, &'static str)> {
    Some(match token {
        "||" => (1, "or"),
        "&&" => (2, "and"),
        "&" => (3, "bitand"),
        "==" => (4, "eq"),
        "!=" => (4, "ne"),
        "<" => (4, "ult"),
        ">" => (4, "ugt"),
        "<=" => (4, "ule"),
        ">=" => (4, "uge"),
        "<<" => (5, "shl"),
        ">>" => (5, "lshr"),
        "+" => (6, "add"),
        "-" => (6, "sub"),
        "*" => (7, "mul"),
        "/" => (7, "udiv"),
        "%" => (7, "urem"),
        _ => return None,
    })
}

// The size of a type that is the same wherever the library is built.
fn scalar(ty: &str) -> Option<u64> {
    let ty = ty.trim();
    if ty.ends_with('*') {
        return Some(8);
    }
    Some(match ty.trim_start_matches("const ").trim() {
        "char" | "unsigned char" | "int8_t" | "uint8_t" | "bool" | "_Bool" => 1,
        "int16_t" | "uint16_t" => 2,
        "int" | "unsigned" | "unsigned int" | "int32_t" | "uint32_t" | "float" => 4,
        "size_t" | "int64_t" | "uint64_t" | "double" | "R_xlen_t" | "SEXP" => 8,
        _ => return None,
    })
}

struct Parser<'a> {
    tokens: std::iter::Peekable<regex::Matches<'static, 'a>>,
}

impl Parser<'_> {
    fn peek(&mut self) -> &str {
        self.tokens.peek().map_or("", |m| m.as_str())
    }

    fn expect(&mut self, token: &str) -> Result<()> {
        ensure!(self.peek() == token, "missing {token}");
        self.tokens.next();
        Ok(())
    }

    fn whole(&mut self) -> Result<Expr> {
        let first = self.parse(1)?;
        if self.peek() != "?" {
            return Ok(first);
        }
        self.tokens.next();
        let yes = self.whole()?;
        self.expect(":")?;
        let no = self.whole()?;
        Ok(Expr::Choice(Box::new(first), Box::new(yes), Box::new(no)))
    }

    fn primary(&mut self) -> Result<Expr> {
        let first = self.tokens.next().context("missing operand")?.as_str();
        if first == "(" {
            let expr = self.whole()?;
            self.expect(")")?;
            return Ok(expr);
        }
        if first == "!" {
            return Ok(Expr::Not(Box::new(self.primary()?)));
        }
        if first.as_bytes()[0].is_ascii_digit() {
            let value = first.trim_end_matches(['u', 'U', 'l', 'L']);
            let n = if let Some(hex) = value.strip_prefix("0x") {
                num_bigint::BigUint::parse_bytes(hex.as_bytes(), 16)
                    .context("invalid hex literal")?
            } else {
                value.parse()?
            };
            return Ok(Expr::Number(n.to_string()));
        }
        ensure!(
            rx!(r"^[a-zA-Z_]\w*$").is_match(first),
            "unexpected token {first}"
        );
        if first == "sizeof" {
            self.expect("(")?;
            let ty = self.tokens.next().context("missing type")?.as_str();
            ensure!(
                rx!(r"^[a-zA-Z_]\w*$").is_match(ty) && self.peek() == ")",
                "sizeof what is not the name of a type"
            );
            self.tokens.next();
            return Ok(Expr::Size(ty.to_owned()));
        }
        let mut path = vec![first.to_owned()];
        while matches!(self.peek(), "." | "->") {
            self.tokens.next();
            path.push(
                self.tokens
                    .next()
                    .context("missing field")?
                    .as_str()
                    .to_owned(),
            );
        }
        if self.peek() == "(" {
            // XLENGTH(x) is rws_r.r_XLENGTH(x) once the macro is expanded.
            self.tokens.next();
            let name = path.last().unwrap();
            let name = name.strip_prefix("r_").unwrap_or(name).to_owned();
            let of = self.whole()?;
            self.expect(")")?;
            return Ok(Expr::Call(name, Box::new(of)));
        }
        let mut expr = Expr::Name(path);
        while self.peek() == "[" {
            self.tokens.next();
            let index = self.whole()?;
            self.expect("]")?;
            expr = Expr::Index(Box::new(expr), Box::new(index));
        }
        Ok(expr)
    }

    fn parse(&mut self, min: u8) -> Result<Expr> {
        let mut left = self.primary()?;
        while let Some((prec, op)) = operator(self.peek()) {
            if prec < min {
                break;
            }
            self.tokens.next();
            let right = self.parse(prec + 1)?;
            left = Expr::Binary(op, Box::new(left), Box::new(right));
        }
        Ok(left)
    }
}

pub(super) fn parse(text: &str) -> Result<Expr> {
    let sized = rx!(r"\bsizeof\s*\(([^()]*)\)").replace_all(text, |c: &regex::Captures| {
        scalar(&c[1]).map_or_else(|| c[0].to_owned(), |n| n.to_string())
    });
    // NULL is ((void*) 0) by the time that a note is text.
    let input =
        rx!(r"\(\s*(?:size_t|unsigned|int|u?int\d+_t|void\s*\*)\s*\)").replace_all(&sized, "");
    let tokens =
        rx!(r"0x[0-9a-fA-F]+[uUlL]*|\d+[uUlL]*|[a-zA-Z_]\w*|->|==|!=|<=|>=|<<|>>|&&|\|\||\S")
            .find_iter(&input)
            .peekable();
    let mut parser = Parser { tokens };
    let expr = parser.whole()?;
    ensure!(
        parser.peek().is_empty(),
        "unexpected token {}",
        parser.peek()
    );
    Ok(expr)
}

pub(super) fn fold(op: &str, a: &str, b: &str) -> Result<Option<String>> {
    use num_bigint::BigInt;
    if !a.as_bytes()[0].is_ascii_digit() || !b.as_bytes()[0].is_ascii_digit() {
        return Ok(None);
    }
    let a = a.parse::<BigInt>()?;
    let b = b.parse::<BigInt>()?;
    let value = match op {
        "add" => a + b,
        "sub" => a - b,
        "mul" => a * b,
        "udiv" => a / b.max(1.into()),
        "urem" => a % b.max(1.into()),
        "bitand" => a & b,
        "shl" => a << usize::try_from(b)?,
        "lshr" => a >> usize::try_from(b)?,
        _ => return Ok(None),
    };
    Ok(Some(value.to_string()))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn notes() {
        let e = parse("(size_t) x->n + 2 * 0x10UL <= n && n != 0").unwrap();
        assert_eq!(e, parse("((x.n + (2 * 16)) <= n) && (n != 0)").unwrap());
        assert!(parse("n + ?").is_err());
        assert!(parse("x | 1").is_err());
        assert_eq!(
            parse("a & 7 == 0 && b").unwrap(),
            parse("(a & (7 == 0)) && b").unwrap()
        );
        assert_eq!(
            parse("p == ((void *)0) || n % 8 == 0").unwrap(),
            parse("(p == 0) || ((n % 8) == 0)").unwrap()
        );
        assert_eq!(
            parse("n * sizeof(double) + sizeof(uint32_t *)").unwrap(),
            parse("n * 8 + 8").unwrap()
        );
        assert_eq!(
            parse("sizeof(rws_payload)").unwrap(),
            Expr::Size("rws_payload".into())
        );
        assert!(parse("sizeof(*p)").is_err());
        assert_eq!(
            parse("n * (wide ? 8 : 4)").unwrap(),
            Expr::Binary(
                "mul",
                Box::new(Expr::Name(vec!["n".into()])),
                Box::new(Expr::Choice(
                    Box::new(Expr::Name(vec!["wide".into()])),
                    Box::new(Expr::Number("8".into())),
                    Box::new(Expr::Number("4".into()))
                ))
            )
        );
        assert_eq!(
            parse("rws_r.r_XLENGTH(x) + !a").unwrap(),
            Expr::Binary(
                "add",
                Box::new(Expr::Call(
                    "XLENGTH".into(),
                    Box::new(Expr::Name(vec!["x".into()]))
                )),
                Box::new(Expr::Not(Box::new(Expr::Name(vec!["a".into()]))))
            )
        );
        assert!(parse("a ? b").is_err());
        assert!(
            parse("sizes[j]").unwrap()
                == Expr::Index(
                    Box::new(Expr::Name(vec!["sizes".into()])),
                    Box::new(Expr::Name(vec!["j".into()]))
                )
        );
    }
}
