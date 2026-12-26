# Compressing repeated observations in R workspaces

This opt-in codec takes a saved RWS workspace. It needs no analysis
script, source dataset, column names supplied by the caller, trained
weights or external data dictionary. It leaves the R package, the RWS
format and its defaults unchanged.

## Results

The complete `flights` archive was **997,623 bytes**, 2,377 bytes below
one decimal MB. Both encoding and decoding ran with an R library in
which `nycflights13` was unavailable. The installed codec and runtime
are excluded from the file size. The input was the same ten-binding
workspace used by the package benchmark. Encoding took 113 seconds and
restoration took 83 seconds, including compilation in each fresh session.

| Representation | Bytes |
| --- | ---: |
| Original uncompressed RWS | 172,773,248 |
| Original compact RWS | 1,862,870 |
| Arithmetic stream for the table | 971,566 |
| Compressed plan, dictionaries and remaining workspace | 26,012 |
| Signature, checksum and metadata length | 45 |
| Complete panel archive | 997,623 |

On a second workspace containing `Lahman::Salaries` ordered by year and
player, compact mode took 90,299 bytes and the archive took 81,240.
The order was set before saving either file. The restored table passed
`identical()`. The comparison is specific to these inputs. The panel
codec expects long groups of recurring keys, so ungrouped or small
tables often stay in the standard format.

See the [comparison against compact mode](benchmark.md) for archive sizes,
compression ratios, save and load times on the other benchmark workspaces.

## Use

Run from the repository root. Use the same build of rws on both sides.
This experiment uses a C++17 compiler (default `clang++`, or set
`CXX` to an executable) and the `zstd` command with `--patch-from`.
The measured build used R 4.6.1, Apple silicon, Zstandard 1.6.0 and
ggplot2 4.0.5. Install the packages needed by the workspace, including
rlang for plots.

```sh
mkdir -p build/lib
R CMD INSTALL --library=build/lib .
export R_LIBS="$PWD/build/lib"
```

To pack an existing workspace, choose a new output path.

```r
source("tools/panel/codec.R")
codec <- panel_codec()
codec$save("original.rws", "workspace.panel")
file.size("workspace.panel")
```

To restore in a fresh R session, use the same repository root.

```r
source("tools/panel/codec.R")
codec <- panel_codec()
restored <- codec$load("workspace.panel")
rws::rws_save("restored.rws", envir = restored, compress = "none")
```

The loader returns an environment. The optional `envir` argument
chooses where to put the objects. Use a fresh environment. A new save
can have different reference numbers, object order and other byte-level
details. The target is the R workspace and its values.

## How it works

1. The planner considers the largest top-level table by row count.
   It removes column names before searching. It tests mixed-radix times,
   quotient and remainder, sums modulo a day and affine relationships
   with group offsets. It stores exceptions and verifies the reconstructed
   table, including attributes, before trying the arithmetic codec.
2. A run-length search finds panel boundaries. The writer tries one-
   and two-column keys and balances dictionary size against collisions.
   It estimates a repetition period from the overlap between sets of
   observed keys. A binary arithmetic coder records which keys occur
   in each panel and how their other fields change.
3. For measurements, the encoder regresses differences within each key
   on changes in earlier fields. It tries coding values with and without
   centering. Adaptive histograms and a small neural network learn from
   already coded rows. For labels, the writer tries a partition by an
   earlier field and clusters labels with similar co-occurrence counts.
   A conditional choice model scores each candidate by its frequency,
   recency and relationships with the other fields. The file includes
   the partition and clusters. A final permutation restores ties and
   out-of-order rows. Text dictionaries can rotate common endings to
   the front and store the differences between adjacent codes.
4. The decoded table and a complete-case subset provide a Zstandard
   dictionary for the ordinary compact workspace. The encoder tries
   reconstructing components of unweighted linear models from their
   stored model frames and matching numeric columns to predictions of
   those models. Only exact matches are omitted. The reader checks
   their reconstructions. It never evaluates an analysis script.
5. For ggplot objects the codec factors out shared table references and
   ggplot2 method definitions. Blank plots in an isolated environment
   provide a second dictionary for standard package code. Corrections
   and checksums travel with the plot objects. All observations and
   labels needed to recreate the workspace are in the archive.
6. The writer compares complete files, including metadata. When the
   panel trial fails or loses, it saves the smaller of the input and a
   normal compact save. The same loader accepts these ordinary RWS files.

## Tests and limitations

```sh
Rscript --vanilla tools/panel/test.R
Rscript --vanilla tools/panel/check.R original.rws restored.rws
```

The tests exercise synthetic panels, renaming, missing values, skewed
label counts, label rotation, model predictions, plot sharing (when
ggplot2 is installed), corruption detection and fallback. The comparison script
checks tables, model components, environments, plot layers and shared
plot data against a supplied original.

This is experimental software for trusted, ordinary data-analysis
workspaces. The writer and reader compile code, load packages and can
run R methods. Use matching versions of R, rws, analysis packages,
BLAS, compiler and math libraries. Floating-point or package differences
can invalidate the arithmetic stream or the reference serializations.
Keep the original. The tool can use several times the size of the input
in memory and writes temporary files. Avoid active bindings, locked
environments and graphs with unusual cross-object aliases. The separate
plot pass and regenerated columns can change sharing in such graphs.
