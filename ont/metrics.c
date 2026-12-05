#define _DEFAULT_SOURCE

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "f6005-v3.h"

#ifndef METRICS_PORT
#define METRICS_PORT 9108
#endif
#define CLIENT_TIMEOUT_MS 500
#define MODEL_TIMEOUT_MS 500
#define FLOW_TIMEOUT_MS 100
#define FLOW_REFRESH_SECONDS 5
#define OLT_TIMEOUT_MS 350
#define OLT_REFRESH_SECONDS 60
#define MAX_GEM_ROWS 128
#define MAX_TCONT_ROWS 16
#define MODEL_FIELD_SIZE 32
#define SYSTEM_JSON_SIZE 640

static char boot_id[39] = "null";
static char mac[20] = "null";
static char model[3 * MODEL_FIELD_SIZE + 2] = "null";
static char firmware[40] = "null";
static char kernel_release[66] = "null";
static int supported;
static char sample[4096];
static char provisioning[MAX_GEM_ROWS * 96 + MAX_TCONT_ROWS * 48 + 128];
static char olt[320] = "null";
static time_t olt_read_at = -1;
static time_t sampled_at = -1;
static int sampled_state;
static void refresh_olt(int state, int los, time_t uptime);
static const char *flow_control_json(int link_up, uint32_t speed, uint32_t duplex, time_t now);

static int (*db_count)(const char *, unsigned *);
static int (*db_list)(const char *, const char *, void *);
static int (*db_get)(const char *, const char *, void *);

static int provisioning_db_ready(void)
{
    static int attached_id = -1;
    static int attempted;
    int id = shmget(65535, 0, 0);
    if (id < 0)
        return 0;
    if (attempted)
        return id == attached_id;
    attempted = 1;

    /* Stock libraries resolve some cross-library references at runtime. */
    static const char *const libraries[] = {
        "libpthread.so.0", "libevent.so", "liboss.so", "libbbx.so",
        "libcommfun.so", "libcfapi.so", "libdb.so"
    };
    void *db = NULL;
    for (size_t i = 0; i < sizeof(libraries) / sizeof(*libraries); ++i) {
        db = dlopen(libraries[i], RTLD_LAZY | RTLD_GLOBAL);
        if (!db)
            return 0;
    }
    if (!dlopen("libdbcspview.so", RTLD_NOW))
        return 0;

    void (*init)(void) = dlsym(db, "DBShmCliInit");
    void **table_head = dlsym(db, "g_ptTblHead");
    db_count = dlsym(db, "dbAPIGetTblRowCount");
    db_list = dlsym(db, "dbAPILstView");
    db_get = dlsym(db, "dbAPIGetView");
    if (!init || !table_head || !db_count || !db_list || !db_get)
        return 0;

    init();
    if (!*table_head || shmget(65535, 0, 0) != id)
        return 0;
    attached_id = id;
    return 1;
}

static int provisioning_rows(const char *table, unsigned capacity, int gem,
                             char *json, size_t size)
{
    /* libdb view ABI in V3.0.10P2N6. Offsets below are byte offsets. */
    char names[MAX_GEM_ROWS][32] = {{0}};
    struct {
        uint32_t magic, capacity, count;
        char (*names)[32];
    } list = {0x01020304, capacity, 0, names};
    unsigned count = 0;
    if (db_count(table, &count) || count > capacity ||
        db_list(table, "IGD", &list) || list.count != count)
        return -1;

    size_t used = 0;
    const char *separator = "";
    for (unsigned i = 0; i < count; ++i) {
        uint32_t row[82] = {gem ? 328 : 296, 0x01020304};
        if (!names[i][0] || !memchr(names[i], '\0', sizeof(names[i])) ||
            db_get(table, names[i], row))
            return -1;
        if (!gem && row[228 / 4] != 1)  /* Assigned T-CONTs only. */
            continue;
        int written = gem
            ? snprintf(json + used, size - used,
                       "%s\n        {\"port_id\": %u, \"tcont_id\": %u, \"alloc_id\": %u, \"queue_id\": %u}",
                       separator, row[132 / 4], row[196 / 4], row[228 / 4], row[260 / 4])
            : snprintf(json + used, size - used,
                       "%s\n        {\"tcont_id\": %u, \"alloc_id\": %u}",
                       separator, row[100 / 4], row[132 / 4]);
        if (written < 0 || (size_t)written >= size - used)
            return -1;
        used += (size_t)written;
        separator = ",";
    }
    int written = snprintf(json + used, size - used, "%s]", used ? "\n      " : "");
    return written < 0 || (size_t)written >= size - used ? -1 : (int)used + written;
}

static void provisioning_json(int state, int los)
{
    strcpy(provisioning, "null");
    if (state != 5 || los != 0 || !provisioning_db_ready())
        return;

    const char prefix[] = "{\n    \"cspd\": {\n      \"gem_ports\": [";
    const char middle[] = ",\n      \"assigned_tconts\": [";
    const char suffix[] = "\n    }\n  }";
    memcpy(provisioning, prefix, sizeof(prefix) - 1);
    size_t used = sizeof(prefix) - 1;
    int length = provisioning_rows("GEMPORT", MAX_GEM_ROWS, 1, provisioning + used,
                                   sizeof(provisioning) - used);
    if (length >= 0 && sizeof(provisioning) - used - (size_t)length >= sizeof(middle)) {
        used += (size_t)length;
        memcpy(provisioning + used, middle, sizeof(middle) - 1);
        used += sizeof(middle) - 1;
        length = provisioning_rows("TCONT", MAX_TCONT_ROWS, 0, provisioning + used,
                                   sizeof(provisioning) - used);
        if (length >= 0 && sizeof(provisioning) - used - (size_t)length >= sizeof(suffix)) {
            memcpy(provisioning + used + length, suffix, sizeof(suffix));
            return;
        }
    }
    strcpy(provisioning, "null");
}

