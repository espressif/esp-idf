/*
 * SPDX-FileCopyrightText: 2024-2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * This file contains all esp_ringbuf unit tests which run on both
 * the chip target as well as on the Linux target.
 */

#include "sdkconfig.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/ringbuf.h"
#include "unity.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_task.h"

#include "test_functions.h"

//Definitions used in multiple test cases
#define TIMEOUT_TICKS               10
#define LARGE_ITEM_SIZE             (2 * SMALL_ITEM_SIZE)  //16 bytes

const uint8_t small_item[SMALL_ITEM_SIZE] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
static const uint8_t large_item[LARGE_ITEM_SIZE] = { 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
                                                     0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17
                                                   };
RingbufHandle_t buffer_handles[NO_OF_RB_TYPES];
SemaphoreHandle_t done_sem;

void send_item_and_check(RingbufHandle_t handle, const uint8_t *item,  size_t item_size, TickType_t ticks_to_wait, bool in_isr)
{
    BaseType_t ret;
    if (in_isr) {
        ret = xRingbufferSendFromISR(handle, (void *)item, item_size, NULL);
    } else {
        ret = xRingbufferSend(handle, (void *)item, item_size, ticks_to_wait);
    }
    TEST_ASSERT_MESSAGE(ret == pdTRUE, "Failed to send item");
}

static void send_item_and_check_failure(RingbufHandle_t handle, const uint8_t *item,  size_t item_size, TickType_t ticks_to_wait, bool in_isr)
{
    BaseType_t ret;
    if (in_isr) {
        ret = xRingbufferSendFromISR(handle, (void *)item, item_size, NULL);
    } else {
        ret = xRingbufferSend(handle, (void *)item, item_size, ticks_to_wait);
    }
    TEST_ASSERT_MESSAGE(ret == pdFALSE, "Sent an item to a full buffer");
}

void receive_check_and_return_item_no_split(RingbufHandle_t handle, const uint8_t *expected_data, size_t expected_size, TickType_t ticks_to_wait, bool in_isr)
{
    //Receive item from no-split buffer
    size_t item_size;
    uint8_t *item;
    if (in_isr) {
        item = (uint8_t *)xRingbufferReceiveFromISR(handle, &item_size);
    } else {
        item = (uint8_t *)xRingbufferReceive(handle, &item_size, ticks_to_wait);
    }
    TEST_ASSERT_MESSAGE(item != NULL, "Failed to receive item");
    TEST_ASSERT_MESSAGE(item_size == expected_size, "Item size is incorrect");
    //Check data of received item
    for (int i = 0; i < item_size; i++) {
        TEST_ASSERT_MESSAGE(item[i] == expected_data[i], "Item data is invalid");
    }
    //Return item
    if (in_isr) {
        vRingbufferReturnItemFromISR(handle, (void *)item, NULL);
    } else {
        vRingbufferReturnItem(handle, (void *)item);
    }

}

void receive_check_and_return_item_allow_split(RingbufHandle_t handle, const uint8_t *expected_data, size_t expected_size, TickType_t ticks_to_wait, bool in_isr)
{
    //Receive item
    size_t item_size1, item_size2;
    uint8_t *item1, *item2;
    BaseType_t ret;
    if (in_isr) {
        ret = xRingbufferReceiveSplitFromISR(handle, (void **)&item1, (void **)&item2, &item_size1, &item_size2);
    } else {
        ret = xRingbufferReceiveSplit(handle, (void **)&item1, (void **)&item2, &item_size1, &item_size2, ticks_to_wait);
    }
    TEST_ASSERT_MESSAGE(ret == pdTRUE, "Failed to receive item");
    TEST_ASSERT_MESSAGE(item1 != NULL, "Failed to receive item");

    //Check data of received item(s) and return them
    if (item2 == NULL) {
        TEST_ASSERT_MESSAGE(item_size1 == expected_size, "Item size is incorrect");
        for (int i = 0; i < item_size1; i++) {
            TEST_ASSERT_MESSAGE(item1[i] == expected_data[i], "Item data is invalid");
        }
        //Return item
        if (in_isr) {
            vRingbufferReturnItemFromISR(handle, (void *)item1, NULL);
        } else {
            vRingbufferReturnItem(handle, (void *)item1);
        }
    } else {
        //Item was split
        TEST_ASSERT_MESSAGE(item_size1 + item_size2 == expected_size, "Total item size is incorrect");
        for (int i = 0; i < item_size1; i++) {
            TEST_ASSERT_MESSAGE(item1[i] == expected_data[i], "Head item data is invalid");
        }
        for (int i = 0; i < item_size2; i++) {
            TEST_ASSERT_MESSAGE(item2[i] == expected_data[item_size1 + i], "Head item data is invalid");
        }
        //Return Items
        if (in_isr) {
            vRingbufferReturnItemFromISR(handle, (void *)item1, NULL);
            vRingbufferReturnItemFromISR(handle, (void *)item2, NULL);
        } else {
            vRingbufferReturnItem(handle, (void *)item1);
            vRingbufferReturnItem(handle, (void *)item2);
        }
    }
}

void receive_check_and_return_item_byte_buffer(RingbufHandle_t handle, const uint8_t *expected_data, size_t expected_size, TickType_t ticks_to_wait, bool in_isr)
{
    //Receive item
    size_t item_size;
    uint8_t *item;
    if (in_isr) {
        item = (uint8_t *)xRingbufferReceiveUpToFromISR(handle, &item_size, expected_size);
    } else {
        item = (uint8_t *)xRingbufferReceiveUpTo(handle, &item_size, ticks_to_wait, expected_size);   //Limit amount of bytes returned to the size of one item
    }
    TEST_ASSERT_MESSAGE(item != NULL, "Failed to receive item");

    //Check data of received item
    for (int i = 0; i < item_size; i++) {
        TEST_ASSERT_MESSAGE(item[i] == expected_data[i], "Item data is invalid");
    }
    //Return item
    if (in_isr) {
        vRingbufferReturnItemFromISR(handle, (void *)item, NULL);
    } else {
        vRingbufferReturnItem(handle, (void *)item);
    }

    //Check if item wrapped around
    if (item_size < expected_size) {
        //Item is wrapped, receive second portion
        size_t item_size2;
        uint8_t *item2;
        if (in_isr) {
            item2 = (uint8_t *)xRingbufferReceiveUpToFromISR(handle, &item_size2, expected_size - item_size);
        } else {
            item2 = (uint8_t *)xRingbufferReceiveUpTo(handle, &item_size2, ticks_to_wait, expected_size - item_size);
        }
        //= (uint8_t *)xRingbufferReceiveUpTo(handle, &item_size2, ticks_to_wait, expected_size - item_size);
        TEST_ASSERT_MESSAGE(item2 != NULL, "Failed to receive item");
        TEST_ASSERT_MESSAGE(item_size + item_size2 == expected_size, "Total item size is incorrect");
        for (int i = 0; i < item_size2; i++) {
            TEST_ASSERT_MESSAGE(item2[i] == expected_data[item_size + i], "Item data is invalid");
        }
        if (in_isr) {
            vRingbufferReturnItemFromISR(handle, (void *)item2, NULL);
        } else {
            vRingbufferReturnItem(handle, (void *)item2);
        }
    } else {
        TEST_ASSERT_MESSAGE(item_size == expected_size, "Item size is incorrect");
    }
}

static void check_too_small_ringbuffer_send_rejected(RingbufferType_t buffer_type)
{
    const size_t too_small_size = ITEM_HDR_SIZE;

    TEST_ASSERT_TRUE(heap_caps_check_integrity_all(true));

    RingbufHandle_t handle = xRingbufferCreate(too_small_size, buffer_type);
    BaseType_t ret = pdFALSE;
    if (handle != NULL) {
        if (buffer_type == RINGBUF_TYPE_NOSPLIT) {
            void *item = NULL;
            ret = xRingbufferSendAcquire(handle, &item, SMALL_ITEM_SIZE, 0);
            if (ret == pdTRUE) {
                memcpy(item, small_item, SMALL_ITEM_SIZE);
            }
        } else {
            ret = xRingbufferSend(handle, small_item, SMALL_ITEM_SIZE, 0);
        }
    }

    TEST_ASSERT_TRUE(heap_caps_check_integrity_all(true));
    TEST_ASSERT_EQUAL(pdFALSE, ret);

    if (handle != NULL && ret == pdFALSE) {
        vRingbufferDelete(handle);
    }
}

static void check_too_small_static_ringbuffer_rejected(RingbufferType_t buffer_type)
{
    static StaticRingbuffer_t ringbuffer_struct;
    //Aligned so the no-split/allow-split alignment assert is satisfied and only the size guard rejects
    static uint8_t ringbuffer_storage[ITEM_HDR_SIZE] __attribute__((aligned(sizeof(size_t))));

    TEST_ASSERT_TRUE(heap_caps_check_integrity_all(true));

    RingbufHandle_t handle = xRingbufferCreateStatic(sizeof(ringbuffer_storage), buffer_type,
                                                     ringbuffer_storage, &ringbuffer_struct);

    TEST_ASSERT_TRUE(heap_caps_check_integrity_all(true));
    TEST_ASSERT_NULL(handle);
}

