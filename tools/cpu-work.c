/*
 * How much this process has computed so far, for tools/codec-scorecard.R.
 * Other work on the machine changes elapsed times by far more than most
 * compression trials do, and these counts by much less.
 *
 * - macOS counts the instructions of the process.
 * - Windows counts the processor cycles of the calling thread. It has no
 *   count of instructions.
 * - Elsewhere, and in a virtual machine that hides the counters of the
 *   processor, this is the CPU time of the thread in nanoseconds.
 *
 * Only ratios of two counts of the same kind mean anything.
 */

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#ifdef __APPLE__
#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

/* In the order of the names in work_counter(). */
enum { INSTRUCTIONS = 1, CYCLES, CPU_TIME };

/* For .C(). Leaves kind at 0 if nothing could be counted. */
void cpu_work(double *work, int *kind)
{
  *kind = 0;

#ifdef _WIN32
  ULONG64 cycles;
  if (QueryThreadCycleTime(GetCurrentThread(), &cycles)) {
    *work = (double) cycles;
    *kind = CYCLES;
  }
#else
#ifdef __APPLE__
  struct rusage_info_v4 usage;
  if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *) &usage) == 0 &&
      usage.ri_instructions > 0) {
    *work = (double) usage.ri_instructions;
    *kind = INSTRUCTIONS;
    return;
  }
#endif
  struct timespec used;
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &used) == 0) {
    *work = 1e9 * (double) used.tv_sec + (double) used.tv_nsec;
    *kind = CPU_TIME;
  }
#endif
}
