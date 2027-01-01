use anyhow::{ensure, Context, Result};
use bounds_proof::driver::{self, Compiler, Options, Report};
use rayon::prelude::*;
use rustc_hash::FxHashSet;
use std::collections::BTreeSet;
use std::fs;
use std::path::Path;

// Keep the small cases in IR so Clang cannot simplify the instructions
// under test before the prover sees them.
#[test]
fn alternatives_and_range_attributes() {
    let asked = FxHashSet::from_iter([1]);
    for body in [
        include_str!("fixtures/alternatives.ll"),
        include_str!("fixtures/range.ll"),
    ] {
        let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
        assert_eq!(left, BTreeSet::from([1]), "{body}");
    }
}

#[test]
fn call_result_and_argument_ranges() {
    let asked = FxHashSet::from_iter([1, 2]);
    let body = include_str!("fixtures/call-range.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([1]));
}

#[test]
fn conditional_capacity() {
    let asked = FxHashSet::from_iter([1, 2]);
    let body = include_str!("fixtures/guards.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([1]));
}

#[test]
fn saturating_room_and_alignment() {
    let asked = FxHashSet::from_iter(1..=6);
    let body = include_str!("fixtures/room.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([2, 4, 6]));
}

#[test]
fn variable_shift_mask() {
    let asked = FxHashSet::from_iter(1..=4);
    let body = include_str!("fixtures/shift.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([2, 3, 4]));
}

#[test]
fn wrapping_left_shift() {
    let asked = FxHashSet::from_iter(1..=3);
    let body = include_str!("fixtures/wrapping.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([2, 3]));
}

#[test]
fn wrapping_matrix_offset() {
    let asked = FxHashSet::from_iter(1..=5);
    let body = include_str!("fixtures/scaled.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([4, 5]));
}

#[test]
fn conditional_decrement() {
    let asked = FxHashSet::from_iter(1..=4);
    let body = include_str!("fixtures/selected.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([3, 4]));
}

#[test]
fn nested_counter() {
    // The two extra counters and their guards exhaust an unrestricted
    // search before it tests count <= row. The retry must check every
    // branch again, including the two invalid updates below.
    let asked = FxHashSet::from_iter(1..=2);
    let body = include_str!("fixtures/counter.ll");
    // A direct bound on the back edge can survive the first pass.
    // It must not prevent the retry for the separate counter.
    let guarded = body.replace(
        "  br label %head\ndone:",
        "  %again = icmp ule i64 %next, %n\n  br i1 %again, label %head, label %finish\ndone:",
    );
    for example in [body, &guarded] {
        assert!(bounds_proof::unproved(example, &asked, f64::INFINITY).is_empty());
        for changed in [
            example.replace("add i32 %count, 1", "add i32 %count, 2"),
            example.replace("i32 %seen, i32 %count", "i32 %seen, i32 65537"),
        ] {
            let left = bounds_proof::unproved(&changed, &asked, f64::INFINITY);
            assert_eq!(left, BTreeSet::from([1, 2]));
        }
    }
}

#[test]
fn doubling_table() {
    let asked = FxHashSet::from_iter(1..=4);
    let body = include_str!("fixtures/capacity.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([3, 4]));

    // An oversized initial table and a quadrupling step can both
    // exceed the byte budget. The hash still fits the chosen table.
    for changed in [
        body.replace("[ 1, %entry ]", "[ 3, %entry ]"),
        body.replace("add i32 %e, 1", "add i32 %e, 2"),
    ] {
        let left = bounds_proof::unproved(&changed, &asked, f64::INFINITY);
        assert_eq!(left, BTreeSet::from([1, 3, 4]));
    }
}

#[test]
fn bounded_advance_after_reserve() {
    let asked = FxHashSet::from_iter([1]);
    let body = include_str!("fixtures/advance.ll");
    assert!(bounds_proof::unproved(body, &asked, f64::INFINITY).is_empty());
    for changed in [
        body.replace("%available, 10", "%available, 9"),
        body.replace("%advance, 10", "%advance, 11"),
        body.replace("ule i64 %newused", "uge i64 %newused"),
        body.replace("add nuw i64 %base", "sub nuw i64 %base"),
    ] {
        let left = bounds_proof::unproved(&changed, &asked, f64::INFINITY);
        assert_eq!(left, BTreeSet::from([1]));
    }
}

#[test]
fn last_row_of_descending_columns() {
    let asked = FxHashSet::from_iter([1]);
    let body = include_str!("fixtures/countdown.ll");
    for valid in [
        body.to_owned(),
        body.replace("add i64 %j, -1", "sub i64 %j, 1"),
    ] {
        assert!(bounds_proof::unproved(&valid, &asked, f64::INFINITY).is_empty());
    }
    for changed in [
        body.replace("%j, -1", "%j, -2"),
        body.replace("br i1 %more", "br i1 %repeat"),
        body.replace("%column, %last", "%column, %rows"),
        body.replace("mul nuw", "mul"),
    ] {
        let left = bounds_proof::unproved(&changed, &asked, f64::INFINITY);
        assert_eq!(left, BTreeSet::from([1]));
    }
}

#[test]
fn subtract_scaled_index() {
    let asked = FxHashSet::from_iter([1, 2]);
    let body = include_str!("fixtures/stride.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([1]));
}

#[test]
fn recognizer_size_and_early_returns() {
    let asked = FxHashSet::from_iter([1, 2, 3, 4]);
    let body = include_str!("fixtures/recognizer.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([1, 3]));
}

#[test]
fn adjacent_tags() {
    let asked = FxHashSet::from_iter([1, 2, 3]);
    let body = include_str!("fixtures/tags.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([1, 3]));
}

// Twelve counters make 132 candidates from pairs alone. The bound on
// the thirteenth comes from the test inside the loop.
#[test]
fn crowded_loop() {
    let asked = FxHashSet::from_iter([1]);
    let body = include_str!("fixtures/crowded.ll");
    assert!(bounds_proof::unproved(body, &asked, f64::INFINITY).is_empty());
    for changed in [
        body.replace("icmp ult i64 %k, %n", "icmp ule i64 %k, %n"),
        body.replace("add i64 %k, 1", "add i64 %k, 2"),
    ] {
        let left = bounds_proof::unproved(&changed, &asked, f64::INFINITY);
        assert_eq!(left, BTreeSet::from([1]));
    }
}

fn check_lines(dir: &Path, normal: Report, reach: Report) -> Result<usize> {
    let mut count = 0;
    let mut errors = vec![];
    for file in normal.files {
        let text = fs::read_to_string(dir.join(&file.name))?;
        let expected: BTreeSet<_> = text
            .lines()
            .enumerate()
            .filter(|(_, line)| line.ends_with("//!"))
            .map(|(i, _)| i + 1)
            .collect();
        count += expected.len();
        let found: BTreeSet<_> = file
            .left
            .iter()
            .map(|&i| &file.checks[i])
            .filter(|c| c.file == file.name)
            .map(|c| c.line)
            .collect();
        for i in expected.difference(&found) {
            errors.push(format!("{}:{i}: not reported", file.name));
        }
        for i in found.difference(&expected) {
            errors.push(format!("{}:{i}: reported", file.name));
        }
    }
    // If a deliberately fallible check is proved, the earlier proof may
    // depend on contradictory assumptions.
    for file in reach.files {
        for (i, c) in file.checks.iter().enumerate() {
            if c.file == file.name && !file.left.contains(&i) {
                errors.push(format!(
                    "{}:{}: unreachable check in {}()",
                    c.file, c.line, c.function
                ));
            }
        }
    }
    ensure!(errors.is_empty(), "{}", errors.join("\n"));
    Ok(count)
}

fn run(compiler: &Compiler, dir: &Path) -> Result<usize> {
    let mut paths: Vec<_> = fs::read_dir(dir)?
        .map(|f| f.map(|e| e.path()))
        .collect::<std::io::Result<_>>()?;
    paths.retain(|p| p.extension().is_some_and(|s| s == "c"));
    paths.sort();
    ensure!(!paths.is_empty(), "no C fixtures under {}", dir.display());
    let flags = vec![
        "-std=gnu99".into(),
        format!("-I{}", driver::root().join("src").display()),
        "-include".into(),
        dir.parent()
            .unwrap()
            .join("prelude.h")
            .display()
            .to_string(),
    ];
    let work = tempfile::tempdir()?;
    let sources = compiler.compile(&paths, &flags, work.path())?;
    let check = |reach| {
        compiler.check(
            &sources,
            &Options {
                reach,
                seconds: f64::INFINITY,
                ..Default::default()
            },
        )
    };
    check_lines(dir, check(false)?, check(true)?)
}

#[test]
fn library_regressions() -> Result<()> {
    let fixtures = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures");
    let compiler = Compiler::new(
        std::env::var_os("CLANG")
            .unwrap_or_else(|| "clang".into())
            .into(),
    )?;
    let cases: Vec<_> = include_str!("fixtures/cases.txt").lines().collect();
    let pool = rayon::ThreadPoolBuilder::new()
        .num_threads(4)
        .stack_size(16 << 20)
        .build()?;
    let outcomes: Vec<_> = pool.install(|| {
        cases
            .par_iter()
            .map(|line| {
                let (folder, name) = line.split_once(' ').unwrap();
                run(&compiler, &fixtures.join(folder))
                    .map(|count| (name, count))
                    .with_context(|| name.to_owned())
            })
            .collect()
    });
    for outcome in outcomes {
        let (name, wrong) = outcome?;
        println!("ok: {name}, {wrong} mistakes");
    }
    Ok(())
}
