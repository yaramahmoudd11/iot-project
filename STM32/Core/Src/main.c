#include "main.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Set these from a calibrated module. Zero disables the corresponding rule. */
#define DEFAULT_GAS_THRESHOLD 2200U
#define DEFAULT_RISE_THRESHOLD 0U
#define MQ2_WARMUP_MS 180000U
#define FRAME_BYTES 256U

ADC_HandleTypeDef hadc1;
UART_HandleTypeDef huart2;

enum AlarmState { NORMAL, GAS_WARNING, FLAME_WARNING, ESCALATED_FIRE, URGENT_GAS };
enum EventKind { DOOR_OPEN, DOOR_CLOSED, ALARM_CHANGED, COMMAND_ACK, HEARTBEAT, TELEMETRY };

volatile uint8_t flameRaw, flameHits, flameConfirmed, pb15, smokeDigital;
volatile uint8_t doorClosed, gasReady, gasAbove, gasRapid, adcOk;
volatile uint16_t gasRaw, gasAverage, gasBaseline;
volatile uint16_t gasThreshold = DEFAULT_GAS_THRESHOLD;
volatile uint16_t riseThreshold = DEFAULT_RISE_THRESHOLD;
volatile enum AlarmState alarmState;
volatile uint32_t doorIrqCount, doorOpenCount, doorCloseCount;
volatile uint32_t adcSampleCount, adcErrorCount, txFrames, eventDrops, commandErrors;

/* Timing values are for Live Expressions, in milliseconds since startup. */
struct SensorTiming {
  uint32_t lastReadMs;
  uint32_t readIntervalMs;
  uint32_t lastChangeMs;
  uint32_t changeIntervalMs;
  uint32_t changeCount;
  uint8_t state;
  uint8_t hasReading;
  uint8_t hasState;
};

volatile struct SensorTiming flameTiming, doorTiming, smokeTiming, gasTiming;

static volatile uint32_t lastDoorEdgeMs;
static uint32_t handledDoorIrq;
static uint32_t started, lastFlame, lastGas, lastAdc, lastTelemetry, lastHeartbeat;
static uint16_t previousAverage;
static uint32_t adcSum, sequence;
static uint8_t samples, gasBatch, previousGasValid, rapidLatched;
static uint8_t telemetryPending = 1, heartbeatPending = 1;

struct Event {
  enum EventKind kind;
  uint32_t time;
  unsigned int value;
};
static struct Event events[16];
static unsigned int eventHead, eventCount;
static char txFrame[FRAME_BYTES], rxFrame[64];
static unsigned int txOffset, txLength, rxLength;
static uint8_t rxDiscard;

void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_ADC1_Init(void);
static void MX_USART2_UART_Init(void);

static void recordSensorRead(volatile struct SensorTiming *timing, uint32_t now)
{
  if (timing->hasReading)
    timing->readIntervalMs = now - timing->lastReadMs;

  timing->lastReadMs = now;
  timing->hasReading = 1;
}

static void recordSensorState(volatile struct SensorTiming *timing, uint8_t state, uint32_t now)
{
  if (!timing->hasState)
  {
    timing->state = state;
    timing->hasState = 1;
    return;
  }

  if (state != timing->state)
  {
    if (timing->changeCount != 0U)
      timing->changeIntervalMs = now - timing->lastChangeMs;

    timing->lastChangeMs = now;
    timing->state = state;
    timing->changeCount++;
  }
}

static uint16_t frameCrc(const char *text)
{
  uint16_t crc = 0xFFFF;
  while (*text)
  {
    crc ^= (uint16_t)(uint8_t)*text++ << 8;
    for (unsigned int bit = 0; bit < 8; bit++)
      crc = (uint16_t)((crc & 0x8000U) ? ((uint32_t)crc << 1) ^ 0x1021U
                                     : (uint32_t)crc << 1);
  }
  return crc;
}

static void queueEvent(enum EventKind kind, unsigned int value, uint32_t now)
{
  if (eventCount == sizeof(events) / sizeof(events[0]))
  {
    eventDrops++;
    return;
  }

  unsigned int tail = (eventHead + eventCount) % (sizeof(events) / sizeof(events[0]));
  events[tail] = (struct Event){kind, now, value};
  eventCount++;
}

void HAL_GPIO_EXTI_Callback(uint16_t pin)
{
  if (pin == GPIO_PIN_13)
  {
    lastDoorEdgeMs = HAL_GetTick();
    doorIrqCount++;
  }
}