enum gpon_operation {
    GPON_GEM_COUNTERS = 13,
    GPON_FEC_COUNTERS = 14,
    GPON_STATE = 17,
    GPON_LOS = 27,
    GPON_TC_DOWN_COUNTERS = 54,
    GPON_TC_UP_COUNTERS = 55,
};

struct gpon_request {
    uint32_t port;
    uint32_t operation;
    union {
        uint8_t bytes[512];
        uint32_t words[128];
        uint64_t wide[64];
    } reply;
};

_Static_assert(sizeof(struct gpon_request) == 520, "unexpected GPON ioctl layout");

static int gpon_query(int fd, enum gpon_operation operation)
{
    struct gpon_request query = {.operation = operation};
    return ioctl(fd, 0, &query) == 0 ? query.reply.bytes[0] : -1;
}

static void gpon_counters(int fd, enum gpon_operation operation, int gem_port,
                          const char *const *names, size_t count,
                          char *json, size_t capacity)
{
    struct gpon_request query = {.operation = operation};
    if (gem_port >= 0)
        query.reply.words[0] = (uint32_t)gem_port;
    strcpy(json, "null");
    if (fd < 0 || ioctl(fd, 0, &query) != 0 ||
        (gem_port >= 0 && query.reply.words[0] != (uint32_t)gem_port))
        return;

    int wide = operation == GPON_GEM_COUNTERS || operation == GPON_FEC_COUNTERS;
    size_t used = 1;
    json[0] = '{';
    const char *separator = "";
    for (size_t i = 0; i < count; ++i) {
        if (!names[i])
            continue;
        uint64_t value = gem_port >= 0 && i == 0 ? query.reply.words[0] :
                         wide ? query.reply.wide[i] : query.reply.words[i];
        int written = snprintf(json + used, capacity - used,
                               "%s\n      \"%s\": %" PRIu64, separator, names[i], value);
        if (written < 0 || (size_t)written >= capacity - used) {
            strcpy(json, "null");
            return;
        }
        used += (size_t)written;
        separator = ",";
    }
    if (capacity - used < sizeof("\n    }")) {
        strcpy(json, "null");
        return;
    }
    strcpy(json + used, "\n    }");
}

static void optics_json(int los, char values[5][16])
{
    /* opticaltst -getpara_g; 16-bit transceiver diagnostic words. */
    struct {
        uint32_t operation;
        uint32_t reserved;
        int16_t temperature;
        uint16_t reserved_word;
        uint16_t voltage;
        uint16_t bias;
        uint16_t tx;
        uint16_t rx;
        uint16_t tail[250];
    } query = {.operation = 14};

    if (!supported || vendor_ioctl("/dev/optical_dev", &query) != 0 ||
        query.voltage == 0 || query.voltage == UINT16_MAX)
        return;
    if (los != 1 && query.rx > 0 && query.rx != UINT16_MAX)
        snprintf(values[0], 16, "%.2f", 10.0 * log10(query.rx) - 40.0);
    if (query.tx > 0 && query.tx != UINT16_MAX)
        snprintf(values[1], 16, "%.2f", 10.0 * log10(query.tx) - 40.0);
    snprintf(values[2], 16, "%.2f", query.temperature / 256.0);
    snprintf(values[3], 16, "%.4f", query.voltage / 10000.0);
    if (query.bias != UINT16_MAX)
        snprintf(values[4], 16, "%.3f", query.bias / 500.0);
}

static void unsigned_json(const char *path, char value[24])
{
    char line[24];
    if (read_line(path, line, sizeof(line)) && line[0] &&
        (line[0] != '0' || !line[1]) &&
        strspn(line, "0123456789") == strlen(line) && strlen(line) <= 20)
        strcpy(value, line);
    else
        strcpy(value, "null");
}

