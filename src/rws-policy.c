#include <stdlib.h>

#include "rws-internal.h"

/* An explicit switch bypasses the balanced sampling policy so each
   method can be measured in isolation. Fast never runs these trials. */
static rws_search search_method(rws_compression mode, const char* name, rws_search balanced)
{
  if (mode == RWS_FAST)
    return RWS_SKIP;
  const char* value = getenv(name);
  if (value != NULL && strcmp(value, "0") == 0)
    return RWS_SKIP;
  if (rws_is_compact(mode) || (value != NULL && strcmp(value, "1") == 0))
    return RWS_FULL;
  return balanced;
}

static bool try_method(rws_compression mode, const char* name)
{
  return search_method(mode, name, RWS_SKIP) == RWS_FULL;
}

/* Some searches allow only an opt-out in the modes that try them. */
static bool enabled(const char* name)
{
  const char* value = getenv(name);
  return value == NULL || strcmp(value, "0") != 0;
}

/* An index holds positions in a sorted dictionary. In compact mode it
   keeps patches and dominant values, for rows that are nearly
   all a few of the dictionary's; deltas, for rows in a slowly changing
   order; and plain frames, for blocks with runs of equal rows. The rest took about a
   quarter of the time to write a QR matrix, and saved under 1% of an
   index on any input tried; see tools/matrix-rows.md. */
void rws_set_policy(rws_writer* w, rws_compression mode)
{
  w->policy = rws_policy_for(mode);
  w->index_policy = w->policy;
  if (rws_is_compact(mode)) {
    w->index_policy = rws_policy_for(RWS_BALANCED);
    w->index_policy.try_patches = w->policy.try_patches;
    w->index_policy.try_dominant = w->policy.try_dominant;
    w->index_policy.try_delta = w->policy.try_delta;
    w->index_policy.plain_frames = RWS_SAMPLE;
  }
}