static void check_too_small_ringbuffer_with_caps_rejected(RingbufferType_t buffer_type)
{
    const size_t too_small_size = ITEM_HDR_SIZE;

    TEST_ASSERT_TRUE(heap_caps_check_integrity_all(true));

    //The size guard rejects before any allocation, so the specific caps are irrelevant here
    RingbufHandle_t handle = xRingbufferCreateWithCaps(too_small_size, buffer_type, MALLOC_CAP_8BIT);

    TEST_ASSERT_TRUE(heap_caps_check_integrity_all(true));
    TEST_ASSERT_NULL(handle);
}

TEST_CASE("Ringbuffer prevents heap corruption when size can underflow max item size", "[esp_ringbuf]")
{
    check_too_small_ringbuffer_send_rejected(RINGBUF_TYPE_NOSPLIT);
    check_too_small_ringbuffer_send_rejected(RINGBUF_TYPE_ALLOWSPLIT);

    check_too_small_static_ringbuffer_rejected(RINGBUF_TYPE_NOSPLIT);
    check_too_small_static_ringbuffer_rejected(RINGBUF_TYPE_ALLOWSPLIT);

    check_too_small_ringbuffer_with_caps_rejected(RINGBUF_TYPE_NOSPLIT);
    check_too_small_ringbuffer_with_caps_rejected(RINGBUF_TYPE_ALLOWSPLIT);

    RingbufHandle_t byte_buffer = xRingbufferCreate(ITEM_HDR_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_NOT_NULL(byte_buffer);
    vRingbufferDelete(byte_buffer);
}

TEST_CASE("Ringbuffer fixed-size no-split creation rejects size overflow", "[esp_ringbuf][linux]")
{
    const size_t overflowing_item_count = (SIZE_MAX / SMALL_ITEM_SIZE) + 2;

    TEST_ASSERT_NULL(xRingbufferCreateNoSplit(SMALL_ITEM_SIZE, overflowing_item_count));
}

/* ----------------- Basic ring buffer behavior tests cases --------------------
 * The following set of test cases will test basic send, receive, wrap around and buffer full
 * behavior of each type of ring buffer.
 * Test Case 1:
 *     1) Send multiple items (nearly fill the buffer)
 *     2) Receive and check the sent items (also prepares the buffer for a wrap around)
 *     3) Send a final item that causes a wrap around
 *     4) Receive and check the wrapped item
 *
 * Test Case 2:
 *     1) Send multiple items (completely fill the buffer)
 *     2) Send another item and verify that send failure occurs
 *     3) Receive one item and verify that space is freed up in the buffer
 *     4) Receive and check the remaining sent items
 *
 * Test Case 3:
 *     1) Send multiple items (nearly fill the buffer)
 *     2) Send another small sized item to fill the buffer without causing a wrap around (not needed in case of byte buffer)
 *     2) Send another item and verify that send failure occurs
 *     4) Receive and check the sent items
 */

TEST_CASE("TC#1: No-Split", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE/2 - ITEM_HDR_SIZE.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == ((BUFFER_SIZE >> 1) - ITEM_HDR_SIZE), "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == ((BUFFER_SIZE >> 1) - ITEM_HDR_SIZE), "Incorrect max item size received");

    //Calculate number of items to send. Aim to almost fill buffer to setup for wrap around
    int no_of_items = (BUFFER_SIZE - (ITEM_HDR_SIZE + SMALL_ITEM_SIZE)) / (ITEM_HDR_SIZE + SMALL_ITEM_SIZE);

    //Test sending items
    for (int i = 0; i < no_of_items; i++) {
        send_item_and_check(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_items, "Incorrect items waiting");

    //Test receiving items
    for (int i = 0; i < no_of_items; i++) {
        receive_check_and_return_item_no_split(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    //Write pointer should be near the end, test wrap around
    UBaseType_t write_pos_before, write_pos_after;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, &write_pos_before, NULL, NULL);
    //Send large item that causes wrap around
    send_item_and_check(buffer_handle, large_item, LARGE_ITEM_SIZE, TIMEOUT_TICKS, false);
    //Receive wrapped item
    receive_check_and_return_item_no_split(buffer_handle, large_item, LARGE_ITEM_SIZE, TIMEOUT_TICKS, false);
    vRingbufferGetInfo(buffer_handle, NULL, NULL, &write_pos_after, NULL, NULL);
    TEST_ASSERT_MESSAGE(write_pos_after < write_pos_before, "Failed to wrap around");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("TC#2: No-Split", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE/2 - ITEM_HDR_SIZE.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == ((BUFFER_SIZE >> 1) - ITEM_HDR_SIZE), "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == ((BUFFER_SIZE >> 1) - ITEM_HDR_SIZE), "Incorrect max item size received");

    //Calculate number of items to send. Aim to fill the buffer
    int no_of_items = (BUFFER_SIZE) / (ITEM_HDR_SIZE + SMALL_ITEM_SIZE);

    //Test sending items
    for (int i = 0; i < no_of_items; i++) {
        send_item_and_check(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_items, "Incorrect items waiting");

    //At this point, the buffer should be full.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == 0, "Buffer full not achieved");

    //Send an item. The item should not be sent to a full buffer.
    send_item_and_check_failure(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //Receive one item
    receive_check_and_return_item_no_split(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //At this point, the buffer should not be full any more
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) > 0, "Buffer should have free space");

    //Test receiving remaining items
    for (int i = 0; i < no_of_items - 1; i++) {
        receive_check_and_return_item_no_split(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("TC#3: No-Split", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE/2 - ITEM_HDR_SIZE.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == ((BUFFER_SIZE >> 1) - ITEM_HDR_SIZE), "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == ((BUFFER_SIZE >> 1) - ITEM_HDR_SIZE), "Incorrect max item size received");

    //Calculate number of medium items to send. Aim to almost fill the buffer
    int no_of_medium_items = (BUFFER_SIZE - (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE))) / (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE));

    //Test sending items
    for (int i = 0; i < no_of_medium_items; i++) {
        send_item_and_check(buffer_handle, large_item, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of medium items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_medium_items, "Incorrect items waiting");

    //Send one small sized item. This will ensure that the item fits at the end of the buffer without causing the write pointer to wrap around.
    send_item_and_check(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //The buffer should not have any free space as the number of bytes remaining should be < ITEM_HDR_SIZE.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == 0, "Buffer full not achieved");

    //Send an item. The item should not be sent to a full buffer.
    send_item_and_check_failure(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //Test receiving medium items
    for (int i = 0; i < no_of_medium_items; i++) {
        receive_check_and_return_item_no_split(buffer_handle, large_item, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Test receiving small item
    receive_check_and_return_item_no_split(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("TC#1: Allow-Split", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_ALLOWSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE - (ITEM_HDR_SIZE * 2).
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == (BUFFER_SIZE - (ITEM_HDR_SIZE * 2)), "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == (BUFFER_SIZE - (ITEM_HDR_SIZE * 2)), "Incorrect max item size received");

    //Calculate number of items to send. Aim to almost fill buffer to setup for wrap around
    int no_of_items = (BUFFER_SIZE - (ITEM_HDR_SIZE + SMALL_ITEM_SIZE)) / (ITEM_HDR_SIZE + SMALL_ITEM_SIZE);

    //Test sending items
    for (int i = 0; i < no_of_items; i++) {
        send_item_and_check(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_items, "Incorrect items waiting");

    //Test receiving items
    for (int i = 0; i < no_of_items; i++) {
        receive_check_and_return_item_allow_split(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    //Write pointer should be near the end, test wrap around
    UBaseType_t write_pos_before, write_pos_after;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, &write_pos_before, NULL, NULL);
    //Send large item that causes wrap around
    send_item_and_check(buffer_handle, large_item, LARGE_ITEM_SIZE, TIMEOUT_TICKS, false);
    //Receive wrapped item
    receive_check_and_return_item_allow_split(buffer_handle, large_item, LARGE_ITEM_SIZE, TIMEOUT_TICKS, false);
    vRingbufferGetInfo(buffer_handle, NULL, NULL, &write_pos_after, NULL, NULL);
    TEST_ASSERT_MESSAGE(write_pos_after < write_pos_before, "Failed to wrap around");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("TC#2: Allow-Split", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_ALLOWSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE - (ITEM_HDR_SIZE * 2).
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == (BUFFER_SIZE - (ITEM_HDR_SIZE * 2)), "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == (BUFFER_SIZE - (ITEM_HDR_SIZE * 2)), "Incorrect max item size received");

    //Calculate number of items to send. Aim to fill the buffer
    int no_of_items = (BUFFER_SIZE) / (ITEM_HDR_SIZE + SMALL_ITEM_SIZE);

    //Test sending items
    for (int i = 0; i < no_of_items; i++) {
        send_item_and_check(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_items, "Incorrect items waiting");

    //At this point, the buffer should be full.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == 0, "Buffer full not achieved");

    //Send an item. The item should not be sent to a full buffer.
    send_item_and_check_failure(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //Receive one item
    receive_check_and_return_item_allow_split(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //At this point, the buffer should not be full any more
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) > 0, "Buffer should have free space");

    //Test receiving remaining items
    for (int i = 0; i < no_of_items - 1; i++) {
        receive_check_and_return_item_allow_split(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("TC#3: Allow-Split", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_ALLOWSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE - (ITEM_HDR_SIZE * 2).
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == (BUFFER_SIZE - (ITEM_HDR_SIZE * 2)), "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == (BUFFER_SIZE - (ITEM_HDR_SIZE * 2)), "Incorrect max item size received");

    //Calculate number of medium items to send. Aim to almost fill the buffer
    int no_of_medium_items = (BUFFER_SIZE - (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE))) / (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE));

    //Test sending items
    for (int i = 0; i < no_of_medium_items; i++) {
        send_item_and_check(buffer_handle, large_item, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of medium items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_medium_items, "Incorrect items waiting");

    //Send one small sized item. This will ensure that the item fits at the end of the buffer without causing the write pointer to wrap around.
    send_item_and_check(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //The buffer should not have any free space as the number of bytes remaining should be < ITEM_HDR_SIZE.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == 0, "Buffer full not achieved");

    //Send an item. The item should not be sent to a full buffer.
    send_item_and_check_failure(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //Test receiving medium items
    for (int i = 0; i < no_of_medium_items; i++) {
        receive_check_and_return_item_allow_split(buffer_handle, large_item, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Test receiving small item
    receive_check_and_return_item_allow_split(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("TC#1: Byte buffer", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == BUFFER_SIZE, "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == BUFFER_SIZE, "Incorrect max item size received");

    //Calculate number of items to send. Aim to almost fill buffer to setup for wrap around
    int no_of_items = (BUFFER_SIZE - SMALL_ITEM_SIZE) / SMALL_ITEM_SIZE;

    //Test sending items
    for (int i = 0; i < no_of_items; i++) {
        send_item_and_check(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_items * SMALL_ITEM_SIZE, "Incorrect number of bytes waiting");

    //Test receiving items
    for (int i = 0; i < no_of_items; i++) {
        receive_check_and_return_item_byte_buffer(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect number of bytes waiting");

    //Write pointer should be near the end, test wrap around
    UBaseType_t write_pos_before, write_pos_after;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, &write_pos_before, NULL, NULL);
    //Send large item that causes wrap around
    send_item_and_check(buffer_handle, large_item, LARGE_ITEM_SIZE, TIMEOUT_TICKS, false);
    //Receive wrapped item
    receive_check_and_return_item_byte_buffer(buffer_handle, large_item, LARGE_ITEM_SIZE, TIMEOUT_TICKS, false);
    vRingbufferGetInfo(buffer_handle, NULL, NULL, &write_pos_after, NULL, NULL);
    TEST_ASSERT_MESSAGE(write_pos_after < write_pos_before, "Failed to wrap around");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("TC#2: Byte buffer", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == BUFFER_SIZE, "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == BUFFER_SIZE, "Incorrect max item size received");

    //Calculate number of items to send. Aim to fill the buffer
    int no_of_items = BUFFER_SIZE / SMALL_ITEM_SIZE;

    //Test sending items
    for (int i = 0; i < no_of_items; i++) {
        send_item_and_check(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_items * SMALL_ITEM_SIZE, "Incorrect number of bytes waiting");

    //At this point, the buffer should be full.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == 0, "Buffer full not achieved");

    //Send an item. The item should not be sent to a full buffer.
    send_item_and_check_failure(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //Receive one item
    receive_check_and_return_item_byte_buffer(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);

    //At this point, the buffer should not be full any more
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) > 0, "Buffer should have free space");

    //Test receiving remaining items
    for (int i = 0; i < no_of_items - 1; i++) {
        receive_check_and_return_item_byte_buffer(buffer_handle, small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("TC#3: Byte buffer", "[esp_ringbuf][linux]")
{
    //Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    //Check buffer free size and max item size upon buffer creation. Should be BUFFER_SIZE.
    TEST_ASSERT_MESSAGE(xRingbufferGetCurFreeSize(buffer_handle) == BUFFER_SIZE, "Incorrect buffer free size received");
    TEST_ASSERT_MESSAGE(xRingbufferGetMaxItemSize(buffer_handle) == BUFFER_SIZE, "Incorrect max item size received");

    //Calculate number of medium items to send. Aim to almost fill the buffer
    int no_of_medium_items = BUFFER_SIZE / MEDIUM_ITEM_SIZE;

    //Test sending items
    for (int i = 0; i < no_of_medium_items; i++) {
        send_item_and_check(buffer_handle, large_item, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify items waiting matches with the number of medium items sent
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == no_of_medium_items * MEDIUM_ITEM_SIZE, "Incorrect number of bytes waiting");

    //The buffer should not have any free space for another item.
    TEST_ASSERT_LESS_THAN_MESSAGE(MEDIUM_ITEM_SIZE, xRingbufferGetCurFreeSize(buffer_handle), "Buffer full not achieved");

    //Send an item. The item should not be sent to a full buffer.
    send_item_and_check_failure(buffer_handle, small_item, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS, false);

    //Test receiving medium items
    for (int i = 0; i < no_of_medium_items; i++) {
        receive_check_and_return_item_byte_buffer(buffer_handle, large_item, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS, false);
    }

    //Verify that no items are waiting
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    //Cleanup
    vRingbufferDelete(buffer_handle);
}

/* ----------------------- Ring buffer queue sets test ------------------------
 * The following test case will test receiving from ring buffers that have been
 * added to a queue set. The test case will do the following...
 * 1) Ring buffer of each type is created and added to the queue set
 * 2) A receiving task is created to select from the queue set and read from the appropriate ring buffer
 */

static void queue_set_receiving_task(void *queue_set_handle)
{
    QueueSetHandle_t queue_set = (QueueSetHandle_t)queue_set_handle;

    //Receive multiple items via queue set
    BaseType_t done = pdFALSE;
    int no_of_items = BUFFER_SIZE / SMALL_ITEM_SIZE;
    int items_rec_count[NO_OF_RB_TYPES] = {0};
    while (done != pdTRUE) {
        QueueSetMemberHandle_t member = xQueueSelectFromSet(queue_set, TIMEOUT_TICKS);
        //Read from selected ring buffer
        if (xRingbufferCanRead(buffer_handles[0], member) == pdTRUE) {
            //No-split buffer
            receive_check_and_return_item_no_split(buffer_handles[0], small_item, SMALL_ITEM_SIZE, 0, false);
            items_rec_count[0] ++;
        } else if (xRingbufferCanRead(buffer_handles[1], member) == pdTRUE) {
            //Allow-split buffer
            receive_check_and_return_item_allow_split(buffer_handles[1], small_item, SMALL_ITEM_SIZE, 0, false);
            items_rec_count[1] ++;
        } else if (xRingbufferCanRead(buffer_handles[2], member) == pdTRUE) {
            //Byte buffer
            receive_check_and_return_item_byte_buffer(buffer_handles[2], small_item, SMALL_ITEM_SIZE, 0, false);
            items_rec_count[2] ++;
        } else {
            TEST_ASSERT_MESSAGE(false, "Error with queue set member");
        }

        //Check for completion
        if (items_rec_count[0] == no_of_items &&
                items_rec_count[1] == no_of_items &&
                items_rec_count[2] == no_of_items) {
            done = pdTRUE;
        }
    }

    xSemaphoreGive(done_sem);
    vTaskDelete(NULL);
}

TEST_CASE("Test ring buffer with queue sets", "[esp_ringbuf][linux]")
{
    QueueSetHandle_t queue_set = xQueueCreateSet(NO_OF_RB_TYPES);
    done_sem = xSemaphoreCreateBinary();

    //Create ring buffer of each type, then add them to a queue set
    for (int i = 0; i < NO_OF_RB_TYPES; i++) {
        buffer_handles[i] = xRingbufferCreate(BUFFER_SIZE, i);
        TEST_ASSERT_MESSAGE(buffer_handles[i] != NULL, "Failed to create ring buffer");
        TEST_ASSERT_MESSAGE(xRingbufferAddToQueueSetRead(buffer_handles[i], queue_set) == pdPASS, "Failed to add to read queue set");
    }
    //Create a task to send items to each ring buffer
    int no_of_items = BUFFER_SIZE / SMALL_ITEM_SIZE;
    xTaskCreatePinnedToCore(queue_set_receiving_task, "rec tsk", 2048, (void *)queue_set, 10, NULL, 0);

    //Send multiple items to each type of ring buffer
    for (int i = 0; i < no_of_items; i++) {
        for (int j = 0; j < NO_OF_RB_TYPES; j++) {
            send_item_and_check(buffer_handles[j], small_item, SMALL_ITEM_SIZE, TIMEOUT_TICKS, false);
        }
    }

    xSemaphoreTake(done_sem, portMAX_DELAY);
    vSemaphoreDelete(done_sem);
    //Remove and delete ring buffers from queue sets
    for (int i = 0; i < NO_OF_RB_TYPES; i++) {
        TEST_ASSERT_MESSAGE(xRingbufferRemoveFromQueueSetRead(buffer_handles[i], queue_set) == pdTRUE, "Failed to remove from read queue set");
        vRingbufferDelete(buffer_handles[i]);
    }
    vQueueDelete(queue_set);
    vTaskDelay(1);
}

/* ---------------------------- Test ring buffer SMP ---------------------------
 * The following test case tests each type of ring buffer in an SMP fashion. A
 * sending task and a receiving task is created. The sending task will split
 * a continuous piece of data into items of random length and send it to a ring
 * buffer. The receiving task will receive and check those items.
 * Every permutation of core pinning of the sending and receiving task will be
 * tested.
 */

#define SRAND_SEED                      3   //Arbitrarily chosen srand() seed
#define SMP_TEST_ITERATIONS             4

static const char continuous_data[] = {"A_very_long_string_that_will_be_split_into_"
                                       "items_of_random_lengths_and_sent_to_the_ring_"
                                       "buffer._The_maximum_random_length_will_also_"
                                       "be_increased_over_multiple_iterations_in_this"
                                       "_test"
                                      };
SemaphoreHandle_t tasks_done;
SemaphoreHandle_t tx_done;
SemaphoreHandle_t rx_done;

size_t continuous_test_string_len(void)
{
    return sizeof(continuous_data);
}

#if !CONFIG_FREERTOS_UNICORE

void send_to_buffer(RingbufHandle_t buffer, size_t max_item_size)
{
    for (int iter = 0; iter < SMP_TEST_ITERATIONS; iter++) {
        size_t bytes_sent = 0;      //Number of data bytes sent in this iteration
        size_t next_item_size;      //Size of next item to send

        while (bytes_sent < CONT_DATA_LEN) {
            //Get size of next item
            next_item_size = rand() % (max_item_size + 1);
            if (next_item_size + bytes_sent > CONT_DATA_LEN) {
                next_item_size = CONT_DATA_LEN - bytes_sent;
            }

            //Send item
            TEST_ASSERT_MESSAGE(xRingbufferSend(buffer, (void *) & (continuous_data[bytes_sent]), next_item_size, TIMEOUT_TICKS) == pdTRUE, "Failed to send an item");
            bytes_sent += next_item_size;
        }
        xSemaphoreGive(tx_done);
        xSemaphoreTake(rx_done, portMAX_DELAY);
    }
}

void read_from_buffer(RingbufHandle_t buffer, RingbufferType_t buf_type, size_t max_rec_size)
{
    for (int iter = 0; iter < SMP_TEST_ITERATIONS; iter++) {
        size_t bytes_rec = 0;      //Number of data bytes received in this iteration
        while (bytes_rec < CONT_DATA_LEN) {
            size_t item_size, item_size2;    //Possible for allow split buffers to receive two items
            char *item_data, *item_data2;

            //Select appropriate receive function for type of ring buffer
            if (buf_type ==  RINGBUF_TYPE_NOSPLIT) {
                item_data = (char *)xRingbufferReceive(buffer, &item_size, TIMEOUT_TICKS);
            } else if (buf_type == RINGBUF_TYPE_ALLOWSPLIT) {
                BaseType_t ret = xRingbufferReceiveSplit(buffer, (void **)&item_data, (void **)&item_data2, &item_size, &item_size2, TIMEOUT_TICKS);
                TEST_ASSERT_MESSAGE(ret == pdTRUE, "Failed to receive any item");
            } else {
                item_data = (char *)xRingbufferReceiveUpTo(buffer, &item_size, TIMEOUT_TICKS, max_rec_size);
            }

            //Check received item and return it
            TEST_ASSERT_MESSAGE(item_data != NULL, "Failed to receive an item");
            if (buf_type == RINGBUF_TYPE_BYTEBUF) {
                TEST_ASSERT_MESSAGE(item_size <= max_rec_size, "Received data exceeds max size");
            }
            for (int i = 0; i < item_size; i++) {
                //Check item_data is valid
                TEST_ASSERT_MESSAGE(item_data[i] == continuous_data[bytes_rec + i], "Received data is corrupted");
            }
            bytes_rec += item_size;
            vRingbufferReturnItem(buffer, item_data);
            if (buf_type == RINGBUF_TYPE_ALLOWSPLIT && item_data2 != NULL) {
                //Check item_data2 is valid
                for (int i = 0; i < item_size2; i++) {
                    TEST_ASSERT_MESSAGE(item_data2[i] == continuous_data[bytes_rec + i], "Received split data is corrupted");
                }
                bytes_rec += item_size2;
                vRingbufferReturnItem(buffer, item_data2);
            }
        }
        TEST_ASSERT_MESSAGE(bytes_rec == CONT_DATA_LEN, "Total length of received data is incorrect");
        xSemaphoreGive(rx_done);
        xSemaphoreTake(tx_done, portMAX_DELAY);
    }
}

void send_task(void *args)
{
    RingbufHandle_t buffer = ((task_args_t *)args)->buffer;
    size_t max_item_len = xRingbufferGetMaxItemSize(buffer);

    //Test sending short length items
    send_to_buffer(buffer, 1);
    //Test sending mid length items
    send_to_buffer(buffer, max_item_len / 2);
    //Test sending long length items
    send_to_buffer(buffer, max_item_len);
    vTaskDelete(NULL);
}

void rec_task(void *args)
{
    RingbufHandle_t buffer = ((task_args_t *)args)->buffer;
    size_t max_rec_len = xRingbufferGetMaxItemSize(buffer);

    //Test receiving short length items
    read_from_buffer(buffer, ((task_args_t *)args)->type, 1);
    //Test receiving mid length items
    read_from_buffer(buffer, ((task_args_t *)args)->type, max_rec_len / 2);
    //Test receiving long length items
    read_from_buffer(buffer, ((task_args_t *)args)->type, max_rec_len);

    xSemaphoreGive(tasks_done);
    vTaskDelete(NULL);
}

void setup(void)
{
    esp_rom_printf("Size of test data: %d\n", CONT_DATA_LEN);
    tx_done = xSemaphoreCreateBinary();                 //Semaphore to indicate send is done for a particular iteration
    rx_done = xSemaphoreCreateBinary();                 //Semaphore to indicate receive is done for a particular iteration
    tasks_done = xSemaphoreCreateBinary();              //Semaphore used to to indicate send and receive tasks completed running
    srand(SRAND_SEED);                                  //Seed RNG
}

void cleanup(void)
{
    //Cleanup
    vSemaphoreDelete(tx_done);
    vSemaphoreDelete(rx_done);
    vSemaphoreDelete(tasks_done);
}

TEST_CASE("Test ring buffer SMP", "[esp_ringbuf][linux]")
{
    setup();
    //Iterate through buffer types (No split, split, then byte buff)
    for (RingbufferType_t buf_type = 0; buf_type < RINGBUF_TYPE_MAX; buf_type++) {
        //Create buffer
        task_args_t task_args;
        task_args.buffer = xRingbufferCreate(CONT_DATA_TEST_BUFF_LEN, buf_type); //Create buffer of selected type
        task_args.type = buf_type;
        TEST_ASSERT_MESSAGE(task_args.buffer != NULL, "Failed to create ring buffer");

        for (int prior_mod = -1; prior_mod < 2; prior_mod++) {  //Test different relative priorities
            //Test every permutation of core affinity
            for (int send_core = 0; send_core < CONFIG_FREERTOS_NUMBER_OF_CORES; send_core++) {
                for (int rec_core = 0; rec_core < CONFIG_FREERTOS_NUMBER_OF_CORES; rec_core ++) {
                    esp_rom_printf("Type: %d, PM: %d, SC: %d, RC: %d\n", buf_type, prior_mod, send_core, rec_core);
                    xTaskCreatePinnedToCore(send_task, "send tsk", 2048, (void *)&task_args, 10 + prior_mod, NULL, send_core);
                    xTaskCreatePinnedToCore(rec_task, "rec tsk", 2048, (void *)&task_args, 10, NULL, rec_core);
                    xSemaphoreTake(tasks_done, portMAX_DELAY);
                    vTaskDelay(5);  //Allow idle to clean up
                }
            }
        }

        //Delete ring buffer
        vRingbufferDelete(task_args.buffer);
        vTaskDelay(10);
    }
    cleanup();
}

#if ( configSUPPORT_STATIC_ALLOCATION == 1 )
TEST_CASE("Test static ring buffer SMP", "[esp_ringbuf][linux]")
{
    setup();
    //Iterate through buffer types (No split, split, then byte buff)
    for (RingbufferType_t buf_type = 0; buf_type < RINGBUF_TYPE_MAX; buf_type++) {
        StaticRingbuffer_t *buffer_struct;
        uint8_t *buffer_storage;
        //Allocate memory and create semaphores
#if CONFIG_SPIRAM_USE_CAPS_ALLOC   //When SPIRAM can only be allocated using heap_caps_malloc()
        buffer_struct = (StaticRingbuffer_t *)heap_caps_malloc(sizeof(StaticRingbuffer_t), MALLOC_CAP_SPIRAM);
        buffer_storage = (uint8_t *)heap_caps_malloc(sizeof(uint8_t) * CONT_DATA_TEST_BUFF_LEN, MALLOC_CAP_SPIRAM);
#else   //Case where SPIRAM is disabled or when SPIRAM is allocatable through malloc()
        buffer_struct = (StaticRingbuffer_t *)malloc(sizeof(StaticRingbuffer_t));
        buffer_storage = (uint8_t *)malloc(sizeof(uint8_t) * CONT_DATA_TEST_BUFF_LEN);
#endif
        TEST_ASSERT(buffer_struct != NULL && buffer_storage != NULL);

        //Create buffer
        task_args_t task_args;
        task_args.buffer = xRingbufferCreateStatic(CONT_DATA_TEST_BUFF_LEN, buf_type, buffer_storage, buffer_struct); //Create buffer of selected type
        task_args.type = buf_type;
        TEST_ASSERT_MESSAGE(task_args.buffer != NULL, "Failed to create ring buffer");

        for (int prior_mod = -1; prior_mod < 2; prior_mod++) {  //Test different relative priorities
            //Test every permutation of core affinity
            for (int send_core = 0; send_core < CONFIG_FREERTOS_NUMBER_OF_CORES; send_core++) {
                for (int rec_core = 0; rec_core < CONFIG_FREERTOS_NUMBER_OF_CORES; rec_core ++) {
                    esp_rom_printf("Type: %d, PM: %d, SC: %d, RC: %d\n", buf_type, prior_mod, send_core, rec_core);
                    xTaskCreatePinnedToCore(send_task, "send tsk", 2048, (void *)&task_args, 10 + prior_mod, NULL, send_core);
                    xTaskCreatePinnedToCore(rec_task, "rec tsk", 2048, (void *)&task_args, 10, NULL, rec_core);
                    xSemaphoreTake(tasks_done, portMAX_DELAY);
                    vTaskDelay(5);  //Allow idle to clean up
                }
            }
        }

        //Delete ring buffer
        vRingbufferDelete(task_args.buffer);

        //Deallocate memory
        free(buffer_storage);
        free(buffer_struct);
        vTaskDelay(10);
    }
    cleanup();
}
#endif

#endif //!CONFIG_FREERTOS_UNICORE

/* ------------------------ Test ring buffer 0 Item Size -----------------------
 * The following test case tests that sending/acquiring an item/bytes of 0 size
 * is permissible.
 */

TEST_CASE("Test ringbuffer 0 item size", "[esp_ringbuf][linux]")
{
    RingbufHandle_t no_split_rb = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    RingbufHandle_t allow_split_rb = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_ALLOWSPLIT);
    RingbufHandle_t byte_rb = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_MESSAGE(no_split_rb && allow_split_rb && byte_rb, "Failed to create ring buffers");

    void *pvItem1;
    void *pvItem2;
    size_t xItemSize1;
    size_t xItemSize2;

    //Test that 0 item size on no split buffers should only send a header with no data
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(no_split_rb, NULL, 0, 0));
    TEST_ASSERT_NOT_EQUAL(NULL, xRingbufferReceive(no_split_rb, &xItemSize1, 0));
    TEST_ASSERT_EQUAL(0, xItemSize1);

    //Test that acquiring 0 item size on no split buffers should only send a header without reserving a data buffer
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(no_split_rb, &pvItem1, 0, 0));
    TEST_ASSERT_NOT_EQUAL(NULL, pvItem1);
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(no_split_rb, pvItem1));
    TEST_ASSERT_NOT_EQUAL(NULL, xRingbufferReceive(no_split_rb, &xItemSize1, 0));
    TEST_ASSERT_EQUAL(0, xItemSize1);

    //Test that 0 item size on allow split buffers should only send a header with no data
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(allow_split_rb, NULL, 0, 0));
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferReceiveSplit(allow_split_rb, &pvItem1, &pvItem2, &xItemSize1, &xItemSize2, 0));
    TEST_ASSERT_NOT_EQUAL(NULL, pvItem1);
    TEST_ASSERT_EQUAL(NULL, pvItem2);
    TEST_ASSERT_EQUAL(0, xItemSize1);

    //Test that 0 item size on byte buffers should send nothing
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(byte_rb, NULL, 0, 0));
    TEST_ASSERT_EQUAL(pdFALSE, xRingbufferReceiveUpTo(byte_rb, &xItemSize1, 0, BUFFER_SIZE));

    //Cleanup
    vRingbufferDelete(no_split_rb);
    vRingbufferDelete(allow_split_rb);
    vRingbufferDelete(byte_rb);
}

/* ------------------------------------------- Test item alignment ---------------------------------------------
 * Item headers hold a size_t, so items of any length must leave the next header aligned for it, including where
 * size_t is wider than 32 bits (e.g. the Linux target on a 64-bit host). This also holds for both parts of a split
 * item and for the item that follows it.
 */
TEST_CASE("Test ring buffer items of any length stay aligned", "[esp_ringbuf][linux]")
{
    RingbufHandle_t no_split_rb = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    RingbufHandle_t allow_split_rb = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_ALLOWSPLIT);
    TEST_ASSERT_MESSAGE(no_split_rb && allow_split_rb, "Failed to create ring buffers");

    for (size_t xLength = 1; xLength <= LARGE_ITEM_SIZE; xLength++) {
        void *pvItem1;
        void *pvItem2;
        size_t xItemSize1;
        size_t xItemSize2;

        //Two items each time, so the second one follows an item of this length
        for (int i = 0; i < 2; i++) {
            TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(no_split_rb, large_item, xLength, 0));
            pvItem1 = xRingbufferReceive(no_split_rb, &xItemSize1, 0);
            TEST_ASSERT_NOT_EQUAL(NULL, pvItem1);
            TEST_ASSERT_EQUAL(xLength, xItemSize1);
            TEST_ASSERT_EQUAL(0, (uintptr_t)pvItem1 % _Alignof(size_t));
            vRingbufferReturnItem(no_split_rb, pvItem1);

            TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(allow_split_rb, large_item, xLength, 0));
            TEST_ASSERT_EQUAL(pdTRUE, xRingbufferReceiveSplit(allow_split_rb, &pvItem1, &pvItem2, &xItemSize1, &xItemSize2, 0));
            TEST_ASSERT_NOT_EQUAL(NULL, pvItem1);
            TEST_ASSERT_EQUAL(xLength, xItemSize1 + (pvItem2 != NULL ? xItemSize2 : 0));
            TEST_ASSERT_EQUAL(0, (uintptr_t)pvItem1 % _Alignof(size_t));
            vRingbufferReturnItem(allow_split_rb, pvItem1);
            if (pvItem2 != NULL) {
                TEST_ASSERT_EQUAL(0, (uintptr_t)pvItem2 % _Alignof(size_t));
                vRingbufferReturnItem(allow_split_rb, pvItem2);
            }
        }
    }

    //Cleanup
    vRingbufferDelete(no_split_rb);
    vRingbufferDelete(allow_split_rb);

    //Place each item so that it is split at the end of an allow-split buffer, followed by another item
    static const uint8_t pad_item[BUFFER_SIZE];
    for (size_t xLength = ITEM_ALIGN + 1; xLength <= LARGE_ITEM_SIZE; xLength++) {
        RingbufHandle_t rb = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_ALLOWSPLIT);
        TEST_ASSERT_NOT_EQUAL(NULL, rb);
        void *pvItem1;
        void *pvItem2;
        size_t xItemSize1;
        size_t xItemSize2;

        //Leave room for one header and ITEM_ALIGN bytes of data before the end of the buffer
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, pad_item, BUFFER_SIZE - 2 * ITEM_HDR_SIZE - ITEM_ALIGN, 0));
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferReceiveSplit(rb, &pvItem1, &pvItem2, &xItemSize1, &xItemSize2, 0));
        TEST_ASSERT_EQUAL(NULL, pvItem2);
        vRingbufferReturnItem(rb, pvItem1);

        //An item longer than ITEM_ALIGN does not fit there, so it is split
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, large_item, xLength, 0));
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, large_item, 1, 0));
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferReceiveSplit(rb, &pvItem1, &pvItem2, &xItemSize1, &xItemSize2, 0));
        TEST_ASSERT_NOT_EQUAL(NULL, pvItem1);
        TEST_ASSERT_NOT_EQUAL(NULL, pvItem2);
        TEST_ASSERT_EQUAL(ITEM_ALIGN, xItemSize1);
        TEST_ASSERT_EQUAL(xLength - ITEM_ALIGN, xItemSize2);
        TEST_ASSERT_EQUAL(0, (uintptr_t)pvItem1 % _Alignof(size_t));
        TEST_ASSERT_EQUAL(0, (uintptr_t)pvItem2 % _Alignof(size_t));
        vRingbufferReturnItem(rb, pvItem1);
        vRingbufferReturnItem(rb, pvItem2);

        //The next item follows the second part of the split item
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferReceiveSplit(rb, &pvItem1, &pvItem2, &xItemSize1, &xItemSize2, 0));
        TEST_ASSERT_NOT_EQUAL(NULL, pvItem1);
        TEST_ASSERT_EQUAL(NULL, pvItem2);
        TEST_ASSERT_EQUAL(1, xItemSize1);
        TEST_ASSERT_EQUAL(0, (uintptr_t)pvItem1 % _Alignof(size_t));
        vRingbufferReturnItem(rb, pvItem1);

        vRingbufferDelete(rb);
    }
}

/* ---------------------------- Test no-split ring buffer SendAquire and SendComplete ---------------------------
 * The following test case tests the SendAquire and SendComplete functions of the no-split ring buffer.
 *
 * The test case will do the following...
 * 1) Create a no-split ring buffer.
 * 2) Acquire space on the buffer to send an item.
 * 3) Send the item to the buffer.
 * 4) Verify that the item is received correctly.
 * 5) Acquire space on the buffer until the buffer is full.
 * 6) Send the items out-of-order to the buffer.
 * 7) Verify that the items are not received until the first item is sent.
 * 8) Send the first item.
 * 9) Verify that the items are received in the correct order.
 */
TEST_CASE("Test no-split buffers always receive items in order", "[esp_ringbuf][linux]")
{
    // Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    // Acquire space on the buffer to send an item and write to the item
    void *item1;
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &item1, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS));
    *(uint32_t *)item1 = 0x123;

    // Send the item to the buffer
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, item1));

    // Verify that the item is received correctly
    size_t item_size;
    uint32_t *received_item = xRingbufferReceive(buffer_handle, &item_size, TIMEOUT_TICKS);
    TEST_ASSERT_NOT_NULL(received_item);
    TEST_ASSERT_EQUAL(item_size, MEDIUM_ITEM_SIZE);
    TEST_ASSERT_EQUAL(*(uint32_t *)received_item, 0x123);

    // Return the space to the buffer after receiving the item
    vRingbufferReturnItem(buffer_handle, received_item);

    // At this point, the buffer should be empty
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    // Acquire space on the buffer until the buffer is full
#define MAX_NUM_ITEMS ( BUFFER_SIZE / ( ITEM_SPACE(MEDIUM_ITEM_SIZE) + ITEM_HDR_SIZE ) )
    void *items[MAX_NUM_ITEMS];
    for (int i = 0; i < MAX_NUM_ITEMS; i++) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &items[i], MEDIUM_ITEM_SIZE, TIMEOUT_TICKS));
        TEST_ASSERT_NOT_NULL(items[i]);
        *(uint32_t *)items[i] = (0x100 + i);
    }

    // Verify that the buffer is full by attempting to acquire space for another item
    void *another_item;
    TEST_ASSERT_EQUAL(pdFALSE, xRingbufferSendAcquire(buffer_handle, &another_item, MEDIUM_ITEM_SIZE, TIMEOUT_TICKS));

    // Send the items out-of-order to the buffer. Verify that the items are not received until the first item is sent.
    // In this case, we send the items in the reverse order until the first item is sent.
    for (int i = MAX_NUM_ITEMS - 1; i > 0; i--) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, items[i]));
        TEST_ASSERT_NULL(xRingbufferReceive(buffer_handle, &item_size, 0));
    }

    // Send the first item
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, items[0]));

    // Verify that the items are received in the correct order
    for (int i = 0; i < MAX_NUM_ITEMS; i++) {
        received_item = xRingbufferReceive(buffer_handle, &item_size, TIMEOUT_TICKS);
        TEST_ASSERT_EQUAL(*(uint32_t *)received_item, (0x100 + i));
        vRingbufferReturnItem(buffer_handle, received_item);
    }

    // Cleanup
    vRingbufferDelete(buffer_handle);
}

