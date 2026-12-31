# How rws compresses data

Suppose an electricity meter reads 100,000 units. An hour later it reads
100,003. If you know the first reading, what do you need to know to
recover the second? Just that we used three units.

Many of the ways rws saves space follow the same rule.

**Original value = prediction + correction**

The prediction can be as simple as yesterday’s temperature or as
involved as a calculation R made while fitting a model. The better the
prediction, the less there usually is to write down. Even a bad guess
works if we keep the exact correction.

A *codec* is a pair of recipes, one for writing data and one for reading
it back. Some codecs make predictions. Others give short names to
repeated values, group similar numbers together or reuse data from
earlier in the file. We’ve used tiny examples so you can do the decoding
by hand. Describing the recipe itself takes space, so most of these
methods need much more data to pay off.

## What changed since the last reading?

**Integer differences** (`RWS_DELTA`) use
`step = current reading - previous reading`. Store the first reading,
then each step.

    Hour           1        2        3        4        5
    Reading   100000   100003   100005   100009   100010
    Stored    100000       +3       +2       +4       +1

To recover the fourth reading, start at 100,000 and add 3, 2 and 4. The
answer is 100,009. The reader can continue from there by adding 1.

Suppose we use between zero and five units each hour. A *bit* is a
choice between 0 and 1. Three bits give us eight combinations, enough to
cover the six possible steps. R uses 32 bits for each integer reading.
There are eight bits in a byte.

For 65,536 readings, the 65,535 steps alone would take 24,576 bytes (24
KiB) at three bits apiece, rounding up to a whole byte. Here’s how close
rws came in one example. We used R 4.6.1 and rws revision `f1c4e58` with
the bundled Zstandard compressor. You can reproduce the comparison with
this code.

``` r

library(rws)
set.seed(47)
reading <- cumsum(sample.int(6, 65536, replace = TRUE) - 1L)

size <- function(mode) {
  bytes <- rws_serialize(reading, compress = mode)
  stopifnot(identical(rws_unserialize(bytes), reading))
  length(bytes)
}

vapply(c("none", "fast", "balanced", "compact"), size, integer(1))
```

| Mode     | Bytes for the whole object | How rws stored the readings           |
|:---------|---------------------------:|:--------------------------------------|
| None     |                    262,188 | Original integers                     |
| Fast     |                     66,766 | Shuffled bytes and Zstandard          |
| Balanced |                     24,650 | Packed integer differences            |
| Compact  |                     24,320 | Prediction from the preceding reading |

Two methods found the same pattern. Balanced mode packed the steps into
three bits each. Compact mode used the previous reading to predict the
next, then compressed the bytes of the corrections. That saved another
330 bytes on this particular sequence. The exact sizes and the methods
that win can vary between builds.

### How the writer chooses

The writer can recognize relationships between whole vectors, such as
two columns that contain the same data. It divides the remaining data
into *blocks* of up to 256 KiB. It compares the sizes of the encodings
it tries, including the headers that tell the reader how to undo them.
It can leave a block as it is if compression would make it larger.

Fast mode can reuse a choice on similar blocks. Balanced mode, the
default, also samples the data to decide which other ideas to try.
Compact mode searches more extensively. Sampling can miss a saving. It
never determines which values the reader gets back. All the encodings
are **lossless**.

