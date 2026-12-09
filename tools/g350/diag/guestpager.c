// Periodically page out the guest memory mapping (/dev/shm/xenia_memory_*) of a process with
// MADV_PAGEOUT. The 1 GB board has no room for GTA V's whole resident guest RAM during loading;
// this lets the kernel keep cold guest pages in zram while the hot ones stay resident.
// usage: guestpager PID [interval_seconds]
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

static unsigned long pageout(pid_t pid) {
  char path[64];
  snprintf(path, sizeof path, "/proc/%d/maps", pid);
  FILE* f = fopen(path, "r");
  if (!f) return 0;
  char line[512];
  unsigned long total = 0;
  while (fgets(line, sizeof line, f)) {
    if (!strstr(line, "xenia_memory")) continue;
    unsigned long start = 0, end = 0;
    if (sscanf(line, "%lx-%lx", &start, &end) != 2 || end <= start) continue;
    for (unsigned long a = start; a < end;) {
      size_t len = (end - a > (4u << 20)) ? (4u << 20) : (size_t)(end - a);
      if (madvise((void*)a, len, MADV_PAGEOUT) == 0) total += len;
      a += len;
    }
  }
  fclose(f);
  return total;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s PID [interval_s]\n", argv[0]);
    return 2;
  }
  pid_t pid = (pid_t)atoi(argv[1]);
  int interval = argc > 2 ? atoi(argv[2]) : 5;
  if (interval < 1) interval = 1;
  while (kill(pid, 0) == 0) {
    unsigned long n = pageout(pid);
    fprintf(stderr, "paged-out pass: %lu MB scanned\n", n >> 20);
    sleep(interval);
  }
  return 0;
}