/* ---------------------------- Test no-split ring buffer SendAquire and SendComplete ---------------------------
 * The following test case tests the SendAquire and SendComplete functions of the no-split ring buffer.
 *
 * The test case will do the following...
 * 1) Create a no-split ring buffer.
 * 2) Acquire space on the buffer to send an item.
 * 3) Send the item to the buffer.
 * 4) Verify that the item is received correctly.
 * 5) Acquire space on the buffer until the buffer is full and the acquire pointer wraps around.
 * 6) Send the items out-of-order to the buffer.
 * 7) Verify that the items are not received until the first item is sent.
 * 8) Send the first item.
 * 9) Verify that the items are received in the correct order.
 */
TEST_CASE("Test no-split buffers can receive items if the acquire pointer wraps around", "[esp_ringbuf][linux]")
{
    // Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    // Acquire space on the buffer to send an item and write to the item
    void *item1;
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &item1, LARGE_ITEM_SIZE, TIMEOUT_TICKS));
    *(uint32_t *)item1 = 0x123;

    // Send the item to the buffer
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, item1));

    // Verify that the item is received correctly
    size_t item_size;
    uint32_t *received_item = xRingbufferReceive(buffer_handle, &item_size, TIMEOUT_TICKS);
    TEST_ASSERT_NOT_NULL(received_item);
    TEST_ASSERT_EQUAL(item_size, LARGE_ITEM_SIZE);
    TEST_ASSERT_EQUAL(*(uint32_t *)received_item, 0x123);

    // Return the space to the buffer after receiving the item
    vRingbufferReturnItem(buffer_handle, received_item);

    // At this point, the buffer should be empty
    UBaseType_t items_waiting;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting);
    TEST_ASSERT_MESSAGE(items_waiting == 0, "Incorrect items waiting");

    // Acquire space on the buffer until the buffer is full and the acquire pointer wraps around
