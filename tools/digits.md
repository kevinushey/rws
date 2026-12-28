# Strings that spell whole numbers

Identifiers are often character vectors of numbers: the 15-digit census
blocks of `commutes`, the zero-padded codes of `hospital_events`, the
node names that igraph makes for `email_network`, and the Ensembl exons
of `rna_seq`, which are `ENSE` and 11 digits. Written as numbers they
can be packed, predicted from their neighbours or from another column,
and looked up in the histories of numeric columns
([#648](https://github.com/kevinushey/rws/issues/648)).

[PIDS](https://doi.org/10.14778/3380750.3380761) finds a pattern in a
string column and splits it into parts with encodings of their own.
rws recognizes one pattern, with a single number in it.

## The layout

A marker takes the place of the vector's length. After it come the
least number of digits and whether strings repeat, the text before and
after the number (up to 64 ASCII bytes each), and an ordinary integer
or double item. The numbers have at most 15 digits, which a double
holds exactly. NA stands for a missing string.

A number is written with zeros in front up to the least number of
digits. The writer takes the shortest string for that number, so `007`
and `1234` can share a column. `7` and `007` cannot, and neither can
any string of another form. One such string keeps the whole column as
it was.

Later vectors refer to the strings by ID. Giving each row an ID, as
[timestamps](timestamps.md) do, made `commutes` 6.5% larger in balanced
mode, because references to later strings became longer. Where strings
repeat, only the first use of each number takes one. The reader needs
a table from numbers to strings for that, which also saves it making
the same string twice.

A number times a constant picks the slot where the reader starts to look
for it, which keeps lookups short where numbers are consecutive or evenly
spaced. Numbers can be picked that all start at one slot (#717), and
some spacings, such as 2,584, are bad too. Once lookups go on to more than
eight other slots a row, the table is filled again by a seed that each
process chooses for itself. Only the reader has this table, so files do
not depend on the seed.

## When to try it

For vectors of 1,024 to 1,048,576 elements, 32 strings have to share a
shape. Up to 8,192 strings are sampled, and more than 1,024 of them have
to be distinct, or half of a sample under 2,048. They are left as they are if all of them are in the stream
already and the references are in order. The sample takes a row at
random from each of its steps. At even steps, a sequence of 20,011 ids
repeated over 2^20 rows looked like a column without repeats, and the
compact file was nine times the size.

The trial then parses the column and compares two sizes:

- the numbers, in the layout chosen for a numeric vector
- the text of each distinct string, with string planes and references to
  known strings, plus the smaller of references and indices for the rows
  that repeat them

Compressing all of a long text column to turn it down costs more than
the numbers do. The text is measured from four blocks spread along the
column, and the repeats from up to 65,536 rows. In compact mode
that block can match the references before it, as the text prefix does.
A sequence of labels that comes round again costs next to nothing there
and nearly its full size as numbers. The numbers have to win by 5% of a
sampled size, and by 32 bytes for the marker.

The trial comes ahead of the dictionaries. For 72,000 labels
`code00000` to `code17219` next to their key, compact mode took 108,129
bytes with a dictionary coded from its contexts and 97,344 with numbers.

## Measurements

R 4.6.1, bundled Zstandard, writer `e4627c1`, on an Apple M4 Pro. The
defaults against `RWS_DIGITS=0` on the same build:

| Workspace | Mode | Off (bytes) | On (bytes) | Saved |
|:--|:--|--:|--:|--:|
| `commutes` | Balanced | 1,656,127 | 1,315,955 | 20.54% |
| `commutes` | Compact | 983,779 | 847,195 | 13.88% |
| `hospital_events` | Balanced | 635,913 | 561,446 | 11.71% |
| `hospital_events` | Compact | 231,230 | 191,654 | 17.12% |
| `email_network` | Balanced | 1,207,495 | 1,187,124 | 1.69% |
| `email_network` | Compact | 1,092,010 | 1,071,046 | 1.92% |
| `rna_seq` | Balanced | 18,054,959 | 17,699,115 | 1.97% |
| `rna_seq` | Compact | 17,663,586 | 17,318,668 | 1.95% |
| `health_records` | Balanced | 3,101,229 | 3,097,698 | 0.11% |
| `health_records` | Compact | 1,964,274 | 1,960,643 | 0.18% |
| `github_events` | Compact | 2,962,403 | 2,957,990 | 0.15% |

No other file of the 29 changed.

For a column of 2^20 rows, the writer holds up to 8 MiB of numbers, and
8 MiB of row and label positions if strings repeat. The reader holds the
numbers, and a table of up to 32 MiB if they repeat.

## Scorecard

The [codec scorecard](codec-scorecard.md) ran five rounds in both modes
across all 29 workspaces, with the switches under test restricted to
`RWS_DIGITS`. All round trips passed. Other work was running, and the
default against itself was over the limit in both modes (a save p95 of
6.75% in balanced mode and 6.91% in compact), so the elapsed times
cannot settle the save test. The last two columns count the instructions
of the process instead, for in-memory saves and loads of the same
workspaces, the fewer of two rounds.

| Mode | Total saved | Extra ms/MiB | Save p95 | Load | Save p95, instructions | Load, instructions |
|:--|--:|--:|--:|--:|--:|--:|
| Balanced | 0.414% | 16.12 | 6.15% | 1.63% | 0.52% | -0.26% |
| Compact | 0.352% | -34.23 | 6.64% | 2.12% | 0.28% | 0.73% |

By the instructions, both modes pass. The largest increase in a save
that gained less than 1% was 1.70% for `github_events` in balanced mode.
