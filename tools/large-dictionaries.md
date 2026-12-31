# Large character dictionaries

Compact mode tries a larger dictionary when ordinary local dictionaries are
ineligible, one for each region of the column. Set
`RWS_LARGE_DICTIONARIES=0` to disable these in compact mode or
`RWS_LARGE_DICTIONARIES=1` to try them in balanced mode.

A column of a data frame can take a [coded
dictionary](contexts.md#more-labels) instead, which `RWS_CONTEXTS` controls.
The writer decides that first, with the trial of the first region below. If
that puts the regional dictionaries ahead, it is not made again.

For its own dictionaries, the writer estimates the savings of keeping every
label or only those used at least two, four or eight times. Estimates charge
packed indices and framing, and cancel the first occurrence of each label.
They approximate global reference widths, and are made before Zstandard has
seen anything. The writer counts all four thresholds in one pass over the
region, and leaves out the pass if an eighth of the rows, in 48 stretches,
has hardly a string twice.

In a column that is grouped, such as the players of a table by player and
season, a row nearly always has the label of the row before or the next new
one. An index of every label then only stays or goes up by one, and takes
about a bit for each row, far less than its packed width. So where at most one
row in eight breaks that sequence, and most of the labels that repeat are new
to the stream, an index of every label is charged a bit for each row and the
packed width for each break.

If the estimated saving after framing is at least another 32 bytes, the
writer tries the dictionary of the first region. It makes the bytes of a
quarter of the region's rows, from the middle of the region on, or of 4,096
rows if that is more. It makes them with that dictionary and with ordinary
references, and compresses each. In compact mode the references are
compressed against those of the region's rows before them, as the writer
matches text. The dictionary is kept if it comes out smaller. Where most
labels are new to the stream, it may take more, by up to a twenty-fourth of
what its indices do. A grouped region whose references would take at least four
times what its index is charged keeps its dictionary without a trial.

This trial is a closer estimate, and still not the size that is written. It
compresses a block of text in one or two ways where the writer keeps the
smallest of several, counts a string that fills a block at its length, and
allows 32 bytes for the framing of a dictionary. Nor does it see that a string
of 2 MiB leaves later references with nothing before it to match.

A later region gets a second trial, of all its rows, with its references
compressed against those of an earlier region. A region written as ordinary
references gives a good deal to the next if that repeats it, and nothing if
not. So the trial is made of the next region that the estimate would give a
dictionary and where at least one in 16 pairs of neighboring strings is one
of the first region's, or of the region's before it. Regions until then go
by the estimate. What the trial finds holds for the rest of the column,
which either goes on by the estimate or is written as ordinary references. A
region that repeats only another one in between is not found, and has its
dictionary.

The references of the earlier region are a model in that second trial. They
are never written, since that region has its dictionary by then,
and regions without a dictionary or a long string may lie between the
two. The verdict is for the regions after the second one, each of which
does follow ordinary references. The second region itself does not, and
is the one that can be written the wrong way. For a region of 65,536
rows over 5,500 labels in random order that repeats itself, that costs
17.6 kB (7.7%) when the column ends there. Deciding for that region
alone would cost 83 kB (34%) with one more repeat, and 287 kB with
three. The same holds with a region of other strings or a string of
2 MiB after the first region.

Words in the order of a text show why there are trials. References to them
repeat in phrases, which Zstandard takes to far less than their widths,
while the index of a dictionary stays close to its packed size. For the
991,578 words of the complete works of Shakespeare, the estimate alone kept
a dictionary for every region. That made the vector 70.9 kB (4.8%) larger
than ordinary references do when it is saved alone in compact mode, and
the shakespeare workspace of `tools/workspaces.R`, where the words are
already in the stream, 52.5 kB larger. With the trials the workspace has no
such dictionary, and the vector alone has one for its first region. That
makes it 42.8 kB (2.9%) smaller than ordinary references do, of which the
region itself is 5.8 kB. The rest is in the later blocks: a dictionary
writes its labels first, so the most common words get the lowest numbers,
and references to them are shorter from then on. The allowance for new
labels is there for that.

The trials see one column. The index of a dictionary is a block of
packed integers, and it used to cut the text after it off from the text
before it, which a [text prefix](text-prefixes.md#blocks-with-a-filter)
would have matched. In the github_events workspace a dictionary that
saved 2.1 kB on its own column made a later list 64.7 kB larger
([#432](https://github.com/kevinushey/rws/issues/432)). A prefix now
reaches past the index, and large dictionaries make that workspace
10.4 kB smaller where they made it 60.7 kB larger.

Up to 16,384 labels cover each region of 65,536 rows. A short column uses
one region. Rare values follow the indices in row order. An unprofitable
first region falls back to ordinary references for the whole column.
A file with such a dictionary sets feature bit 4, so that a reader
without support for it stops at the header.

## What the trials cost

Until [#827](https://github.com/kevinushey/rws/issues/827) both trials were
of whole regions. In compact mode they and the estimates took about 950
million instructions over the workspaces, to save 60 KiB. These changes brought
that to about 320 million, to save 63 KiB:

- **Part of a region.** A trial of a quarter of the rows takes a third of the
  work, and decides as one of all of them does for nearly every column of the
  workspaces and of the data sets of installed packages. The words of the
  shakespeare workspace lose a dictionary that made it 3.5 KiB larger, and a
  column of `pharmaverseadam::adex` loses one that saved 309 bytes. With an
  eighth of the rows, all of this would cost another fifth less, but
  `Lahman::People` would lose 3.7 kB of the 12.9 kB that it saves. A quarter
  without the rows before it to match favored dictionaries by about 3% for
  words, and by more for phrases, where one column came out 6% larger.
  What this gives up is among words in phrases that repeat: later rows have
  more to match than the first ones, so their references look cheaper than
  those of the region are. The worst of 172 columns made that way is one of
  65,536 words after a vector of the same words. It takes 134,731 bytes, as
  it does without dictionaries, where a trial of the whole region kept one
  and took 110,561. Others are up to 7% smaller than with such a trial.
- **One trial of the first region.** The baseball workspace's `playerID` had
  the same trial twice, to choose between coded indices and regional
  dictionaries, and to write the latter.
- **Fewer second trials.** `playerID` runs by player, so its second region
  repeats nothing of the first. A region that does repeat some of it is
  still tried in full, since it can do so in any of its rows: with a quarter
  of them, a column whose second region repeats half of the first was up to
  25% larger. No column of the workspaces has such a trial. This has a
  price where the second region is new and then comes again: it has its
  dictionary by the time a trial of its first copy turns them down for the
  rest. One region and two copies of another take 360,190 bytes instead of
  343,501, and with a region of `NA` between them and four copies 360,221
  instead of 272,363. Four copies without the `NA` take 360,211 instead of
  547,115.
- **No estimate for keys.** Columns of strings that are nearly all different
  took more than half of the time spent on estimates.

Two things were tried and left out. Raising the 32 bytes would save next to
nothing, as the estimate does not predict what a trial finds: it put
`playerID` of `Lahman::FieldingOF` at 337 bytes, where the dictionary saved
4.4 kB, 9.9% of the table, and three columns that lose at 5.6 to 17 kB. (That
was before [grouped columns](#grouped-columns) like the first had an estimate of
their own.)
Compressing at level 1 would take a third off the work of a trial, but it
favors dictionaries by about 2% of the references, as much as many of them
save.

## Grouped columns

The packed width was charged for every row of a grouped column too, which made
the estimate leave out labels or find no dictionary at all. The players of
`Lahman::AllstarFull` and `Lahman::FieldingPost` had none. With the breaks
counted, large dictionaries save 224.7 kB instead of 160.5 on 54 data sets of
installed packages that have a long character vector, for about half the extra
work. `Lahman::AllstarFull` gets 18% smaller, `CollegePlaying` 16%,
`FieldingPost` 13%, and none of the data sets gets larger. On the workspaces
they save 68.7 kB instead of 64.7. baseball gets 4.3 kB smaller and covid 254
bytes larger. Nearly all of this is in the Lahman tables. The event logs
`eventdataR::hospital_billing` and `sepsis` get 0.5 and 0.7% smaller.

What the numbers in the rule are for:

- **One break in eight rows.** Without this limit the estimate gave
  github_events dictionaries that made it 15.5 kB larger.
- **Labels that are new to the stream.** The orders that a table of order lines
  refers to come in the order that the stream has them in, and references to
  them take little. With 6,000 orders the lines were 1.4 kB (11%) larger with a
  dictionary, which the trial does not see.
- **Four times the cost.** Going without a trial is most of the time saved. At
  twice the cost, `modeldata::tate_text` was 962 bytes (1.4%) larger. Three
  times was enough for everything that was measured.

Trying the same columns in balanced mode was left out. It would make
health_records 4.2% and baseball 2.3% smaller, and the 54 data sets 1.8%, but
on a Ryzen 9 5950X it takes 54 ms (45 to 63) for each MiB that it saves on the
workspaces, where the limit is 25.