static void updateDoor(uint32_t now)
{
  uint32_t irq = doorIrqCount;
  if (irq == handledDoorIrq || (uint32_t)(now - lastDoorEdgeMs) < 25U)
    return;

  uint8_t closed = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_13) == GPIO_PIN_SET;
  if (irq != doorIrqCount)
    return;
  handledDoorIrq = irq;
  uint32_t readMs = HAL_GetTick();
  recordSensorRead(&doorTiming, readMs);
  recordSensorState(&doorTiming, closed, readMs);
  if (closed == doorClosed)
    return;

  doorClosed = closed;
  if (closed)
    doorCloseCount++;
  else
    doorOpenCount++;
  queueEvent(closed ? DOOR_CLOSED : DOOR_OPEN, closed, now);
}

static void sampleFlame(uint32_t now)
{
  GPIO_PinState input = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_12);
  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_15, input);
  flameRaw = pb15 = input == GPIO_PIN_SET;
  uint32_t flameReadMs = HAL_GetTick();

  smokeDigital = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_14) == GPIO_PIN_RESET;
  uint32_t smokeReadMs = HAL_GetTick();

  recordSensorRead(&flameTiming, flameReadMs);
  recordSensorState(&flameTiming, flameRaw, flameReadMs);
  recordSensorRead(&smokeTiming, smokeReadMs);
  recordSensorState(&smokeTiming, smokeDigital, smokeReadMs);

  if ((uint32_t)(now - lastFlame) < 50U)
    return;
  lastFlame = now;
  if (!flameRaw)
    flameHits = 0;
  else if (flameHits < 3U)
    flameHits++;
  flameConfirmed = flameHits == 3U;
}

static void sampleGas(uint32_t now)
{
  if ((uint32_t)(now - lastGas) >= 1000U)
  {
    lastGas = now;
    adcSum = samples = 0;
    gasBatch = 1;
    lastAdc = now - 10U;
  }
  if (!gasBatch || (uint32_t)(now - lastAdc) < 10U)
    return;

  lastAdc = now;
  HAL_StatusTypeDef status = HAL_ADC_Start(&hadc1);
  if (status == HAL_OK)
  {
    status = HAL_ADC_PollForConversion(&hadc1, 2U);
    if (status == HAL_OK)
    {
      gasRaw = (uint16_t)HAL_ADC_GetValue(&hadc1);
      recordSensorRead(&gasTiming, HAL_GetTick());
    }
    if (HAL_ADC_Stop(&hadc1) != HAL_OK)
      status = HAL_ERROR;
  }
  if (status != HAL_OK)
  {
    adcErrorCount++;
    adcOk = gasBatch = previousGasValid = gasReady = 0;
    rapidLatched = 0;
    return;
  }

  adcSampleCount++;
  adcSum += gasRaw;
  if (++samples < 8U)
    return;

  gasBatch = 0;
  adcOk = 1;
  gasAverage = (uint16_t)(adcSum / 8U);
  /* gasReady stays set after warm-up even when HAL_GetTick wraps. */
  uint8_t warmed = gasReady || (uint32_t)(now - started) >= MQ2_WARMUP_MS;
  if (warmed && previousGasValid && riseThreshold &&
      (int32_t)gasAverage - (int32_t)previousAverage >= riseThreshold)
    rapidLatched = 1;
  else if (!gasThreshold || gasAverage < gasThreshold)
    rapidLatched = 0;

  gasReady = warmed;
  previousAverage = gasAverage;
  previousGasValid = warmed;
}

static void updateAlarm(uint32_t now)
{
  gasAbove = gasReady && gasThreshold && gasAverage >= gasThreshold;
  recordSensorState(&gasTiming, gasAbove, HAL_GetTick());
  gasRapid = gasReady && rapidLatched;
  enum AlarmState next = NORMAL;
  if (gasRapid)
    next = URGENT_GAS;
  else if (gasAbove && flameConfirmed)
    next = ESCALATED_FIRE;
  else if (flameConfirmed)
    next = FLAME_WARNING;
  else if (gasAbove)
    next = GAS_WARNING;

  if (next != alarmState)
  {
    alarmState = next;
    queueEvent(ALARM_CHANGED, next, now);
  }
}

