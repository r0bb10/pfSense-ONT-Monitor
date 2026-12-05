#define _DEFAULT_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/klog.h>

#include "f6005-v3.h"

#define MDIO "/sys/devices/platform/np/test/mdio0_extern_"
#define AN_CONTROL 0
#define AN_STATUS 1
#define AN_ADVERTISEMENT 0x10
#define AN_PARTNER 0x13
#define AN_ENABLED 0x1000
#define AN_RESTART 0x0200
#define AN_COMPLETE 0x0020
#define PAUSE 0x0400
#define CPU1_ONLINE "/sys/devices/system/cpu/cpu1/online"

struct pause_state {
    int mac;
    int control;
    int status;
    int local;
    int partner;
};

static char *log_before, *log_after;
static int log_capacity;

static int mdio_command(const char *path, unsigned int reg, int value)
{
    char command[32];
    int length = value < 0 ? snprintf(command, sizeof(command), "1 7 %x\n", reg)
                           : snprintf(command, sizeof(command), "1 7 %x %x\n", reg, value);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t written = write(fd, command, (size_t)length);
    close(fd);
    return written == length ? 0 : -1;
}

static int mdio_read(unsigned int reg)
{
    int before = klogctl(3, log_before, log_capacity);
    if (before < 0 || mdio_command(MDIO "read", reg, -1) != 0)
        return -1;
    int after = klogctl(3, log_after, log_capacity);
    if (after < 0 || (after <= before && memcmp(log_before, log_after, (size_t)after) == 0))
        return -1;
    log_after[after] = '\0';

    char prefix[64];
    snprintf(prefix, sizeof(prefix), "read phy 0x1, devd 0x7, addr 0x%x, data 0x", reg);
    const char *last = NULL;
    for (const char *match = log_after; (match = strstr(match, prefix)); ++match)
        last = match;
    if (!last || (after > before && memcmp(log_before, log_after, (size_t)before) == 0 &&
                  last < log_after + before))
        return -1;
    char *end;
    const char *start = last + strlen(prefix);
    unsigned long value = strtoul(start, &end, 16);
    return end != start && *end == '\n' && value < 0xffff ? (int)value : -1;
}

static int set_mac(int value)
{
    struct switch_query query = {.operation = SWITCH_MAC_PAUSE_SET, .values = {(uint32_t)value}};
    if (switch_query(&query) != 0)
        return -1;
    query = (struct switch_query){.operation = SWITCH_MAC_PAUSE_GET};
    return switch_query(&query) == 0 && query.values[0] == (uint32_t)value ? 0 : -1;
}

static int read_pause(struct pause_state *state)
{
    struct switch_query query = {.operation = SWITCH_MAC_PAUSE_GET};
    if (switch_query(&query) != 0 || query.values[0] > 1)
        return -1;
    state->mac = query.values[0];
    state->control = mdio_read(AN_CONTROL);
    state->status = mdio_read(AN_STATUS);
    state->local = mdio_read(AN_ADVERTISEMENT);
    state->partner = mdio_read(AN_PARTNER);
    return state->control < 0 || state->status < 0 || state->local < 0 || state->partner < 0 ? -1 : 0;
}

static int pause_negotiated(const struct pause_state *state)
{
    struct switch_query link = {.operation = SWITCH_LINK_GET};
    return state->mac && (state->control & AN_ENABLED) && !(state->control & AN_RESTART) &&
           (state->status & AN_COMPLETE) && (state->local & state->partner & PAUSE) &&
           switch_query(&link) == 0 && link.values[0] == 1 && link.values[2] == 2;
}

static int pause_restored(const struct pause_state *state)
{
    return !state->mac && !(state->local & PAUSE);
}

static void restore_pause_configuration(const struct pause_state *before, int mac_changed)
{
    int phy_ok = mdio_command(MDIO "write", AN_ADVERTISEMENT, before->local) == 0 &&
                 mdio_read(AN_ADVERTISEMENT) == before->local;
    int mac_ok = !mac_changed || set_mac(before->mac) == 0;
    if (!phy_ok || !mac_ok)
        fputs("Could not verify flow-control rollback.\n", stderr);
}

