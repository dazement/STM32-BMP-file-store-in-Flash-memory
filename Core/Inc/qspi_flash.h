#ifndef QSPI_FLASH_H
#define QSPI_FLASH_H

#include "main.h"

/* W25Q128 on the board's QUADSPI. Commands and addresses use 1 line; bulk
   reads (0x6B) and page programs (0x32) move data on 4 lines. Commands,
   data transfers and BUSY waits all finish on the QUADSPI interrupt; the CPU
   sleeps in WFI meanwhile. The functions still return only when the step is done. */
HAL_StatusTypeDef QspiFlash_ReadId(QSPI_HandleTypeDef *qspi, uint8_t id[3]);
HAL_StatusTypeDef QspiFlash_EnableQuad(QSPI_HandleTypeDef *qspi);
HAL_StatusTypeDef QspiFlash_Read(QSPI_HandleTypeDef *qspi, uint32_t address,
                                 uint8_t *data, uint32_t count);
HAL_StatusTypeDef QspiFlash_EraseSector(QSPI_HandleTypeDef *qspi, uint32_t address);
HAL_StatusTypeDef QspiFlash_EraseBlock64(QSPI_HandleTypeDef *qspi, uint32_t address);
HAL_StatusTypeDef QspiFlash_ProgramPage(QSPI_HandleTypeDef *qspi, uint32_t address,
                                        uint8_t *data, uint32_t count);

#endif
