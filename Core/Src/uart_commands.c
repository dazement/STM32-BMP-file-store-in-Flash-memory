#include "uart_commands.h"
#include "qspi_flash.h"
#include "uart_dma.h"
#include "bmp_gray.h"
#include "debug_log.h"
#include <stdio.h>
#include <string.h>

#define MAX_PAYLOAD 1024U
#define SECTOR_BYTES 4096U
#define PAGE_BYTES 256U
#define PAYLOAD_OFFSET PAGE_BYTES
#define IMAGE_LIMIT 0x3F0000U
#define BLOCK_BYTES 65536U
#define PIXELS_PER_CHUNK 1024U

static QSPI_HandleTypeDef *flash;
static UART_HandleTypeDef *serial;
static uint8_t chip_id[3];
static uint32_t sector_address;
static uint8_t received[MAX_PAYLOAD];
static uint8_t sector[SECTOR_BYTES];
static uint8_t window[4];  /* last bytes received; a command is "UF<op>1" */
static uint32_t last_byte_tick;
static const uint8_t record_magic[8] = {'U','F','T','R','E','C','0','1'};
static uint8_t file_buffer[4096];
static uint8_t input_rgb[PIXELS_PER_CHUNK * 3];
static uint8_t converted[PIXELS_PER_CHUNK];
static uint8_t output_header[1078];

/* Per-phase CPU cycles (DWT) for the '%' command. UFL1 clears the store
   phases, UFG1 the gray phases, so one full pipeline run keeps both. */
enum { P_RX, P_CRC, P_ERASE, P_PROGRAM, P_VERIFY, P_ACK,
       P_PRECHECK, P_READ, P_CONVERT, P_GRAY_CRC, P_TX, P_COUNT };
static const char *const phase_names[P_COUNT] = {
  "rx", "crc", "erase", "program", "verify", "ack",
  "precheck", "read", "convert", "gray_crc", "tx"};
static uint64_t prof[P_COUNT];
static uint32_t mark;

/* Adds the cycles since the previous mark to 'phase'. */
static void lap(unsigned phase)
{
  uint32_t now = DWT->CYCCNT;
  prof[phase] += now - mark;
  mark = now;
}

