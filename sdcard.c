#include "sdcard.h"

#include <stdio.h>
#include <string.h>
#include "hardware/gpio.h"

/* SD commands (SPI mode) */
#define CMD0_GO_IDLE_STATE        0
#define CMD8_SEND_IF_COND         8
#define CMD16_SET_BLOCKLEN        16
#define CMD12_STOP_TRANSMISSION   12
#define CMD17_READ_SINGLE_BLOCK   17
#define CMD18_READ_MULTIPLE_BLOCK 18
#define CMD24_WRITE_BLOCK         24
#define CMD25_WRITE_MULTIPLE_BLOCK 25
#define CMD55_APP_CMD             55
#define CMD58_READ_OCR            58
#define ACMD41_SD_SEND_OP_COND    41

#define TOKEN_START_MULT_WRITE 0xFC
#define TOKEN_STOP_TRAN        0xFD

#define R1_IDLE        0x01
#define R1_ILLEGAL_CMD 0x04

#define DATA_TOKEN     0xFE

static inline void cs_select(sd_spi_t *sd)
{
    gpio_put(sd->pin_cs, 0);
}

static inline void cs_deselect(sd_spi_t *sd)
{
    gpio_put(sd->pin_cs, 1);
}

static uint8_t spi_xfer_byte(sd_spi_t *sd, uint8_t tx)
{
    uint8_t rx = 0xFF;
    spi_write_read_blocking(sd->spi, &tx, &rx, 1);
    return rx;
}

static void spi_send_ff(sd_spi_t *sd, size_t n)
{
    uint8_t ff = 0xFF;
    for (size_t i = 0; i < n; i++) {
        spi_write_blocking(sd->spi, &ff, 1);
    }
}

static void sd_wait_ready(sd_spi_t *sd)
{
    /* Card pulls MISO low while busy. Wait for 0xFF. */
    absolute_time_t deadline = make_timeout_time_ms(500);
    while (!time_reached(deadline)) {
        if (spi_xfer_byte(sd, 0xFF) == 0xFF) return;
    }
}

static uint8_t sd_command(sd_spi_t *sd, uint8_t cmd, uint32_t arg, uint8_t crc)
{
    uint8_t packet[6];
    packet[0] = (uint8_t)(0x40 | cmd);
    packet[1] = (uint8_t)(arg >> 24);
    packet[2] = (uint8_t)(arg >> 16);
    packet[3] = (uint8_t)(arg >> 8);
    packet[4] = (uint8_t)(arg);
    packet[5] = crc;

    sd_wait_ready(sd);
    spi_write_blocking(sd->spi, packet, sizeof(packet));

    /* Read R1: response has bit 7 clear. Allow up to 10 bytes (NCR). */
    for (int i = 0; i < 10; i++) {
        uint8_t r1 = spi_xfer_byte(sd, 0xFF);
        if ((r1 & 0x80) == 0) return r1;
    }
    return 0xFF; /* timeout / no response */
}

static uint8_t sd_acmd(sd_spi_t *sd, uint8_t cmd, uint32_t arg, uint8_t crc)
{
    /* CMD55 prefix: complete transaction */
    cs_select(sd);
    uint8_t r1 = sd_command(sd, CMD55_APP_CMD, 0, 0x65);
    cs_deselect(sd);
    spi_xfer_byte(sd, 0xFF);
    if (r1 > 1) return r1;

    /* Actual application command: CS left selected for caller */
    cs_select(sd);
    return sd_command(sd, cmd, arg, crc);
}

void sd_spi_config(sd_spi_t *sd, spi_inst_t *spi,
                   uint pin_miso, uint pin_cs, uint pin_sck, uint pin_mosi)
{
    sd->spi = spi;
    sd->pin_miso = pin_miso;
    sd->pin_cs = pin_cs;
    sd->pin_sck = pin_sck;
    sd->pin_mosi = pin_mosi;
    sd->baud_slow = 400 * 1000;
    sd->baud_fast = 12 * 1000 * 1000;
    sd->sdhc = false;
}

