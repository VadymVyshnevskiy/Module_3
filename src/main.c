// Calculator: encoder sets numbers and operation, button confirms,
// result is printed to the console (UART2, 115200).
//
// Pins (STM32F411 Black Pill):
//   Encoder CLK -> PB7 (TIM4_CH2)
//   Encoder DT  -> PB6 (TIM4_CH1)
//   Encoder SW  -> PB5 (button, active low)
//   UART TX     -> PA2 (to RX of USB-UART adapter)
//   UART RX     -> PA3 (to TX of USB-UART adapter)

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "stm32f4xx_hal.h"

#define BUTTON_PORT     GPIOB
#define BUTTON_PIN      GPIO_PIN_5

// How many timer counts one encoder "click" gives.
// Most encoders (KY-040, EC11) give 4. If the number changes only every second click - set 2.
#define ENCODER_COUNTS_PER_STEP     4

#define DEBOUNCE_MS     20

enum { STATE_FIRST, STATE_OPERATION, STATE_SECOND };

static const char *OPERATION_TEXT[] = { " + ", " - ", " * ", " / " };
#define OPERATION_COUNT 4

static TIM_HandleTypeDef htim4;
static UART_HandleTypeDef huart2;

static int shown_len = 0;   // length of the text that can still be changed


// ---------- HAL tick ----------

void SysTick_Handler(void)
{
    HAL_IncTick();
}


// ---------- Init ----------

static void uart_init(void)
{
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART2_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin       = GPIO_PIN_2 | GPIO_PIN_3;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_PULLUP;
    gpio.Speed     = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = GPIO_AF7_USART2;
    HAL_GPIO_Init(GPIOA, &gpio);

    huart2.Instance          = USART2;
    huart2.Init.BaudRate     = 115200;
    huart2.Init.WordLength   = UART_WORDLENGTH_8B;
    huart2.Init.StopBits     = UART_STOPBITS_1;
    huart2.Init.Parity       = UART_PARITY_NONE;
    huart2.Init.Mode         = UART_MODE_TX_RX;
    huart2.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
    huart2.Init.OverSampling = UART_OVERSAMPLING_16;
    HAL_UART_Init(&huart2);
}

static void encoder_init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_TIM4_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin       = GPIO_PIN_6 | GPIO_PIN_7;
    gpio.Mode      = GPIO_MODE_AF_PP;
    gpio.Pull      = GPIO_PULLUP;
    gpio.Speed     = GPIO_SPEED_FREQ_LOW;
    gpio.Alternate = GPIO_AF2_TIM4;
    HAL_GPIO_Init(GPIOB, &gpio);

    // TIM4 counts encoder pulses by itself (encoder mode)
    htim4.Instance               = TIM4;
    htim4.Init.Prescaler         = 0;
    htim4.Init.CounterMode       = TIM_COUNTERMODE_UP;
    htim4.Init.Period            = 0xFFFF;
    htim4.Init.ClockDivision     = TIM_CLOCKDIVISION_DIV4;
    htim4.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;

    TIM_Encoder_InitTypeDef enc = {0};
    enc.EncoderMode  = TIM_ENCODERMODE_TI12;
    enc.IC1Polarity  = TIM_ICPOLARITY_RISING;
    enc.IC1Selection = TIM_ICSELECTION_DIRECTTI;
    enc.IC1Prescaler = TIM_ICPSC_DIV1;
    enc.IC1Filter    = 15;  // max filter against contact bounce
    enc.IC2Polarity  = TIM_ICPOLARITY_RISING;
    enc.IC2Selection = TIM_ICSELECTION_DIRECTTI;
    enc.IC2Prescaler = TIM_ICPSC_DIV1;
    enc.IC2Filter    = 15;
    HAL_TIM_Encoder_Init(&htim4, &enc);
    HAL_TIM_Encoder_Start(&htim4, TIM_CHANNEL_ALL);
}

static void button_init(void)
{
    __HAL_RCC_GPIOB_CLK_ENABLE();

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin  = BUTTON_PIN;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(BUTTON_PORT, &gpio);
}


