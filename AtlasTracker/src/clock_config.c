/**
 * clock_config.c — SystemClock_Config override for AtlasTracker
 *
 * Uses the 24 MHz HSE directly as SYSCLK (no PLL).
 *
 * IMPORTANT — voltage scaling:
 *   The USB FS peripheral/transceiver is only specified to operate in
 *   voltage Range 1 (SCALE1, 1.2 V). It is NOT guaranteed to meet the FS
 *   driver electrical/timing characteristics in Range 2 (SCALE2, 1.0 V).
 *   Running USB in Range 2 lets enumeration begin (D+ pull-up asserts, host
 *   detects attach + reset) but corrupts the GET_DESCRIPTOR data stage,
 *   producing "device descriptor request failed" on the host.
 *   Since all builds require USB CDC, the core runs at SCALE1.
 *
 * Hardware requirements:
 *   - 24 MHz crystal/oscillator on OSC_IN (PF0) / OSC_OUT (PF1).
 *   - If using a single-ended CMOS clock source (oscillator module with
 *     output on OSC_IN only), change RCC_HSE_ON → RCC_HSE_BYPASS below.
 *
 * Clock tree at 24 MHz:
 *   HSE (24 MHz) → SYSCLK → HCLK → APB1, APB2 (all × 1)
 *   VCore = SCALE1 (1.2 V), Flash latency = 0 WS (RM0440 §3.3.3, Table 9:
 *   Range 1 supports 0 WS up to 34 MHz)
 *
 * USB CDC note:
 *   HSI48 clocks the USB peripheral (trimmed by CRS against USB SOF). It is
 *   kept enabled in all builds since all builds provide USB CDC.
 *
 * This function is called by hw_config_init() (SrcWrapper) before setup(),
 * and again by the STM32LowPower library after every deepSleep() wake to
 * restore clocks that were gated during stop mode.
 */

#include "stm32g4xx_hal.h"

__attribute__((weak)) void Error_Handler(void) { while (1); }

/* Forward-declared by low_power.c (STM32duino Low Power) as a WEAK symbol. */
extern void configIPClock(void);

/* Called by LowPower_stop() after WFI returns to restore clocks.
 * Must call HAL_ResumeTick() first so the HAL_Delay(10) that follows can tick. */
void SystemClock_ConfigFromStop(void)
{
    HAL_ResumeTick();
    configIPClock();
    SystemClock_Config();
}

void SystemClock_Config(void)
{
    RCC_OscInitTypeDef osc = {};
    RCC_ClkInitTypeDef clk = {};

    /*
     * SCALE1 = 1.2 V core voltage. Required for USB FS operation.
     * Supports SYSCLK up to 170 MHz; 24 MHz is well within range.
     */
    HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE1);

    /* Enable HSE and HSI48 (HSI48 clocks the USB peripheral via CRS). */
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE | RCC_OSCILLATORTYPE_HSI48;
    osc.HSEState       = RCC_HSE_ON;    /* passive crystal; use RCC_HSE_BYPASS for oscillator module */
    osc.HSI48State     = RCC_HSI48_ON;
    osc.PLL.PLLState   = RCC_PLL_NONE;  /* PLL not used — HSE drives SYSCLK directly */
    if (HAL_RCC_OscConfig(&osc) != HAL_OK) {
        Error_Handler();
    }

    /* SYSCLK = HSE = 24 MHz; all bus prescalers = 1. */
    clk.ClockType      = RCC_CLOCKTYPE_HCLK  | RCC_CLOCKTYPE_SYSCLK
                       | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource   = RCC_SYSCLKSOURCE_HSE;
    clk.AHBCLKDivider  = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV1;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;

    /* At SCALE1 (1.2 V) and 24 MHz: 0 wait states (RM0440 Table 9). */
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_0) != HAL_OK) {
        Error_Handler();
    }
}