bool sd_init(sd_spi_t *sd)
{
    spi_init(sd->spi, sd->baud_slow);
    spi_set_format(sd->spi, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);

    gpio_set_function(sd->pin_miso, GPIO_FUNC_SPI);
    gpio_set_function(sd->pin_sck, GPIO_FUNC_SPI);
    gpio_set_function(sd->pin_mosi, GPIO_FUNC_SPI);

    gpio_init(sd->pin_cs);
    gpio_set_dir(sd->pin_cs, GPIO_OUT);
    cs_deselect(sd);

    /* >= 74 clock cycles with CS high and MOSI high. */
    spi_send_ff(sd, 10);

    /* CMD0: enter SPI idle state (retry a few times). */
    uint8_t r1 = 0xFF;
    for (int tries = 0; tries < 10; tries++) {
        cs_select(sd);
        r1 = sd_command(sd, CMD0_GO_IDLE_STATE, 0, 0x95);
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        if (r1 == R1_IDLE) break;
        sleep_ms(10);
    }
    if (r1 != R1_IDLE) {
        printf("sd: CMD0 failed (R1=0x%02x)\n", r1);
        return false;
    }

    /* CMD8: check voltage range / SD version. */
    cs_select(sd);
    r1 = sd_command(sd, CMD8_SEND_IF_COND, 0x000001AA, 0x87);
    bool sdv2 = false;
    if (r1 == R1_IDLE) {
        uint8_t r7[4] = {0};
        spi_read_blocking(sd->spi, 0xFF, r7, 4);
        sdv2 = (r7[2] == 0x01 && r7[3] == 0xAA);
        if (!sdv2) {
            printf("sd: CMD8 bad echo\n");
            cs_deselect(sd);
            spi_xfer_byte(sd, 0xFF);
            return false;
        }
    } else if (r1 & R1_ILLEGAL_CMD) {
        /* SD v1 or MMC */
        sdv2 = false;
    } else {
        printf("sd: CMD8 failed (R1=0x%02x)\n", r1);
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        return false;
    }
    cs_deselect(sd);
    spi_xfer_byte(sd, 0xFF);

    /* ACMD41: initialize card. */
    absolute_time_t deadline = make_timeout_time_ms(1000);
    uint32_t acmd41_arg = sdv2 ? 0x40000000 : 0; /* HCS for SDv2 */
    for (;;) {
        r1 = sd_acmd(sd, ACMD41_SD_SEND_OP_COND, acmd41_arg, 0x65);
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        if (r1 == 0x00) break;
        if (time_reached(deadline)) {
            printf("sd: ACMD41 timeout (R1=0x%02x)\n", r1);
            return false;
        }
        sleep_ms(10);
    }

    /* CMD58: read OCR to detect SDHC/SDXC (CCS bit). */
    sd->sdhc = false;
    if (sdv2) {
        cs_select(sd);
        r1 = sd_command(sd, CMD58_READ_OCR, 0, 0xFD);
        if (r1 == 0x00) {
            uint8_t ocr[4] = {0};
            spi_read_blocking(sd->spi, 0xFF, ocr, 4);
            sd->sdhc = (ocr[0] & 0x40) != 0; /* CCS */
        }
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
    }

    /* For SDSC, force block length to 512 bytes. */
    if (!sd->sdhc) {
        cs_select(sd);
        r1 = sd_command(sd, CMD16_SET_BLOCKLEN, 512, 0x15);
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        if (r1 != 0x00) {
            printf("sd: CMD16 failed (R1=0x%02x)\n", r1);
            return false;
        }
    }

    /* Speed up after init. */
    spi_set_baudrate(sd->spi, sd->baud_fast);

    printf("sd: init ok (%s)\n", sd->sdhc ? "SDHC/SDXC" : "SDSC");
    return true;
}