// ---------- Input ----------

// Returns how many clicks the encoder was turned since last call (+ right, - left)
static int encoder_get_steps(void)
{
    static int16_t last = 0;

    int16_t now = (int16_t)__HAL_TIM_GET_COUNTER(&htim4);
    int16_t diff = now - last;
    int steps = diff / ENCODER_COUNTS_PER_STEP;

    last += steps * ENCODER_COUNTS_PER_STEP;
    return steps;
}

// Returns true once per button press
static bool button_pressed(void)
{
    if (HAL_GPIO_ReadPin(BUTTON_PORT, BUTTON_PIN) == GPIO_PIN_SET) return false;

    HAL_Delay(DEBOUNCE_MS);
    if (HAL_GPIO_ReadPin(BUTTON_PORT, BUTTON_PIN) == GPIO_PIN_SET) return false;

    // wait until the button is released
    while (HAL_GPIO_ReadPin(BUTTON_PORT, BUTTON_PIN) == GPIO_PIN_RESET) {}
    HAL_Delay(DEBOUNCE_MS);

    return true;
}


// ---------- Console output ----------

static void print(const char *text)
{
    HAL_UART_Transmit(&huart2, (uint8_t *)text, strlen(text), HAL_MAX_DELAY);
}

// Replace the last shown text with a new one using '\b'
static void show(const char *text)
{
    for (int i = 0; i < shown_len; i++) print("\b");
    for (int i = 0; i < shown_len; i++) print(" ");
    for (int i = 0; i < shown_len; i++) print("\b");

    print(text);
    shown_len = strlen(text);
}

// Current text becomes fixed, next show() will not erase it
static void confirm(void)
{
    shown_len = 0;
}

static void show_number(int value)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", value);
    show(buf);
}

static void print_result(int a, int operation, int b)
{
    char buf[32];
    long result = 0;

    switch (operation)
    {
        case 0: result = (long)a + b; break;
        case 1: result = (long)a - b; break;
        case 2: result = (long)a * b; break;
        case 3:
            if (b == 0)
            {
                print(" = error (division by zero)\r\n");
                return;
            }
            // two digits after the point, without float
            result = (long)a * 100 / b;
            const char *sign = (result < 0) ? "-" : "";
            if (result < 0) result = -result;
            snprintf(buf, sizeof(buf), " = %s%ld.%02ld\r\n", sign, result / 100, result % 100);
            print(buf);
            return;
    }

    snprintf(buf, sizeof(buf), " = %ld\r\n", result);
    print(buf);
}


// ---------- Main ----------

int main(void)
{
    HAL_Init();     // runs on internal 16 MHz clock, enough for this task
    uart_init();
    encoder_init();
    button_init();

    print("\r\nCalculator. Turn the encoder to set a value, press the button to confirm.\r\n");

    int state = STATE_FIRST;
    int a = 0;
    int b = 0;
    int operation = 0;

    show_number(a);

    while (1)
    {
        int steps = encoder_get_steps();
        if (steps != 0)
        {
            switch (state)
            {
                case STATE_FIRST:
                    a += steps;
                    show_number(a);
                    break;

                case STATE_OPERATION:
                    operation = ((operation + steps) % OPERATION_COUNT + OPERATION_COUNT) % OPERATION_COUNT;
                    show(OPERATION_TEXT[operation]);
                    break;

                case STATE_SECOND:
                    b += steps;
                    show_number(b);
                    break;
            }
        }

        if (button_pressed())
        {
            confirm();

            switch (state)
            {
                case STATE_FIRST:
                    state = STATE_OPERATION;
                    show(OPERATION_TEXT[operation]);
                    break;

                case STATE_OPERATION:
                    state = STATE_SECOND;
                    show_number(b);
                    break;

                case STATE_SECOND:
                    print_result(a, operation, b);

                    // start again
                    state = STATE_FIRST;
                    a = 0;
                    b = 0;
                    operation = 0;
                    show_number(a);
                    break;
            }
        }

        HAL_Delay(1);
    }
}