static void read_identity(void)
{
    char line[38];
    if (read_line("/proc/sys/kernel/random/boot_id", line, sizeof(line)) &&
        strlen(line) == 36 && strspn(line, "0123456789abcdef-") == 36)
        snprintf(boot_id, sizeof(boot_id), "\"%.36s\"", line);
    if (read_line(ETH "address", line, sizeof(line)) &&
        strlen(line) == 17 && strspn(line, "0123456789abcdef:") == 17)
        snprintf(mac, sizeof(mac), "\"%.17s\"", line);
    if (read_line("/etc/zte_ver_num", line, sizeof(line))) {
        supported = strcmp(line, F6005_TESTED_FIRMWARE) == 0;
        if (line[0] && strspn(line, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._-") == strlen(line))
            snprintf(firmware, sizeof(firmware), "\"%s\"", line);
    }
    char release[64];
    if (read_line("/proc/sys/kernel/osrelease", release, sizeof(release)) && release[0] &&
        strspn(release, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._-+") == strlen(release))
        snprintf(kernel_release, sizeof(kernel_release), "\"%s\"", release);
}

static void cpu_count_json(const char *list, char value[24])
{
    unsigned long count = 0, previous = 0;
    for (const char *p = list; ;) {
        char *end;
        if (*p < '0' || *p > '9')
            return;
        unsigned long first = strtoul(p, &end, 10), last = first;
        if (first > 4095 || (count && first <= previous))
            return;
        if (*end == '-') {
            p = end + 1;
            if (*p < '0' || *p > '9')
                return;
            last = strtoul(p, &end, 10);
            if (last < first || last > 4095)
                return;
        }
        count += last - first + 1;
        if (!*end)
            break;
        if (*end != ',')
            return;
        previous = last;
        p = end + 1;
    }
    snprintf(value, 24, "%lu", count);
}

static void cpu_usage_json(const char *online, time_t now, char value[24])
{
    static char previous_online[128];
    static uint64_t previous[8];
    static time_t previous_at = -1;
    char line[256];
    uint64_t ticks[8];
    if (!online[0] || now < 0 || !read_line("/proc/stat", line, sizeof(line)) ||
        sscanf(line, "cpu %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64
               " %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64,
               &ticks[0], &ticks[1], &ticks[2], &ticks[3],
               &ticks[4], &ticks[5], &ticks[6], &ticks[7]) != 8) {
        previous_at = -1;
        return;
    }
    if (previous_at >= 0 && now > previous_at && now - previous_at <= 30 &&
        strcmp(online, previous_online) == 0) {
        uint64_t busy = 0, idle = 0;
        int valid = 1;
        for (size_t i = 0; i < 8; ++i) {
            if (ticks[i] < previous[i]) {
                valid = 0;
                break;
            }
            if (i == 3 || i == 4)
                idle += ticks[i] - previous[i];
            else
                busy += ticks[i] - previous[i];
        }
        if (valid && busy + idle)
            snprintf(value, 24, "%.1f", 100.0 * busy / (busy + idle));
    }
    memcpy(previous, ticks, sizeof(previous));
    strcpy(previous_online, online);
    previous_at = now;
}

static void memory_json(char total[24], char available[24], char used[24])
{
    FILE *file = fopen("/proc/meminfo", "r");
    if (!file)
        return;
    uint64_t total_kib = 0, available_kib = 0;
    int have_total = 0, have_available = 0;
    char line[128];
    while ((!have_total || !have_available) && fgets(line, sizeof(line), file)) {
        if (sscanf(line, "MemTotal: %" SCNu64, &total_kib) == 1)
            have_total = total_kib <= UINT64_MAX / 1024;
        if (sscanf(line, "MemAvailable: %" SCNu64, &available_kib) == 1)
            have_available = available_kib <= UINT64_MAX / 1024;
    }
    fclose(file);
    if (have_total)
        snprintf(total, 24, "%" PRIu64, total_kib * 1024);
    if (have_available)
        snprintf(available, 24, "%" PRIu64, available_kib * 1024);
    if (have_total && have_available && available_kib <= total_kib)
        snprintf(used, 24, "%" PRIu64, (total_kib - available_kib) * 1024);
}

static void system_json(time_t now, char json[SYSTEM_JSON_SIZE])
{
    char present[24] = "null", available[24] = "null", usage[24] = "null";
    char online[128] = "", line[128];
    if (read_line("/sys/devices/system/cpu/present", line, sizeof(line)))
        cpu_count_json(line, present);
    if (read_line("/sys/devices/system/cpu/online", online, sizeof(online)))
        cpu_count_json(online, available);
    cpu_usage_json(strcmp(available, "null") == 0 ? "" : online, now, usage);

    char total_ram[24] = "null", available_ram[24] = "null", used_ram[24] = "null";
    memory_json(total_ram, available_ram, used_ram);
    double load[3];
    char averages[3][24] = {"null", "null", "null"};
    if (read_line("/proc/loadavg", line, sizeof(line)) &&
        sscanf(line, "%lf %lf %lf", &load[0], &load[1], &load[2]) == 3) {
        for (size_t i = 0; i < 3; ++i)
            if (isfinite(load[i]) && load[i] >= 0 && load[i] <= UINT32_MAX)
                snprintf(averages[i], sizeof(averages[i]), "%.2f", load[i]);
    }
    snprintf(json, SYSTEM_JSON_SIZE, "{\n    \"kernel_release\": %s,\n"
             "    \"cpu\": {\n      \"cores_present\": %s,\n      \"cores_available\": %s,\n"
             "      \"utilization_percent\": %s,\n      \"load_average\": {\n"
             "        \"1m\": %s,\n        \"5m\": %s,\n        \"15m\": %s\n      }\n    },\n"
             "    \"memory\": {\n      \"total_bytes\": %s,\n      \"available_bytes\": %s,\n"
             "      \"used_bytes\": %s\n    }\n  }", kernel_release, present, available, usage,
             averages[0], averages[1], averages[2], total_ram, available_ram, used_ram);
}

static void ethernet_port_counters(char json[256])
{
    struct switch_query query = {.operation = SWITCH_PORT_COUNTERS_GET};
    strcpy(json, "null");
    if (!supported || switch_query(&query) != 0)
        return;

    /* Port 0 on this firmware; copy the ABI's unaligned 64-bit reply fields. */
    const unsigned char *reply = (const unsigned char *)&query;
    uint64_t rx_bytes, rx_packets, tx_bytes, tx_packets;
    memcpy(&rx_bytes, reply + 16, sizeof(rx_bytes));
    memcpy(&rx_packets, reply + 24, sizeof(rx_packets));
    memcpy(&tx_bytes, reply + 112, sizeof(tx_bytes));
    memcpy(&tx_packets, reply + 120, sizeof(tx_packets));
    snprintf(json, 256, "{\n      \"rx_bytes\": %" PRIu64 ",\n      \"rx_packets\": %" PRIu64
             ",\n      \"tx_bytes\": %" PRIu64 ",\n      \"tx_packets\": %" PRIu64 "\n    }",
             rx_bytes, rx_packets, tx_bytes, tx_packets);
}

static int refresh_metrics(void)
{
    struct timespec uptime;
    int have_time = clock_gettime(CLOCK_BOOTTIME, &uptime) == 0;
    if (have_time && uptime.tv_sec == sampled_at)
        return 1;

    char seconds[24] = "null";
    if (have_time)
        snprintf(seconds, sizeof(seconds), "%lld", (long long)uptime.tv_sec);
    static const char *const states[] = {
        "null", "\"O1\"", "\"O2\"", "\"O3\"", "\"O4\"", "\"O5\"", "\"O6\"", "\"O7\""
    };
    int state = 0;
    int los = -1;
    int gpon = supported ? open("/dev/gpondrv_dev", O_RDWR | O_CLOEXEC) : -1;
    if (gpon >= 0) {
        state = gpon_query(gpon, GPON_STATE);
        /* gpontest -los prints !reply[0], i.e. 1 with signal present. */
        int alarm = gpon_query(gpon, GPON_LOS);
        if (alarm == 0 || alarm == 1)
            los = alarm;
    }
    /* See the kernel adapters as well as gpontest: some CLI labels differ. */
    static const char *const fec_names[] = {
        "corrected_bytes", "corrected_codewords", "uncorrected_bytes",
        "total_codewords", "fec_seconds"
    };
    static const char *const tc_down_names[] = {
        "gtc_frames", "gem_frames", "psync_events", "psync_and_delimiter_loss_events",
        "phy_sync_headers", "bip_status", "bip_checked_frames", "valid_ethernet_frames",
        "ethernet_crc_errors", "undersize_ethernet_frames", "oversize_ethernet_frames",
        "omci_frames", "valid_omci_frames", "ploam_messages", NULL,
        "frames_64_octets", "frames_65_to_127_octets", "frames_128_to_255_octets",
        "frames_256_to_511_octets", "frames_512_to_1023_octets", "frames_1024_octets_and_above"
    };
    static const char *const tc_up_names[] = {
        "tx_bursts", "gem_frames", "ploam_messages", "cpu_ploam_messages"
    };
    char fec[320], tc_down[1024], tc_up[256];
    gpon_counters(gpon, GPON_FEC_COUNTERS, -1, fec_names, sizeof(fec_names) / sizeof(*fec_names),
                  fec, sizeof(fec));
    gpon_counters(gpon, GPON_TC_DOWN_COUNTERS, -1, tc_down_names, sizeof(tc_down_names) / sizeof(*tc_down_names),
                  tc_down, sizeof(tc_down));
    gpon_counters(gpon, GPON_TC_UP_COUNTERS, -1, tc_up_names, sizeof(tc_up_names) / sizeof(*tc_up_names),
                  tc_up, sizeof(tc_up));
    if (gpon >= 0)
        close(gpon);
    if (state < 1 || state > 7)
        state = 0;
    char optics[5][16] = {"null", "null", "null", "null", "null"};
    optics_json(los, optics);

    static const char *const speeds[] = {"null", "10", "100", "1000", "2500", "5000", "10000"};
    const char *link = "null", *speed = "null", *duplex = "null";
    struct switch_query sw = {.operation = SWITCH_LINK_GET};
    int native_link_up = 0;
    if (supported && switch_query(&sw) == 0 && sw.values[0] <= 1) {
        native_link_up = sw.values[0] == 1;
        link = sw.values[0] ? "true" : "false";
        if (sw.values[0] && sw.values[1] < sizeof(speeds) / sizeof(*speeds)) {
            speed = speeds[sw.values[1]];
            duplex = sw.values[2] == 2 ? "\"full\"" : sw.values[2] == 1 ? "\"half\"" : "null";
        }
    } else {
        char carrier[24];
        unsigned_json(ETH "carrier", carrier);
        if (strcmp(carrier, "1") == 0)
            link = "true";
        else if (strcmp(carrier, "0") == 0)
            link = "false";
    }
    char rx_errors[24], tx_errors[24], rx_bytes[24], tx_bytes[24];
    unsigned_json(ETH "statistics/rx_errors", rx_errors);
    unsigned_json(ETH "statistics/tx_errors", tx_errors);
    unsigned_json(ETH "statistics/rx_bytes", rx_bytes);
    unsigned_json(ETH "statistics/tx_bytes", tx_bytes);
    char port_counters[256];
    ethernet_port_counters(port_counters);
    const char *flow = flow_control_json(native_link_up, sw.values[1], sw.values[2],
                                         have_time ? uptime.tv_sec : -1);
    char system[SYSTEM_JSON_SIZE];
    system_json(have_time ? uptime.tv_sec : -1, system);

    int length = snprintf(sample, sizeof(sample),
             "{\n  \"schema_version\": 1,\n  \"exporter_version\": \"" ONT_BUILD_VERSION "\",\n"
              "  \"device\": {\n    \"model\": %s,\n    \"software\": %s,\n"
             "    \"boot_id\": %s,\n    \"uptime_seconds\": %s\n  },\n"
             "  \"system\": %s,\n"
             "  \"gpon\": {\n    \"state\": %s,\n    \"los\": %s\n  },\n"
             "  \"optics\": {\n    \"rx_power_dbm\": %s,\n    \"tx_power_dbm\": %s,\n"
             "    \"temperature_c\": %s,\n    \"voltage_v\": %s,\n    \"bias_ma\": %s,\n"
             "    \"laser_driver\": null\n  },\n"
             "  \"ethernet\": {\n    \"link_up\": %s,\n    \"speed_mbps\": %s,\n"
             "    \"duplex\": %s,\n    \"mac\": %s,\n    \"flow_control\": %s\n  },\n"
             "  \"counters\": {\n    \"linux_eth0\": {\n      \"rx_errors\": %s,\n"
              "      \"tx_errors\": %s,\n      \"rx_bytes\": %s,\n      \"tx_bytes\": %s\n    },\n"
              "    \"ethernet_port\": %s,\n"
             "    \"gpon_fec\": %s,\n    \"gpon_tc_downstream\": %s,\n"
             "    \"gpon_tc_upstream\": %s,\n    \"gpon_gem\": ",
               model, firmware, boot_id, seconds, system, states[state], los == -1 ? "null" : los ? "true" : "false",
              optics[0], optics[1], optics[2], optics[3], optics[4], link, speed, duplex, mac, flow,
              rx_errors, tx_errors, rx_bytes, tx_bytes, port_counters, fec, tc_down, tc_up);
    if (length < 0 || (size_t)length >= sizeof(sample))
        return 0;
    provisioning_json(state, los);
    refresh_olt(state, los, have_time ? uptime.tv_sec : -1);
    sampled_at = have_time ? uptime.tv_sec : -1;
    sampled_state = state;
    return 1;
}

static void gem_json(int port, char *json, size_t capacity)
{
    static const char *const names[] = {
        "port_id", "discarded_frames", NULL, "rx_frames", "tx_frames",
        "rx_octets", "tx_octets", "rx_blocks", "tx_blocks", "key_errors"
    };
    strcpy(json, "null");
    if (port < 0 || sampled_state != 5)
        return;

    int fd = open("/dev/gpondrv_dev", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return;
    gpon_counters(fd, GPON_GEM_COUNTERS, port, names, sizeof(names) / sizeof(*names),
                  json, capacity);
    close(fd);
}

static int64_t monotonic_ms(void)
{
    struct timespec time;
    return clock_gettime(CLOCK_MONOTONIC, &time) == 0
           ? (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000 : 0;
}

static int ready(int fd, short events, int64_t deadline)
{
    struct pollfd client = {.fd = fd, .events = events};
    int64_t remaining = deadline - monotonic_ms();
    return remaining > 0 && poll(&client, 1, (int)remaining) > 0 &&
           (client.revents & events);
}

static void reap_diagnostic(pid_t pid)
{
    pid_t finished;
    do {
        finished = waitpid(pid, NULL, WNOHANG);
    } while (finished < 0 && errno == EINTR);
    if (finished == 0) {
        kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    }
}

static void devinfo_field(const char *table, const char *name, char value[MODEL_FIELD_SIZE])
{
    char field[64];
    snprintf(field, sizeof(field), "<DM name=\"%s\" val=\"", name);
    const char *start = strstr(table, field);
    if (!start)
        return;
    start += strlen(field);
    size_t size = strspn(start, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz ._-/()");
    if (size > 0 && size < MODEL_FIELD_SIZE && start[size] == '"') {
        memcpy(value, start, size);
        value[size] = '\0';
    }
}

static void parse_device_model(char *text)
{
    char *table = strstr(text, "<Tbl name=\"DevInfo\" RowCount=\"1\">");
    char *end = table ? strstr(table, "</Tbl>") : NULL;
    if (!end)
        return;
    *end = '\0';

    char manufacturer[MODEL_FIELD_SIZE] = "", name[MODEL_FIELD_SIZE] = "", revision[MODEL_FIELD_SIZE] = "";
    devinfo_field(table, "ModelName", name);
    if (!name[0])
        return;
    devinfo_field(table, "ManuFacturer", manufacturer);
    devinfo_field(table, "HardwareVer", revision);
    snprintf(model, sizeof(model), "\"%s%s%s%s%s\"", manufacturer, manufacturer[0] ? " " : "",
             name, revision[0] ? " " : "", revision);
}

static int capture_diagnostic(const char *path, char *const command[], const char *complete,
                              int timeout_ms, char *text, size_t capacity)
{
    int output[2];
    if (pipe(output) != 0)
        return 0;
    pid_t pid = fork();
    if (pid == 0) {
        close(output[0]);
        if (dup2(output[1], STDOUT_FILENO) >= 0) {
            if (output[1] != STDOUT_FILENO)
                close(output[1]);
            execv(path, command);
        }
        _exit(127);
    }
    close(output[1]);
    int captured = 0;
    if (pid > 0) {
        size_t used = 0;
        int64_t deadline = monotonic_ms() + timeout_ms;
        while (used < capacity - 1 && ready(output[0], POLLIN | POLLHUP, deadline)) {
            ssize_t count = read(output[0], text + used, capacity - 1 - used);
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0 || memchr(text + used, '\0', (size_t)count))
                break;
            used += (size_t)count;
            text[used] = '\0';
            if (strstr(text, complete)) {
                captured = 1;
                break;
            }
        }
        reap_diagnostic(pid);
    }
    close(output[0]);
    return captured;
}

static void read_model(void)
{
    char *const command[] = {"sendcmd", "1", "DB", "p", "DevInfo", NULL};
    char text[4096];
    if (capture_diagnostic("/bin/sendcmd", command, "</Tbl>", MODEL_TIMEOUT_MS, text, sizeof(text)))
        parse_device_model(text);
}

static const char *flow_control_json(int link_up, uint32_t speed, uint32_t duplex, time_t now)
{
    static time_t checked_at = -1;
    static uint32_t last_speed, last_duplex;
    static const char *reading = "null";
    if (!link_up || now < 0) {
        checked_at = -1;
        return "null";
    }
    if (checked_at >= 0 && now - checked_at < FLOW_REFRESH_SECONDS &&
        speed == last_speed && duplex == last_duplex)
        return reading;

    checked_at = now;
    last_speed = speed;
    last_duplex = duplex;
    reading = "null";
    char *const command[] = {"hardware", "flowcontrol", "status", NULL};
    char text[192], negotiated[4], newline;
    unsigned mac_enabled, control, status, local, partner;
    /* The helper takes the same lock as settings changes and issues only MDIO reads. */
    if (capture_diagnostic("/Plugin/hardware", command, "\n", FLOW_TIMEOUT_MS, text, sizeof(text)) &&
        sscanf(text, "MAC=%u AN=%x AN-status=%x local=%x partner=%x symmetric-pause=%3[a-z]%c",
               &mac_enabled, &control, &status, &local, &partner, negotiated, &newline) == 7 &&
        newline == '\n') {
        if (strcmp(negotiated, "yes") == 0)
            reading = "\"symmetric\"";
        else if (strcmp(negotiated, "no") == 0 && mac_enabled == 0 && !(local & 0x0c00))
            reading = "\"off\"";
    }
    return reading;
}

static int hex_digit(char c)
{
    const char *lower = "0123456789abcdef";
    const char *upper = "0123456789ABCDEF";
    const char *digit = strchr(lower, c);
    if (digit)
        return c ? (int)(digit - lower) : -1;
    digit = strchr(upper, c);
    return digit ? (int)(digit - upper) : -1;
}

static int olt_field(const char **cursor, const char *label, unsigned char *bytes, size_t count)
{
    const char *p = *cursor + strspn(*cursor, " \t\r\n");
    size_t length = strlen(label);
    if (strncmp(p, label, length) != 0)
        return 0;
    p += length;
    for (size_t i = 0; i < count; ++i) {
        size_t spaces = strspn(p, " \t\r\n");
        if (i && !spaces)
            return 0;
        p += spaces;
        int hi = hex_digit(*p++);
        if (hi < 0)
            return 0;
        int lo = hex_digit(*p++);
        if (lo < 0)
            return 0;
        bytes[i] = (unsigned char)(hi * 16 + lo);
    }
    if (!strchr(" \t\r\n", *p) || !*p)
        return 0;
    *cursor = p;
    return 1;
}

static void olt_hex(const unsigned char *bytes, size_t size, char *json)
{
    static const char digits[] = "0123456789abcdef";
    size_t i = 0;
    while (i < size && bytes[i] == 0)
        ++i;
    if (i == size) {
        strcpy(json, "null");
        return;
    }
    *json++ = '"';
    for (i = 0; i < size; ++i) {
        *json++ = digits[bytes[i] >> 4];
        *json++ = digits[bytes[i] & 15];
    }
    *json++ = '"';
    *json = '\0';
}

static const char *olt_vendor_name(const unsigned char vendor[4])
{
    /* Common PON vendor IDs: https://hack-gpon.org/vendor/. */
    static const struct {
        char id[4];
        const char *name;
    } vendors[] = {
        {"ADTN", "Adtran"},
        {"ALCL", "Nokia / Alcatel-Lucent"},
        {"ALLG", "ALLNET"},
        {"ASKY", "Askey"},
        {"AVMG", "AVM"},
        {"CDAT", "C-Data"},
        {"CDKT", "KingType"},
        {"CIGG", "CIG"},
        {"CMDT", "Comtrend"},
        {"CXNK", "Calix"},
        {"DDKT", "DKT"},
        {"DLNK", "D-Link"},
        {"DSNW", "DASAN"},
        {"ELTR", "Electra"},
        {"ELTX", "Eltex"},
        {"FHTT", "FiberHome"},
        {"GMTK", "GemTek"},
        {"GNXS", "Genexis"},
        {"GPNC", "NuCom"},
        {"GTHG", "Alcatel-Lucent (ODM)"},
        {"HALN", "HALNy"},
        {"HBMT", "Hisense"},
        {"HSGQ", "HSGQ"},
        {"HUMA", "Humax"},
        {"HWTC", "Huawei"},
        {"ICTR", "Icotera"},
        {"ISKT", "Iskratel"},
        {"KAON", "KAONMEDIA"},
        {"LEOX", "LEOX"},
        {"LQDE", "Lantiq"},
        {"MSTC", "Mitrastar"},
        {"NOKG", "Nokia (GemTek ODM)"},
        {"NOKW", "Nokia (GemTek ODM)"},
        {"PRLN", "Prolink"},
        {"PTIN", "Altice / PT Inovacao"},
        {"RTKG", "Realtek"},
        {"SCOM", "Sercomm"},
        {"SKYW", "Skyworth"},
        {"SMBS", "Sagemcom"},
        {"SPGA", "Source Photonics"},
        {"TDTC", "Tenda"},
        {"TMBB", "Technicolor"},
        {"TPLG", "TP-Link"},
        {"UBNT", "Ubiquiti"},
        {"UGRD", "UGrid"},
        {"YHTC", "Youhua"},
        {"YOTC", "YOTC"},
        {"ZNTS", "DZS"},
        {"ZRMT", "Zaram"},
        {"ZTEG", "ZTE"},
        {"ZYWN", "Zyxel"},
        {"ZYXE", "Zyxel"},
    };
    for (size_t i = 0; i < sizeof(vendors) / sizeof(*vendors); ++i) {
        if (memcmp(vendor, vendors[i].id, 4) == 0)
            return vendors[i].name;
    }
    return NULL;
}

static void olt_version_json(const unsigned char vendor[4], const unsigned char version[14],
                             char json[31])
{
    static const unsigned char zero_tail[8];
    /* Only decode the observed ALCL layout and digits whose binary and BCD values agree. */
    if (memcmp(vendor, "ALCL", 4) == 0 &&
        version[0] > 0 && version[0] <= 9 && version[1] <= 9 && version[2] <= 9 &&
        version[3] == 0 && version[4] == 0 && (version[5] == 1 || version[5] == 2) &&
        memcmp(version + 6, zero_tail, sizeof(zero_tail)) == 0) {
        snprintf(json, 31, "\"%d.%d.%02d\"", version[0], version[1], version[2]);
        return;
    }

    /* Other OLTs send printable ASCII padded with NULs or spaces. */
    size_t size = 14;
    while (size && (version[size - 1] == '\0' || version[size - 1] == ' '))
        --size;
    strcpy(json, "null");
    if (size == 0 || (size == 1 && version[0] == '0'))
        return;
    for (size_t i = 0; i < size; ++i) {
        if (version[i] < ' ' || version[i] > '~')
            return;
    }
    *json++ = '"';
    for (size_t i = 0; i < size; ++i) {
        if (version[i] == '"' || version[i] == '\\')
            *json++ = '\\';
        *json++ = (char)version[i];
    }
    *json++ = '"';
    *json = '\0';
}

static void parse_olt(const char *text)
{
    const char *class = strstr(text, "ME CLASS: 131");
    const char *table = class ? strstr(class, "DB NAME: olt_g,") : NULL;
    const char *record = table ? strstr(table, "<-----MeID[ 0x0000,0 ], Addr[") : NULL;
    const char *p = record ? strchr(record, '\n') : NULL;
    unsigned char vendor[4], equipment[20], version[14], tod[14];
    if (!p || !olt_field(&p, "Vendorid:", vendor, sizeof(vendor)) ||
        !olt_field(&p, "EquipmentID:", equipment, sizeof(equipment)) ||
        !olt_field(&p, "Version:", version, sizeof(version)) ||
        !olt_field(&p, "TimeofDay:", tod, sizeof(tod)) ||
        !strstr(p, "Total Record(s) num: 1"))
        return;
    for (size_t i = 0; i < sizeof(vendor); ++i) {
        if (!memchr("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", vendor[i], 36))
            return;
    }
    char equipment_hex[43], version_text[31], version_hex[31], tod_hex[31];
    olt_hex(equipment, sizeof(equipment), equipment_hex);
    olt_version_json(vendor, version, version_text);
    olt_hex(version, sizeof(version), version_hex);
    olt_hex(tod, sizeof(tod), tod_hex);
    const char *name = olt_vendor_name(vendor);
    const char *quote = name ? "\"" : "";
    snprintf(olt, sizeof(olt), "{\n    \"vendor_id\": \"%.4s\",\n"
             "    \"vendor_name\": %s%s%s,\n"
             "    \"equipment_id_hex\": %s,\n    \"version\": %s,\n"
             "    \"version_hex\": %s,\n"
             "    \"time_of_day_hex\": %s\n  }", (const char *)vendor,
             quote, name ? name : "null", quote,
             equipment_hex, version_text, version_hex, tod_hex);
}

static void query_olt(void)
{
    /* This firmware uses legacy PTY pairs, with no mounted /dev/pts. */
    static const char slots[] = "0123456789abcdef";
    int master = -1, slave = -1;
    for (size_t i = 0; i < sizeof(slots) - 1; ++i) {
        char path[] = "/dev/ptyp0";
        path[9] = slots[i];
        master = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
        if (master < 0)
            continue;
        path[5] = 't';
        slave = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
        if (slave >= 0)
            break;
        close(master);
        master = -1;
    }
    if (slave < 0)
        return;

    int console = open("/dev/console", O_RDONLY | O_NOCTTY | O_CLOEXEC);
    /* Same ioctl as stock `redir printf`. Only release a redirect we acquired. */
    if (console >= 0 && ioctl(slave, TIOCCONS, 0) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            if (dup2(slave, STDIN_FILENO) >= 0 && dup2(slave, STDOUT_FILENO) >= 0 &&
                dup2(slave, STDERR_FILENO) >= 0)
                execl("/bin/sendcmd", "sendcmd", "132", "omcidebug", "showmedata", "131",
                      (char *)NULL);
            _exit(127);
        }
        if (pid > 0) {
            char text[2048];
            size_t used = 0;
            int64_t deadline = monotonic_ms() + OLT_TIMEOUT_MS;
            while (used < sizeof(text) - 1 && ready(master, POLLIN, deadline)) {
                ssize_t count = read(master, text + used, sizeof(text) - used - 1);
                if (count < 0 && (errno == EINTR || errno == EAGAIN))
                    continue;
                if (count <= 0 || memchr(text + used, '\0', (size_t)count))
                    break;
                used += (size_t)count;
                text[used] = '\0';
                if (strstr(text, "Total Record(s) num: 1\n") ||
                    strstr(text, "Total Record(s) num: 1\r\n")) {
                    parse_olt(text);
                    break;
                }
            }
            reap_diagnostic(pid);
        }
        ioctl(console, TIOCCONS, 0);
    }
    if (console >= 0)
        close(console);
    close(slave);
    close(master);
}

static void refresh_olt(int state, int los, time_t uptime)
{
    if (state != 5 || los != 0 || uptime < 0) {
        strcpy(olt, "null");
        olt_read_at = -1;
    } else if (olt_read_at < 0 || uptime - olt_read_at >= OLT_REFRESH_SECONDS) {
        olt_read_at = uptime;
        strcpy(olt, "null");
        query_olt();
    }
}

static int send_response_part(int fd, int64_t deadline, const char *data, size_t length)
{
    for (size_t sent = 0; sent < length;) {
        ssize_t count = send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (count > 0)
            sent += (size_t)count;
        else if (count < 0 && (errno == EAGAIN || errno == EINTR) &&
                 ready(fd, POLLOUT, deadline))
            continue;
        else
            return 0;
    }
    return 1;
}

static int response_header(int fd, int64_t deadline, const char *status, size_t body_length)
{
    char header[192];
    int length = snprintf(header, sizeof(header),
                          "HTTP/1.1 %s\r\nContent-Type: application/json\r\n"
                          "Content-Length: %zu\r\nCache-Control: no-store\r\n"
                          "Connection: close\r\n\r\n", status, body_length);
    return length > 0 && (size_t)length < sizeof(header) &&
           send_response_part(fd, deadline, header, (size_t)length);
}

static void respond(int fd, int64_t deadline, const char *status, const char *body)
{
    size_t length = strlen(body);
    if (response_header(fd, deadline, status, length))
        send_response_part(fd, deadline, body, length);
}

static void serve(int fd)
{
    char request[1024];
    size_t used = 0;
    int64_t deadline = monotonic_ms() + CLIENT_TIMEOUT_MS;
    while (used < sizeof(request) - 1 && ready(fd, POLLIN, deadline)) {
        ssize_t count = recv(fd, request + used, sizeof(request) - used - 1, 0);
        if (count < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (count <= 0 || memchr(request + used, '\0', (size_t)count))
            return;
        used += (size_t)count;
        request[used] = '\0';
        if (!strstr(request, "\r\n\r\n"))
            continue;

        *strstr(request, "\r\n") = '\0';
        char *version = strrchr(request, ' ');
        if (!version || (strcmp(version, " HTTP/1.1") && strcmp(version, " HTTP/1.0"))) {
            respond(fd, deadline, "404 Not Found", "{\"error\":\"not found\"}\n");
            return;
        }
        *version = '\0';
        int gem_port = -1;
        const char prefix[] = "GET /metrics?gem_port_id=";
        if (strncmp(request, prefix, sizeof(prefix) - 1) == 0) {
            const char *id = request + sizeof(prefix) - 1;
            size_t digits = strspn(id, "0123456789");
            if (digits > 0 && digits <= 4 && id[digits] == '\0')
                gem_port = atoi(id);
            if (gem_port < 0 || gem_port > 4095) {
                respond(fd, deadline, "400 Bad Request", "{\"error\":\"invalid GEM port ID\"}\n");
                return;
            }
        } else if (strcmp(request, "GET /metrics") != 0) {
            respond(fd, deadline, "404 Not Found", "{\"error\":\"not found\"}\n");
            return;
        }
        char gem[480], suffix[sizeof(gem) + sizeof(olt) + 64];
        if (!refresh_metrics()) {
            respond(fd, deadline, "500 Internal Server Error", "{\"error\":\"sample too large\"}\n");
            return;
        }
        gem_json(gem_port, gem, sizeof(gem));
        int length = snprintf(suffix, sizeof(suffix), "%s\n  },\n"
                              "  \"olt\": %s,\n  \"provisioning\": ", gem, olt);
        size_t sample_length = strlen(sample);
        size_t provisioning_length = strlen(provisioning);
        deadline = monotonic_ms() + CLIENT_TIMEOUT_MS;
        if (length < 0 || (size_t)length >= sizeof(suffix))
            respond(fd, deadline, "500 Internal Server Error", "{\"error\":\"sample too large\"}\n");
        else if (response_header(fd, deadline, "200 OK", sample_length + (size_t)length + provisioning_length + 3) &&
                 send_response_part(fd, deadline, sample, sample_length) &&
                 send_response_part(fd, deadline, suffix, (size_t)length) &&
                 send_response_part(fd, deadline, provisioning, provisioning_length))
            send_response_part(fd, deadline, "\n}\n", 3);
        return;
    }
    if (used == sizeof(request) - 1)
        respond(fd, deadline, "431 Request Header Fields Too Large", "{\"error\":\"headers too large\"}\n");
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("metrics " ONT_BUILD_VERSION);
        return 0;
    }
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(METRICS_PORT)};
    const char *ip = argc == 2 ? argv[1] : F6005_DEFAULT_IP;
    if (argc > 2 || inet_pton(AF_INET, ip, &address.sin_addr) != 1 ||
        address.sin_addr.s_addr == htonl(INADDR_ANY)) {
        fprintf(stderr, "usage: %s [bind-ipv4]\n", argv[0]);
        return 2;
    }
    int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int reuse = 1;
    if (listener < 0 || setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0 ||
        bind(listener, (const struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(listener, 4) < 0) {
        perror("listen setup");
        return 1;
    }

    read_identity();
    read_model();
    for (;;) {
        int fd = accept(listener, NULL, NULL);
        if (fd >= 0) {
            if (fcntl(fd, F_SETFL, O_NONBLOCK) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0)
                serve(fd);
            close(fd);
        } else if (errno == EMFILE || errno == ENFILE || errno == ENOMEM || errno == ENOBUFS) {
            sleep(1);
        } else if (errno == EBADF || errno == EINVAL || errno == ENOTSOCK) {
            perror("accept");
            return 1;
        }
    }
}