bool sd_read_block(sd_spi_t *sd, uint32_t block_addr, uint8_t *buf)
{
    if (!sd->sdhc) block_addr *= 512; /* SDSC uses byte addressing */

    cs_select(sd);
    uint8_t r1 = sd_command(sd, CMD17_READ_SINGLE_BLOCK, block_addr, 0xFF);
    if (r1 != 0x00) {
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        printf("sd: CMD17 failed (R1=0x%02x)\n", r1);
        return false;
    }

    /* Wait for data token 0xFE. */
    absolute_time_t deadline = make_timeout_time_ms(200);
    uint8_t token = 0xFF;
    while (!time_reached(deadline)) {
        token = spi_xfer_byte(sd, 0xFF);
        if (token == DATA_TOKEN) break;
        if (token != 0xFF) break; /* error token */
    }
    if (token != DATA_TOKEN) {
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        printf("sd: read data token timeout (0x%02x)\n", token);
        return false;
    }

    spi_read_blocking(sd->spi, 0xFF, buf, 512);

    /* Discard CRC. */
    uint8_t crc[2];
    spi_read_blocking(sd->spi, 0xFF, crc, 2);

    cs_deselect(sd);
    spi_xfer_byte(sd, 0xFF);
    return true;
}

bool sd_write_block(sd_spi_t *sd, uint32_t block_addr, const uint8_t *buf)
{
    if (!sd->sdhc) block_addr *= 512;

    cs_select(sd);
    uint8_t r1 = sd_command(sd, CMD24_WRITE_BLOCK, block_addr, 0xFF);
    if (r1 != 0x00) {
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        printf("sd: CMD24 failed (R1=0x%02x)\n", r1);
        return false;
    }

    /* One byte gap, then data token. */
    spi_xfer_byte(sd, 0xFF);
    spi_xfer_byte(sd, DATA_TOKEN);
    spi_write_blocking(sd->spi, buf, 512);

    /* Dummy CRC. */
    uint8_t crc[2] = {0xFF, 0xFF};
    spi_write_blocking(sd->spi, crc, 2);

    /* Data response token: 0bxxx0sss1, 0x05 = accepted. */
    uint8_t resp = spi_xfer_byte(sd, 0xFF);
    if ((resp & 0x1F) != 0x05) {
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        printf("sd: write rejected (resp=0x%02x)\n", resp);
        return false;
    }

    /* Wait for card to finish programming (busy = 0x00). */
    absolute_time_t deadline = make_timeout_time_ms(500);
    bool done = false;
    while (!time_reached(deadline)) {
        if (spi_xfer_byte(sd, 0xFF) == 0xFF) {
            done = true;
            break;
        }
    }

    cs_deselect(sd);
    spi_xfer_byte(sd, 0xFF);

    if (!done) {
        printf("sd: write busy timeout\n");
        return false;
    }
    return true;
}

bool sd_read_blocks(sd_spi_t *sd, uint32_t block_addr, uint8_t *buf, size_t count)
{
    if (count == 0) return true;
    if (!sd->sdhc) block_addr *= 512;

    cs_select(sd);
    uint8_t r1 = sd_command(sd, CMD18_READ_MULTIPLE_BLOCK, block_addr, 0xFF);
    if (r1 != 0x00) {
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        printf("sd: CMD18 failed (R1=0x%02x)\n", r1);
        return false;
    }

    for (size_t i = 0; i < count; i++) {
        /* Wait for data token 0xFE. */
        absolute_time_t deadline = make_timeout_time_ms(200);
        uint8_t token = 0xFF;
        while (!time_reached(deadline)) {
            token = spi_xfer_byte(sd, 0xFF);
            if (token == DATA_TOKEN) break;
            if (token != 0xFF) break; /* error token */
        }
        if (token != DATA_TOKEN) {
            /* Abort the multi-block transfer. */
            sd_command(sd, CMD12_STOP_TRANSMISSION, 0, 0xFF);
            sd_wait_ready(sd);
            cs_deselect(sd);
            spi_xfer_byte(sd, 0xFF);
            printf("sd: read data token timeout (0x%02x, block %u/%u)\n",
                   token, (unsigned)i, (unsigned)count);
            return false;
        }

        spi_read_blocking(sd->spi, 0xFF, buf + i * 512, 512);
        uint8_t crc[2];
        spi_read_blocking(sd->spi, 0xFF, crc, 2);
    }

    /* Stop transmission (CMD12 is R1b: busy follows). */
    r1 = sd_command(sd, CMD12_STOP_TRANSMISSION, 0, 0xFF);
    sd_wait_ready(sd);
    cs_deselect(sd);
    spi_xfer_byte(sd, 0xFF);
    if (r1 != 0x00) {
        printf("sd: CMD12 failed (R1=0x%02x)\n", r1);
        return false;
    }
    return true;
}