#define MAX_LARGE_ITEMS ( BUFFER_SIZE / ( LARGE_ITEM_SIZE + ITEM_HDR_SIZE ) )
    void *items[MAX_LARGE_ITEMS];
    for (int i = 0; i < MAX_LARGE_ITEMS; i++) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &items[i], LARGE_ITEM_SIZE, TIMEOUT_TICKS));
        TEST_ASSERT_NOT_NULL(items[i]);
        *(uint32_t *)items[i] = (0x100 + i);
    }

    // At this point, the buffer should be full and the acquire pointer must have wrapped around
    xRingbufferPrintInfo(buffer_handle);
    UBaseType_t uFree, uRead, uWrite, uAcquire;
    vRingbufferGetInfo(buffer_handle, &uFree, &uRead, &uWrite, &uAcquire, &items_waiting);
    TEST_ASSERT_EQUAL_UINT32(uAcquire, uWrite);
    TEST_ASSERT_EQUAL_UINT32(uAcquire, uRead);
    TEST_ASSERT_EQUAL_UINT32(uAcquire, uFree);
    TEST_ASSERT_EQUAL(0U, xRingbufferGetCurFreeSize(buffer_handle));

    // Send the items out-of-order to the buffer. Verify that the items are not received until the first item is sent.
    // In this case, we send the items in the reverse order until the first item is sent.
    for (int i = MAX_LARGE_ITEMS - 1; i > 0; i--) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, items[i]));
        TEST_ASSERT_NULL(xRingbufferReceive(buffer_handle, &item_size, 0));
    }

    // Send the first item
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, items[0]));

    // Verify that the items are received in the correct order
    for (int i = 0; i < MAX_LARGE_ITEMS; i++) {
        received_item = xRingbufferReceive(buffer_handle, &item_size, TIMEOUT_TICKS);
        TEST_ASSERT_EQUAL(*(uint32_t *)received_item, (0x100 + i));
        vRingbufferReturnItem(buffer_handle, received_item);
    }

    // Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("Test no-split buffers do not return the item after a wrap around dummy before it is sent", "[esp_ringbuf][linux]")
{
    // When an item does not fit before the tail, a dummy header is written there and the item goes to the
    // head of the buffer. Sending any later item marks the dummy as written while the wrapped item is still
    // being written by its owner, and the reader must not hand that item out yet.
    static uint8_t storage[BUFFER_SIZE] __attribute__((aligned(ITEM_ALIGN)));
    static StaticRingbuffer_t buffer_struct;
    RingbufHandle_t buffer_handle = xRingbufferCreateStatic(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT, storage, &buffer_struct);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");

    // 28 byte items: two of them fill the buffer up to a tail gap of at least one header but less than one
    // item, on both the 32-bit (36 of 80 bytes) and the 64-bit (48 of 128 bytes) layouts, so the next
    // acquire has to write a dummy and wrap around
    const size_t item_size = 28;
    const size_t item_space = ITEM_HDR_SIZE + ITEM_SPACE(item_size);
    TEST_ASSERT(BUFFER_SIZE % item_space >= ITEM_HDR_SIZE);

    // Send and receive items one at a time, so all pointers advance together up to the tail gap
    void *item;
    size_t item_len;
    for (int i = 0; i < BUFFER_SIZE / item_space; i++) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &item, item_size, 0));
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, item));
        item = xRingbufferReceive(buffer_handle, &item_len, 0);
        TEST_ASSERT_NOT_NULL(item);
        vRingbufferReturnItem(buffer_handle, item);
    }

    // Acquire the item that wraps around to the head, then acquire and send the item after it
    void *wrapped_item;
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &wrapped_item, item_size, 0));
    TEST_ASSERT_EQUAL_PTR(storage + ITEM_HDR_SIZE, wrapped_item);
    void *next_item;
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &next_item, item_size, 0));
    memset(next_item, 0xBB, item_size);
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, next_item));

    // Nothing can be received while the wrapped item has not been sent
    TEST_ASSERT_NULL(xRingbufferReceive(buffer_handle, &item_len, 0));

    // Send the wrapped item; both items are now received in order
    memset(wrapped_item, 0xAA, item_size);
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, wrapped_item));
    item = xRingbufferReceive(buffer_handle, &item_len, 0);
    TEST_ASSERT_EQUAL_PTR(wrapped_item, item);
    TEST_ASSERT_EQUAL(item_size, item_len);
    TEST_ASSERT_EQUAL_HEX8(0xAA, ((uint8_t *)item)[0]);
    vRingbufferReturnItem(buffer_handle, item);
    item = xRingbufferReceive(buffer_handle, &item_len, 0);
    TEST_ASSERT_EQUAL_PTR(next_item, item);
    TEST_ASSERT_EQUAL(item_size, item_len);
    TEST_ASSERT_EQUAL_HEX8(0xBB, ((uint8_t *)item)[0]);
    vRingbufferReturnItem(buffer_handle, item);
    TEST_ASSERT_NULL(xRingbufferReceive(buffer_handle, &item_len, 0));

    // Cleanup
    vRingbufferDelete(buffer_handle);
}

