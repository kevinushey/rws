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
fn reloaded_field() {
    let asked = FxHashSet::from_iter([1]);
    let body = include_str!("fixtures/reload.ll");
    let left = |s: &str| bounds_proof::unproved(s, &asked, f64::INFINITY);
    assert!(left(body).is_empty());

    // Clang can leave the pointer equality before either of the reads.
    let saved = body.find("  %saved =").unwrap();
    let after = body.find("  %after =").unwrap();
    let value = body.find("  %value =").unwrap();
    let swapped = format!("{}{}", &body[after..value], &body[saved..after]);
    assert!(left(&body.replace(&body[saved..value], &swapped)).is_empty());

    for changed in [
        body.replace("@llvm.assume(i1 %same)", "@llvm.assume(i1 %kept)"),
        body.replace("eq ptr %after", "ne ptr %after"),
        body.replace("ptr %after, %before", "ptr %after, %other"),
        body.replace("  %value =", "  store i64 8, ptr %before\n  %value ="),
        body.replace("  %value =", "  call void @change(ptr %where)\n  %value ="),
        body.replace("load i64, ptr %after", "load volatile i64, ptr %after"),
        body.replace("load i64, ptr %before", "load i32, ptr %before")
            .replace("i64 %n", "i32 %n")
            .replace("i64 %saved", "i32 %saved"),
    ] {
        assert_eq!(left(&changed), BTreeSet::from([1]), "{changed}");
    }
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
fn digit_count() {
    let asked = FxHashSet::from_iter([1]);
    let body = include_str!("fixtures/digits.ll");
    assert!(bounds_proof::unproved(body, &asked, f64::INFINITY).is_empty());

    for changed in [
        body.replace("%start, 1000", "%start, 1001"),
        body.replace("%i, 2", "%i, 1"),
        body.replace("%digit, 10", "%digit, 9"),
        body.replace("%pad, i64 0", "%pad, i64 %value"),
    ] {
        let left = bounds_proof::unproved(&changed, &asked, f64::INFINITY);
        assert_eq!(left, BTreeSet::from([1]), "{changed}");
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

// A stack that is empty only while there is something to push. The
// claim is one thing or another, and neither holds each time by itself.
// In the second file clang has moved it to the end of the loop, as a
// test of the two next values joined by an or.
#[test]
fn claim_of_one_thing_or_another() {
    let asked = FxHashSet::from_iter([1, 2]);
    let unproved = |body: &str| bounds_proof::unproved(body, &asked, f64::INFINITY);
    let head = include_str!("fixtures/claim.ll");
    let latch = include_str!("fixtures/claim-latch.ll");
    assert!(unproved(head).is_empty());
    assert!(unproved(latch).is_empty());

    // The last entry can go with nothing to push.
    let stays = "br i1 %last, label %done, label %latch";
    for body in [head, latch] {
        assert_eq!(
            unproved(&body.replace(stays, "br label %latch")),
            BTreeSet::from([1])
        );
    }
    // Nothing to push at first.
    let start = head.replace("  call void @llvm.assume(i1 %some)\n", "");
    assert_eq!(unproved(&start), BTreeSet::from([1]));
    let start = latch.replace("[ 1, %entry ]", "[ 0, %entry ]");
    assert_eq!(unproved(&start), BTreeSet::from([2]));
    // Without the claim, nothing says to look for it.
    for (body, claim, to) in [
        (
            head,
            "br i1 %neither, label %bad1, label %claimed",
            "br label %claimed",
        ),
        (
            latch,
            "br i1 %neither, label %bad1, label %head",
            "br label %head",
        ),
    ] {
        assert_eq!(unproved(&body.replace(claim, to)), BTreeSet::from([2]));
    }
}

// A constant mask keeps whole fields of a register: bits below an index
// bound are clear, two masks of one flag byte share its bits, and a
// shifted or truncated copy has the fields of what it was made from.
// The even tests are near misses: one more value, no bound on the top
// bits, a mask of another bit, and a copy shifted by another amount.
#[test]
fn masked_fields() {
    let asked = FxHashSet::from_iter(1..=10);
    let body = include_str!("fixtures/fields.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([2, 4, 6, 8, 10]));

    // A counter that leaves the loop once a masked bit is set. The step
    // to 256 is reached, so its test has to stay.
    let asked = FxHashSet::from_iter(1..=3);
    let body = include_str!("fixtures/fields-loop.ll");
    let left = bounds_proof::unproved(body, &asked, f64::INFINITY);
    assert_eq!(left, BTreeSet::from([2]));
}

// The tests left in a fixture of several functions.
fn left_in(text: &str, asked: &FxHashSet<usize>) -> BTreeSet<usize> {
    let mut left = BTreeSet::new();
    let mut rest = text;
    while let Some(start) = rest.find("define ") {
        let end = start + rest[start..].find("\n}").expect("unclosed function") + 2;
        left.extend(bounds_proof::unproved(
            &rest[start..end],
            asked,
            f64::INFINITY,
        ));
        rest = &rest[end..];
    }
    left
}

// A way into a block can hold what no register there records. The
// near misses lack the test on one way, ask for one less, and ask at a
// loop head about the way into the loop alone.
#[test]
fn ways_into_a_block() {
    let asked = FxHashSet::from_iter(1..=5);
    let left = left_in(include_str!("fixtures/ways.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 4, 5]));
}

// A count rounded up to bytes and words. The near misses take half as
// many bytes, and drop the limit that keeps a mask from losing bits.
#[test]
fn rounded_shifts() {
    let asked = FxHashSet::from_iter(1..=5);
    let left = left_in(include_str!("fixtures/shifts.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 5]));
}

// A product divided by a constant is bounded by one factor where the
// other is at most the constant. The near misses have a factor one
// more than that, or twice as much, and ask for less of what may be 0.
#[test]
fn quotients_of_products() {
    let asked = FxHashSet::from_iter(1..=7);
    let left = left_in(include_str!("fixtures/quotients.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 4, 6]));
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
    // Each worker can run a separate clang process. Keep the usual
    // cap of four, but respect a smaller worker budget for the tests.
    let workers = std::env::var("RAYON_NUM_THREADS")
        .ok()
        .and_then(|n| n.parse::<std::num::NonZeroUsize>().ok())
        .map_or(4, |n| n.get().min(4));
    let pool = rayon::ThreadPoolBuilder::new()
        .num_threads(workers)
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

// A number with one bit set is two to the count of its trailing zeros.
// The near misses count the zeros of a number of any bits, of another
// number than the one with one bit, and of a number with two bits.
#[test]
fn single_bits() {
    let asked = FxHashSet::from_iter(1..=5);
    let left = left_in(include_str!("fixtures/single-bit.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 3, 5]));
}

// What clang makes of a test for a product or a sum that wraps: whether it
// did, and the product or sum where it did not. The near misses have a
// factor of any size, use the product where it may have wrapped, and add
// two numbers that come to one more than 64 bits hold.
#[test]
fn sums_and_products_that_wrap() {
    let asked = FxHashSet::from_iter(1..=7);
    let left = left_in(include_str!("fixtures/overflow.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 4, 6]));
}

// Signed minimums and maximums are the unsigned ones of numbers that
// are not negative, and a parameter is within its type and the range
// that it must be in. The near misses have a range that poison may be
// outside of, a range that wraps, a minimum and a maximum of what may
// be negative, two numbers of 64 bits, and a count of 64 bits.
#[test]
fn signed_least() {
    let asked = FxHashSet::from_iter(1..=11);
    let left = left_in(include_str!("fixtures/signed-least.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 3, 4, 7, 9, 11]));
}

// A signed division or shift of a number that is not negative is the
// unsigned one. The near misses divide and shift what may be negative,
// and divide by a negative number.
#[test]
fn signed_halves() {
    let asked = FxHashSet::from_iter(1..=5);
    let left = left_in(include_str!("fixtures/signed-halves.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 3, 5]));
}

// A constant shifted by a register that is at most s is at most the
// constant shifted by s, and a number below two to the j has all but
// j leading zeros. The near misses have one more entry than a mask
// covers, a shift that loses the constant, a shift that nothing
// bounds, and one leading zero more than there may be.
#[test]
fn shifted_constants() {
    let asked = FxHashSet::from_iter(1..=7);
    let left = left_in(include_str!("fixtures/shifted-constants.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 4, 5, 7]));
}

// A choice of a constant or a value that is not the constant was made
// where the condition chose the value. The near misses are a choice
// that is the constant, which the value may be too, and a constant
// other than the one that the choice is tested for.
#[test]
fn selected_constants() {
    let asked = FxHashSet::from_iter(1..=4);
    let left = left_in(include_str!("fixtures/chosen-constants.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 4]));
}

// A mask of a register with constant bits set beside its own keeps
// fields of the register and the constant bits that it covers. The
// near misses are a constant bit that the mask drops, bits set that
// the register may have too, and a difference that is there.
#[test]
fn disjoint_masks() {
    let asked = FxHashSet::from_iter(1..=5);
    let left = left_in(include_str!("fixtures/disjoint-masks.ll"), &asked);
    assert_eq!(left, BTreeSet::from([2, 3, 5]));
}

#[test]
fn reader_checks() {
    let asked = FxHashSet::from_iter(1..=12);
    let body = include_str!("fixtures/reader.ll");
    let left = BTreeSet::from([2, 4, 6, 10, 11]);
    assert_eq!(left_in(body, &asked), left);

    // A shift may lose the high bits, nonadjacent widths need a different
    // multiplier, and an alignment mask may clear a significant high bit.
    for (before, after, open) in [
        ("shl nuw i64 16", "shl i64 16", 5),
        ("i64 3, i64 2", "i64 4, i64 2", 7),
        ("2097152", "2097153", 12),
    ] {
        let mut expected = left.clone();
        expected.insert(open);
        assert_eq!(left_in(&body.replace(before, after), &asked), expected);
    }
}
