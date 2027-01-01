//! The proof stage of tools/bounds.py.
mod integer;
mod ir;
mod poly;
mod proof;
mod solver;

use rustc_hash::FxHashSet;
use std::collections::BTreeSet;
use std::io::{self, BufRead, Write};

fn unproved(body: &str, asked: &FxHashSet<usize>, seconds: f64) -> BTreeSet<usize> {
    let text = ir::clean(body);
    let entry = ir::entry_label(&text);
    let code = ir::Code::new(&text, &entry);
    proof::Proof::new(&code).unproved(asked, seconds)
}

// Each request is "byte-count seconds [test ...]\n" followed by one
// LLVM function. Reply explicitly even when every test was proved so
// that EOF or a worker failure cannot be mistaken for a successful proof.
fn serve(
    mut input: impl BufRead,
    mut output: impl Write,
) -> Result<(), Box<dyn std::error::Error>> {
    let mut header = String::new();
    while input.read_line(&mut header)? != 0 {
        let mut fields = header.split_whitespace();
        let size = fields.next().ok_or("missing size")?.parse()?;
        let seconds = fields.next().ok_or("missing time limit")?.parse()?;
        let asked = fields.map(str::parse).collect::<Result<_, _>>()?;
        let mut body = vec![0; size];
        input.read_exact(&mut body)?;
        let result = unproved(std::str::from_utf8(&body)?, &asked, seconds);
        write!(output, "ok")?;
        for id in result {
            write!(output, " {id}")?;
        }
        writeln!(output)?;
        output.flush()?;
        header.clear();
    }
    Ok(())
}

fn main() -> Result<(), Box<dyn std::error::Error>> {
    serve(io::stdin().lock(), io::stdout().lock())
}

#[cfg(test)]
mod tests {
    use super::*;

    const BODY: &str = r#"define void @example(i64 %x) {
entry:
  %a = icmp ult i64 %x, 4
  br i1 %a, label %inside, label %outside
inside:
  %b = icmp uge i64 %x, 4
  br i1 %b, label %fail, label %done
fail:
  call void @rws.unproved.4()
  unreachable
outside:
  call void @rws.unproved.7()
  unreachable
done:
  ret void
}"#;

    #[test]
    fn independent_requests_and_limits() {
        let mut output = vec![];
        let input = format!(
            "{0} inf 4 7\n{BODY}{0} inf 4\n{BODY}{0} 0 4 7\n{BODY}",
            BODY.len()
        );
        serve(input.as_bytes(), &mut output).unwrap();
        assert_eq!(output, b"ok 7\nok\nok 4 7\n");
    }

    #[test]
    fn incomplete_request_is_an_error() {
        let mut output = vec![];
        assert!(serve(&b"6 inf 4\nabc"[..], &mut output).is_err());
        assert!(output.is_empty());
    }

    #[test]
    fn every_inlined_copy_must_be_proved() {
        let body = BODY.replace("unproved.7", "unproved.4");
        let left = unproved(&body, &FxHashSet::from_iter([4]), f64::INFINITY);
        assert_eq!(left, BTreeSet::from([4]));
    }

    #[test]
    fn induction_checks_the_back_edge() {
        let body = r#"define void @count() {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %body ]
  %too_big = icmp uge i64 %i, 8
  br i1 %too_big, label %fail, label %body
body:
  %next = add nuw i64 %i, 1
  %more = icmp ult i64 %next, 8
  br i1 %more, label %loop, label %done
fail:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}"#;
        let tests = FxHashSet::from_iter([1]);
        assert!(unproved(body, &tests, f64::INFINITY).is_empty());
        let extra_iteration = body.replace("ult", "ule");
        assert_eq!(
            unproved(&extra_iteration, &tests, f64::INFINITY),
            BTreeSet::from([1])
        );
    }
}