static void acquire_all_items(RingbufHandle_t buffer_handle, void **items, int capacity)
{
    // Acquire all items with SendAcquire
    for (int i = 0; i < capacity; i++) {
        printf("Acquire %d item\n", i);
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &items[i], MEDIUM_ITEM_SIZE, 0));
        TEST_ASSERT_NOT_NULL(items[i]);
    }
}

static void write_and_send_all_items(RingbufHandle_t buffer_handle, void **items, int capacity, uint8_t data[])
{
    // Write to all acquired items and send them with SendComplete
    for (int i = 0; i < capacity; i++) {
        printf("Write and Send %d item\n", i);
        memset(items[i], data[i], MEDIUM_ITEM_SIZE);
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, items[i]));
    }
}

static void receive_all_items(RingbufHandle_t buffer_handle, void **rx_items, int capacity)
{
    // Receive all items
    for (int i = 0; i < capacity; i++) {
        printf("Receive %d item\n", i);
        size_t item_size;
        rx_items[i] = xRingbufferReceive(buffer_handle, &item_size, 0);
        TEST_ASSERT_NOT_NULL(rx_items[i]);
        TEST_ASSERT_EQUAL(MEDIUM_ITEM_SIZE, item_size);
    }
}

static void read_and_return_item(RingbufHandle_t buffer_handle, void **rx_items, int index, uint8_t data)
{
    TEST_ASSERT_NOT_NULL(rx_items[index]);
    TEST_ASSERT_EQUAL(((uint8_t *)rx_items[index])[0], data);
    vRingbufferReturnItem(buffer_handle, rx_items[index]);
}

