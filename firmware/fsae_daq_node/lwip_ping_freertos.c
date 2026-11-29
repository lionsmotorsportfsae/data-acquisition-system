
/*
 * Copyright (c) 2016, Freescale Semiconductor, Inc.
 * Copyright 2016-2020, 2022-2025 NXP
 * All rights reserved.
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "app.h"

#include "fsl_clock.h"
#include "fsl_debug_console.h"
#include "fsl_gpio.h"
#include "fsl_lpspi.h"

#include "FreeRTOS.h"
#include "task.h"

#define LAN8651_TASK_STACK_SIZE 1024U
#define LAN8651_TASK_PRIORITY   (tskIDLE_PRIORITY + 2U)

/* Implemented in lan8651_port.c */
void LAN8651_Probe(void);

/* Initialize the LAN8651 SPI interface and control pins. */
static bool LAN8651_HW_Init(void)
{
    const gpio_pin_config_t resetConfig = {
        .pinDirection = kGPIO_DigitalOutput,
        .outputLogic = 1U
    };

    const gpio_pin_config_t irqConfig = {
        .pinDirection = kGPIO_DigitalInput,
        .outputLogic = 0U
    };

    GPIO_PortInit(GPIO1);
    GPIO_PortInit(GPIO5);

    GPIO_PinInit(GPIO1, 3U, &resetConfig);
    GPIO_PinInit(GPIO5, 7U, &irqConfig);

    /* Configure Flexcomm 6 clock. */
    CLOCK_SetClkDiv(kCLOCK_DivFlexcom6Clk, 1U);
    CLOCK_AttachClk(kFRO12M_to_FLEXCOMM6);

    uint32_t spiClock = CLOCK_GetLPFlexCommClkFreq(6U);

    if (spiClock == 0U)
    {
        PRINTF("ERROR: SPI6 clock unavailable\r\n");
        return false;
    }

    /* Configure LPSPI6 as a 1 MHz master. */
    lpspi_master_config_t config;
    LPSPI_MasterGetDefaultConfig(&config);

    config.baudRate = 1000000U;
    config.bitsPerFrame = 8U;
    config.cpol = kLPSPI_ClockPolarityActiveHigh;
    config.cpha = kLPSPI_ClockPhaseFirstEdge;
    config.whichPcs = kLPSPI_Pcs0;
    config.pcsActiveHighOrLow = kLPSPI_PcsActiveLow;

    LPSPI_MasterInit(LPSPI6, &config, spiClock);

    PRINTF("LAN8651 SPI initialized\r\n");

    return true;
}

/* FreeRTOS task for LAN8651 bring-up. */
static void LAN8651_Task(void *parameters)
{
    (void)parameters;

    if (LAN8651_HW_Init())
    {
        LAN8651_Probe();
    }

    vTaskDelete(NULL);
}

int main(void)
{
    BOARD_InitHardware();

    if (xTaskCreate(LAN8651_Task,
                    "lan8651",
                    LAN8651_TASK_STACK_SIZE,
                    NULL,
                    LAN8651_TASK_PRIORITY,
                    NULL) != pdPASS)
    {
        PRINTF("ERROR: Failed to create LAN8651 task\r\n");

        for (;;)
        {
        }
    }

    vTaskStartScheduler();

    /* The scheduler should not return. */
    for (;;)
    {
    }
}
