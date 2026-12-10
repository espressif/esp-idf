/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "soc/soc_caps.h"

/* Match the sample storage type to the default voltage-output resolution. */
#if SOC_DAC_RESOLUTION > 8
typedef uint16_t dac_test_sample_t;
#else
typedef uint8_t dac_test_sample_t;
#endif

/* Read back the analog output of DAC channel 0. */
void adc_init(void);
int adc_read(void);
void adc_deinit(void);

/**
 * @brief Measure a running waveform via ADC.
 * @param expected_freq_hz Expected frequency of the waveform in Hz. Must be in the range (0, 1000] Hz.
 * @return Frequency of the waveform in Hz, or 0 on failure.
 */
uint32_t adc_freq_measure(uint32_t expected_freq_hz);