The names beginning with `RWS_` below are switches for individual
trials. You can leave them alone. See [Choosing a compression
mode](https://kevinushey.github.io/rws/articles/compression.html) for
advice on saving your own data and [Encodings and what they
save](https://kevinushey.github.io/rws/articles/encodings.html) for the
switches, limits and measurements.

## How many bits does a number need?

### Pack a narrow range

**Bit packing** uses `value = minimum + offset`. If the values run from
1,000 through 1,003, we can subtract 1,000 from every one of them.

    Value      1000   1002   1001   1003   1000
    Offset        0      2      1      3      0
    Bits         00     10     01     11     00

Each extra bit doubles the number of choices. To cover `n` choices with
equal-length codes, take `log2(n)` and round up to a whole number. Four
choices take two bits. If every value is the same, the minimum and the
length tell us everything. We need zero bits per element.

**Decimal packing** uses `value = whole number / power of ten`. Prices
of 12.34, 12.36 and 12.39 become 1,234, 1,236 and 1,239 cents. Now the
offsets are 0, 2 and 5. The reader adds 1,234 and divides by 100. The
writer checks that the division gives back exactly the bits R used for
each original price. In compact mode rws can also take integer
differences between successive prices in cents.

**The outlier plan** takes a few unusual values out of the range.
Suppose the readings are 19, 20, 21 and occasionally 999,999. Two bits
still suffice if we give the first three readings codes 0, 1 and 2 and
let code 3 stand for 999,999. A *double* is R’s usual 64-bit
representation of a number. Packed doubles can keep up to three distinct
exceptions this way, including a missing value (`NA`) or negative zero.

**Subdivision** gives each stretch of values its own range. Take
`10, 11, 10, 9000, 9001, 9001`. The first half needs a base of 10 and
the second a base of 9,000. With those two bases we need only one bit
per value. The split pays off when it saves more than the extra headers
cost.

### Find the units the data came in

**A grid of products and ratios** (`RWS_GRID`) uses
`value = count / divisor` or `value = count × step`. Thirds don’t have
short decimal expansions. But we can store one third, two thirds and
five thirds as the counts 1, 2 and 5 with a common divisor of 3. The
reader repeats the original operation. That detail matters because on a
computer `3 * 0.1` and `3 / 10` can differ in the last bit.

**Per-element scales** (`RWS_SCALES`) use `value = digits × 10^power`.
Each value gets its own power, just as in scientific notation.

|   Value | Digits | Power | Where to move the decimal point |
|--------:|-------:|------:|:--------------------------------|
| 0.00123 |    123 |    −5 | Five places left                |
|    12.3 |    123 |    −1 | One place left                  |
|  12,300 |    123 |     2 | Two places right                |

The numbers span a wide range, but the digits repeat. rws packs the
digits and compresses the powers separately.

### Keep only the precision the data already have

**Float32 values** (`RWS_FLOAT32`) must pass a round trip from 64 bits
to 32 bits and back. Weather data often come from files of 32-bit
numbers that R expands to doubles. For example, 1.5 fits in either
format exactly. R’s double for 0.1 would change if we shrank it to 32
bits. rws checks each value and can give one distinct exception, often
`NA`, a special code.

To compare two such numbers, rws gives each possible bit pattern an
integer *key* ordered by the value it represents. Imagine numbering the
marks on a ruler, even where the spaces between marks vary. rws can
store the keys or the steps between them.

**Float32 strides** (`RWS_FLOAT32_STRIDES`) use
`step = key here - key one stride back`. Suppose a weather station
records two readings a day, in this order.

                 Mon am   Mon pm   Tue am   Tue pm   Wed am   Wed pm
    Temperature      12       22       12       22       12       22

With a stride of two, each morning is compared with the previous
morning. All four steps after Monday are zero. The dimensions of an
array tell rws which strides might be useful.

**Float32 decimals** (`RWS_FLOAT32_LATTICE`) are for measurements that
were kept to a decimal place before they went into a file of 32-bit
numbers, such as 283.1 and 283.2 degrees. Neither is exact in 32 bits,
and the keys of the two nearest floats are 3,277 apart, where the next
pair of tenths may be 3,276 apart. rws stores 2831 and 2832 instead,
which are always one apart, and checks that dividing each by ten and
rounding to 32 bits gives back the value it had.

**Decimal prediction** (`RWS_DECIMAL_PREDICTION`) takes prices such as
12.50, 12.52 and 12.51 and uses their values in cents. The writer can
then store the first price and steps of 2 and −1. It checks that
dividing by 100 gives the original values down to the last bit.

**Ordered doubles** (`RWS_ORDERED`) use the same numbering idea at full
precision. The writer samples both the steps between keys and the
changes in those steps. It tries the steps unless the changes take
clearly fewer bits, or neither where both look too large.

    Keys               100   110   121   133   146
    Steps                     10    11    12    13
    Changes in steps                 1     1     1

Starting with a step of 10, add one to the step each time, then add that
step to the previous key. This works well for nearly ordered
measurements such as timestamps recorded to fractions of a second. The
arithmetic operates on integer keys, so even the last bits of each
double survive.

## What repeats?

### Repeated values

**A palette** (`RWS_PALETTE`) gives each distinct number a short code,
starting at zero. With just three numbers, we can use two bits per entry
even if the numbers themselves have many decimal places.

    Code           0         1         2
    Palette     3.14159   9.80665   2.71828

    Codes          0         1         0         2
    Values      3.14159   9.80665   3.14159   2.71828

The palette can hold up to 2,048 distinct values. How often they repeat
matters because the file has to include the palette too.

**Numeric runs** (`RWS_RLE`) describe a stretch of equal values by its
value and length. The reader expands each pair in turn.

    Values        7        2        9
    Lengths       5        3        4
    Result    7 7 7 7 7   2 2 2   9 9 9 9

Long runs help even when no single value accounts for most of the block.
The lengths and the values each get their own compression.

### A few exceptions

**Dominant values** (`RWS_DOMINANT`) use one value as the default if it
accounts for at least two thirds of the block. For a sensor that usually
reads zero, count the zeros before each measurement.

    Readings       0 0 0 8 0 0 0 0 4 0 0 0
    Gaps           3 4
    Measurements   8 4

The reader writes three zeros, an 8, four zeros and a 4. It knows the
total length, so it fills the last three places with zeros.

**Patches** (`RWS_PATCHES`) work when most values fall in a narrow range
and the exceptions can all be different. Pack the usual range, then
replace the values at a short list of positions.

    Unpacked    10   12     10   15   14     10
    Patches               9876             5432
    Result      10   12   9876   15   14   5432

The outlier plan needs one special code for each distinct exception.
Patches can handle up to 1,024 exceptional positions per block.

### Repeated bytes

**Zstandard** looks for stretches of bytes it has already seen. In
`west east west east`, a direction to copy the first nine characters can
supply the last nine. Zstandard also takes advantage of how common
different symbols are. A symbol with probability `p` ideally costs about
`-log2(p)` bits. An outcome with a one-in-two chance carries one bit of
information, a one-in-eight chance three.

**Byte shuffling** puts the same part of each number together. Imagine
three four-byte integers that differ only in the first byte, with
letters standing for individual bytes.

    In memory       A B C D    E B C D    F B C D
    Shuffled        A E F    B B B    C C C    D D D

Now Zstandard can see the repeated bytes together. Each group is called
a *plane*. The reader takes one byte from each plane to rebuild each
number. If entire doubles repeat, leaving their eight bytes together can
make the longer match easier to find. rws tries that too.

**Byte alignment** (`RWS_ALIGN`) can save space by adding bits. Suppose
a packed value takes six bits. Copies of that value can start at
different places inside a byte, so the surrounding bits change what
Zstandard sees. Padding each code to eight bits makes every copy of the
same code look like the same byte. The extra bits earn their keep if the
compressed result shrinks.

## What does another column tell us?

### Predict a value

**Prediction** (`RWS_PREDICT`) tries four rules. Each uses something the
reader already knows by the time it reaches a value.

| Rule | Relationship | Example |
|:---|:---|:---|
| Adjacent values | Current = previous + step | A meter goes from 1,000 to 1,003 with a step of 3. |
| Common stride | Value = count × common unit | 3,600, 10,800 and 7,200 seconds are 1, 3 and 2 hours. |
| Column difference | Prediction = first column − second column | At minute 605 a flight due at minute 600 is five minutes late. |
| Keyed lookup | Prediction = last value seen for this key | Two flights with the same aircraft registration usually have the same aircraft model. |

The first three use arithmetic. For the lookup, rws records which bits
of the prediction to flip. This operation is called *exclusive or*, or
XOR. Suppose the prediction is 3 and the answer is 2.

    Prediction   011
    Flip         001
    Answer       010

A 1 in the middle line says to change that bit. A 0 says to leave it
alone. A perfect prediction gives a row of zeros. The reader can still
restore the answer exactly when every bit of the guess is wrong.

**Group lookup** (`RWS_GROUP_LOOKUP`) makes an extra search for reliable
keys. With thousands of aircraft, a sample of flights may include very
few repeat registrations. If the repeats agree on the model, that can be
enough to try the lookup on the whole block. The rows stay in their
original order.

### Recognize a calculation

**Linear prediction** (`RWS_LINEAR`) uses
`value = slope × earlier value + correction`. Suppose the width of a
part is usually half its length.

    Length       100   120   140   160
    Half length   50    60    70    80
    Width         51    59    70    81
    Correction    +1    -1     0    +1

Store the slope once. The reader can multiply each length by 0.5 and add
the small correction for that row.

**Mixed radix** (`RWS_RADIX`) takes advantage of the two ways we count
minutes. In a clock time written as HHMM, the number is
`100 × hour + minute`. In minutes since midnight, it is
`60 × hour + minute`.

    Clock time        1358   1359   1400   1401
    Total minutes      838    839    840    841

The jump of 41 becomes a step of one. To recover 1400, divide 840 by 60.
That gives 14 hours and zero minutes left over. The same conversion can
help predict a delay from two clock times.

**Derived columns** (`RWS_DERIVED`) use a calculation on one or two
earlier columns at their original precision. A whole column can often be
described by a short rule and very few corrections.

| Calculation | Example |
|:---|:---|
| Whole quotient or remainder | Dividing 1345 by 100 gives hour 13 and remainder 45. |
| Multiply and add | Degrees Fahrenheit = 1.8 × degrees Celsius + 32. |
| Add or subtract | Fitted value = observed value − residual. |
| Divide | Batting average = hits / times at bat. |
| Take a logarithm | Log price = log(price). |
| Subtract the logarithm of an earlier row | Daily return = log(price) − log(price the day before). |
| Subtract or divide by a repeating table | For each station, subtract that station’s mean from every reading. |

In the last case rws can store a small table of means once and reuse it
each time the stations come around. It can also use both the centers and
scales from R’s [`scale()`](https://rdrr.io/r/base/scale.html). For all
these calculations the reader repeats the arithmetic and applies the
recorded bit flips. Even if the predicted and actual numbers differ only
in the last bit, the original survives. Where a value needed for the
calculation is missing, rws can predict a missing result too
(`RWS_MISSING_TERMS`).

Logarithms (`RWS_LOG`) need more care, because computers don’t all agree
on the last digit of [`log()`](https://rdrr.io/r/base/Log.html). rws
carries its own [`log()`](https://rdrr.io/r/base/Log.html),
[`log1p()`](https://rdrr.io/r/base/Log.html),
[`log2()`](https://rdrr.io/r/base/Log.html) and
[`log10()`](https://rdrr.io/r/base/Log.html), which give the same number
everywhere, and stores the few values where your R returned a neighbor.

### Learn what is likely

**Column contexts** (`RWS_CONTEXTS`) estimate the chance of a value
given what we already know about the row. Suppose half the lengths in a
catalog use meters and half use centimeters. Either unit is equally
likely until we look at the product column.

| Product         | Meters | Centimeters |
|:----------------|-------:|------------:|
| Rolls of fabric |     99 |           1 |
| Zippers         |      1 |          99 |

Knowing the product lets us guess the unit correctly 99 times out of
100. The occasional roll measured in centimeters still has to come back
exactly.

Recall the ideal cost of `-log2(p)` bits for an outcome with probability
`p`. With equally likely units, each choice costs one bit. With the
product known, the common choice costs about 0.014 bits and the rare
choice about 6.64. Averaged over the table, that’s about 0.08 bits per
unit. This average is called *conditional entropy*.

How can we spend a fraction of a bit? A technique called *range coding*
encodes many choices together. rws keeps counts for combinations of
earlier columns and can include the previous row’s value too. It uses
those counts to spend fewer bits on likely outcomes and more on
surprises. The reader updates the same counts as it goes, so the file
can leave out the count tables.

**Column steps and differences** (`RWS_CONTEXT_STEPS`) apply that idea
to changes. A day’s appointments can have hundreds of different end
times but just a few durations. With `duration = end - start`, the
reader can decode 15 or 30 minutes and add it to the known start time.
For an event log, it can decode the time since the previous event
instead.

**Column order** (`RWS_COLUMN_ORDER`) can put a predictor first. Suppose
we record arrival times in minutes after midnight. A flight usually has
the same scheduled time, but its actual arrival varies.

    In R       flight   actual   scheduled   delay
                 123      607         600       7
    On disk    flight   scheduled   delay   actual
                 123         600       7      607

In the second order the flight helps predict the schedule. By the time
we reach the actual arrival, we know the delay is seven minutes and can
predict 600 + 7 = 607. We still code any exceptions. The file records
which columns moved so the reader can put the actual arrival back in the
second position.

## Which parts of a table can we reuse?

**Scattered changes** (`RWS_CHANGES`) start with the rule
`new value = old value`. If you save a dataset before and after cleaning
it, the two versions might differ only where you replaced suspect
measurements with `NA`.

    Original    10  12  10000  14  15  9999
    Cleaned     10  12     NA  14  15    NA

The reader copies the earlier values, skips two, replaces one, skips two
more and replaces one. Both replacements are the same, so one copy of
`NA` suffices.

**Missing masks** (`RWS_MISSING_MASKS`) reuse the answer to a different
question. Which rows have missing values? Suppose two sensors went
offline together.

    Temperature   20  NA  22  NA  24
    Humidity      60  NA  65  NA  70

The reader can recover the missing positions from the temperature
column. For humidity, a reference to that pattern and the three numbers
60, 65 and 70 supply the entire column.

**Row maps** (`RWS_ROW_MAPS`) use `subset = original[rows, ]`. Suppose
we’ve saved a table of flights, then a second table of the longest
delays in decreasing order.

| Row in original | Flight number | Delay in minutes |
|----------------:|--------------:|-----------------:|
|               1 |           310 |               45 |
|               2 |           127 |                0 |
|               3 |           208 |               75 |
|               4 |           412 |               30 |

The row numbers `3, 1, 4` recover both `208, 310, 412` and `75, 45, 30`.
The same selection can serve many matching numeric columns. If the rows
stay in their original order, a single bit per source row can say
whether to keep it.

**Character row maps** (`RWS_STRING_ROW_MAPS`) use the same row numbers
for text. If the table also has each flight’s airline, the numeric
columns have already found rows `3, 1, 4`, and the airlines of the
second table are those of the same rows in the first.

## What patterns do strings and records contain?

### Give repeated labels short names

**Local string dictionaries** give each label a short code within one
column. rws already gives strings numbers as it encounters them in the
workspace. A column containing only London, Paris and Berlin can give
those cities local codes 0, 1 and 2, however large their original
numbers were. Each code then fits in two bits. An ordinary local
dictionary can hold up to 4,096 labels.

**Large dictionaries** (`RWS_LARGE_DICTIONARIES`) give each region of up
to 65,536 entries its own dictionary with room for up to 16,384 labels.
A sales table organized by country might have a different set of popular
products in each region. The writer can give frequent products short
codes and write the rare ones separately.

**String deltas** (`RWS_STRING_DELTAS`) use
`step = current string ID - previous string ID`. A filtered copy of a
customer list might refer to strings 90001, 90002, 90005 and 90006 in
the original table of strings. After 90001 the reader needs just the
steps 1, 3 and 1 to recover the IDs. The names themselves can look
completely unrelated.

### Store the number that a string spells

**Digit strings** (`RWS_DIGITS`) are identifiers such as `100482`,
`00417` or `ENSE00001484009`: a whole number of up to 15 digits, perhaps
with the same text before or after it in every row. The writer keeps
that text once, along with the least number of digits, and stores the
numbers themselves. The integers can then use anything in this article
that suits integers, from packing into fewer bits to the difference from
another column.

The spelling has to be recoverable. A column with both `7` and `007`
keeps its strings, and so does one with a single entry of another form,
such as `1e+05` or `n/a`. Missing strings become missing numbers.

### Count seconds between dates

**Timestamp strings** (`RWS_TIMESTAMPS`) have the exact layout
`YYYY-MM-DD HH:MM:SS`. The strings `1969-12-31 23:59:59` and
`1970-01-01 00:00:00` become the integers -1 and 0. The writer counts
86,400 seconds per day so the result is independent of the local time
zone. Missing strings use the missing integer.

Balanced and compact modes try this on columns with many different
timestamps. If any entry has an invalid date, fractional seconds or a
value outside the signed integer range, the whole column keeps its
ordinary string encoding.

**Date strings** (`RWS_DATES`) have the exact layout `YYYY-MM-DD`. The
writer splits each date into its year and its day within the year,
counting from zero.

    Date       2004-04-02   2004-09-10   2010-09-13
    Year             2004         2004         2010
    Day                92          253          255

A single count of days would hide both patterns that dates tend to have:
a few years that come up again and again, and a season that every year
shares. Compact mode tries this on columns with too many different dates
for a dictionary. A partial date such as `2014-01` or one that doesn’t
exist, such as `2023-02-29`, keeps the whole column as strings. A
missing or empty string doesn’t.

### Group similar bytes

**String planes** (`RWS_STRING_PLANES`) apply byte shuffling to strings
of the same width. Here are the letters and digits of four identifiers,
with the string headers left out.

    Original    ABC001   ABC002   ABC003   ABC004
    By place    AAAA   BBBB   CCCC   0000   0000   1234

Take the third character from each group to get `ABC003`. Phone numbers
and timestamps often have this kind of regular layout.

**Hexadecimal keys** (`RWS_HEX`) have 16 possible digits, so each digit
needs four bits. Two fit in a byte. A 32-digit key therefore takes 16
bytes for the digits. The writer also records upper or lower case and
whether to insert the four dashes of a UUID, a common form of
identifier.

**Stronger text compression** (`RWS_TEXT_ZSTD`) gives Zstandard more
time to find useful matches. The usual compression level is 1. For text
and metadata the writer can also try level 6. R functions with similar
expressions often give that extra search something to find.

**Text prefixes** (`RWS_TEXT_PREFIX`) let Zstandard look back into up to
2 MiB of earlier text and metadata. Suppose one column contains product
identifiers and another contains web addresses ending in those
identifiers. Even if the two columns land in separate blocks, the reader
can copy matching text from the earlier one.

**Records** (`RWS_RECORDS`) group the short numeric fields in a list of
small records by type. For example, each record might contain an integer
ID, a measurement and a yes-or-no flag.

    Records       (1, 12.5, TRUE)  (2, 12.7, TRUE)  (3, 12.6, FALSE)

    IDs            1      2      3
    Measurements   12.5   12.7   12.6
    Flags          TRUE   TRUE   FALSE

Now the measurements can use decimal packing and the flags have only two
values. A map tells the reader where each field belongs among the names,
labels and other parts of the records.

**Adjacent columns** (`RWS_ADJACENT`) use this map when a table has one
short integer column per day. A count often stays still for several days
and sometimes goes down after a correction.

                  Mon    Tue    Wed    Thu
    Counts       1500   1500   1504   1503
    On disk      1500      0      4     -1

The reader adds the changes along the row, then uses the map to put each
count back in its original column. The additions wrap at 32 bits, so
even a missing count survives the trip exactly.

**Lists of row numbers** (`RWS_PARTITIONS`) are what a grouped table
keeps beside its rows: for each group, the rows that belong to it.

    Group         a      b      a      c      b      a

    Rows of a     1      3      6
    Rows of b     2      5
    Rows of c     4

    On disk       1      2      1      3      2      1

Every row is in exactly one group, so the list says no more than the
group of each row does. That takes one small number per row in place of
a row number, and it runs in the order of the table: where the table is
sorted by its groups it is a few long runs, and elsewhere the columns
the groups were made from predict it. The reader counts the rows of each
group and deals the row numbers out again.

## Can we recover a whole vector or matrix?

### Copies and selections

**Equal payloads** (`RWS_DEDUP_PAYLOADS`) rely on exact equality. A
*payload* is the data in a vector, apart from attributes such as its
names. If two separate vectors contain identical bytes, rws can write
those bytes once. The reader gives each vector its own copy and
attributes. When two names already refer to the very same R object, rws
preserves that sharing even with compression turned off.

**Transposed matrices** (`RWS_TRANSPOSE`) follow the rule
`B[i, j] = A[j, i]`. Say a matrix has one row per city and one column
per month. Its transpose has one row per month and one column per city.
If we save both, a reference to the first matrix and instructions to
swap rows and columns can supply all the numbers in the second.

**Matrix selections** (`RWS_MATRIX_SELECTIONS`) use `X[rows, ]` or
`X[, columns]`. If a workspace holds a matrix together with the training
and test sets made from it, rws can store the row numbers of each set.
The reader collects the corresponding rows from the original matrix. The
same idea works for a selection of columns.

### Dictionaries of numbers and rows

**Matrix row dictionaries** (`RWS_MATRIX_ROWS`) give each distinct row a
number. One code per row can describe many columns at once.

    Original rows     Codes          Code   Dictionary row
    1 0 0               0              0        1 0 0
    1 1 0               2              1        1 0 1
    1 0 0               0              2        1 1 0
    1 1 0               2
    1 0 1               1

The second row has code 2, so take `1 1 0` from the dictionary. Sorting
also brings matching entries in the first few columns together, even
when the last column makes every row different.

A **one-column row dictionary** treats a vector as a matrix with one
column. Like a palette, it replaces repeated numbers with codes. It can
cover many blocks at once, so it can capture fitted values that repeat
thousands of rows apart.

**Shared numeric dictionaries** (`RWS_SHARED_DICTIONARIES`) let a second
vector reuse the first vector’s dictionary and add any values it lacks.
If two shops draw on the same price list and one offers an extra price,
that shop needs only the extra price and its own sequence of codes.

For **wide matrices**, `RWS_MATRIX_ROWS` also controls a different way
to lay out the data. Suppose each column is an observation.

    Temperature     20     21     22     20
    Pressure      1000   1001   1002   1000
    Humidity        60     62     61     59

R stores the first column as 20, 1,000, 60, then the second as 21,
1,001, 62, and so on. Storing each row separately gives each measurement
its own narrow range. The reader puts the numbers back in column order.

### Replay a calculation

**Replayed QR matrices** (`RWS_QR`) exploit a calculation made while
fitting a model. When you fit a linear model, R arranges the predictors
in a table called the *model matrix*, usually written `X`. To solve the
equations for the fit, R breaks that matrix into two simpler parts whose
product gives the original, `X = Q × R`. It keeps the results in a
special layout in `fit$qr$qr`.

Suppose the predictors are a yes-or-no indicator, a count and a price.
The input columns are easy to pack. The calculation can turn them into
long fractions that have little in common from one row to the next. How
could we get those fractions back from the inputs?

Below the first few rows, each step adds a multiple of a previously
computed column to the column in progress. A final multiplication
rescales the result. One multiplier describes a step for every row. For
example, if a step says to add twice the earlier column, a row holding 5
with an earlier value of 3 becomes `5 + 2 × 3 = 11`.

rws tries to recover the inputs and multipliers. It keeps the top rows
of the QR matrix and uses the inputs and multipliers to rebuild the
rest. It compares each entry with the original and records any
corrections. If a column needs too many corrections, rws stores it
directly.

The reader can then reconstruct the matrix without fitting the model
again. It checks the result against a checksum of the original matrix.
[Reading a file on another
computer](https://kevinushey.github.io/rws/articles/compression.html#reading-a-file-on-another-computer)
explains how rws recovers the same bits even when the two computers use
different linear algebra libraries.

**Model matrix lookups** (`RWS_QR_LOOKUPS`) shorten the inputs. A model
can’t multiply an airline by a number, so R gives each airline but the
first a column of its own in the model matrix: 1 for that airline’s
flights and 0 for all others. The fit also keeps the airlines
themselves, in a table of the variables it used. So rws writes that
table first. For each column it then stores only which number stands for
which airline, and the reader fills the column in.

    airline          AA  B6  UA  B6
    column for B6     0   1   0   1      AA → 0, B6 → 1, UA → 0
    column for UA     0   0   1   0      AA → 0, B6 → 0, UA → 1

**Replayed fit vectors** (`RWS_FIT`) continue from there. With the
matrix in hand, R computes two more results that have a value for each
observation: the *effects* and the *residuals* of the fit. It starts
from the response and again adds a multiple of one column of the matrix
at each step. The file already holds the response and the matrix, so rws
stores one multiplier per step, and the reader repeats the arithmetic.

On the flight analysis described in [Encodings and what they
save](https://kevinushey.github.io/rws/articles/encodings.html#whole-vectors),
one model’s QR matrix went from 11.4 MB to 0.9 MB, and replaying the
effects and residuals of its models took the file from 8.1 MB to 2.7 MB.
The same question that helped with a single meter reading applies to a
whole model. Given what the reader can work out, how much is left to
write down?

**Computed vectors of glm fits** (`RWS_GLM`) ask it of the rest of the
model. A fit from [`glm()`](https://rdrr.io/r/stats/glm.html) keeps four
vectors with a number for every row of the data: the linear predictors,
the fitted values, the residuals and the weights. Each is a long
fraction, and each follows from something else in the fit.

    linear predictor = 0.25 + 0.1 × visits - 0.02 × price
    fitted value     = exp(linear predictor) / (1 + exp(linear predictor))
    residual         = (response - fitted value) / slope of that curve

The first line is the model matrix times the coefficients, and the
replayed QR matrix already has the model matrix. The other two are
functions that R applies to the linear predictors, and the reader can
apply them too.

One step needs care. Computers don’t all agree on the last digit of
[`exp()`](https://rdrr.io/r/base/Log.html): the answer depends on the
operating system’s math library. So rws carries its own
[`exp()`](https://rdrr.io/r/base/Log.html), one that always returns the
closest possible number, and stores the few values where your R returned
its neighbor. About one value in a thousand needs that. A checksum of
each vector again tells the reader whether it got the same bits.

**Matrix products** (`RWS_PRODUCTS`) replay a simpler calculation. A
principal component analysis turns a table of measurements into
*scores*: each row of the data is multiplied by a table of weights, the
*rotation*, after the mean of each column is taken away.
[`prcomp()`](https://rdrr.io/r/stats/prcomp.html) keeps the scores, the
rotation and the means, and a workspace often still holds the data. The
scores are long fractions again, and there is one for every row and
component.

R adds the columns of the data into each score one at a time. rws does
the same sums in the same order and compares the result with the scores,
bit for bit. If they agree, the file names the data and the rotation and
keeps the means, and the reader multiplies again. A checksum tells it
whether it got the same bits. A different linear algebra library can add
in another order and round differently. Then the comparison fails and
rws stores the scores as usual.
