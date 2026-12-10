#include "board.h"

#include <stdarg.h>
#include <stdio.h>
#include "stm32g4xx_hal.h"

static UART_HandleTypeDef uart = {.Instance = LPUART1};
static FDCAN_HandleTypeDef can;
static bool uses_crystal;

static void fatal(void)
{
    for (;;) {
        HAL_GPIO_TogglePin(GPIOA, GPIO_PIN_5);
        HAL_Delay(150);
    }
}

void SysTick_Handler(void)
{
    HAL_IncTick();
}

void board_init(void)
{
    HAL_Init();
    __HAL_RCC_GPIOA_CLK_ENABLE();
    GPIO_InitTypeDef gpio = {
        .Pin = GPIO_PIN_5, .Mode = GPIO_MODE_OUTPUT_PP, .Speed = GPIO_SPEED_FREQ_LOW
    };
    HAL_GPIO_Init(GPIOA, &gpio);
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5, GPIO_PIN_SET);

    RCC_OscInitTypeDef osc = {.OscillatorType = RCC_OSCILLATORTYPE_HSE, .HSEState = RCC_HSE_ON};
    uses_crystal = HAL_RCC_OscConfig(&osc) == HAL_OK;
    if (uses_crystal) {
        RCC_ClkInitTypeDef clocks = {
            .ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2,
            .SYSCLKSource = RCC_SYSCLKSOURCE_HSE, .AHBCLKDivider = RCC_SYSCLK_DIV1,
            .APB1CLKDivider = RCC_HCLK_DIV1, .APB2CLKDivider = RCC_HCLK_DIV1
        };
        if (HAL_RCC_ClockConfig(&clocks, FLASH_LATENCY_0) != HAL_OK) {
            fatal();
        }
    }

    RCC_PeriphCLKInitTypeDef peripheral_clocks = {
        .PeriphClockSelection = RCC_PERIPHCLK_LPUART1 | RCC_PERIPHCLK_FDCAN,
        .Lpuart1ClockSelection = RCC_LPUART1CLKSOURCE_PCLK1,
        .FdcanClockSelection = RCC_FDCANCLKSOURCE_PCLK1
    };
    if (HAL_RCCEx_PeriphCLKConfig(&peripheral_clocks) != HAL_OK) {
        fatal();
    }

    gpio = (GPIO_InitTypeDef){
        .Pin = GPIO_PIN_2 | GPIO_PIN_3, .Mode = GPIO_MODE_AF_PP, .Pull = GPIO_PULLUP,
        .Speed = GPIO_SPEED_FREQ_LOW, .Alternate = GPIO_AF12_LPUART1
    };
    HAL_GPIO_Init(GPIOA, &gpio);
    __HAL_RCC_LPUART1_CLK_ENABLE();
    uart.Init = (UART_InitTypeDef){
        .BaudRate = 115200, .WordLength = UART_WORDLENGTH_8B, .StopBits = UART_STOPBITS_1,
        .Parity = UART_PARITY_NONE, .Mode = UART_MODE_TX_RX, .HwFlowCtl = UART_HWCONTROL_NONE,
        .OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE, .ClockPrescaler = UART_PRESCALER_DIV1
    };
    if (HAL_UART_Init(&uart) != HAL_OK) {
        fatal();
    }

    gpio = (GPIO_InitTypeDef){
        .Pin = GPIO_PIN_11 | GPIO_PIN_12, .Mode = GPIO_MODE_AF_PP, .Pull = GPIO_PULLUP,
        .Speed = GPIO_SPEED_FREQ_HIGH, .Alternate = GPIO_AF9_FDCAN1
    };
    HAL_GPIO_Init(GPIOA, &gpio);
    __HAL_RCC_FDCAN_CLK_ENABLE();
}

const char *board_clock_name(void)
{
    return uses_crystal ? "HSE 24 MHz" : "HSI 16 MHz";
}

uint32_t board_millis(void)
{
    return HAL_GetTick();
}

void board_delay(uint32_t milliseconds)
{
    HAL_Delay(milliseconds);
}

int console_getchar(void)
{
    if (__HAL_UART_GET_FLAG(&uart, UART_FLAG_ORE)) {
        __HAL_UART_CLEAR_OREFLAG(&uart);
    }
    if (__HAL_UART_GET_FLAG(&uart, UART_FLAG_RXNE)) {
        return (int)(uart.Instance->RDR & 0xFFU);
    }
    return -1;
}

void console_printf(const char *format, ...)
{
    char text[192];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (length > 0) {
        uint16_t count = length < (int)sizeof(text) ? (uint16_t)length : sizeof(text) - 1U;
        HAL_UART_Transmit(&uart, (uint8_t *)text, count, 50);
    }
}

