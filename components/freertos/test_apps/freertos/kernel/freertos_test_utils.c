/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include "sdkconfig.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "freertos_test_utils.h"

static bool prvTestTaskIsRunning(TaskHandle_t xTask)
{
    for (BaseType_t xCoreID = 0; xCoreID < CONFIG_FREERTOS_NUMBER_OF_CORES; xCoreID++) {
        if (xTaskGetCurrentTaskHandleForCore(xCoreID) == xTask) {
            return true;
        }
    }
    return false;
}

BaseType_t xTestDeleteSuspendedTask(TaskHandle_t xTask, TickType_t xTicksToWait)
{
    const TickType_t xStartTick = xTaskGetTickCount();

    vTaskSuspend(xTask);
    // A suspended task that runs on the other core stops only when that core switches it out
    while (eTaskGetState(xTask) != eSuspended || prvTestTaskIsRunning(xTask)) {
        if (xTaskGetTickCount() - xStartTick >= xTicksToWait) {
            return pdFAIL;
        }
        vTaskDelay(1);
    }
    vTaskDelete(xTask);
    return pdPASS;
}

#if ( CONFIG_FREERTOS_NUMBER_OF_CORES > 1 )

typedef struct {
    const TestFunction_t pxTestCode;
    void * const pvTestCodeArg;
    const SemaphoreHandle_t xTaskDoneSem;
} TestArgs_t;

static void test_func_task(void * pvParameters)
{
    TestArgs_t * pxTestArgs = (TestArgs_t *) pvParameters;
    /* Call the test function */
    pxTestArgs->pxTestCode(pxTestArgs->pvTestCodeArg);
    /* Indicate completion to the creation task and wait to be deleted. */
    xSemaphoreGive(pxTestArgs->xTaskDoneSem);
    vTaskSuspend(NULL);
}

void vTestOnAllCores(TestFunction_t pxTestCode, void * pvTestCodeArg, uint32_t ulStackDepth, UBaseType_t uxPriority)
{
    SemaphoreHandle_t xTaskDoneSem = xSemaphoreCreateCounting(CONFIG_FREERTOS_NUMBER_OF_CORES, 0);
    TaskHandle_t xTaskHandles[ CONFIG_FREERTOS_NUMBER_OF_CORES ];
    TestArgs_t xTestArgs = {
        .pxTestCode = pxTestCode,
        .pvTestCodeArg = pvTestCodeArg,
        .xTaskDoneSem = xTaskDoneSem,
    };

    /* Create a separate task on each core to run the test function */
    for (BaseType_t xCoreID = 0; xCoreID < CONFIG_FREERTOS_NUMBER_OF_CORES; xCoreID++) {
#if ( CONFIG_FREERTOS_SMP == 1 )
        xTaskCreateAffinitySet(test_func_task,
                               "task",
                               ulStackDepth,
                               (void *) &xTestArgs,
                               uxPriority,
                               (UBaseType_t)(1 << xCoreID),
                               &(xTaskHandles[ xCoreID ]));
#else
        xTaskCreatePinnedToCore(test_func_task,
                                "task",
                                ulStackDepth,
                                (void *) &xTestArgs,
                                uxPriority,
                                &(xTaskHandles[ xCoreID ]),
                                xCoreID);
#endif
    }

    /* Wait for each tasks to complete test */
    for (BaseType_t xCoreID = 0; xCoreID < CONFIG_FREERTOS_NUMBER_OF_CORES; xCoreID++) {
        xSemaphoreTake(xTaskDoneSem, portMAX_DELAY);
    }

    /* Cleanup */
    for (BaseType_t xCoreID = 0; xCoreID < CONFIG_FREERTOS_NUMBER_OF_CORES; xCoreID++) {
        vTaskDelete(xTaskHandles[ xCoreID ]);
    }
    vSemaphoreDelete(xTaskDoneSem);
    vTaskDelay(10); // Short delay to allow task memory to be freed
}

#endif /* ( CONFIG_FREERTOS_NUMBER_OF_CORES > 1 ) */
