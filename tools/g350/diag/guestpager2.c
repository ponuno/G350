// Rotating-window MADV_PAGEOUT for the guest memory mapping: one slice per pass, so hot pages are
// not evicted every pass (full-range pageout at a short interval thrashed), while the resident
// footprint stays bounded. usage: guestpager2 PID [interval_s] [windows]
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

#ifndef MADV_PAGEOUT
#define MADV_PAGEOUT 21
#endif

#define MAXR 64

static int collect(pid_t pid, unsigned long start[MAXR], unsigned long end[MAXR]) {
  char path[64];
  snprintf(path, sizeof path, "/proc/%d/maps", pid);
  FILE* f = fopen(path, "r");
  if (!f) return 0;
  char line[512];
  int n = 0;
  while (fgets(line, sizeof line, f) && n < MAXR) {
    if (!strstr(line, "xenia_memory")) continue;
    unsigned long s = 0, e = 0;
    if (sscanf(line, "%lx-%lx", &s, &e) != 2 || e <= s) continue;
    start[n] = s;
    end[n] = e;
    n++;
  }
  fclose(f);
  return n;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s PID [interval_s] [windows]\n", argv[0]);
    return 2;
  }
  pid_t pid = (pid_t)atoi(argv[1]);
  int interval = argc > 2 ? atoi(argv[2]) : 3;
  int windows = argc > 3 ? atoi(argv[3]) : 4;
  if (interval < 1) interval = 1;
  if (windows < 1) windows = 1;
  unsigned long start[MAXR], end[MAXR];
  int pass = 0;
  while (kill(pid, 0) == 0) {
    int n = collect(pid, start, end);
    unsigned long total = 0;
    for (int i = 0; i < n; i++) total += end[i] - start[i];
    unsigned long lo = total / windows * (unsigned)(pass % windows);
    unsigned long hi = (pass % windows == windows - 1) ? total : total / windows * (unsigned)(pass % windows + 1);
    unsigned long off = 0, paged = 0;
    for (int i = 0; i < n; i++) {
      unsigned long len = end[i] - start[i];
      unsigned long a = start[i], b = end[i];
      if (off + len <= lo) { off += len; continue; }
      if (off >= hi) break;
      unsigned long s = start[i] + (lo > off ? lo - off : 0);
      unsigned long e = start[i] + (hi < off + len ? hi - off : len);
      for (unsigned long p = s; p < e;) {
        size_t chunk = (e - p > (4u << 20)) ? (4u << 20) : (size_t)(e - p);
        if (madvise((void*)p, chunk, MADV_PAGEOUT) == 0) paged += chunk;
        p += chunk;
      }
      off += len;
    }
    fprintf(stderr, "pass %d: window %d/%d paged %.0f MB of %.0f MB\n", pass, pass % windows + 1, windows,
            paged / 1048576.0, total / 1048576.0);
    pass++;
    sleep(interval);
  }
  return 0;
}