bool can_start(CanMode mode)
{
    const uint32_t modes[] = {
        FDCAN_MODE_BUS_MONITORING, FDCAN_MODE_NORMAL, FDCAN_MODE_INTERNAL_LOOPBACK, FDCAN_MODE_NORMAL
    };
    bool obd_filters = mode == CAN_DIAGNOSTIC || mode == CAN_LOOPBACK;
    // Both board clocks give 500 kbit/s with 16 time quanta and an 87.5% sample point.
    const uint32_t prescaler = uses_crystal ? 3U : 2U;
    can_stop();
    can = (FDCAN_HandleTypeDef){
        .Instance = FDCAN1,
        .Init = {
            .ClockDivider = FDCAN_CLOCK_DIV1, .FrameFormat = FDCAN_FRAME_CLASSIC,
            .Mode = modes[mode], .AutoRetransmission = DISABLE,
            .TransmitPause = DISABLE, .ProtocolException = DISABLE,
            .NominalPrescaler = prescaler, .NominalSyncJumpWidth = 2,
            .NominalTimeSeg1 = 13, .NominalTimeSeg2 = 2,
            .DataPrescaler = 1, .DataSyncJumpWidth = 1, .DataTimeSeg1 = 1, .DataTimeSeg2 = 1,
            .StdFiltersNbr = obd_filters ? 1U : 0U,
            .ExtFiltersNbr = obd_filters ? 1U : 0U,
            .TxFifoQueueMode = FDCAN_TX_FIFO_OPERATION
        }
    };
    uint32_t unmatched_std = obd_filters ? FDCAN_REJECT : FDCAN_ACCEPT_IN_RX_FIFO0;
    uint32_t unmatched_ext = mode == CAN_LISTEN_ONLY ? FDCAN_ACCEPT_IN_RX_FIFO0 : FDCAN_REJECT;
    if (HAL_FDCAN_Init(&can) != HAL_OK ||
        HAL_FDCAN_ConfigGlobalFilter(&can, unmatched_std, unmatched_ext, FDCAN_REJECT_REMOTE, FDCAN_REJECT_REMOTE) != HAL_OK) {
        return false;
    }
    if (obd_filters) {
        FDCAN_FilterTypeDef filter = {
            .IdType = FDCAN_STANDARD_ID, .FilterIndex = 0, .FilterType = FDCAN_FILTER_MASK,
            .FilterConfig = FDCAN_FILTER_TO_RXFIFO0, .FilterID1 = 0x7E8, .FilterID2 = 0x7F8
        };
        if (HAL_FDCAN_ConfigFilter(&can, &filter) != HAL_OK) {
            return false;
        }
        filter.IdType = FDCAN_EXTENDED_ID;
        filter.FilterID1 = 0x18DAF100;
        filter.FilterID2 = 0x1FFFFF00;
        if (HAL_FDCAN_ConfigFilter(&can, &filter) != HAL_OK) {
            return false;
        }
    }
    return HAL_FDCAN_Start(&can) == HAL_OK;
}

void can_stop(void)
{
    // Reset also drops any queued transmission before returning to idle.
    __HAL_RCC_FDCAN_FORCE_RESET();
    __HAL_RCC_FDCAN_RELEASE_RESET();
}

bool can_send(uint32_t id, const uint8_t *data, uint8_t length)
{
    if (length > 8U) {
        return false;
    }
    FDCAN_TxHeaderTypeDef header = {
        .Identifier = id, .IdType = id <= 0x7FFU ? FDCAN_STANDARD_ID : FDCAN_EXTENDED_ID,
        .TxFrameType = FDCAN_DATA_FRAME,
        .DataLength = length, .ErrorStateIndicator = FDCAN_ESI_ACTIVE,
        .BitRateSwitch = FDCAN_BRS_OFF, .FDFormat = FDCAN_CLASSIC_CAN, .TxEventFifoControl = FDCAN_NO_TX_EVENTS
    };
    if (HAL_FDCAN_AddMessageToTxFifoQ(&can, &header, data) != HAL_OK) {
        return false;
    }
    uint32_t slot = HAL_FDCAN_GetLatestTxFifoQRequestBuffer(&can);
    uint32_t start = board_millis();
    while (HAL_FDCAN_IsTxBufferMessagePending(&can, slot)) {
        if (board_millis() - start >= 75U) {
            HAL_FDCAN_AbortTxRequest(&can, slot);
            return false;
        }
    }
    return (can.Instance->TXBTO & slot) != 0;
}

bool can_receive(CanFrame *frame)
{
    FDCAN_RxHeaderTypeDef header;
    // The HAL copies according to DLC before this application checks the format.
    uint8_t raw[64];
    if (HAL_FDCAN_GetRxFifoFillLevel(&can, FDCAN_RX_FIFO0) == 0U ||
        HAL_FDCAN_GetRxMessage(&can, FDCAN_RX_FIFO0, &header, raw) != HAL_OK) {
        return false;
    }
    if (header.FDFormat != FDCAN_CLASSIC_CAN || header.RxFrameType != FDCAN_DATA_FRAME) {
        return false;
    }
    frame->id = header.Identifier;
    frame->extended = header.IdType == FDCAN_EXTENDED_ID;
    frame->length = header.DataLength <= 8U ? (uint8_t)header.DataLength : 8U;
    for (unsigned index = 0; index < frame->length; ++index) {
        frame->data[index] = raw[index];
    }
    return true;
}

void can_report(void)
{
    static const char *const errors_by_code[] = {
        "none", "stuff", "form", "ACK", "bit recessive", "bit dominant", "CRC", "no change"
    };
    FDCAN_ProtocolStatusTypeDef status;
    FDCAN_ErrorCountersTypeDef errors;
    HAL_FDCAN_GetProtocolStatus(&can, &status);
    HAL_FDCAN_GetErrorCounters(&can, &errors);
    console_printf("CAN status LEC=%u (%s) TEC=%u REC=%u bus-off=%u RX-lost=%u\r\n",
                   (unsigned)status.LastErrorCode, errors_by_code[status.LastErrorCode & 7U],
                   (unsigned)errors.TxErrorCnt, (unsigned)errors.RxErrorCnt,
                   (unsigned)status.BusOff,
                   (unsigned)(__HAL_FDCAN_GET_FLAG(&can, FDCAN_FLAG_RX_FIFO0_MESSAGE_LOST) != 0U));
}
