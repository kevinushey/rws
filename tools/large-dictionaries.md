# Large character dictionaries

Compact mode tries a larger dictionary when ordinary local dictionaries
are ineligible. Set `RWS_LARGE_DICTIONARIES=0` to disable this in compact
mode or `RWS_LARGE_DICTIONARIES=1` to try it in balanced mode. The writer
estimates the savings of keeping every label or only those used at least
two, four or eight times. Estimates charge packed indices and framing,
and cancel the first occurrence of each label. They approximate global
reference widths and cannot predict every gain from Zstandard.

Up to 16,384 labels cover each region of 65,536 rows. A short column uses
one region. Rare values follow the indices in row order. An unprofitable
first region falls back to ordinary references for the whole column.
Older readers reject streams using this experiment at the header.
