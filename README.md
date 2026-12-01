# BMP Flash 저장 실습

STM32F746G-DISCO의 USART1과 보드 내장 QUADSPI Flash를 사용합니다.
현재 단계는 **3 MiB 이상의 24비트 BMP 전체 저장 → Flash 재읽기 → Gray BMP 변환 → PC 수신**입니다.
UART RX는 하드웨어 Double Buffer, Gray 출력 TX는 DMA 이중 버퍼를 사용합니다.
수신 데이터 도착은 인터럽트(DMA HT·TC, USART IDLE)가 알려 주며, 기다리는 동안 CPU는 `WFI`로 잠듭니다.

## 준비 (macOS · Windows)

| 항목 | macOS | Windows |
| --- | --- | --- |
| VS Code + STM32Cube for VS Code 확장 | 필요 (ARM GCC, CMake, Ninja, STM32CubeProgrammer를 자동 설치) | 같음 |
| Python 3.9 이상 | `python3` (Xcode Command Line Tools에 포함) | [python.org](https://www.python.org/downloads/)에서 설치, `py` 명령 사용 |
| pyserial | 선택 (없으면 표준 라이브러리로 통신) | **필수**: `py -m pip install pyserial` |
| C 컴파일러 (모의 테스트용, 선택) | Xcode Command Line Tools의 `cc` | MSYS2 MinGW `gcc` 또는 LLVM `clang` (없으면 건너뜀) |
| 보드 포트 | `/dev/cu.usbmodem…` 자동 선택 | `COM3` 같은 COM 포트 자동 선택 |

Windows에서 ST-LINK가 인식되지 않으면 ST 웹사이트의 ST-LINK USB 드라이버(STSW-LINK009)를 설치합니다.

```sh
git clone https://github.com/dazement/STM32-BMP-file-store-in-Flash-memory.git
cd STM32-BMP-file-store-in-Flash-memory
```

이 README의 명령은 저장소 폴더에서 실행합니다. **Windows에서는 `python3` 대신 `py`를 씁니다**
(예: `py pc/gray_convert.py`). 포트를 직접 고를 때는 `--port /dev/cu.usbmodem1103`(macOS),
`--port COM5`(Windows)처럼 지정합니다.

| 작업 | macOS | Windows (PowerShell·명령 프롬프트) |
| --- | --- | --- |
| 전체 실행 | `./run_all.sh` | `py run_all.py` |
| Gray 변환 | `python3 pc/gray_convert.py` | `py pc/gray_convert.py` |
| 원본 저장·복원 Demo | `python3 pc/bmp_roundtrip.py` | `py pc/bmp_roundtrip.py` |
| PC 단위 테스트 | `python3 -m unittest discover -s pc -p "test_*.py"` | `py -m unittest discover -s pc -p "test_*.py"` |

## 파일 구성

| 파일 | 역할 |
| --- | --- |
| `Core/Src/main.c` | CubeMX 생성 코드. Flash ID를 읽고 명령 처리를 시작합니다 |
| `Core/Src/uart_commands.c` | PC 명령 처리: UFT1(1 KiB 확인), UFL1(파일 저장), UFR1(파일 읽기), UFS1(속도), UFG1(Gray), `?`(ID), `!`(버퍼 통계) |
| `Core/Src/uart_dma.c` | USART1 DMA: RX 하드웨어 Double Buffer, TX 이중 버퍼 |
| `Core/Src/qspi_flash.c` | W25Q128 QSPI Flash 드라이버: ID, 읽기, 삭제, Page Program (전송·BUSY 대기는 QUADSPI 인터럽트) |
| `Core/Src/bmp_gray.c` | BMP 헤더 해석·생성, Gray 변환, CRC32 (HAL을 쓰지 않아 PC에서도 컴파일) |
| `Core/Src/debug_log.c` | 디버거로 보는 RAM 로그 |
| `pc/board.py` | 시리얼 포트 연결과 모든 보드 명령의 PC 쪽 |
| `pc/bmp_image.py` | 테스트 BMP 생성, 입력 검사, PC 기준 Gray 변환 |
| `pc/bmp_roundtrip.py` | 3 MiB 원본 저장·복원 Demo (CRC32·SHA-256, JSON 기록) |
| `pc/gray_convert.py` | 원본 저장 → Flash 재읽기 → Gray 변환 → PC 수신, 시간 CSV 기록 |
| `pc/bmp_store.py` | 원본 저장·재읽기 진단 (버퍼 A/B 모두 사용 확인, `*_flash_readback.bmp`) |
| `pc/small_roundtrip.py` | 칩 마지막 4 KiB에서 1 KiB 저장·재읽기 반복 |
| `pc/test_pc.py` | 보드 없이 실행하는 PC 단위 테스트 |
| `tests/test_firmware.c` | 보드 없이 실행하는 C 모의 테스트 (RX·TX·BMP) |
| `run_all.py` | 테스트 → 빌드 → 다운로드 → 보드 검증 9단계 |

## STM32CubeMX 설정

`bmp_gray_practice.ioc`를 STM32CubeMX 6.18.1(STM32Cube FW_F7 V1.17.4)로 열면 아래 설정이 모두 들어 있습니다.
처음부터 만들 때는 Board Selector에서 **STM32F746G-DISCO**를 고르고,
모든 주변장치를 기본 모드로 초기화할지 묻는 창에서 No를 누른 뒤 아래 항목만 설정합니다.

### Pinout & Configuration

| 항목 | 설정 |
| --- | --- |
| SYS | Debug: Serial Wire (PA13 SWDIO, PA14 SWCLK), Timebase Source: SysTick |
| RCC | HSE: Crystal/Ceramic Resonator (PH0, PH1) |
| USART1 | Mode: Asynchronous, PA9 TX, PB7 RX (ST-LINK 가상 COM 포트) |
| USART1 Parameter | 115200 Bits/s, 8 Bits, Parity None, Stop Bits 1, TX and RX, Over Sampling 16, HW Flow Control 없음 |
| QUADSPI | Bank1 with Quad SPI Lines: PB2 CLK, PB6 NCS, PD11 IO0, PD12 IO1, PE2 IO2, PD13 IO3 |
| QUADSPI Parameter | Clock Prescaler 1 (108 MHz, 오실로스코프로 볼 때는 26 = 8 MHz), FIFO Threshold 4, Sample Shifting: Half Cycle, Flash Size 23 (16 MiB), Chip Select High Time 8 Cycles, Clock Mode Low |
| CORTEX_M7 | CPU ICache·DCache Disabled, MPU는 CubeMX 기본 Region 0 유지 (ICache는 `main.c` USER CODE에서 켭니다) |

USART1의 DMA Settings 탭에서 두 요청을 추가합니다. 두 요청 모두 FIFO는 사용하지 않습니다.

| DMA Request | Stream | Direction | Mode | Priority | Increment | Data Width |
| --- | --- | --- | --- | --- | --- | --- |
| USART1_RX | DMA2 Stream 2 | Peripheral To Memory | **Circular** | Low | Memory | Byte / Byte |
| USART1_TX | DMA2 Stream 7 | Memory To Peripheral | Normal | Low | Memory | Byte / Byte |

NVIC는 Priority Group을 4 bits for pre-emption priority로 두고
USART1 global interrupt, DMA2 stream2 global interrupt, DMA2 stream7 global interrupt, QUADSPI global interrupt를 켭니다.

### Clock Configuration

- HSE 25 MHz → PLL Source HSE, /M 25, ×N 432, /P 2 → SYSCLK 216 MHz (System Clock Mux: PLLCLK).
- /Q는 9로 둡니다(48 MHz).
- AHB /1 = 216 MHz, APB1 /4 = 54 MHz, APB2 /2 = 108 MHz입니다. USART1 클럭은 PCLK2 108 MHz입니다.
- Over-Drive와 Flash Latency 7 WS는 CubeMX가 216 MHz 설정에 맞춰 생성합니다.

### Project Manager

- Project Name `bmp_gray_practice`, Toolchain / IDE: **CMake**.
- Minimum Heap Size 0x200, Minimum Stack Size 0x400.
- Code Generator: Copy only the necessary library files,
  Keep User Code when re-generating 체크, Delete previously generated files when not re-generated 체크.

### 코드 재생성 시 주의

- USART1_RX DMA는 반드시 Circular여야 합니다. `UartDmaRx_Start()`는 Circular가 아니면 `HAL_ERROR`를 반환합니다.
  Double Buffer 모드는 CubeMX 항목이 아니며 펌웨어가 `HAL_DMAEx_MultiBufferStart_IT()`로 실행 중에 켭니다.
- USART IDLE 인터럽트도 CubeMX 항목이 아닙니다. `UartDmaRx_Start()`가 켜고,
  `stm32f7xx_it.c`의 `USER CODE BEGIN USART1_IRQn 0` 블록에서 `UartDmaRx_UartIrqHandler()`가 처리합니다.
- 115200은 부팅 시 속도입니다. 230400–4500000(`pc/board.py`의 `BAUDS`)은 PC 요청으로 펌웨어가 실행 중에 바꿉니다.
- CubeMX 기본 MPU Region 0은 0x60000000–0xDFFFFFFF 접근을 막습니다.
  QUADSPI 레지스터(0xA0001000)를 여는 Region 1은 `main.c`의 `USER CODE BEGIN SysInit` 블록에 있으므로 재생성해도 유지됩니다.
- 직접 작성한 코드는 `USER CODE BEGIN`/`END` 블록 안에만 둡니다.
  추가 소스 파일은 최상위 `CMakeLists.txt`의 `target_sources`에 등록되어 있으며,
  이 파일은 처음 한 번만 생성되므로 재생성해도 덮어쓰지 않습니다(`cmake/stm32cubemx/`는 매번 다시 생성됩니다).
- GENERATE CODE 후 CMake Debug 프리셋으로 다시 빌드합니다.

## 회색조 전체 과정 실행

새 펌웨어를 다운로드하고 Continue를 누른 뒤, Serial Monitor를 닫고 실행합니다.

```sh
python3 pc/gray_convert.py
```

운용 출력은 8비트 Gray로 고정합니다. UART 전송 단위는 8N1이며 입력 원본은 24비트 BMP를 유지합니다.
기본 입력은 아래의 3,145,782바이트 BMP입니다. UART 기본 속도는 921600입니다.
원본 전체를 백업 없이 바로 Flash에 저장하며, 삭제·프로그램 완료를 확인한 다음
픽셀을 Flash에서 다시 읽어 변환합니다. Flash 원본 전체 CRC는 변환하며 함께 계산해 마지막 줄(`GRAY DONE`)로 보내고, PC가 비교합니다.
MCU는 전체 이미지를 RAM에 보관하지 않습니다.

결과는 `pc/results/test_1024x1024_gray8.bmp`에 저장됩니다.
PC는 출력 CRC, Flash 원본 CRC, 독립 기준 변환과의 바이트 비교를 모두 확인합니다.
8비트 출력은 256개 회색 팔레트를 포함한 정상 BMP입니다.
변환식은 `(77*R + 150*G + 29*B + 128) >> 8`입니다.
상향식·하향식 저장 순서와 행 패딩을 처리합니다.

`pc/results/timings.csv`에 입력 전송 요청부터 Gray 마지막 바이트 수신까지의 시간을 기록합니다.
삭제 시간은 본 처리 시간에 포함됩니다.
`--repeat 3`으로 8비트 출력을 3회 측정하면 중앙값을 확인할 수 있습니다.
`--baud 2250000`처럼 `BAUDS`의 다른 값으로 링크 속도를 바꿀 수 있습니다.

Flash의 저장 데이터만으로 변환하는 확인은 MCU를 리셋한 뒤 다음과 같이 실행합니다.
원본 파일은 Flash CRC와 출력 비교의 기준으로만 PC에서 사용하며 MCU로 재전송하지 않습니다.

```sh
python3 pc/gray_convert.py --convert-only
```

## 실행

아래 명령은 회색조 변환 전의 원본 저장·재읽기 진단용입니다.

1. VS Code의 Serial Monitor를 종료합니다.
2. 새 펌웨어를 Run and Debug로 다운로드하고 Continue를 누릅니다.
3. 일반 터미널에서 실행합니다.

```sh
python3 pc/bmp_store.py
```

기본 입력은 `pc/images/test_1024x1024.bmp`입니다.
1024×1024, 24비트, 3,145,782바이트이며 없으면 자동 생성합니다.
자신의 BMP는 `--in 경로/image.bmp`로 선택합니다. `pc/images/earth_apollo17_1024x1024.bmp`도 함께 들어 있습니다.
입력은 압축되지 않은 24비트 BMP, 3 MiB 이상 4,128,768바이트 이하입니다.

프로그램은 시작 시 115200 baud로 연결한 뒤 921600 baud로 변경합니다.
`--baud 115200`으로 낮은 속도에서 비교할 수도 있습니다.
정상 종료 시 MCU 통신 속도를 115200으로 복구합니다.
오류 후 다음 연결이 실패하면 보드 RESET으로 초기화합니다.

## 처리 구조

- DMA2 Stream2 Channel4, 하드웨어 DBM, M0/M1 각각 32768바이트(합계 64 KiB).
- PC는 CRC가 붙은 4 KiB 청크를 ACK 없이 최대 15개(61,500바이트)까지 미리 전송합니다.
  64 KiB 블록 삭제 중에도 수신 버퍼가 이 데이터를 받아 두므로 UART가 멈추지 않습니다.
- DMA가 B를 채우는 동안 A에서 복사한 청크를 Flash에 저장할 수 있습니다.
- 수신 위치는 인터럽트만 갱신합니다. 뱅크 완료(TC), 뱅크 절반(HT), 회선 유휴(USART IDLE)
  인터럽트가 CT·NDTR로 계산한 위치를 알리고, `UartDmaRx_Read()`는 알려진 만큼만 복사합니다.
- 읽을 데이터가 없으면 `UartDmaRx_Read()`는 DMA 카운터를 반복해서 읽지 않고 `WFI`로 잠듭니다.
  다음 인터럽트가 CPU를 깨우며, 1 ms SysTick 인터럽트는 시간 초과 계산에만 쓰입니다.
- 짧은 명령이나 마지막 청크처럼 뱅크 절반보다 작은 데이터는 송신 측이 멈추는 순간의 IDLE 인터럽트로 알려집니다.
- 복사 직후에는 DMA 하드웨어 위치를 다시 확인해, 복사 중 덮어쓴 데이터는 받아들이지 않습니다.
- TX도 DMA 완료 인터럽트를 `WFI`로 기다립니다. 명령 응답 줄과 1 KiB 재전송도 같은 TX DMA로 보냅니다.
- QSPI Flash 읽기·쓰기는 FIFO 인터럽트(`HAL_QSPI_Receive_IT`·`HAL_QSPI_Transmit_IT`)로,
  삭제·쓰기 완료(BUSY) 대기는 하드웨어 자동 폴링의 상태 일치 인터럽트(`HAL_QSPI_AutoPolling_IT`)로 끝나며,
  그동안 CPU는 `WFI`로 잠듭니다. 데이터가 없는 짧은 명령도 전송 완료 인터럽트(`HAL_QSPI_Command_IT`)로 끝납니다.
  `HAL_Delay`도 tick을 반복 확인하지 않고 `WFI`로 잠들었다가 SysTick 인터럽트로 깹니다(`main.c` USER CODE 4).
  QSPI DMA는 쓸 수 없습니다. F746에서 QUADSPI의 DMA 요청은 DMA2 Stream7뿐인데 USART1 TX가 이미 사용합니다.
- 현재 D-cache는 비활성화되어 있습니다. 활성화하려면 DMA 메모리의 캐시 정책을 함께 설정해야 합니다.
- 64 KiB 블록 삭제, 256바이트 Quad Page Program(`0x32`), Quad 읽기(`0x6B`, 108 MHz), BUSY/WEL 확인을 사용합니다.
  Quad 명령에 필요한 QE 비트는 부팅 때 확인하고, 꺼져 있으면 휘발성 상태 레지스터(`0x50`)에만 켭니다.

첫 4 MiB 안의 0x000000–0x3EFFFF를 이미지 영역으로 사용합니다.
실제 삭제 범위는 파일 크기를 64 KiB 경계로 올림한 크기입니다.
저장 전에 기존 Flash 내용을 백업하지 않으므로 이 범위의 기존 데이터는 그대로 덮어써집니다.
펌웨어는 청크를 받을 때마다 64 KiB 경계에서 블록을 삭제하고 바로 Page Program합니다.
실패한 재읽기는 `.partial`로 남고 완료된 파일로 취급하지 않습니다.

이미지를 전부 저장한 뒤 Flash에서 별도로 다시 읽어
`pc/results/*_flash_readback.bmp`에 저장합니다.
PC 원본과 바이트 단위 비교 및 CRC 비교가 모두 통과해야 PASS입니다.
버퍼 A/B 전환 횟수와 버퍼 초과 횟수도 출력합니다.
표시 시간은 저장 및 재읽기 구간입니다.

## IDE 디버그 확인

PC 프로그램 결과와 별도로 MCU 쪽 상태를 VS Code 디버거에서 확인할 수 있습니다.
Run and Debug로 실행하고 Continue를 누른 뒤, **STM32Cube Live Watch**(한국어 UI: STM32Cube 실시간 감시) 창에
아래 식을 추가합니다. Live Watch는 프로그램을 멈추지 않고 RAM을 읽으므로 921600 baud 전송 중에도 쓸 수 있습니다.

| 식 | 내용 |
| --- | --- |
| `uart_rx_debug` | 인터럽트가 알린 수신 바이트, 뱅크 A/B 완료(TC)·절반(HT)·IDLE 횟수, WFI 대기 횟수, 버퍼 초과, UART 오류(PE·FE·NE·ORE) |
| `debug_log` | 최근 32줄 로그. MCU가 PC로 보낸 응답 줄과 명령마다 남기는 수신 상태 요약 |
| `debug_log_lines` | 지금까지 쓴 로그 줄 수. 가장 최근 줄은 `debug_log[(debug_log_lines - 1) % 32]` |

로그 한 줄은 `<HAL tick ms> <내용>` 형식입니다. 명령이 끝날 때마다 `CMD UFL1` 같은 명령 이름과 응답 줄 뒤에
`RX <받은 바이트> B A<뱅크 A 완료> B<뱅크 B 완료> ovr<버퍼 초과> PE<패리티> FE<프레이밍> NE<노이즈> ORE<오버런>`
형식의 요약이 남습니다.
921600 baud 전송 뒤에도 FE(프레이밍)·NE(노이즈)·ORE(오버런)가 0이면 MCU 쪽에서 본 수신도 깨지지 않은 것입니다.
수신 이벤트 카운터는 수신을 다시 시작할 때(속도 변경, 오류 복구) 0이 되고, 오류 카운터는 리셋 전까지 유지됩니다.

세미호스팅 `printf`는 출력할 때마다 CPU를 멈추므로 고속 전송 중 확인에는 쓰지 않습니다.
CPU가 `WFI`로 잠든 동안에도 디버거 연결이 유지되도록 `main.c`에서 `HAL_DBGMCU_EnableDBGSleepMode()`를 호출합니다.

## 작은 데이터 반복 확인

```sh
python3 pc/small_roundtrip.py --repeat 12
```

이 테스트는 칩의 마지막 4 KiB에서 1024바이트 저장·재읽기를 반복합니다.
비어 있거나 이전 실습의 검증된 기록이 있는 경우에만 그 영역을 재사용합니다.

## 개발 검증

펌웨어는 CMake Debug 프리셋으로 빌드합니다. 측정 시간이 빌드 방법에 따라 달라지지 않도록 Debug도 `-O2`로 최적화합니다(`CMakeLists.txt`).
PC 프로토콜 및 BMP 생성 검사는 다음과 같습니다.

```sh
python3 -m unittest discover -s pc -p "test_*.py" -v
```

아래 C 모의 검사 명령은 macOS 기준입니다. Windows에서는 `py run_all.py`가 `gcc`나 `clang`을 찾아 같은 검사를 실행합니다.
`tests/test_firmware.c` 하나가 세 묶음을 차례로 검사하고 묶음마다 PASS 줄을 출력합니다.
`tests/hal_stub/stm32f7xx_hal.h`가 HAL을 대신하므로 펌웨어의 실제 헤더와 소스를 그대로 씁니다.

- UART RX 이중 버퍼: 생산 코드에 모의 DMA 레지스터를 연결하여 인터럽트가 알리기 전의 데이터는 읽지 않는지,
  `WFI` 대기 중 인터럽트로 깨어나 이어 읽는지, A/B 전환, 부분 수신, 지연된 IRQ, 덮어쓰기 감지와 오류 복구를 확인합니다.
- UART TX 이중 버퍼: 버퍼 소유권, 부분 Flush, 전송 순서, 시작 실패, UART 오류, 시간 초과를 확인합니다.
- BMP Gray 변환 핵심 함수: 색 변환, CRC, 행 패딩, 저장 순서, 잘못된 헤더를 확인합니다.

```sh
cc -std=c11 -Wall -Wextra -Werror -I tests/hal_stub -I Core/Inc tests/test_firmware.c Core/Src/bmp_gray.c -o /tmp/bmp_gray_firmware_test
/tmp/bmp_gray_firmware_test
```

`/tmp/bmp_gray_firmware_test 입력.bmp 출력.bmp`처럼 파일 두 개를 주면
펌웨어의 Gray 변환 코드로 실제 BMP를 PC에서 변환합니다. 보드 없이 변환 결과를 PC 기준 변환과 비교할 때 씁니다.

모의 검사는 실제 보드에서의 통신 검증을 대신하지 않습니다.

VS Code 없이 명령줄에서 빌드·다운로드하려면 OS와 관계없이 `run_all.py`를 쓰는 것이 가장 간단합니다.
STM32Cube 확장이 설치한 도구를 `CUBE_BUNDLE_PATH` 환경변수나 기본 위치
(macOS `~/Library/Application Support/stm32cube/bundles`, Windows `%LOCALAPPDATA%\stm32cube\bundles`)에서 찾습니다.
macOS에서 직접 실행할 때는 다음과 같습니다(번들 버전은 설치된 것에 맞춰 바꿉니다).

```sh
CUBE="$HOME/Library/Application Support/stm32cube/bundles"
export PATH="$CUBE/gnu-tools-for-stm32/14.3.1+st.2/bin:$PATH"
cmake --preset Debug && cmake --build --preset Debug
"$CUBE/programmer/2.23.0/bin/STM32_Programmer_CLI" -c port=SWD mode=UR reset=HWrst \
  -d build/Debug/bmp_gray_practice.elf -v -rst
```

## 한 번에 전체 실행

Serial Monitor와 VS Code 디버그 세션을 닫고 실행합니다.
단위 테스트 → 빌드(`build/cli/`) → 다운로드 → 보드 검증 → Flash 저장 증명을 차례로 수행하며,
실패하면 그 단계에서 멈춥니다. 실제 내용은 `run_all.py` 하나이고, `run_all.sh`는 macOS용 바로가기입니다.

```sh
./run_all.sh          # macOS (python3 run_all.py와 같음)
py run_all.py         # Windows
```

시작할 때 도구 위치, 보드 포트, ST-LINK를 다른 프로그램이 쓰고 있는지를 먼저 확인합니다.
C 컴파일러가 없으면 C 모의 테스트만 건너뛰고 마지막에 알려 줍니다.

Flash 저장 증명은 두 가지입니다.

1. ST 외부 로더로 펌웨어를 거치지 않고 QSPI Flash 칩을 직접 덤프해 원본 BMP와 비교합니다.
2. SWD로 MCU RAM 320 KB 전체를 0xA5로 덮어쓴 뒤 펌웨어를 재시작하고, Flash에서만 복원·변환합니다.

이미지(3,145,782바이트)는 MCU 내부 RAM(320 KB)보다 크고, 보드의 SDRAM은 초기화하지 않으며 MPU로 막혀 있습니다.

## 4단계 최적화 결과 (2026-12-01)

목표는 전체 처리시간(입력 전송 시작 → Gray 마지막 바이트 수신)을 줄이는 것입니다.
처리 순서(전체 저장 → Flash 재읽기 → 변환)와 ST-LINK VCP(USART1) 링크는 그대로 둡니다.
Baseline은 2026-11-16 측정(QSPI 8 MHz 1-line, `-O0`, 캐시 꺼짐)입니다. 최종은 태그 `phase4-step4`(400f0b9) 펌웨어입니다.
측정 기록은 `pc/results/timings.csv`(Baseline)와 `pc/results/timings_phase4.csv`(label `final`)에 있습니다.

| 조건 | Baseline (11-16) | 최종 (12-01) | 변화 |
| --- | --- | --- | --- |
| 921600 baud | 72.4 s | 51.51 s | −28.9% |
| 2,250,000 baud | — | 25.17 s (3회, 25.169–25.173 s) | 921600 Baseline 대비 −65.2% (2.88배) |
| 2,250,000 baud + 추가 최적화 (아래) | — | **24.60 s** (4회, 24.597–24.599 s) | 921600 Baseline 대비 −66.0% (2.94배), 115200 대비 15.2배 |
| 115200 baud | 374.7 s | — | 2.25M 최종이 14.9배 빠름 |

적용한 최적화입니다. 태그마다 커밋했으며, 단계별 기여는 따로 측정하지 않았습니다.

| 태그 | 내용 |
| --- | --- |
| `phase4-step0` | DWT 사이클 카운터로 MCU 구간별 시간 측정 (`%` 명령, CSV `profile_us`) |
| `phase4-step1` | CRC32 비트 단위 → 256-entry 표, Debug 빌드 `-O2`, I-Cache |
| `phase4-step2` | QSPI 8 MHz 1-line → 108 MHz Quad (`0x6B` 읽기, `0x32` 쓰기, 부팅 시 QE 확인) |
| `phase4-step3` | UART RX DBM 4 KiB×2 → 32 KiB×2, PC가 ACK 없이 보내는 청크 2 → 15 |
| `phase4-step4` | baud 230400–4500000 허용. 이 보드에서는 2.25M가 최대 |

Baseline에 이미 있던 것: 64 KiB 블록 erase, 256 B page program, UART RX DMA(DBM)·TX DMA, QSPI 인터럽트+`WFI`.
3M·4.5M은 펌웨어가 `BAUD` 응답을 보낸 뒤 통신이 끊깁니다(ST-LINK VCP). 보드가 그 속도에 남으므로 리셋해야 합니다.

### 구간별 시간 (2.25M, 중앙값 실행)

| 단계 | 구간 | 시간 | 비율 |
| --- | --- | --- | --- |
| 저장 | 수신 대기 (rx) | 3.18 s | 12.6% |
| | 청크·전체 CRC | 0.42 s | 1.7% |
| | 64 KiB erase ×49 (블록당 221 ms) | 10.84 s | 43.1% |
| | 256 B program ×12,289 (페이지당 0.40 ms) | 4.95 s | 19.7% |
| | 재읽기 비교 (verify) | 0.46 s | 1.8% |
| | ACK | 0.06 s | 0.2% |
| Gray | Flash 원본 CRC 재검증 (precheck) | 0.58 s | 2.3% |
| | Flash 읽기 | 0.38 s | 1.5% |
| | RGB→Gray 변환 | 0.05 s | 0.2% |
| | 출력 CRC | 0.07 s | 0.3% |
| | 송신 대기 (tx) | 4.17 s | 16.6% |
| | 합계 | 25.17 s | MCU 저장 19,922 ms + Gray 5,247 ms |

### 분석

- **Gray 송신은 UART 이론값입니다.**
  - Gray 5.25 s에서 precheck를 빼면 4.668 s입니다. 이론값 1,049,654 B × 10 bit / 2.25M = 4.665 s와 같습니다.
  - Flash 읽기·변환·CRC는 TX DMA가 보내는 동안 실행되므로 전체 시간에 드러나지 않습니다.
- **저장 시간은 Flash가 아니라 PC→보드 데이터 도착 속도가 정합니다.**
  - 저장 19.92 s는 UART 이론값 3,148,854 B × 10 bit / 2.25M = 13.99 s보다 깁니다. MCU 작업(CRC·erase·program·verify·ACK) 16.74 s보다도 깁니다.
  - 그 차이만큼 MCU가 데이터를 기다렸습니다(rx 3.18 s).
  - 실효 속도는 이론값의 70%입니다. 921600에서는 86%(39.56 s, 이론 34.17 s)입니다.
  - 원인이 ST-LINK VCP인지 PC 드라이버인지는 확인하지 않았습니다. 보드→PC 방향은 이론값대로 나옵니다.
- **이 링크로 가능한 하한은 24.59 s입니다.**
  - 저장 19.92 s + Gray 송신 4.67 s = 24.59 s이고, 측정값 25.17 s는 그 97.7%입니다.
  - 남은 0.58 s는 precheck입니다. 921600도 하한 50.95 s 대비 51.51 s로 같은 구조입니다.
- **Amdahl 법칙으로 본 남은 여지**
  - RGB→Gray 변환(0.2%)과 출력 CRC(0.3%)는 무한히 빨라져도 전체가 0.5% 미만으로 줄어듭니다.
  - Memory copy(DMA 버퍼 → 작업 버퍼)는 rx·tx 구간 안에 있습니다. 링크 속도에 묶인 구간이라 줄여도 전체 시간은 그대로입니다.
  - Flash erase+program 15.79 s(62.7%)는 수신과 겹쳐 실행되므로, 줄여도 저장 시간은 줄지 않습니다.
- **DMA/Interrupt는 이미 적용되어 있고, QSPI DMA는 적용하지 않았습니다.**
  - UART RX·TX는 DMA+IRQ로, QSPI는 IRQ+`WFI`로 동작합니다.
  - 남은 QSPI DMA는 precheck의 Flash 읽기만 줄입니다(≤0.3 s, 약 1%).
  - QUADSPI와 USART1_TX는 같은 DMA2 Stream7만 쓸 수 있어 번갈아 써야 합니다. 효과에 비해 위험이 커서 적용하지 않았습니다.

### 검증 범위

- 4회 모두 Flash 원본 CRC32 978AB7D9 일치, 출력 CRC32 58622AEF와 독립 기준 변환 바이트 일치, overrun 0.
- 최종 펌웨어로 저장한 뒤 ST 외부 로더로 Flash 3,145,782바이트를 직접 덤프했습니다. SHA-256이 원본과 같습니다(Quad 쓰기 확인).
- MCU 구간 합계가 PC에서 잰 전체 시간과 0.02% 안에서 일치합니다.
- 하지 않은 것: 최종 펌웨어로 `run_all.py` 9단계 실행, 단계별 누적 측정, 전송 창 2/15 비교, 115200 재측정.
  `phase4-step0` 펌웨어는 `run_all.py` 1–5단계까지 통과한 뒤 중단했습니다.

### 추가 최적화 (2026-12-01)

`phase4-step4` 다음에 아래를 차례로 시도했습니다. 모두 2.25M baud이고, label은 `timings_phase4.csv`의 행입니다.

| 시도 (label) | 결과 | 판단 |
| --- | --- | --- |
| 폴링 → 인터럽트 (`irq`): 데이터 없는 QSPI 명령 `HAL_QSPI_Command_IT`, QE 쓰기 `Transmit_IT`, `HAL_Delay`를 `WFI`로 | 25.18 s (3회, 25.17–25.21 s) | 변화 없음. program이 47 ms 늘었지만(명령당 약 3.8 µs) 수신 대기 뒤에 숨습니다. |
| D-1 PC가 청크를 묶어 쓰기 (`d1-batch8`, `d1-batch15`): 실험 스크립트, 코드 미반영 | 8개씩 25.17 s, 15개씩 30.24 s (각 2회) | PC 쓰기 크기는 병목이 아닙니다. 15개씩은 창이 빌 때까지 기다려 링크가 놀았습니다. |
| **A Flash 원본 CRC를 변환과 겹쳐 계산** (`A-crc-overlap`) | **24.60 s** (4회) | −0.57 s. 이 링크의 하한 24.59 s에 도달했습니다. |
| B precheck 생략, C QSPI DMA | 적용 안 함 | A 이후에는 줄일 대상이 없습니다. |
| D-2 ST-LINK 펌웨어 업그레이드(현재 V2J40M27), E 보드 USB(CN13) CDC | 측정 안 함 | 하드웨어 작업을 생략했습니다. E 코드는 작성했지만 USB 경로를 검증하지 못해 삭제했습니다. 삭제 전 그 펌웨어의 ST-LINK 경로는 24.59 s였습니다(`E-fw-stlink`). |

A는 이렇게 동작합니다.

- 변환 루프는 Flash를 파일 순서대로 읽습니다. 그래서 픽셀을 읽을 때 CRC를 갱신하고, 건너뛴 구간(헤더, 행 패딩, 끝부분)만 따로 읽어 파일 전체 CRC를 만듭니다.
- 이 CRC는 `GRAY DONE` 줄로 보내고 PC가 비교합니다. 전에는 MCU가 송신 전에 비교했습니다.
- 원본이 다르면 Gray를 다 받은 뒤 실패합니다. 크기가 같은 다른 BMP로 `--convert-only`를 실행해 실패하는 것을 확인했습니다.
- precheck 구간은 0.58 s에서 0.20 s로 줄었고, 송신과 겹칩니다.
- Gray 단계는 4.668 s로 UART 이론값 4.665 s와 같습니다. Flash만으로 변환(`--convert-only`)하면 4.67 s입니다.

## 보드 검증 결과 (2026-10-15)

아래 표는 수신 대기를 인터럽트·`WFI` 방식으로 바꾸기 전(`HAL_Delay(1)` 반복 확인) 펌웨어 기준입니다.
2026-11-04에 인터럽트 방식 펌웨어로 `run_all.py` 9단계를 다시 모두 통과했습니다(921600 baud).
2026-11-10에 코드 정리(`connect()` 공용화, 명령 파서 단순화) 후 다시 9단계를 모두 통과했습니다.

| 항목 | 10-15 (폴링) | 11-04 (인터럽트) | 11-10 (코드 정리 후) |
| --- | --- | --- | --- |
| 원본 저장·복원 `bmp_roundtrip.py` | 86.5 s | 86.3 s, 전체 일치, 버퍼 초과 0회 | 85.2 s, 전체 일치, 버퍼 초과 0회 |
| Gray 전체 과정 `gray_convert.py` | 72.8 s | 72.7 s, 출력 CRC32 58622AEF 동일 | 71.0 s, 출력 CRC32 58622AEF 동일 |
| Gray 변환 MCU 시간 | 20.9 s | 20.5 s | 20.0 s |
| RAM 전체 덮어쓴 뒤 복원 `--read-only` | 34.6 s | 34.1 s, 전체 일치 | 34.1 s, 전체 일치 |

`pc/results/`에는 가장 최근 실행(11-10) 결과만 둡니다. 이 표의 10-15·11-04 측정 기록(JSON, CSV)은
커밋 `aefd8a6`까지의 git 기록에 있습니다(예: `git show aefd8a6:pc/results/timings.csv`).

STM32F746G-DISCO(ST-LINK V2J40M27, QSPI Flash W25Q128 / JEDEC EF4018)에서 백업을 제거한 현재 소스를
빌드·다운로드한 뒤 `run_all.py`로 확인했습니다(전체 약 4분).
macOS에서 표준 라이브러리 통신과 pyserial 통신(Windows와 같은 경로) 두 방식 모두 9단계를 통과했습니다.
Windows 실제 PC에서의 실행은 아직 확인하지 않았으며, Windows용 도구 경로 탐색은 모의 폴더로 확인했습니다.
UART는 921600 baud, 입력은 `pc/images/test_1024x1024.bmp`(3,145,782바이트, CRC32 978AB7D9)입니다.

| 항목 | 명령 | 결과 |
| --- | --- | --- |
| PC 단위 테스트 | `python3 -m unittest discover -s pc -p 'test_*.py'` | 16개 PASS |
| C 모의 테스트 | `tests/test_firmware.c` (RX·TX·BMP 세 묶음) | 3개 PASS |
| 펌웨어 빌드 | CMake Debug, GCC 14.3.1 | 경고 0, FLASH 38,164 B (3.6%), RAM 35,320 B (10.8%) |
| 다운로드 | STM32_Programmer_CLI | Download verified successfully |
| 원본 저장·복원 | `bmp_roundtrip.py` | 3,145,782바이트 전체 일치, CRC32·SHA-256 일치, 버퍼 초과 0회, 86.5 s |
| Gray 전체 과정 | `gray_convert.py` | Flash CRC 일치, 기준 변환과 일치, 72.8 s |
| 작은 데이터 반복 | `small_roundtrip.py --repeat 12` | 12회 모두 PASS |
| Flash 칩 직접 덤프 | ST 외부 로더 `W25Q128JVEIQ_STM32F746G-DISCO.stldr` | `0x90000000`부터 3,145,782바이트 = 원본 BMP |
| RAM 전체 덮어쓴 뒤 복원 | `bmp_roundtrip.py --read-only` | RAM 320 KB를 0xA5로 채운 뒤에도 전체 일치, 34.6 s |
| RAM 전체 덮어쓴 뒤 Gray 변환 | `gray_convert.py --convert-only` | Flash CRC 일치, 기준 변환과 일치, 20.9 s |

원본과 복원 BMP의 SHA-256은 `0bfd1da377908544c1b1d2c0e10f8a3b53434448786bcac53d12b27c50f1dd8c`로 같습니다.
8비트 Gray 출력은 1,049,654바이트, CRC32 58622AEF로 이전 측정과 같습니다.
프로젝트 스크립트와 별도로 `shasum`·`cmp`로 복원 파일을 비교하고,
변환식을 다시 계산해 1,048,576개 픽셀 모두와 256단계 팔레트가 일치함을 확인했습니다.
측정 기록(`demo_report_20261015_*.json`, `timings.csv`)은 커밋 `aefd8a6`까지의 git 기록에 있습니다.

## 10월 21일 2차 발표 필수 Demo

원본 BMP 그대로 저장·복원하는 실행 프로그램입니다.

```sh
python3 pc/bmp_roundtrip.py
```

리셋 후 Flash에서 복원만 확인하려면 `--read-only`를 사용합니다.
CRC32, SHA-256, 전체 바이트 비교와 실제 칩 ID를 JSON으로 기록합니다.
발표 자료와 대본은 `presentation_oct20/output/`에 있습니다.

## 문제 해결

| 증상 | 해결 |
| --- | --- |
| `ST-LINK를 다른 프로그램이 사용 중입니다` | VS Code 디버그 세션(Shift+F5)이나 STM32CubeProgrammer를 종료합니다. |
| `시리얼 포트` 오류, 포트를 열 수 없음 | VS Code Serial Monitor 등 포트를 연 프로그램을 닫습니다. 포트가 여러 개면 `--port`로 지정합니다. |
| `Windows에서는 pyserial이 필요합니다` | `py -m pip install pyserial` |
| `도구를 찾을 수 없습니다` | VS Code에 STM32Cube 확장을 설치하고 프로젝트를 한 번 빌드합니다. 다른 위치라면 `CUBE_BUNDLE_PATH`를 번들 폴더로 지정합니다. |
| `보드 응답 시간 초과` | 보드 RESET 버튼을 누르고 다시 실행합니다. 검증 중 한 번, 3 MB 재읽기가 95.8% 지점에서 멈췄습니다(받은 부분은 원본과 일치). 이후 7회 반복에서는 재현되지 않았습니다. |
