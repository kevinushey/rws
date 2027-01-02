#include "rws-internal.h"

/* After seven constant blocks the trial of the first block has expired.
   Another must leave it alone, or a long enough run can wrap its age.
   Leave a tenth block so neither measurement marks its block as final. */
int main(void)
{
  static uint8_t data[10 * RWS_BLOCK_SIZE];
  data[0] = 1;
  static rws_writer w;
  rws_set_policy(&w, RWS_FAST);
  rws_writer_start_blocks(&w);

  rws_measure m;
  rws_start_measure(&w, &m, data, sizeof(data), 4);
  for (int i = 0; i < 8; i++)
    rws_measure_blocks(&w, &m, m.size);

  uint64_t expired[RWS_MEASURE_STATE];
  memcpy(expired, m.blocks, sizeof(expired));
  rws_measure_blocks(&w, &m, m.size);
  rws_writer_close(&w);

  if (m.offset != 9 * RWS_BLOCK_SIZE || memcmp(expired, m.blocks, sizeof(expired)) != 0) {
    fprintf(stderr, "a constant block changed an expired trial\n");
    return 1;
  }
  return 0;
}
