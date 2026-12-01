#include "qspi_flash.h"

#define PAGE_BYTES   256U
#define SECTOR_BYTES 4096U
#define IO_TIMEOUT   100U
#define READ_QUAD    0x6BU  /* Fast Read Quad Output: 8 dummy clocks, data on 4 lines */
#define PROGRAM_QUAD 0x32U  /* Quad Input Page Program: data on 4 lines */

/* 1 while an interrupt-driven QSPI step runs; the HAL callbacks below end it. */
static volatile uint32_t pending;
static volatile HAL_StatusTypeDef result;

static void finish(HAL_StatusTypeDef status)
{
  result = status;
  pending = 0;
}

void HAL_QSPI_RxCpltCallback(QSPI_HandleTypeDef *qspi) { (void)qspi; finish(HAL_OK); }
void HAL_QSPI_TxCpltCallback(QSPI_HandleTypeDef *qspi) { (void)qspi; finish(HAL_OK); }
void HAL_QSPI_StatusMatchCallback(QSPI_HandleTypeDef *qspi) { (void)qspi; finish(HAL_OK); }
void HAL_QSPI_ErrorCallback(QSPI_HandleTypeDef *qspi) { (void)qspi; finish(HAL_ERROR); }

/* Sleeps in WFI until the QSPI interrupt ends the step that 'status' started.
   With PRIMASK set, an interrupt that arrives after the check stays pending and
   WFI returns at once; SysTick wakes the CPU every 1 ms for the timeout. */
static HAL_StatusTypeDef wait_irq(QSPI_HandleTypeDef *qspi, HAL_StatusTypeDef status,
                                  uint32_t timeout_ms)
{
  uint32_t start = HAL_GetTick();
  while (status == HAL_OK && pending)
  {
    if ((uint32_t)(HAL_GetTick() - start) >= timeout_ms)
    {
      status = HAL_TIMEOUT;
      break;
    }
    uint32_t irq_state = __get_PRIMASK();
    __disable_irq();
    if (pending)
    {
      __WFI();
      __NOP(); __NOP(); __NOP();  /* same errata workaround as uart_dma.c */
    }
    __set_PRIMASK(irq_state);
  }
  if (status == HAL_OK)
    status = result;
  if (status != HAL_OK)
  {
    __HAL_QSPI_DISABLE_IT(qspi, QSPI_IT_TC | QSPI_IT_TE | QSPI_IT_FT | QSPI_IT_SM);
    HAL_QSPI_Abort(qspi);
    pending = 0;
  }
  return status;
}

static QSPI_CommandTypeDef make_command(uint8_t instruction, uint32_t address,
                                        uint32_t count, int has_address)
{
  QSPI_CommandTypeDef cmd = {0};
  cmd.InstructionMode = QSPI_INSTRUCTION_1_LINE;
  cmd.Instruction = instruction;
  cmd.AddressMode = has_address ? QSPI_ADDRESS_1_LINE : QSPI_ADDRESS_NONE;
  cmd.AddressSize = QSPI_ADDRESS_24_BITS;
  cmd.Address = address;
  cmd.AlternateByteMode = QSPI_ALTERNATE_BYTES_NONE;
  /* The instruction fixes how many lines carry the data. */
  int quad = instruction == READ_QUAD || instruction == PROGRAM_QUAD;
  cmd.DataMode = !count ? QSPI_DATA_NONE : quad ? QSPI_DATA_4_LINES : QSPI_DATA_1_LINE;
  cmd.NbData = count;
  cmd.DummyCycles = instruction == READ_QUAD ? 8 : 0;
  cmd.DdrMode = QSPI_DDR_MODE_DISABLE;
  cmd.DdrHoldHalfCycle = QSPI_DDR_HHC_ANALOG_DELAY;
  cmd.SIOOMode = QSPI_SIOO_INST_EVERY_CMD;
  return cmd;
}

static HAL_StatusTypeDef read_data(QSPI_HandleTypeDef *qspi, uint8_t instruction,
                                   uint32_t address, uint8_t *data,
                                   uint32_t count, int has_address)
{
  QSPI_CommandTypeDef cmd = make_command(instruction, address, count, has_address);
  /* With a data phase this only configures the command; Receive_IT starts it. */
  HAL_StatusTypeDef status = HAL_QSPI_Command(qspi, &cmd, IO_TIMEOUT);
  if (status != HAL_OK)
  {
    HAL_QSPI_Abort(qspi);
    return status;
  }
  pending = 1;
  return wait_irq(qspi, HAL_QSPI_Receive_IT(qspi, data), IO_TIMEOUT);
}

/* No data phase: the instruction lasts 8-32 QSPI clocks (0.1-0.3 us at 108 MHz),
   shorter than entering an interrupt, so HAL's blocking call stays. */
static HAL_StatusTypeDef send_command(QSPI_HandleTypeDef *qspi,
                                      uint8_t instruction, uint32_t address,
                                      int has_address)
{
  QSPI_CommandTypeDef cmd = make_command(instruction, address, 0, has_address);
  HAL_StatusTypeDef status = HAL_QSPI_Command(qspi, &cmd, IO_TIMEOUT);
  if (status != HAL_OK)
    HAL_QSPI_Abort(qspi);
  return status;
}

/* The QSPI hardware re-reads status register 1 every 16 clocks and raises the
   status-match interrupt once BUSY (bit 0) is 0. */
