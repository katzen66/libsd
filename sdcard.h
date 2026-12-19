#ifndef SDCARD_H
#define SDCARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "hardware/spi.h"
#include "pico/stdlib.h"

/*
 * Minimal SD card (SPI mode) driver for RP2040 / Pico SDK.
 *
 * Wiring (example, SPI0):
 *   MISO -> GP16 (RX)
 *   CS   -> GP17 (active low, any GPIO)
 *   SCK  -> GP18
 *   MOSI -> GP19 (TX)
 *
 * Call sd_spi_config() once, then sd_init(). After sd_init() succeeds,
 * sd_read_block()/sd_write_block() transfer single 512-byte sectors.
 */

typedef struct {
    spi_inst_t *spi;
    uint pin_miso;
    uint pin_cs;
    uint pin_sck;
    uint pin_mosi;
    uint32_t baud_slow;
    uint32_t baud_fast;
    bool sdhc; /* true for SDHC/SDXC (block addressing), false for SDSC (byte addressing) */
} sd_spi_t;

/* Configure the SPI peripheral and GPIO pins. Does not touch the card. */
void sd_spi_config(sd_spi_t *sd, spi_inst_t *spi,
                   uint pin_miso, uint pin_cs, uint pin_sck, uint pin_mosi);

/* Initialize the card in SPI mode. Returns true on success. */
bool sd_init(sd_spi_t *sd);

/* Read one 512-byte block. buf must point to at least 512 bytes. */
bool sd_read_block(sd_spi_t *sd, uint32_t block_addr, uint8_t *buf);

/* Write one 512-byte block. buf must point to at least 512 bytes. */
bool sd_write_block(sd_spi_t *sd, uint32_t block_addr, const uint8_t *buf);

/* Read `count` consecutive 512-byte blocks into buf (count * 512 bytes). */
bool sd_read_blocks(sd_spi_t *sd, uint32_t block_addr, uint8_t *buf, size_t count);

/* Write `count` consecutive 512-byte blocks from buf (count * 512 bytes). */
bool sd_write_blocks(sd_spi_t *sd, uint32_t block_addr, const uint8_t *buf, size_t count);

/* Send a raw SD command (CS handled). Returns R1; optionally reads `rlen` extra bytes into rbuf. */
uint8_t sd_raw_cmd(sd_spi_t *sd, uint8_t cmd, uint32_t arg, uint8_t crc, uint8_t *rbuf, size_t rlen);

#endif /* SDCARD_H */
