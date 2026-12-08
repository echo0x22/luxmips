/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef SPIDEV_H
#define SPIDEV_H
#include <hcuapi/iocbase.h>
#define SPI_CPHA 1
#define SPI_CPOL 2
#define SPI_MODE_0 0
#define SPI_MODE_1 1
#define SPI_MODE_2 2
#define SPI_MODE_3 3
#define SPI_CS_HIGH 4
#define SPI_LSB_FIRST 8
#define SPI_3WIRE 16
#define SPI_LOOP 32
#define SPI_NO_CS 64
#define SPI_READY 128
#define SPI_TX_DUAL 256
#define SPI_TX_QUAD 512
#define SPI_RX_DUAL 1024
#define SPI_RX_QUAD 2048
struct spi_ioc_transfer
{
  uint32_t tx_buf;
  uint32_t rx_buf;
  uint32_t len;
  uint32_t speed_hz;
  uint16_t delay_usecs;
  uint8_t bits_per_word;
  uint8_t cs_change;
  uint8_t tx_nbits;
  uint8_t rx_nbits;
  uint16_t pad;
};
#define SPI_MSGSIZE(count) ((sizeof(struct spi_ioc_transfer) * (count) >= (1UL << _IOC_SIZEBITS)) ? 0 : sizeof(struct spi_ioc_transfer) * (count))
#define SPI_IOC_MESSAGE(count) _IOW(SPI_IOCBASE, 0, char[SPI_MSGSIZE(count)])
#define SPI_IOC_RD_MODE _IOR(SPI_IOCBASE, 1, uint8_t)
#define SPI_IOC_WR_MODE _IOW(SPI_IOCBASE, 1, uint8_t)
#define SPI_IOC_RD_LSB_FIRST _IOR(SPI_IOCBASE, 2, uint8_t)
#define SPI_IOC_WR_LSB_FIRST _IOW(SPI_IOCBASE, 2, uint8_t)
#define SPI_IOC_RD_BITS_PER_WORD _IOR(SPI_IOCBASE, 3, uint8_t)
#define SPI_IOC_WR_BITS_PER_WORD _IOW(SPI_IOCBASE, 3, uint8_t)
#define SPI_IOC_RD_MAX_SPEED_HZ _IOR(SPI_IOCBASE, 4, uint32_t)
#define SPI_IOC_WR_MAX_SPEED_HZ _IOW(SPI_IOCBASE, 4, uint32_t)
#define SPI_IOC_RD_MODE32 _IOR(SPI_IOCBASE, 5, uint32_t)
#define SPI_IOC_WR_MODE32 _IOW(SPI_IOCBASE, 5, uint32_t)
#endif
