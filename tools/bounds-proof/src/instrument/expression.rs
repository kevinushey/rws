//! Bounds notes use a small expression language. Parse only its arithmetic,
//! comparisons, boolean operators, and field accesses.
use super::*;

#[derive(Debug, PartialEq)]
pub(super) enum Expr {
    Number(String),
    Name(Vec<String>),
    Binary(&'static str, Box<Expr>, Box<Expr>),
}

fn operator(token: &str) -> Option<(u8, &'static str)> {
    Some(match token {
        "||" => (1, "or"),
        "&&" => (2, "and"),
        "==" => (3, "eq"),
        "!=" => (3, "ne"),
        "<" => (3, "ult"),
        ">" => (3, "ugt"),
        "<=" => (3, "ule"),
        ">=" => (3, "uge"),
        "<<" => (4, "shl"),
        ">>" => (4, "lshr"),
        "+" => (5, "add"),
        "-" => (5, "sub"),
        "*" => (6, "mul"),
        "/" => (6, "udiv"),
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

    fn parse(&mut self, min: u8) -> Result<Expr> {
        let first = self.tokens.next().context("missing operand")?.as_str();
        let mut left = if first == "(" {
            let expr = self.parse(1)?;
            ensure!(self.peek() == ")", "missing closing parenthesis");
            self.tokens.next();
            expr
        } else if first.as_bytes()[0].is_ascii_digit() {
            let value = first.trim_end_matches(['u', 'U', 'l', 'L']);
            let n = if let Some(hex) = value.strip_prefix("0x") {
                num_bigint::BigUint::parse_bytes(hex.as_bytes(), 16)
                    .context("invalid hex literal")?
            } else {
                value.parse()?
            };
            Expr::Number(n.to_string())
        } else {
            ensure!(
                rx!(r"^[a-zA-Z_]\w*$").is_match(first),
                "unexpected token {first}"
            );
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
            Expr::Name(path)
        };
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
    let input = rx!(r"\(\s*(?:size_t|unsigned|int|u?int\d+_t)\s*\)").replace_all(text, "");
    let tokens =
        rx!(r"0x[0-9a-fA-F]+[uUlL]*|\d+[uUlL]*|[a-zA-Z_]\w*|->|==|!=|<=|>=|<<|>>|&&|\|\||\S")
            .find_iter(&input)
            .peekable();
    let mut parser = Parser { tokens };
    let expr = parser.parse(1)?;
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
        assert!(parse("x & 1").is_err());
    }
}
