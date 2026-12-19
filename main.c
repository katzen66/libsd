#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "pico/stdlib.h"
#include "sdcard.h"

/*
 * Minimal SD card SPI interactive console for RP2040.
 *
 * Wiring (SPI0 default in this build):
 *   MISO -> GP4
 *   CS   -> GP5
 *   SCK  -> GP2
 *   MOSI -> GP3
 *   VCC  -> 3V3 (or module VCC via regulator as appropriate)
 *   GND  -> GND
 */
#define SPI_INST spi0
#define PIN_MISO 4
#define PIN_CS   5
#define PIN_SCK  2
#define PIN_MOSI 3

#define MAX_BLOCKS 4

static sd_spi_t sd;
static bool sd_ready = false;
static uint8_t buf[MAX_BLOCKS * 512];

static void hexdump(const uint8_t *data, size_t len, uint32_t base)
{
    for (size_t i = 0; i < len; i += 16) {
        printf("%08lx: ", (unsigned long)(base + i));
        size_t n = len - i;
        if (n > 16) n = 16;
        for (size_t j = 0; j < 16; j++) {
            if (j < n) printf("%02x ", data[i + j]);
            else printf("   ");
            if (j == 7) printf(" ");
        }
        printf(" |");
        for (size_t j = 0; j < n; j++) {
            char c = (char)data[i + j];
            putchar(isprint((unsigned char)c) ? c : '.');
        }
        printf("|\n");
    }
}

static void cmd_help(void)
{
    printf("Commands:\n");
    printf("  help                         Show this help\n");
    printf("  init                         (Re)initialize SD card\n");
    printf("  stat                         Show card status\n");
    printf("  read <lba> [count]           Read block(s) and hexdump (count default 1, max %d)\n", MAX_BLOCKS);
    printf("  read512 <lba> [count]        Read block(s) and dump full 512 bytes each\n");
    printf("  write <lba> <byte> [count]   Fill+write block(s) with byte value (DANGEROUS)\n");
    printf("  raw <cmd> <arg> [crc] [rlen] Send raw SD command, print R1 (+ extra bytes)\n");
    printf("Notes: numbers are decimal or 0xhex. LBA is a 512-byte block address.\n");
}

static void cmd_stat(void)
{
    printf("sd: ready=%s type=%s spi=%s miso=%u cs=%u sck=%u mosi=%u\n",
           sd_ready ? "yes" : "no",
           sd.sdhc ? "SDHC/SDXC(block)" : "SDSC(byte)",
           sd.spi == spi0 ? "spi0" : "spi1",
           sd.pin_miso, sd.pin_cs, sd.pin_sck, sd.pin_mosi);
}

static bool parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) return false;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 0);
    if (end == s || *end != '\0') return false;
    *out = (uint32_t)v;
    return true;
}

static int cmd_init(void)
{
    sd_spi_config(&sd, SPI_INST, PIN_MISO, PIN_CS, PIN_SCK, PIN_MOSI);
    sd_ready = sd_init(&sd);
    if (!sd_ready) {
        printf("init failed\n");
        return 1;
    }
    return 0;
}

static void cmd_read(int argc, char **argv, bool full)
{
    if (!sd_ready) { printf("card not initialized (run: init)\n"); return; }
    if (argc < 2) { printf("usage: %s <lba> [count]\n", argv[0]); return; }
    uint32_t lba = 0, count = 1;
    if (!parse_u32(argv[1], &lba)) { printf("bad lba\n"); return; }
    if (argc >= 3 && !parse_u32(argv[2], &count)) { printf("bad count\n"); return; }
    if (count < 1 || count > MAX_BLOCKS) { printf("count must be 1..%d\n", MAX_BLOCKS); return; }

    bool ok;
    if (count == 1) ok = sd_read_block(&sd, lba, buf);
    else ok = sd_read_blocks(&sd, lba, buf, count);
    if (!ok) { printf("read failed\n"); return; }

    for (uint32_t i = 0; i < count; i++) {
        printf("Block %lu (%s):\n", (unsigned long)(lba + i), full ? "full" : "first 128 bytes");
        hexdump(buf + i * 512, full ? 512 : 128, (uint32_t)i * 512);
        if (i == 0 || count == 1) {
            printf("block[%lu] signature: %02x %02x\n",
                   (unsigned long)(lba + i), buf[i * 512 + 510], buf[i * 512 + 511]);
        }
    }
}

