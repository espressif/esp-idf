/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#pragma once

/**
 * Initialize the application queue, semaphore, and CDC console.
 * Call this before starting class_driver_task() and before enabling
 * the BOOT button interrupt.
 */
void class_driver_init(void);

/**
 * Release the resources created by class_driver_init(). Call this after
 * class_driver_app_loop() returns and the BOOT button interrupt is removed.
 */
void class_driver_deinit(void);

/** Install every class driver, then run the shared client-event loop. */
void class_driver_task(void *arg);

/**
 * Open and close devices from messages posted by the class callbacks.
 * Returns after BOOT, once the class task has uninstalled the drivers
 * and stopped.
 */
void class_driver_app_loop(void);

/** Post APP_QUIT from the BOOT button ISR. */
void class_driver_quit_from_isr(void);