static void handleCommand(char *line, uint32_t now)
{
  char *separator = strrchr(line, '*');
  if (!separator || strlen(separator + 1) != 4U ||
      strspn(separator + 1, "0123456789abcdefABCDEF") != 4U)
  {
    commandErrors++;
    return;
  }

  unsigned long crc = strtoul(separator + 1, NULL, 16);
  *separator = '\0';
  if (frameCrc(line) != crc)
  {
    commandErrors++;
    return;
  }

  unsigned int reply = 400;
  if (strncmp(line, "threshold=", 10) == 0 || strncmp(line, "rise=", 5) == 0)
  {
    char *digits = strchr(line, '=') + 1;
    if (*digits && strlen(digits) <= 4U && strspn(digits, "0123456789") == strlen(digits))
    {
      unsigned long value = strtoul(digits, NULL, 10);
      if (value <= 4095U)
      {
        if (line[0] == 't')
          gasThreshold = (uint16_t)value;
        else
        {
          riseThreshold = (uint16_t)value;
          rapidLatched = 0;
        }
        reply = 200;
      }
    }
  }
  else if (strcmp(line, "calibrate") == 0)
  {
    reply = (gasReady && adcOk) ? 200 : 409;
    if (reply == 200)
      gasBaseline = gasAverage;
  }
  else if (strcmp(line, "selftest") == 0)
    reply = adcOk ? 200 : 503;

  queueEvent(COMMAND_ACK, reply, now);
}

/* Keep sensing while UART hardware shifts bytes at 9600 baud. */
static void serviceSerial(uint32_t now)
{
  uint32_t flags = USART2->SR;
  if (flags & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE))
  {
    char byte = (char)USART2->DR;
    if (flags & (USART_SR_ORE | USART_SR_FE | USART_SR_NE))
    {
      rxDiscard = 1;
      commandErrors++;
    }
    else if (byte == '\n')
    {
      if (!rxDiscard && rxLength)
      {
        rxFrame[rxLength] = '\0';
        handleCommand(rxFrame, now);
      }
      rxDiscard = rxLength = 0;
    }
    else if (byte != '\r' && !rxDiscard)
    {
      if (rxLength < sizeof(rxFrame) - 1U)
        rxFrame[rxLength++] = byte;
      else
      {
        rxDiscard = 1;
        commandErrors++;
      }
    }
  }

  if (txOffset < txLength && (flags & USART_SR_TXE))
    USART2->DR = (uint8_t)txFrame[txOffset++];

  if (txLength && txOffset == txLength && (USART2->SR & USART_SR_TC))
  {
    txLength = txOffset = 0;
    txFrames++;
  }
}

static void prepareFrame(uint32_t now)
{
  if (txLength)
    return;

  static const char *const types[] = {
    "door_open_or_loop_cut", "door_closed", "alarm", "ack", "heartbeat", "telemetry"
  };
  static const char *const states[] = {
    "NORMAL", "GAS_SMOKE_WARNING", "FLAME_WARNING", "ESCALATED_FIRE", "URGENT_GAS_LEAK"
  };
  static const char *const priorities[] = {"none", "warning", "high", "emergency", "emergency"};
  struct Event event = {TELEMETRY, now, 0};
  if (eventCount)
  {
    event = events[eventHead];
    eventHead = (eventHead + 1U) % (sizeof(events) / sizeof(events[0]));
    eventCount--;
  }
  else if (heartbeatPending)
  {
    event.kind = HEARTBEAT;
    heartbeatPending = 0;
  }
  else if (telemetryPending)
    telemetryPending = 0;
  else
    return;

  enum AlarmState state = event.kind == ALARM_CHANGED ? (enum AlarmState)event.value : alarmState;
  uint8_t closed = event.kind == DOOR_OPEN || event.kind == DOOR_CLOSED ? event.value : doorClosed;
  const char *priority = event.kind == DOOR_OPEN ? "high" : priorities[state];
  int length = snprintf(txFrame, sizeof(txFrame),
      "{\"type\":\"%s\",\"seq\":%lu,\"ms\":%lu,\"gas\":%u,\"ready\":%u,\"adc_ok\":%u,"
      "\"flame\":%s,\"confirmed\":%u,\"door\":\"%s\",\"smoke\":%s,\"PB15\":%u,"
      "\"state\":\"%s\",\"priority\":\"%s\",\"ack\":%u,\"drops\":%lu}",
      types[event.kind], (unsigned long)sequence++, (unsigned long)event.time,
      (unsigned int)gasAverage, (unsigned int)gasReady, (unsigned int)adcOk,
      flameRaw ? "true" : "false", (unsigned int)flameConfirmed,
      closed ? "closed" : "open", smokeDigital ? "true" : "false", (unsigned int)pb15,
      states[state], priority, event.kind == COMMAND_ACK ? event.value : 0U,
      (unsigned long)eventDrops);
  if (length < 0 || (unsigned int)length + 6U >= sizeof(txFrame))
  {
    eventDrops++;
    return;
  }
  unsigned int crc = frameCrc(txFrame);
  snprintf(txFrame + length, sizeof(txFrame) - (unsigned int)length, "*%04X\n", crc);
  txLength = (unsigned int)length + 6U;
}

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();
  MX_ADC1_Init();
  MX_USART2_UART_Init();
  if (HAL_ADCEx_Calibration_Start(&hadc1) != HAL_OK)
    adcErrorCount++;

  started = HAL_GetTick();
  lastGas = started - 1000U;
  lastFlame = started - 50U;
  lastTelemetry = lastHeartbeat = started;
  doorClosed = HAL_GPIO_ReadPin(GPIOB, GPIO_PIN_13) == GPIO_PIN_SET;
  uint32_t doorReadMs = HAL_GetTick();
  recordSensorRead(&doorTiming, doorReadMs);
  recordSensorState(&doorTiming, doorClosed, doorReadMs);
  if (!doorClosed)
    queueEvent(DOOR_OPEN, 0, started);

  while (1)
  {
    uint32_t now = HAL_GetTick();
    serviceSerial(now);
    updateDoor(now);
    sampleFlame(now);
    sampleGas(now);
    updateAlarm(now);
    if ((uint32_t)(now - lastTelemetry) >= 5000U)
    {
      lastTelemetry = now;
      telemetryPending = 1;
    }
    if ((uint32_t)(now - lastHeartbeat) >= 15000U)
    {
      lastHeartbeat = now;
      heartbeatPending = 1;
    }
    prepareFrame(now);
  }
}