rws_compression_policy rws_policy_for(rws_compression mode)
{
  rws_compression_policy policy = { 0 };
  policy.mode = mode;
  if (mode == RWS_NONE)
    return policy;

  policy.try_palette = try_method(mode, "RWS_PALETTE");
  policy.try_scales = RWS_EXACT_DIVISION && try_method(mode, "RWS_SCALES");
  policy.try_float32 = search_method(mode, "RWS_FLOAT32", RWS_FULL) == RWS_FULL;
  /* Compact mode samples strides as balanced mode does, even with the
     switch at 1: trying each one cost more time than it saved on the
     grids in tools/float32.md. */
  policy.try_float32_strides = !policy.try_float32 ? RWS_SKIP :
    search_method(mode, "RWS_FLOAT32_STRIDES", RWS_SAMPLE);
  if (rws_is_compact(mode) && policy.try_float32_strides == RWS_FULL)
    policy.try_float32_strides = RWS_SAMPLE;
  policy.try_delta = search_method(mode, "RWS_DELTA", RWS_SAMPLE);
  policy.try_predict = search_method(mode, "RWS_PREDICT", RWS_SAMPLE);
  policy.try_matrix_rows = search_method(mode, "RWS_MATRIX_ROWS", RWS_SAMPLE);
  policy.try_shared_dictionaries = policy.try_matrix_rows && enabled("RWS_SHARED_DICTIONARIES");
  policy.try_qr = search_method(mode, "RWS_QR", RWS_FULL) == RWS_FULL;
  policy.try_qr_lookups = policy.try_qr && enabled("RWS_QR_LOOKUPS");
  policy.try_fit = search_method(mode, "RWS_FIT", RWS_FULL) == RWS_FULL;
  policy.try_glm = search_method(mode, "RWS_GLM", RWS_FULL) == RWS_FULL;
  policy.try_masks = try_method(mode, "RWS_MISSING_MASKS");
  policy.try_decimal_prediction = mode != RWS_FAST && enabled("RWS_DECIMAL_PREDICTION");
  policy.try_ordered = try_method(mode, "RWS_ORDERED");
  policy.try_group_lookup = policy.try_predict == RWS_FULL && try_method(mode, "RWS_GROUP_LOOKUP");
  policy.try_linear = try_method(mode, "RWS_LINEAR");
  policy.try_row_maps = search_method(mode, "RWS_ROW_MAPS", RWS_FULL) == RWS_FULL;
  policy.try_string_rows = policy.try_row_maps && enabled("RWS_STRING_ROW_MAPS");
  policy.try_selections = enabled("RWS_MATRIX_SELECTIONS");
  /* Compact mode alone: a load computes the product again, which took
     most of what the rest of the handwritten digits took to load, and
     the save and the load together cost 19 ms for each MiB saved; see
     tools/matrix-products.md. */
  policy.try_products = try_method(mode, "RWS_PRODUCTS");
  policy.try_predictions = policy.try_row_maps && try_method(mode, "RWS_PREDICTIONS");
  policy.try_derived = search_method(mode, "RWS_DERIVED", RWS_FULL) == RWS_FULL;
  policy.try_missing_terms = policy.try_derived && enabled("RWS_MISSING_TERMS");
  policy.try_changes = policy.try_derived && enabled("RWS_CHANGES");
  policy.try_logarithms = policy.try_derived && enabled("RWS_LOG");
  policy.try_contexts = try_method(mode, "RWS_CONTEXTS");
  /* steps and differences come with the trial unless the switch is 0 */
  policy.try_context_steps = policy.try_contexts && search_method(mode, "RWS_CONTEXT_STEPS", RWS_FULL) == RWS_FULL;
  policy.try_column_order = rws_is_compact(mode) && policy.try_contexts && enabled("RWS_COLUMN_ORDER");
  policy.try_timestamps = mode != RWS_FAST && enabled("RWS_TIMESTAMPS");
  policy.try_dates = try_method(mode, "RWS_DATES");
  policy.try_digits = mode != RWS_FAST && enabled("RWS_DIGITS");
  policy.try_radix = try_method(mode, "RWS_RADIX");
  policy.try_aligned = search_method(mode, "RWS_ALIGN", RWS_SAMPLE);
  policy.try_hex = search_method(mode, "RWS_HEX", RWS_FULL) == RWS_FULL;
  policy.try_string_planes = search_method(mode, "RWS_STRING_PLANES", RWS_FULL) == RWS_FULL;
  policy.try_chunks = try_method(mode, "RWS_LARGE_DICTIONARIES");
  policy.try_patches = try_method(mode, "RWS_PATCHES");
  policy.try_dominant = rws_is_compact(mode) && enabled("RWS_DOMINANT");
  policy.try_rle = rws_is_compact(mode) && enabled("RWS_RLE");
  policy.try_grid = RWS_EXACT_DIVISION && search_method(mode, "RWS_GRID", RWS_FULL) == RWS_FULL;
  policy.try_records = search_method(mode, "RWS_RECORDS", RWS_SAMPLE);
  policy.try_adjacent = rws_is_compact(mode) && policy.try_records && enabled("RWS_ADJACENT");
  policy.try_prefix = try_method(mode, "RWS_TEXT_PREFIX");
  policy.text_zstd = try_method(mode, "RWS_TEXT_ZSTD");
  policy.plain_frames = rws_is_compact(mode) ? RWS_FULL : RWS_SKIP;

  policy.try_string_deltas = enabled("RWS_STRING_DELTAS");
  /* Even an explicit request for full hashes leaves fast mode sampled. */
  if (mode == RWS_FAST)
    policy.try_payloads = enabled("RWS_DEDUP_PAYLOADS") ? RWS_SAMPLE : RWS_SKIP;
  else
    policy.try_payloads = search_method(mode, "RWS_DEDUP_PAYLOADS", RWS_SAMPLE);
  policy.try_transpose = policy.try_payloads != RWS_SKIP && enabled("RWS_TRANSPOSE");

  /* Experimental mode alone. RWS_TABLES=1 has every table that the coder
     takes coded, so that the coder can be measured where it loses. */
  if (mode == RWS_EXPERIMENTAL) {
    const char* tables = getenv("RWS_TABLES");
    policy.try_tables = tables == NULL ? RWS_SAMPLE : strcmp(tables, "0") == 0 ? RWS_SKIP :
      strcmp(tables, "1") == 0 ? RWS_FULL : RWS_SAMPLE;
    policy.try_byte_model = enabled("RWS_BYTE_MODEL");
    policy.try_coded_rows = policy.try_row_maps && enabled("RWS_CODED_ROWS");

    /* A plan of a table takes minutes, and the byte model seconds for a
       megabyte. Without the flags of an interrupt a writer looks for one
       only between vectors (see rws_writer_look()), and its polls in the
       middle of either would see none: neither is tried. */
    if (!rws_has_interrupt_flags()) {
      policy.try_tables = RWS_SKIP;
      policy.try_byte_model = false;
    }
  }
  return policy;
}