static void read_received_all_items(RingbufHandle_t buffer_handle, void **rx_items, int capacity, uint8_t data[])
{
    for (int i = 0; i < capacity; i++) {
        printf("Read and return %d item\n", i);
        read_and_return_item(buffer_handle, rx_items, i, data[i]);
    }
}

TEST_CASE("Test no-split buffers returning oldest item when full frees one slot", "[esp_ringbuf][linux]")
{
    // Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");
    const int capacity = BUFFER_SIZE / (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE));
    TEST_ASSERT_EQUAL(4, capacity);
    void *rx_items[capacity];
    uint8_t data[] = {10, 11, 12, 13};

    acquire_all_items(buffer_handle, rx_items, capacity);
    write_and_send_all_items(buffer_handle, rx_items, capacity, data);
    receive_all_items(buffer_handle, rx_items, capacity);

    const int free_idx = 0;
    printf("-- Read and returning only %d item\n", free_idx);
    TEST_ASSERT_EQUAL(((uint8_t *)rx_items[free_idx])[0], data[free_idx]);
    vRingbufferReturnItem(buffer_handle, rx_items[free_idx]);
    xRingbufferPrintInfo(buffer_handle);

    printf("-- Verify that only the first item is returned.\n");
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &rx_items[free_idx], MEDIUM_ITEM_SIZE, 0));
    xRingbufferPrintInfo(buffer_handle);
    data[free_idx] = 20;
    memset(rx_items[free_idx], data[free_idx], MEDIUM_ITEM_SIZE);
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(buffer_handle, rx_items[free_idx]));

    printf("-- Attempting to acquire a second item should fail, as expected.\n");
    TEST_ASSERT_EQUAL(pdFALSE, xRingbufferSendAcquire(buffer_handle, &rx_items[free_idx], MEDIUM_ITEM_SIZE, 0));

    printf("-- Receive the first item second time, making it available for reading\n");
    size_t item_size;
    rx_items[free_idx] = xRingbufferReceive(buffer_handle, &item_size, 0);
    TEST_ASSERT_NOT_NULL(rx_items[free_idx]);
    TEST_ASSERT_EQUAL(((uint8_t *)rx_items[free_idx])[0], data[free_idx]);

    printf("-- Read and return all items\n");
    read_received_all_items(buffer_handle, rx_items, capacity, data);
    xRingbufferPrintInfo(buffer_handle);

    printf("-- Repeat the process: Acquire -> Write -> Send -> Receive -> Read -> Return\n");
    for (int i = 0; i < capacity; i++) {
        data[i] = 100 + i;
    }
    acquire_all_items(buffer_handle, rx_items, capacity);
    write_and_send_all_items(buffer_handle, rx_items, capacity, data);
    receive_all_items(buffer_handle, rx_items, capacity);
    read_received_all_items(buffer_handle, rx_items, capacity, data);

    // Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("Test no-split buffers returning non-oldest item when full does not free slot", "[esp_ringbuf][linux]")
{
    // Create buffer
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");
    const int capacity = BUFFER_SIZE / (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE));
    TEST_ASSERT_EQUAL(4, capacity);
    void *rx_items[capacity];
    uint8_t data[] = {10, 11, 12, 13};

    acquire_all_items(buffer_handle, rx_items, capacity);
    write_and_send_all_items(buffer_handle, rx_items, capacity, data);
    receive_all_items(buffer_handle, rx_items, capacity);

    const int free_idx = 1;
    printf("-- Read and returning only %d item\n", free_idx);
    TEST_ASSERT_EQUAL(((uint8_t *)rx_items[free_idx])[0], data[free_idx]);
    vRingbufferReturnItem(buffer_handle, rx_items[free_idx]);

    printf("-- Verify that only the second item is returned. Can not acquire the second item\n");
    TEST_ASSERT_EQUAL(pdFALSE, xRingbufferSendAcquire(buffer_handle, &rx_items[free_idx], MEDIUM_ITEM_SIZE, 0));

    xRingbufferPrintInfo(buffer_handle);
    printf("-- Read and return the rest of the items\n");
    for (int i = 0; i < capacity; i++) {
        if (i != free_idx) {
            read_and_return_item(buffer_handle, rx_items, i, data[i]);
        }
    }
    xRingbufferPrintInfo(buffer_handle);

    printf("-- Repeat the process: Acquire -> Write -> Send -> Receive -> Read -> Return\n");
    for (int i = 0; i < capacity; i++) {
        data[i] = 100 + i;
    }
    acquire_all_items(buffer_handle, rx_items, capacity);
    write_and_send_all_items(buffer_handle, rx_items, capacity, data);
    receive_all_items(buffer_handle, rx_items, capacity);
    read_received_all_items(buffer_handle, rx_items, capacity, data);

    // Cleanup
    vRingbufferDelete(buffer_handle);
}