bool sd_write_blocks(sd_spi_t *sd, uint32_t block_addr, const uint8_t *buf, size_t count)
{
    if (count == 0) return true;
    if (!sd->sdhc) block_addr *= 512;

    cs_select(sd);
    uint8_t r1 = sd_command(sd, CMD25_WRITE_MULTIPLE_BLOCK, block_addr, 0xFF);
    if (r1 != 0x00) {
        cs_deselect(sd);
        spi_xfer_byte(sd, 0xFF);
        printf("sd: CMD25 failed (R1=0x%02x)\n", r1);
        return false;
    }

    for (size_t i = 0; i < count; i++) {
        sd_wait_ready(sd);
        spi_xfer_byte(sd, 0xFF); /* gap */
        spi_xfer_byte(sd, TOKEN_START_MULT_WRITE);

        spi_write_blocking(sd->spi, buf + i * 512, 512);

        uint8_t crc[2] = {0xFF, 0xFF};
        spi_write_blocking(sd->spi, crc, 2);

        uint8_t resp = spi_xfer_byte(sd, 0xFF);
        if ((resp & 0x1F) != 0x05) {
            /* Abort with stop token. */
            sd_wait_ready(sd);
            spi_xfer_byte(sd, TOKEN_STOP_TRAN);
            sd_wait_ready(sd);
            cs_deselect(sd);
            spi_xfer_byte(sd, 0xFF);
            printf("sd: write rejected (resp=0x%02x, block %u/%u)\n",
                   resp, (unsigned)i, (unsigned)count);
            return false;
        }

        /* Wait for card to finish programming this block. */
        absolute_time_t deadline = make_timeout_time_ms(500);
        bool done = false;
        while (!time_reached(deadline)) {
            if (spi_xfer_byte(sd, 0xFF) == 0xFF) { done = true; break; }
        }
        if (!done) {
            sd_wait_ready(sd);
            spi_xfer_byte(sd, TOKEN_STOP_TRAN);
            sd_wait_ready(sd);
            cs_deselect(sd);
            spi_xfer_byte(sd, 0xFF);
            printf("sd: write busy timeout (block %u/%u)\n", (unsigned)i, (unsigned)count);
            return false;
        }
    }

    /* Stop multi-block write. */
    sd_wait_ready(sd);
    spi_xfer_byte(sd, TOKEN_STOP_TRAN);

    /* Card may be busy after stop token. */
    absolute_time_t deadline = make_timeout_time_ms(500);
    bool done = false;
    while (!time_reached(deadline)) {
        if (spi_xfer_byte(sd, 0xFF) == 0xFF) { done = true; break; }
    }

    cs_deselect(sd);
    spi_xfer_byte(sd, 0xFF);

    if (!done) {
        printf("sd: stop-tran busy timeout\n");
        return false;
    }
    return true;
}

uint8_t sd_raw_cmd(sd_spi_t *sd, uint8_t cmd, uint32_t arg, uint8_t crc, uint8_t *rbuf, size_t rlen)
{
    cs_select(sd);
    uint8_t r1 = sd_command(sd, cmd, arg, crc);
    if (rbuf && rlen > 0) {
        spi_read_blocking(sd->spi, 0xFF, rbuf, rlen);
    }
    cs_deselect(sd);
    spi_xfer_byte(sd, 0xFF);
    return r1;
}