static int apply_pause(const struct pause_state *before, int enable)
{
    int advertisement = enable ? before->local | PAUSE : before->local & ~PAUSE;
    int change_phy = advertisement != before->local;
    int change_mac = before->mac != enable;
    if (change_phy && (!(before->control & AN_ENABLED) || (before->control & AN_RESTART) ||
                       (enable && (!(before->status & AN_COMPLETE) || !(before->partner & PAUSE))))) {
        fputs("Autonegotiation or partner is not ready; no changes made.\n", stderr);
        return 1;
    }
    if (change_mac && set_mac(enable) != 0) {
        if (set_mac(before->mac) != 0)
            fputs("Could not verify MAC rollback.\n", stderr);
        return 1;
    }
    if (change_phy) {
        if (mdio_command(MDIO "write", AN_ADVERTISEMENT, advertisement) != 0 ||
            mdio_read(AN_ADVERTISEMENT) != advertisement) {
            restore_pause_configuration(before, change_mac);
            fputs("Could not verify PHY advertisement.\n", stderr);
            return 1;
        }
        if (mdio_command(MDIO "write", AN_CONTROL, before->control | AN_RESTART) != 0) {
            restore_pause_configuration(before, change_mac);
            fputs("Could not restart PHY autonegotiation.\n", stderr);
            return 1;
        }
        sleep(2);
    }
    for (int attempt = 0; attempt < (change_phy ? 5 : 1); ++attempt) {
        struct pause_state after;
        if (read_pause(&after) == 0 &&
            (enable ? pause_negotiated(&after) : pause_restored(&after))) {
            puts(enable ? "MAC + symmetric PHY PAUSE verified." : "Stock MAC and PAUSE advertisement restored.");
            return 0;
        }
        if (change_phy && attempt < 4)
            sleep(1);
    }
    fputs("Could not verify final flow-control state; inspect status before retrying.\n", stderr);
    return 1;
}

static int run_flowcontrol(const char *action)
{
    struct pause_state state;
    if (read_pause(&state) != 0) {
        fputs("Could not read the MAC or PHY state.\n", stderr);
        return 1;
    }
    if (strcmp(action, "enable") == 0 || strcmp(action, "restore") == 0)
        return apply_pause(&state, strcmp(action, "enable") == 0);
    if (strcmp(action, "verify-restored") == 0)
        return pause_restored(&state) ? 0 : 1;

    int negotiated = pause_negotiated(&state);
    printf("MAC=%d AN=0x%04x AN-status=0x%04x local=0x%04x partner=0x%04x symmetric-pause=%s\n",
           state.mac, state.control, state.status, state.local, state.partner, negotiated ? "yes" : "no");
    return strcmp(action, "verify") == 0 && !negotiated ? 1 : 0;
}

static int run_cpu1(const char *action)
{
    char state[4];
    if (!read_line(CPU1_ONLINE, state, sizeof(state)) ||
        (strcmp(state, "0") != 0 && strcmp(state, "1") != 0)) {
        fputs("Could not read CPU1 state.\n", stderr);
        return 1;
    }

    if (strcmp(action, "status") != 0) {
        const char *desired = strcmp(action, "online") == 0 ? "1\n" : "0\n";
        if (state[0] != desired[0]) {
            int fd = open(CPU1_ONLINE, O_WRONLY | O_CLOEXEC);
            if (fd < 0) {
                perror("CPU1 state");
                return 1;
            }
            ssize_t written = write(fd, desired, 2);
            close(fd);
            if (written != 2 || !read_line(CPU1_ONLINE, state, sizeof(state)) ||
                state[0] != desired[0] || state[1] != '\0') {
                fputs("Could not verify CPU1 state.\n", stderr);
                return 1;
            }
        }
    }
    puts(state[0] == '1' ? "CPU1 online" : "CPU1 offline");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        puts("hardware " ONT_BUILD_VERSION);
        return 0;
    }
    int cpu1 = argc == 3 && strcmp(argv[1], "cpu1") == 0 &&
               (strcmp(argv[2], "status") == 0 || strcmp(argv[2], "online") == 0 ||
                strcmp(argv[2], "offline") == 0);
    int flowcontrol = argc == 3 && strcmp(argv[1], "flowcontrol") == 0 &&
                      (strcmp(argv[2], "status") == 0 || strcmp(argv[2], "verify") == 0 ||
                       strcmp(argv[2], "verify-restored") == 0 ||
                       strcmp(argv[2], "enable") == 0 || strcmp(argv[2], "restore") == 0);
    if (!cpu1 && !flowcontrol) {
        fprintf(stderr, "usage: %s cpu1 status|online|offline\n"
                        "       %s flowcontrol status|verify|verify-restored|enable|restore\n",
                argv[0], argv[0]);
        return 2;
    }
    char firmware[32];
    if (!read_line("/etc/zte_ver_num", firmware, sizeof(firmware)) ||
        strcmp(firmware, F6005_TESTED_FIRMWARE) != 0) {
        fputs("Unsupported ONT firmware.\n", stderr);
        return 12;
    }
    /* Serialize reads and writes across exporter and control processes. */
    int lock = open("/var/ont-pause.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (lock < 0) {
        perror("hardware lock");
        return 1;
    }
    if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
        perror("hardware lock");
        close(lock);
        return 1;
    }
    if (cpu1) {
        int result = run_cpu1(argv[2]);
        close(lock);
        return result;
    }
    log_capacity = klogctl(10, NULL, 0);
    if (log_capacity <= 0 || log_capacity > 1024 * 1024) {
        close(lock);
        return 1;
    }
    log_before = malloc((size_t)log_capacity);
    log_after = malloc((size_t)log_capacity + 1);
    int result = log_before && log_after ? run_flowcontrol(argv[2]) : 1;
    free(log_before);
    free(log_after);
    close(lock);
    return result;
}
