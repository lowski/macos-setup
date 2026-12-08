// sysstat-probe: read CPU / MEM / GPU utilization for the tmux status bar in
// a single short-lived process, without the cost of `top -l1` (~1 s of CPU
// per call, mostly kernel time spent sampling every process).
//
// Usage:  sysstat-probe STATE_FILE
// Output: "<cpu> <mem> <gpu>\n" -- each a whole percentage, or "-" when the
//         host can't report it. Formatting is left to sysstat.sh.
//
// CPU is busy time since the previous call, from the kernel's cumulative tick
// counters (HOST_CPU_LOAD_INFO). The previous sample lives in STATE_FILE,
// which this program alone owns. With no usable state the baseline is zero,
// so the very first reading is the average since boot.
//
// Build: cc -O2 -Wall -Wextra -o sysstat-probe sysstat-probe.c \
//          -framework IOKit -framework CoreFoundation

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define UNKNOWN (-1)

typedef struct {
    uint32_t ticks[CPU_STATE_MAX];  // cumulative, summed over all CPUs
    int busy_pct;                   // value computed when this sample was taken
} cpu_sample;

static bool read_cpu_ticks(uint32_t ticks[CPU_STATE_MAX]) {
    host_cpu_load_info_data_t load;
    mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
    if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO,
                        (host_info_t)&load, &count) != KERN_SUCCESS) {
        return false;
    }
    for (int i = 0; i < CPU_STATE_MAX; i++) ticks[i] = load.cpu_ticks[i];
    return true;
}

// A missing or malformed file yields a zero baseline (since-boot average).
static cpu_sample load_state(const char *path) {
    cpu_sample s = {.ticks = {0}, .busy_pct = UNKNOWN};
    FILE *f = fopen(path, "r");
    if (f == NULL) return s;
    unsigned u, sy, id, ni;
    int pct;
    if (fscanf(f, "%u %u %u %u %d", &u, &sy, &id, &ni, &pct) == 5) {
        s.ticks[CPU_STATE_USER] = u;
        s.ticks[CPU_STATE_SYSTEM] = sy;
        s.ticks[CPU_STATE_IDLE] = id;
        s.ticks[CPU_STATE_NICE] = ni;
        s.busy_pct = pct;
    }
    fclose(f);
    return s;
}

// Write-then-rename so a concurrent reader (another tmux client running the
// same bar) sees either the old sample or the new one, never a torn file.
// Failure only costs the next reading its baseline, so it is not reported.
static void save_state(const char *path, const cpu_sample *s) {
    char tmp[1024];
    if (snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid()) >= (int)sizeof tmp) return;
    FILE *f = fopen(tmp, "w");
    if (f == NULL) return;
    int written = fprintf(f, "%u %u %u %u %d\n",
                          s->ticks[CPU_STATE_USER], s->ticks[CPU_STATE_SYSTEM],
                          s->ticks[CPU_STATE_IDLE], s->ticks[CPU_STATE_NICE],
                          s->busy_pct);
    if (fclose(f) != 0 || written < 0 || rename(tmp, path) != 0) unlink(tmp);
}

static int cpu_busy_pct(const char *state_path) {
    cpu_sample now;
    if (!read_cpu_ticks(now.ticks)) return UNKNOWN;
    cpu_sample prev = load_state(state_path);

    // Counters are 32-bit and wrap (~35 days of idle ticks on 14 cores);
    // unsigned subtraction keeps the delta correct across one wrap.
    uint64_t total = 0;
    for (int i = 0; i < CPU_STATE_MAX; i++) total += (uint32_t)(now.ticks[i] - prev.ticks[i]);
    uint32_t idle = now.ticks[CPU_STATE_IDLE] - prev.ticks[CPU_STATE_IDLE];

    // Several clients refresh the bar at the same moment. A call within half
    // a second of the last sample has too few ticks to be meaningful, so it
    // repeats the last value and leaves the baseline for the next real one.
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    long hz = sysconf(_SC_CLK_TCK);
    uint64_t min_ticks = (ncpu > 0 && hz > 0) ? (uint64_t)(ncpu * hz / 2) : 1;
    if (total < min_ticks && prev.busy_pct != UNKNOWN) return prev.busy_pct;
    if (total == 0) return UNKNOWN;

    // Truncate like the old `printf "%2d", 100 - idle` did.
    now.busy_pct = (int)(100.0 - 100.0 * (double)idle / (double)total);
    save_state(state_path, &now);
    return now.busy_pct;
}

// Same source as `memory_pressure`'s "System-wide memory free percentage".
static int mem_used_pct(void) {
    int free_pct;
    size_t len = sizeof free_pct;
    if (sysctlbyname("kern.memorystatus_level", &free_pct, &len, NULL, 0) != 0) return UNKNOWN;
    return 100 - free_pct;
}

// "Device Utilization %" of the first IOAccelerator that reports one -- the
// value `ioreg -r -d 1 -c IOAccelerator | grep ... | head -1` used to pick.
static int gpu_busy_pct(void) {
    io_iterator_t iter;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOAccelerator"),
                                     &iter) != KERN_SUCCESS) {
        return UNKNOWN;
    }
    int pct = UNKNOWN;
    io_object_t svc;
    while (pct == UNKNOWN && (svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
        CFTypeRef stats = IORegistryEntryCreateCFProperty(svc, CFSTR("PerformanceStatistics"),
                                                          kCFAllocatorDefault, 0);
        if (stats != NULL && CFGetTypeID(stats) == CFDictionaryGetTypeID()) {
            CFTypeRef util = CFDictionaryGetValue(stats, CFSTR("Device Utilization %"));
            if (util != NULL && CFGetTypeID(util) == CFNumberGetTypeID()) {
                CFNumberGetValue(util, kCFNumberIntType, &pct);
            }
        }
        if (stats != NULL) CFRelease(stats);
        IOObjectRelease(svc);
    }
    IOObjectRelease(iter);
    return pct;
}

static void print_pct(int pct, char sep) {
    if (pct == UNKNOWN) printf("-%c", sep);
    else printf("%d%c", pct, sep);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s STATE_FILE\n", argv[0]);
        return 2;
    }
    print_pct(cpu_busy_pct(argv[1]), ' ');
    print_pct(mem_used_pct(), ' ');
    print_pct(gpu_busy_pct(), '\n');
    return 0;
}
