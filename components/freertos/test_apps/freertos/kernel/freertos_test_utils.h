/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sdkconfig.h"
#include <stdint.h>
#include "FreeRTOS.h"
#include "task.h"

/**
 * @brief Suspend a task, wait until no core runs it, then delete it
 *
 * Deleting a suspended task that no core runs frees the task at once.
 *
 * @param xTask Task to delete
 * @param xTicksToWait Maximum number of ticks to wait until no core runs the suspended task
 * @return
 *      - pdPASS if the task is suspended and no core runs the task within the timeout. The task is deleted.
 *      - pdFAIL if the timeout expires first. The task is not deleted.
 */
BaseType_t xTestDeleteSuspendedTask(TaskHandle_t xTask, TickType_t xTicksToWait);

#if ( CONFIG_FREERTOS_NUMBER_OF_CORES > 1 )

/**
 * @brief Prototype for test function.
 *
 * A test function can be passed to vTestOnAllCores() which will run the test function from a task on each core.
 */
typedef void (* TestFunction_t)(void *);

/**
 * @brief Run a test function on each core
 *
 * This function will internally create a task pinned to each core, where each task will call the provided test
 * function. This function will block until all cores finish executing the test function.
 *
 * @param pxTestCode Test function
 * @param pvTestCodeArg Argument provided to test function
 * @param ulStackDepth Stack depth of the created tasks
 * @param uxPriority Priority of the created tasks
 */
void vTestOnAllCores(TestFunction_t pxTestCode, void * pvTestCodeArg, uint32_t ulStackDepth, UBaseType_t uxPriority);

#endif /* ( CONFIG_FREERTOS_NUMBER_OF_CORES > 1 ) */