static void MX_GPIO_Init(void)
{
  __HAL_RCC_AFIO_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  GPIO_InitTypeDef gpio = {0};

  gpio.Pin = GPIO_PIN_0;
  gpio.Mode = GPIO_MODE_ANALOG;
  HAL_GPIO_Init(GPIOA, &gpio);

  gpio.Pin = GPIO_PIN_12 | GPIO_PIN_14;
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOB, &gpio);

  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_15, GPIO_PIN_RESET);
  gpio.Pin = GPIO_PIN_15;
  gpio.Mode = GPIO_MODE_OUTPUT_PP;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOB, &gpio);

  gpio.Pin = GPIO_PIN_13;
  gpio.Mode = GPIO_MODE_IT_RISING_FALLING;
  gpio.Pull = GPIO_PULLDOWN;
  HAL_GPIO_Init(GPIOB, &gpio);
  __HAL_GPIO_EXTI_CLEAR_IT(GPIO_PIN_13);
  HAL_NVIC_SetPriority(EXTI15_10_IRQn, 2, 0);
  HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);
}

void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};
  RCC_PeriphCLKInitTypeDef PeriphClkInit = {0};
  /* Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_NONE;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }
  /* Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_HSI;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;
  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_0) != HAL_OK)
  {
    Error_Handler();
  }
  PeriphClkInit.PeriphClockSelection = RCC_PERIPHCLK_ADC;
  PeriphClkInit.AdcClockSelection = RCC_ADCPCLK2_DIV2;
  if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInit) != HAL_OK)
  {
    Error_Handler();
  }
}

static void MX_ADC1_Init(void)
{
  ADC_ChannelConfTypeDef sConfig = {0};
  /* Common config
  */
  hadc1.Instance = ADC1;
  hadc1.Init.ScanConvMode = ADC_SCAN_DISABLE;
  hadc1.Init.ContinuousConvMode = DISABLE;
  hadc1.Init.DiscontinuousConvMode = DISABLE;
  hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START;
  hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT;
  hadc1.Init.NbrOfConversion = 1;
  if (HAL_ADC_Init(&hadc1) != HAL_OK)
  {
    Error_Handler();
  }
  /* Configure Regular Channel
  */
  sConfig.Channel = ADC_CHANNEL_0;
  sConfig.Rank = ADC_REGULAR_RANK_1;
  sConfig.SamplingTime = ADC_SAMPLETIME_239CYCLES_5;
  if (HAL_ADC_ConfigChannel(&hadc1, &sConfig) != HAL_OK)
  {
    Error_Handler();
  }
}

static void MX_USART2_UART_Init(void)
{
  huart2.Instance = USART2;
  huart2.Init.BaudRate = 9600;
  huart2.Init.WordLength = UART_WORDLENGTH_8B;
  huart2.Init.StopBits = UART_STOPBITS_1;
  huart2.Init.Parity = UART_PARITY_NONE;
  huart2.Init.Mode = UART_MODE_TX_RX;
  huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart2.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart2) != HAL_OK)
  {
    Error_Handler();
  }
}

void Error_Handler(void)
{
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
}
