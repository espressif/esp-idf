/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdint.h>

/* Exported to the main CPU as ulp_counter */
volatile uint32_t counter;

int main(void)
{
    counter++;
    /* The LP core halts when main returns, until the next LP timer wakeup */
    return 0;
}