TEST_CASE("Test no-split full buffer becomes empty when oldest is returned last", "[esp_ringbuf][linux]")
{
    RingbufHandle_t buffer_handle = xRingbufferCreate(BUFFER_SIZE, RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(buffer_handle != NULL, "Failed to create ring buffer");
    const int capacity = BUFFER_SIZE / (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE));
    TEST_ASSERT_EQUAL(4, capacity);
    uint8_t data[] = {10, 11, 12, 13};

    // 1) Acquire, write, complete: buffer becomes FULL
    void *rx_items[capacity];
    acquire_all_items(buffer_handle, rx_items, capacity);
    write_and_send_all_items(buffer_handle, rx_items, capacity, data);
    TEST_ASSERT_EQUAL(0U, xRingbufferGetCurFreeSize(buffer_handle)); // FULL

    // 2) Receive all items but DON'T return yet (hold them)
    receive_all_items(buffer_handle, rx_items, capacity);
    UBaseType_t items_waiting_after_recv;
    vRingbufferGetInfo(buffer_handle, NULL, NULL, NULL, NULL, &items_waiting_after_recv);
    TEST_ASSERT_EQUAL(0, items_waiting_after_recv);
    TEST_ASSERT_EQUAL(0U, xRingbufferGetCurFreeSize(buffer_handle)); // still FULL

    // 3) Return non-oldest first — still no space (FULL must remain)
    for (int i = 1; i < capacity; ++i) {
        read_and_return_item(buffer_handle, rx_items, i, data[i]);
    }
    void *tmp;
    TEST_ASSERT_EQUAL(pdFALSE, xRingbufferSendAcquire(buffer_handle, &tmp, MEDIUM_ITEM_SIZE, 0));
    TEST_ASSERT_NULL(tmp);

    // 4) Return the oldest last — now FULL must clear, buffer becomes truly empty
    xRingbufferPrintInfo(buffer_handle);
    read_and_return_item(buffer_handle, rx_items, 0, data[0]);
    xRingbufferPrintInfo(buffer_handle);

    // Verify: pointers collapse, not FULL anymore, new acquires succeed
    UBaseType_t uFree, uRead, uWrite, uAcquire, waiting;
    vRingbufferGetInfo(buffer_handle, &uFree, &uRead, &uWrite, &uAcquire, &waiting);
    TEST_ASSERT_EQUAL_UINT32(waiting, 0);
    TEST_ASSERT_EQUAL_UINT32(uFree, uRead);
    TEST_ASSERT_EQUAL_UINT32(uFree, uAcquire);

    TEST_ASSERT_GREATER_THAN_UINT32(0, xRingbufferGetCurFreeSize(buffer_handle)); // FULL cleared

    void *slot;
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(buffer_handle, &slot, MEDIUM_ITEM_SIZE, 0));
    TEST_ASSERT_NOT_NULL(slot);
    vRingbufferDelete(buffer_handle);
}