static void cmd_write(int argc, char **argv)
{
    if (!sd_ready) { printf("card not initialized (run: init)\n"); return; }
    if (argc < 3) { printf("usage: write <lba> <byte> [count]\n"); return; }
    uint32_t lba = 0, val = 0, count = 1;
    if (!parse_u32(argv[1], &lba) || !parse_u32(argv[2], &val)) { printf("bad args\n"); return; }
    if (argc >= 4 && !parse_u32(argv[3], &count)) { printf("bad count\n"); return; }
    if (count < 1 || count > MAX_BLOCKS) { printf("count must be 1..%d\n", MAX_BLOCKS); return; }
    if (val > 0xFF) { printf("byte value must be 0..255\n"); return; }

    printf("WARNING: writing %lu block(s) at lba %lu filled with 0x%02lx\n",
           (unsigned long)count, (unsigned long)lba, (unsigned long)val);
    printf("Type YES to confirm: ");

    char confirm[16];
    int p = 0;
    while (p < (int)sizeof(confirm) - 1) {
        int c = getchar();
        if (c == EOF) { sleep_ms(1); continue; }
        if (c == '\r' || c == '\n') { putchar('\n'); break; }
        confirm[p++] = (char)c;
        putchar(c);
    }
    confirm[p] = '\0';
    if (strcmp(confirm, "YES") != 0) { printf("aborted\n"); return; }

    memset(buf, (int)val, count * 512);
    bool ok;
    if (count == 1) ok = sd_write_block(&sd, lba, buf);
    else ok = sd_write_blocks(&sd, lba, buf, count);
    printf("write %s\n", ok ? "ok" : "FAILED");
}

static void cmd_raw(int argc, char **argv)
{
    if (sd.spi == NULL) { printf("run init first (to configure SPI)\n"); return; }
    if (argc < 3) { printf("usage: raw <cmd> <arg> [crc] [rlen]\n"); return; }
    uint32_t cmd = 0, arg = 0, crc = 0xFF, rlen = 0;
    if (!parse_u32(argv[1], &cmd) || !parse_u32(argv[2], &arg)) { printf("bad args\n"); return; }
    if (argc >= 4 && !parse_u32(argv[3], &crc)) { printf("bad crc\n"); return; }
    if (argc >= 5 && !parse_u32(argv[4], &rlen)) { printf("bad rlen\n"); return; }
    if (rlen > 16) rlen = 16;

    uint8_t extra[16] = {0};
    uint8_t r1 = sd_raw_cmd(&sd, (uint8_t)cmd, arg, (uint8_t)crc, rlen ? extra : NULL, rlen);
    printf("R1=0x%02x\n", r1);
    if (rlen) {
        printf("extra:");
        for (uint32_t i = 0; i < rlen; i++) printf(" %02x", extra[i]);
        printf("\n");
    }
}

static int tokenize(char *line, char **argv, int max)
{
    int argc = 0;
    char *p = line;
    while (*p && argc < max) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) *p++ = '\0';
    }
    return argc;
}

static void run_command(char *line)
{
    char *argv[8];
    int argc = tokenize(line, argv, 8);
    if (argc == 0) return;

    if (strcmp(argv[0], "help") == 0 || strcmp(argv[0], "?") == 0) cmd_help();
    else if (strcmp(argv[0], "init") == 0) cmd_init();
    else if (strcmp(argv[0], "stat") == 0) cmd_stat();
    else if (strcmp(argv[0], "read") == 0 || strcmp(argv[0], "r") == 0) cmd_read(argc, argv, false);
    else if (strcmp(argv[0], "read512") == 0 || strcmp(argv[0], "dump") == 0) cmd_read(argc, argv, true);
    else if (strcmp(argv[0], "write") == 0 || strcmp(argv[0], "w") == 0) cmd_write(argc, argv);
    else if (strcmp(argv[0], "raw") == 0) cmd_raw(argc, argv);
    else printf("unknown command: %s (try 'help')\n", argv[0]);
}

int main(void)
{
    stdio_init_all();
    sleep_ms(3000);
    printf("\nSD card SPI console\n");
    printf("Pins: SPI%d MISO=%d CS=%d SCK=%d MOSI=%d\n",
           (SPI_INST == spi0) ? 0 : 1, PIN_MISO, PIN_CS, PIN_SCK, PIN_MOSI);
    printf("Type 'help' for commands. Auto-init...\n");
    cmd_init();

    char line[128];
    int pos = 0;
    printf("> ");
    while (true) {
        int c = getchar();
        if (c == EOF) { sleep_ms(1); continue; }
        if (c == '\r' || c == '\n') {
            putchar('\n');
            line[pos] = '\0';
            run_command(line);
            pos = 0;
            printf("> ");
        } else if (c == 0x7f || c == 0x08) {
            if (pos > 0) { pos--; printf("\b \b"); }
        } else if (pos < (int)sizeof(line) - 1 && isprint(c)) {
            line[pos++] = (char)c;
            putchar(c);
        }
    }
}