static uint32_t get_u32(const uint8_t *data)
{
  return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
         ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static void put_u32(uint8_t *data, uint32_t value)
{
  for (unsigned i = 0; i < 4; ++i)
    data[i] = (uint8_t)(value >> (8U * i));
}

static uint32_t crc32(const uint8_t *data, uint32_t count)
{
  return BmpGray_CrcUpdate(0xFFFFFFFFU, data, count) ^ 0xFFFFFFFFU;
}

/* Sends through the TX DMA; the TX complete interrupt ends the wait. */
static void send_bytes(const uint8_t *data, uint32_t count)
{
  if (UartDmaTx_Begin(serial) != HAL_OK)
    return;
  if (UartDmaTx_Write(data, count) != HAL_OK || UartDmaTx_Flush() != HAL_OK)
    UartDmaTx_Abort();
}

static void send_line(const char *line)
{
  DebugLog_Write(line);
  send_bytes((const uint8_t *)line, (uint32_t)strlen(line));
}

/* Reads the fixed-size request that follows a command; reports a timeout. */
static int read_request(uint8_t *request, uint32_t size, const char *error)
{
  if (UartDmaRx_Read(request, size, 2000) == HAL_OK)
    return 1;
  send_line(error);
  return 0;
}

/* Reception health after each command, for the debugger's log view. */
static void log_rx_health(void)
{
  DebugLog_Printf("RX %lu B A%lu B%lu ovr%lu PE%lu FE%lu NE%lu ORE%lu",
                  (unsigned long)uart_rx_debug.received,
                  (unsigned long)uart_rx_debug.bank_full[0],
                  (unsigned long)uart_rx_debug.bank_full[1],
                  (unsigned long)uart_rx_debug.overruns,
                  (unsigned long)uart_rx_debug.parity_errors,
                  (unsigned long)uart_rx_debug.framing_errors,
                  (unsigned long)uart_rx_debug.noise_errors,
                  (unsigned long)uart_rx_debug.overrun_errors);
}

static int all_ff(const uint8_t *data, uint32_t count)
{
  for (uint32_t i = 0; i < count; ++i)
    if (data[i] != 0xFF)
      return 0;
  return 1;
}

static int sector_is_reusable(void)
{
  if (all_ff(sector, sizeof(sector)))
    return 1;

  /* Recognize exactly the pattern used by the preceding tutorial. */
  static const char old_signature[] = "BMP_GRAY_FLASH_TEST_V1";
  int previous_test = 1;
  for (uint32_t i = 0; i < PAGE_BYTES; ++i)
  {
    uint8_t expected = i < sizeof(old_signature) - 1 ?
                       (uint8_t)old_signature[i] : (uint8_t)(i ^ 0xA5U);
    if (sector[i] != expected)
      previous_test = 0;
  }
  if (previous_test && all_ff(sector + PAGE_BYTES, SECTOR_BYTES - PAGE_BYTES))
    return 1;

  /* Reuse only a completely verified record created by this program.
     A signature alone does not authorize erasing other contents. */
  if (memcmp(sector, record_magic, sizeof(record_magic)) != 0)
    return 0;
  uint32_t length = get_u32(sector + 8);
  if (length == 0 || length > MAX_PAYLOAD)
    return 0;
  return all_ff(sector + 16, PAGE_BYTES - 16) &&
         crc32(sector + PAYLOAD_OFFSET, length) == get_u32(sector + 12) &&
         all_ff(sector + PAYLOAD_OFFSET + length,
                SECTOR_BYTES - PAYLOAD_OFFSET - length);
}

static void handle_transfer(void)
{
  uint8_t header[8];
  if (!read_request(header, sizeof(header), "ERROR header timeout\n"))
    return;
  uint32_t length = get_u32(header);
  uint32_t input_crc = get_u32(header + 4);
  if (length == 0 || length > MAX_PAYLOAD)
  {
    send_line("ERROR length must be 1..1024\n");
    return;
  }
  if (sector_address == 0)
  {
    send_line("ERROR unsupported flash ID\n");
    return;
  }

  send_line("READY\n");
  if (UartDmaRx_Read(received, length, 5000) != HAL_OK)
  {
    send_line("ERROR payload timeout\n");
    return;
  }
  if (crc32(received, length) != input_crc)
  {
    send_line("ERROR input CRC mismatch; flash unchanged\n");
    return;
  }

  if (QspiFlash_Read(flash, sector_address, sector, sizeof(sector)) != HAL_OK)
  {
    send_line("ERROR sector precheck read\n");
    return;
  }
  if (!sector_is_reusable())
  {
    send_line("ERROR existing sector data preserved\n");
    return;
  }

  uint32_t start = HAL_GetTick();
  if (QspiFlash_EraseSector(flash, sector_address) != HAL_OK ||
      QspiFlash_Read(flash, sector_address, sector, sizeof(sector)) != HAL_OK ||
      !all_ff(sector, sizeof(sector)))
  {
    send_line("ERROR erase or erase verification\n");
    return;
  }
  for (uint32_t offset = 0; offset < length; offset += PAGE_BYTES)
  {
    uint32_t count = length - offset;
    if (count > PAGE_BYTES)
      count = PAGE_BYTES;
    if (QspiFlash_ProgramPage(flash, sector_address + PAYLOAD_OFFSET + offset,
                              received + offset, count) != HAL_OK)
    {
      send_line("ERROR page program\n");
      return;
    }
  }

  /* Commit ownership only after actual flash bytes match the UART input. */
  if (QspiFlash_Read(flash, sector_address + PAYLOAD_OFFSET, sector, length) != HAL_OK ||
      memcmp(received, sector, length) != 0 || crc32(sector, length) != input_crc)
  {
    send_line("ERROR flash readback mismatch\n");
    return;
  }
  uint8_t record[16];
  memcpy(record, record_magic, sizeof(record_magic));
  put_u32(record + 8, length);
  put_u32(record + 12, input_crc);
  if (QspiFlash_ProgramPage(flash, sector_address, record, sizeof(record)) != HAL_OK ||
      QspiFlash_Read(flash, sector_address, sector, sizeof(sector)) != HAL_OK ||
      memcmp(sector, record, sizeof(record)) != 0 || !sector_is_reusable())
  {
    send_line("ERROR stored record verification\n");
    return;
  }

  char line[96];
  snprintf(line, sizeof(line), "STORED %lu %08lX %lu\n",
           (unsigned long)length, (unsigned long)input_crc,
           (unsigned long)(HAL_GetTick() - start));
  send_line(line);
  /* The outgoing bytes come from the flash read, not the UART input buffer. */
  send_bytes(sector + PAYLOAD_OFFSET, length);
}

static void stream_flash(void)
{
  uint8_t request[4];
  if (!read_request(request, sizeof(request), "ERROR read request timeout\n"))
    return;
  uint32_t length = get_u32(request);
  if (!sector_address || length == 0 || length > IMAGE_LIMIT)
  {
    send_line("ERROR invalid flash read range\n");
    return;
  }
  if (UartDmaTx_Begin(serial) != HAL_OK)
  {
    send_line("ERROR flash read TX DMA startup\n");
    return;
  }
  char line[80];
  snprintf(line, sizeof(line), "FILE DATA %lu\n", (unsigned long)length);
  send_line(line);
  uint32_t crc = 0xFFFFFFFFU;
  for (uint32_t offset = 0; offset < length; offset += sizeof(file_buffer))
  {
    uint32_t count = length - offset;
    if (count > sizeof(file_buffer))
      count = sizeof(file_buffer);
    if (QspiFlash_Read(flash, offset, file_buffer, count) != HAL_OK ||
        UartDmaTx_Write(file_buffer, count) != HAL_OK)
    {
      UartDmaTx_Abort();
      return; /* No successful trailer on failure. */
    }
    crc = BmpGray_CrcUpdate(crc, file_buffer, count);
  }
  if (UartDmaTx_Flush() != HAL_OK)
  {
    UartDmaTx_Abort();
    return;
  }
  snprintf(line, sizeof(line), "FILE DATA DONE %08lX\n",
           (unsigned long)(crc ^ 0xFFFFFFFFU));
  send_line(line);
}

static void receive_file(void)
{
  uint8_t header[8];
  if (!read_request(header, sizeof(header), "ERROR file header timeout\n"))
    return;
  uint32_t length = get_u32(header);
  uint32_t expected_crc = get_u32(header + 4);
  if (!sector_address || !length || length > IMAGE_LIMIT)
  {
    send_line("ERROR invalid file size or flash ID\n");
    return;
  }
  send_line("FILE READY\n");
  uint32_t start = HAL_GetTick();
  memset(prof, 0, P_PRECHECK * sizeof(prof[0]));
  mark = DWT->CYCCNT;
  uint32_t crc = 0xFFFFFFFFU;
  for (uint32_t offset = 0; offset < length; offset += sizeof(file_buffer))
  {
    uint32_t count = length - offset;
    if (count > sizeof(file_buffer))
      count = sizeof(file_buffer);
    uint8_t crc_header[4];
    if (UartDmaRx_Read(crc_header, 4, 5000) != HAL_OK ||
        UartDmaRx_Read(file_buffer, count, 5000) != HAL_OK)
    {
      send_line("ERROR file receive timeout or DMA overrun\n");
      return;
    }
    lap(P_RX);
    if (crc32(file_buffer, count) != get_u32(crc_header))
    {
      send_line("ERROR file chunk CRC\n");
      return;
    }
    lap(P_CRC);
    if ((offset & (BLOCK_BYTES - 1U)) == 0 &&
        QspiFlash_EraseBlock64(flash, offset) != HAL_OK)
    {
      send_line("ERROR file block erase\n");
      return;
    }
    lap(P_ERASE);
    for (uint32_t page = 0; page < count; page += PAGE_BYTES)
    {
      uint32_t n = count - page;
      if (n > PAGE_BYTES)
        n = PAGE_BYTES;
      if (QspiFlash_ProgramPage(flash, offset + page, file_buffer + page, n) != HAL_OK)
      {
        send_line("ERROR file page program\n");
        return;
      }
    }
    lap(P_PROGRAM);
    if (QspiFlash_Read(flash, offset, sector, count) != HAL_OK ||
        memcmp(file_buffer, sector, count) != 0)
    {
      send_line("ERROR file flash verification\n");
      return;
    }
    lap(P_VERIFY);
    crc = BmpGray_CrcUpdate(crc, sector, count);
    lap(P_CRC);
    char line[80];
    snprintf(line, sizeof(line), "ACK %lu\n", (unsigned long)(offset + count));
    send_line(line);
    lap(P_ACK);
  }
  crc ^= 0xFFFFFFFFU;
  if (crc != expected_crc)
  {
    send_line("ERROR complete file CRC\n");
    return;
  }
  char line[96];
  snprintf(line, sizeof(line), "FILE STORED %lu %08lX %lu\n",
           (unsigned long)length, (unsigned long)crc,
           (unsigned long)(HAL_GetTick() - start));
  send_line(line);
}

static void change_baud(void)
{
  uint8_t request[4];
  if (!read_request(request, sizeof(request), "ERROR baud request timeout\n"))
    return;
  uint32_t baud = get_u32(request);
  /* Same list as BAUDS in pc/board.py. From 1M up, 108 MHz / baud is exact. */
  static const uint32_t supported[] = {115200, 230400, 460800, 921600, 1000000,
                                       1500000, 2000000, 2250000, 3000000, 4500000};
  uint32_t i = 0;
  while (i < sizeof(supported) / sizeof(supported[0]) && supported[i] != baud)
    ++i;
  if (i == sizeof(supported) / sizeof(supported[0]))
  {
    send_line("ERROR unsupported baud\n");
    return;
  }
  char line[32];
  snprintf(line, sizeof(line), "BAUD %lu\n", (unsigned long)baud);
  send_line(line);
  HAL_Delay(30);
  HAL_UART_AbortReceive(serial);
  serial->Init.BaudRate = baud;
  if (HAL_UART_Init(serial) == HAL_OK)
    UartDmaRx_Start(serial);
}

/* Adds flash bytes [from, to) to *crc: the parts the pixel reads skip. */
static int crc_flash(uint32_t *crc, uint32_t from, uint32_t to)
{
  while (from < to)
  {
    uint32_t count = to - from;
    if (count > sizeof(sector)) count = sizeof(sector);
    if (QspiFlash_Read(flash, from, sector, count) != HAL_OK) return 0;
    *crc = BmpGray_CrcUpdate(*crc, sector, count);
    from += count;
  }
  return 1;
}

static int emit(const uint8_t *data, uint32_t count, uint32_t *crc)
{
  if (UartDmaTx_Write(data, count) != HAL_OK) return 0;
  lap(P_TX);
  *crc = BmpGray_CrcUpdate(*crc, data, count);
  lap(P_GRAY_CRC);
  return 1;
}

static void send_gray(void)
{
  uint8_t request[9];
  if (!read_request(request, sizeof(request), "ERROR gray request timeout\n"))
    return;
  if (!sector_address)
  {
    send_line("ERROR unsupported flash ID\n");
    return;
  }
  /* request + 4 holds the PC's source CRC; the PC compares it with GRAY DONE. */
  uint32_t file_size = get_u32(request);
  uint32_t start = HAL_GetTick();
  memset(prof + P_PRECHECK, 0, (P_COUNT - P_PRECHECK) * sizeof(prof[0]));
  mark = DWT->CYCCNT;
  if (request[8] != 8)
  {
    send_line("ERROR Gray output is fixed at 8 bits\n");
    return;
  }
  if (file_size < 54 || file_size > IMAGE_LIMIT ||
      QspiFlash_Read(flash, 0, input_rgb, 54) != HAL_OK)
  {
    send_line("ERROR gray source read or size\n");
    return;
  }
  BmpGrayInfo info;
  if (!BmpGray_Parse(input_rgb, file_size, &info))
  {
    send_line("ERROR unsupported or malformed stored BMP\n");
    return;
  }

  lap(P_PRECHECK);
  if (UartDmaTx_Begin(serial) != HAL_OK)
  {
    send_line("ERROR gray TX DMA startup\n");
    return;
  }
  char line[96];
  snprintf(line, sizeof(line), "GRAY DATA %lu 8\n", (unsigned long)info.output_size);
  send_line(line);
  uint32_t output_crc = 0xFFFFFFFFU;
  uint32_t header_size = BmpGray_MakeHeader(&info, output_header);
  if (!emit(output_header, header_size, &output_crc)) goto failure;

  /* CRC of the whole stored file (header, padding and trailing bytes too),
     computed while the pixels stream out instead of in a pass before them.
     It covers flash [0, crc_end); pixel reads only move forward. */
  uint32_t source_crc = 0xFFFFFFFFU, crc_end = 0;
  for (uint32_t row = 0; row < info.rows; ++row)
  {
    for (uint32_t x = 0; x < info.width; x += PIXELS_PER_CHUNK)
    {
      uint32_t pixels = info.width - x;
      if (pixels > PIXELS_PER_CHUNK) pixels = PIXELS_PER_CHUNK;
      uint32_t address = info.pixel_offset + row * info.input_stride + x * 3U;
      /* Fresh SPI Flash read, not the prior UART receive buffer. */
      if (!crc_flash(&source_crc, crc_end, address) ||
          QspiFlash_Read(flash, address, input_rgb, pixels * 3U) != HAL_OK) goto failure;
      lap(P_READ);
      source_crc = BmpGray_CrcUpdate(source_crc, input_rgb, pixels * 3U);
      crc_end = address + pixels * 3U;
      lap(P_PRECHECK);
      BmpGray_Convert(input_rgb, pixels, converted);
      lap(P_CONVERT);
      if (!emit(converted, pixels, &output_crc)) goto failure;
    }
    uint32_t padding = info.output_stride - info.width;
    static const uint8_t zeros[3] = {0};
    if (padding && !emit(zeros, padding, &output_crc)) goto failure;
  }
  if (!crc_flash(&source_crc, crc_end, file_size)) goto failure;
  source_crc ^= 0xFFFFFFFFU;
  if (UartDmaTx_Flush() != HAL_OK) goto failure;
  lap(P_TX);
  snprintf(line, sizeof(line), "GRAY DONE %08lX %08lX %lu\n",
           (unsigned long)(output_crc ^ 0xFFFFFFFFU), (unsigned long)source_crc,
           (unsigned long)(HAL_GetTick() - start));
  send_line(line);
  return;

failure:
  /* No successful trailer is emitted for a partial or failed output. */
  UartDmaTx_Abort();
}

void UartCommands_Init(QSPI_HandleTypeDef *qspi, UART_HandleTypeDef *uart,
                       const uint8_t jedec[3])
{
  flash = qspi;
  serial = uart;
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->LAR = 0xC5ACCE55U;  /* M7 ignores DWT writes until unlocked when no debugger did it */
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  memcpy(chip_id, jedec, sizeof(chip_id));
  sector_address = 0;
  if (chip_id[0] == 0xEF && chip_id[1] == 0x40 && chip_id[2] == 0x18)
    sector_address = 0xFFF000U;
  else if (chip_id[0] == 0xEF && chip_id[1] == 0x40 && chip_id[2] == 0x16)
    sector_address = 0x3FF000U;
  if (sector_address && QspiFlash_EnableQuad(flash) != HAL_OK)
  {
    DebugLog_Write("QSPI quad enable failed: flash commands refused");
    sector_address = 0;
  }
  if (UartDmaRx_Start(serial) != HAL_OK)
    send_line("ERROR UART DMA startup\r\n");
  else
    send_line("UART double-buffer Flash test ready. Run PC test.\r\n");
}

void UartCommands_Poll(void)
{
  uint8_t byte;
  HAL_StatusTypeDef status = UartDmaRx_Read(&byte, 1, 10);
  if (status != HAL_OK)
  {
    if (status != HAL_TIMEOUT)
    {
      log_rx_health();
      DebugLog_Write("RX error: restarting reception");
      UartDmaRx_Start(serial);
      memset(window, 0, sizeof(window));
    }
    return;
  }
  if (byte == '?')
  {
    char line[64];
    snprintf(line, sizeof(line), "UFT READY %02X%02X%02X DBM GRAY GRAY8\n",
             (unsigned)chip_id[0], (unsigned)chip_id[1], (unsigned)chip_id[2]);
    send_line(line);
    memset(window, 0, sizeof(window));
    return;
  }
  if (byte == '!')
  {
    char line[80];
    snprintf(line, sizeof(line), "DBM STATS %lu %lu %lu\n",
             (unsigned long)uart_rx_debug.bank_full[0],
             (unsigned long)uart_rx_debug.bank_full[1],
             (unsigned long)uart_rx_debug.overruns);
    send_line(line);
    memset(window, 0, sizeof(window));
    return;
  }
  if (byte == '%')
  {
    char line[256];  /* PC read_line accepts up to 255 bytes */
    int used = snprintf(line, sizeof(line), "PROF us");
    for (unsigned i = 0; i < P_COUNT; ++i)
      used += snprintf(line + used, sizeof(line) - (size_t)used, " %s=%lu", phase_names[i],
                       (unsigned long)(prof[i] / (SystemCoreClock / 1000000U)));
    snprintf(line + used, sizeof(line) - (size_t)used, "\n");
    send_line(line);
    memset(window, 0, sizeof(window));
    return;
  }
  /* Bytes more than 1 s apart do not form a command. */
  if ((uint32_t)(HAL_GetTick() - last_byte_tick) > 1000U)
    memset(window, 0, sizeof(window));
  last_byte_tick = HAL_GetTick();
  memmove(window, window + 1, sizeof(window) - 1);
  window[3] = byte;
  uint8_t operation = window[2];
  if (window[0] == 'U' && window[1] == 'F' && window[3] == '1' &&
      memchr("TLRSG", operation, 5) != NULL)
  {
    memset(window, 0, sizeof(window));
    DebugLog_Printf("CMD UF%c1", (char)operation);
    if (operation == 'T') handle_transfer();
    else if (operation == 'R') stream_flash();
    else if (operation == 'S') change_baud();
    else if (operation == 'G') send_gray();
    else receive_file();
    log_rx_health();
  }
}