static HAL_StatusTypeDef wait_ready(QSPI_HandleTypeDef *qspi, uint32_t timeout_ms)
{
  QSPI_CommandTypeDef cmd = make_command(0x05, 0, 1, 0);
  QSPI_AutoPollingTypeDef poll = {0};
  poll.Match = 0x00;
  poll.Mask = 0x01;
  poll.MatchMode = QSPI_MATCH_MODE_AND;
  poll.StatusBytesSize = 1;
  poll.Interval = 16;
  poll.AutomaticStop = QSPI_AUTOMATIC_STOP_ENABLE;
  pending = 1;
  return wait_irq(qspi, HAL_QSPI_AutoPolling_IT(qspi, &cmd, &poll), timeout_ms);
}

static HAL_StatusTypeDef write_enable(QSPI_HandleTypeDef *qspi)
{
  HAL_StatusTypeDef status = send_command(qspi, 0x06, 0, 0);
  if (status != HAL_OK)
    return status;
  uint8_t sr1 = 0;
  status = read_data(qspi, 0x05, 0, &sr1, 1, 0);
  if (status != HAL_OK)
    return status;
  return ((sr1 & 0x03U) == 0x02U) ? HAL_OK : HAL_ERROR;
}

/* Sector (0x20) or 64 KiB block (0xD8) erase, waiting before and after. */
static HAL_StatusTypeDef erase(QSPI_HandleTypeDef *qspi, uint8_t instruction,
                               uint32_t address, uint32_t timeout_ms)
{
  HAL_StatusTypeDef status = wait_ready(qspi, timeout_ms);
  if (status == HAL_OK)
    status = write_enable(qspi);
  if (status == HAL_OK)
    status = send_command(qspi, instruction, address, 1);
  if (status == HAL_OK)
    status = wait_ready(qspi, timeout_ms);
  return status;
}

/* Read-only probe: no erase, program, or flash status-register writes. */
HAL_StatusTypeDef QspiFlash_ReadId(QSPI_HandleTypeDef *qspi, uint8_t id[3])
{
  return read_data(qspi, 0x9F, 0, id, 3, 0);
}

/* Quad commands need QE, bit 1 of status register 2. If it is clear, it is set
   in the volatile copy only (0x50), so the chip's stored settings never change.
   The other bits are written back as read, which leaves the OTP lock bits alone. */
HAL_StatusTypeDef QspiFlash_EnableQuad(QSPI_HandleTypeDef *qspi)
{
  uint8_t sr2 = 0;
  HAL_StatusTypeDef status = read_data(qspi, 0x35, 0, &sr2, 1, 0);
  if (status != HAL_OK || (sr2 & 0x02U))
    return status;
  sr2 |= 0x02U;
  QSPI_CommandTypeDef cmd = make_command(0x31, 0, 1, 0);
  status = send_command(qspi, 0x50, 0, 0);
  if (status == HAL_OK)
    status = HAL_QSPI_Command(qspi, &cmd, IO_TIMEOUT);
  if (status == HAL_OK)
    status = HAL_QSPI_Transmit(qspi, &sr2, IO_TIMEOUT);
  if (status != HAL_OK)
  {
    HAL_QSPI_Abort(qspi);
    return status;
  }
  status = read_data(qspi, 0x35, 0, &sr2, 1, 0);
  return (status == HAL_OK && !(sr2 & 0x02U)) ? HAL_ERROR : status;
}

HAL_StatusTypeDef QspiFlash_ProgramPage(QSPI_HandleTypeDef *qspi, uint32_t address,
                                        uint8_t *data, uint32_t count)
{
  if (count == 0 || count > PAGE_BYTES || address >= 0x1000000U ||
      count > 0x1000000U - address ||
      (address & (PAGE_BYTES - 1U)) + count > PAGE_BYTES)
    return HAL_ERROR;
  HAL_StatusTypeDef status = write_enable(qspi);
  if (status != HAL_OK)
    return status;
  QSPI_CommandTypeDef cmd = make_command(PROGRAM_QUAD, address, count, 1);
  status = HAL_QSPI_Command(qspi, &cmd, IO_TIMEOUT);
  if (status != HAL_OK)
  {
    HAL_QSPI_Abort(qspi);
    return status;
  }
  pending = 1;
  status = wait_irq(qspi, HAL_QSPI_Transmit_IT(qspi, data), IO_TIMEOUT);
  if (status != HAL_OK)
    return status;
  return wait_ready(qspi, 100);
}

HAL_StatusTypeDef QspiFlash_Read(QSPI_HandleTypeDef *qspi, uint32_t address,
                                 uint8_t *data, uint32_t count)
{
  if (count == 0 || address >= 0x1000000U || count > 0x1000000U - address)
    return HAL_ERROR;
  HAL_StatusTypeDef status = wait_ready(qspi, 2000);
  if (status != HAL_OK)
    return status;
  return read_data(qspi, READ_QUAD, address, data, count, 1);
}

HAL_StatusTypeDef QspiFlash_EraseSector(QSPI_HandleTypeDef *qspi, uint32_t address)
{
  if (address >= 0x1000000U || (address & (SECTOR_BYTES - 1U)) != 0)
    return HAL_ERROR;
  return erase(qspi, 0x20, address, 2000);
}

HAL_StatusTypeDef QspiFlash_EraseBlock64(QSPI_HandleTypeDef *qspi, uint32_t address)
{
  if (address >= 0x1000000U || (address & 0xFFFFU) != 0)
    return HAL_ERROR;
  return erase(qspi, 0xD8, address, 5000);
}