/* ----------------------------------- Test ring buffer reset --------------------------------------
 * Reset Case: Test that vRingbufferReset() empties the ring buffer
 * Reset refuses unreturned items: Test that vRingbufferReset() fails while retrieved items are not returned,
 *                                 including when every item of a full ring buffer has been retrieved
 * Reset refuses uncompleted acquisitions: Test that vRingbufferReset() fails while acquired items are not
 *                                         sent, including when they fill the ring buffer and later
 *                                         acquisitions are sent first
 * Reset unblocks sender: Test that vRingbufferReset() will unblock a previously blocked sender
 */

static uint8_t item[SMALL_ITEM_SIZE] = {0};

TEST_CASE("Test ring buffer reset", "[esp_ringbuf][linux]")
{
    // Create buffer
    RingbufHandle_t rb = xRingbufferCreate(SMALL_ITEM_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_MESSAGE(rb != NULL, "Failed to create ring buffer");
    // Fill buffer
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, item, SMALL_ITEM_SIZE, 0));
    // Confirm buffer is full
    TEST_ASSERT_EQUAL(0, xRingbufferGetCurFreeSize(rb));
    // Reset ring buffer
    vRingbufferReset(rb);
    // Confirm buffer is empty
    TEST_ASSERT_EQUAL(SMALL_ITEM_SIZE, xRingbufferGetCurFreeSize(rb));
    // Cleanup
    vRingbufferDelete(rb);
}

TEST_CASE("Test ring buffer reset refuses unreturned items", "[esp_ringbuf][linux]")
{
    size_t item_size;
    void *retrieved;

    // Byte buffer with part of its data retrieved
    RingbufHandle_t rb = xRingbufferCreate(2 * SMALL_ITEM_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_MESSAGE(rb != NULL, "Failed to create ring buffer");
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, item, SMALL_ITEM_SIZE, 0));
    retrieved = xRingbufferReceive(rb, &item_size, 0);
    TEST_ASSERT_NOT_NULL(retrieved);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, vRingbufferReset(rb));
    vRingbufferReturnItem(rb, retrieved);
    TEST_ASSERT_EQUAL(ESP_OK, vRingbufferReset(rb));
    vRingbufferDelete(rb);

    // Full byte buffer with all of its data retrieved
    rb = xRingbufferCreate(SMALL_ITEM_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_MESSAGE(rb != NULL, "Failed to create ring buffer");
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, item, SMALL_ITEM_SIZE, 0));
    retrieved = xRingbufferReceive(rb, &item_size, 0);
    TEST_ASSERT_NOT_NULL(retrieved);
    TEST_ASSERT_EQUAL(SMALL_ITEM_SIZE, item_size);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, vRingbufferReset(rb));
    vRingbufferReturnItem(rb, retrieved);
    TEST_ASSERT_EQUAL(ESP_OK, vRingbufferReset(rb));
    vRingbufferDelete(rb);

    // Full no-split buffer with all of its items retrieved
    void *items[4];
    rb = xRingbufferCreate(4 * (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE)), RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(rb != NULL, "Failed to create ring buffer");
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, large_item, MEDIUM_ITEM_SIZE, 0));
    }
    TEST_ASSERT_EQUAL(0, xRingbufferGetCurFreeSize(rb));
    for (int i = 0; i < 4; i++) {
        items[i] = xRingbufferReceive(rb, &item_size, 0);
        TEST_ASSERT_NOT_NULL(items[i]);
    }
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, vRingbufferReset(rb));
    for (int i = 0; i < 4; i++) {
        vRingbufferReturnItem(rb, items[i]);
    }
    TEST_ASSERT_EQUAL(ESP_OK, vRingbufferReset(rb));
    vRingbufferDelete(rb);

    // Full allow-split buffer with all of its items retrieved
    void *tails[4];
    size_t tail_size;
    rb = xRingbufferCreate(4 * (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE)), RINGBUF_TYPE_ALLOWSPLIT);
    TEST_ASSERT_MESSAGE(rb != NULL, "Failed to create ring buffer");
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, large_item, MEDIUM_ITEM_SIZE, 0));
    }
    TEST_ASSERT_EQUAL(0, xRingbufferGetCurFreeSize(rb));
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferReceiveSplit(rb, &items[i], &tails[i], &item_size, &tail_size, 0));
    }
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, vRingbufferReset(rb));
    for (int i = 0; i < 4; i++) {
        vRingbufferReturnItem(rb, items[i]);
        if (tails[i] != NULL) {
            vRingbufferReturnItem(rb, tails[i]);
        }
    }
    TEST_ASSERT_EQUAL(ESP_OK, vRingbufferReset(rb));
    vRingbufferDelete(rb);
}

TEST_CASE("Test ring buffer reset refuses uncompleted acquisitions", "[esp_ringbuf][linux]")
{
    void *slots[4];
    RingbufHandle_t rb = xRingbufferCreate(4 * (ITEM_HDR_SIZE + ITEM_SPACE(MEDIUM_ITEM_SIZE)), RINGBUF_TYPE_NOSPLIT);
    TEST_ASSERT_MESSAGE(rb != NULL, "Failed to create ring buffer");

    // Part of the buffer acquired
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(rb, &slots[0], MEDIUM_ITEM_SIZE, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, vRingbufferReset(rb));
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(rb, slots[0]));
    TEST_ASSERT_EQUAL(ESP_OK, vRingbufferReset(rb));

    // Whole buffer acquired, none sent
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendAcquire(rb, &slots[i], MEDIUM_ITEM_SIZE, 0));
    }
    TEST_ASSERT_EQUAL(0, xRingbufferGetCurFreeSize(rb));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, vRingbufferReset(rb));

    // Whole buffer acquired, only a later acquisition sent
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(rb, slots[1]));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, vRingbufferReset(rb));

    // Whole buffer acquired, all sent
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(rb, slots[0]));
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(rb, slots[2]));
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSendComplete(rb, slots[3]));
    TEST_ASSERT_EQUAL(ESP_OK, vRingbufferReset(rb));

    vRingbufferDelete(rb);
}

static volatile bool post_reset_send = false;

static void post_reset_send_task(void *arg)
{
    RingbufHandle_t rb = (RingbufHandle_t)arg;
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, item, SMALL_ITEM_SIZE, portMAX_DELAY));
    post_reset_send = true;
    vTaskDelete(NULL);
}

TEST_CASE("Test ring buffer reset unblocks sender ", "[esp_ringbuf][linux]")
{
    // Create buffer
    RingbufHandle_t rb = xRingbufferCreate(SMALL_ITEM_SIZE, RINGBUF_TYPE_BYTEBUF);
    TEST_ASSERT_MESSAGE(rb != NULL, "Failed to create ring buffer");
    // Fill buffer
    TEST_ASSERT_EQUAL(pdTRUE, xRingbufferSend(rb, item, SMALL_ITEM_SIZE, 0));
    // Confirm buffer is full
    TEST_ASSERT_EQUAL(0, xRingbufferGetCurFreeSize(rb));
    // Launch task to block on sending to full ring buffer
    post_reset_send = false;
    xTaskCreatePinnedToCore(post_reset_send_task, "send tsk", 2048, (void*)rb, ESP_TASK_MAIN_PRIO + 1, NULL, 0);
    vTaskDelay(10);
    // Confirm blocked task has not sent
    TEST_ASSERT_EQUAL(false, post_reset_send);
    // Reset the ring buffer
    vRingbufferReset(rb);

    TEST_ASSERT_EQUAL(true, post_reset_send);
    // Cleanup
    vRingbufferDelete(rb);
    vTaskDelay(1);
}
