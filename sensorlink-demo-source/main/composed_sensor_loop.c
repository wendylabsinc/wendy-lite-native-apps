#include "composed_sensor_loop.h"

#include <inttypes.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "wendy_core.h"

static const char *TAG = "composed_sensor_loop";

#define PERIOD_US (COMPOSED_SENSOR_PERIOD_MS * 1000LL)

#define FRAME_DONE_BIT (1 << 0)
#define STOP_BIT (1 << 1)
#define START_BIT (1 << 2)
#define STREAM_ENDED_BIT (1 << 3)

// The placeholder sample until the composition is defined: "hello", without
// a terminating NUL. Never written, so every push points straight at it.
static const uint8_t s_sample[] = {'h', 'e', 'l', 'l', 'o'};

_Static_assert(sizeof(s_sample) == COMPOSED_SENSOR_SAMPLE_BYTES, "the sample size must match the manifest");

static TaskHandle_t s_task;
static EventGroupHandle_t s_events;

// Guards the pending/active target fields below.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static bool s_pending_valid;
static int s_pending_client_id;
static uint32_t s_pending_channel_id;

static bool s_active_valid;
static int s_active_client_id;
static uint32_t s_active_channel_id;

// Ticks to sleep for wait_us (> 0), rounded up so the task does not wake
// before its deadline and spin.
static TickType_t ticks_for_us(int64_t wait_us)
{
    const int64_t tick_us = 1000000 / configTICK_RATE_HZ;
    return (TickType_t)((wait_us + tick_us - 1) / tick_us);
}

static void stream_push_cb(int client_id, uint32_t channel_id, enum wendy_core_sensor_result result)
{
    xEventGroupSetBits(s_events, FRAME_DONE_BIT);
}

static void stream_end_cb(int client_id, uint32_t channel_id, enum wendy_core_sensor_result result)
{
    xEventGroupSetBits(s_events, STREAM_ENDED_BIT);
}

static void composed_sensor_loop_task(void *arg)
{
    for (;;) {
        xEventGroupWaitBits(s_events, START_BIT, pdTRUE, pdFALSE, portMAX_DELAY);

        taskENTER_CRITICAL(&s_lock);
        bool valid = s_pending_valid;
        int client_id = s_pending_client_id;
        uint32_t channel_id = s_pending_channel_id;
        if (valid) {
            s_pending_valid = false;
            s_active_valid = true;
            s_active_client_id = client_id;
            s_active_channel_id = channel_id;
        }
        taskEXIT_CRITICAL(&s_lock);

        if (!valid) {
            // Latched start was cancelled by a race with
            // composed_sensor_loop_stop() before we got here.
            continue;
        }

        ESP_LOGI(TAG, "starting stream for client %d channel %" PRIu32, client_id, channel_id);
        xEventGroupClearBits(s_events, STOP_BIT);
        enum wendy_core_sensor_result begun = wendy_core_sensor_stream_begin(client_id, channel_id);
        if (begun != WENDY_CORE_SENSOR_OK) {
            ESP_LOGW(TAG, "stream begin refused for client %d channel %" PRIu32 ": %d",
                     client_id, channel_id, begun);
            taskENTER_CRITICAL(&s_lock);
            s_active_valid = false;
            taskEXIT_CRITICAL(&s_lock);
            continue;
        }

        // Sample n is taken and sent at t0 + n * PERIOD_US. The first one goes
        // out straight away, so a client does not wait a whole period.
        int64_t t0 = esp_timer_get_time();
        int64_t n = 0;
        bool pending = false;

        for (;;) {
            if (xEventGroupGetBits(s_events) & STOP_BIT) {
                break;
            }

            int64_t due = t0 + n * PERIOD_US;
            int64_t now = esp_timer_get_time();
            if (now < due) {
                // Sleep until the sample is due; a stop wakes us at once.
                xEventGroupWaitBits(s_events, STOP_BIT, pdFALSE, pdFALSE, ticks_for_us(due - now));
                continue;
            }

            if (pending) {
                // The previous sample is still in flight; wait for its done
                // callback. Only one push may be in flight at a time.
                EventBits_t bits = xEventGroupWaitBits(s_events, FRAME_DONE_BIT | STOP_BIT, pdFALSE, pdFALSE,
                                                       portMAX_DELAY);
                if (bits & STOP_BIT) {
                    break;
                }
                pending = false;
                now = esp_timer_get_time();
            }

            if (now - due >= PERIOD_US) {
                // The link stalled past the next sample. Skip the missed
                // samples rather than sending them in a burst.
                int64_t realigned = (now - t0) / PERIOD_US;
                ESP_LOGW(TAG, "link stalled for client %d channel %" PRIu32 ", skipped %" PRId64 " samples",
                         client_id, channel_id, realigned - n);
                n = realigned;
            }

            pending = true;
            xEventGroupClearBits(s_events, FRAME_DONE_BIT);
            wendy_core_sensor_stream_push(client_id, channel_id, s_sample, sizeof(s_sample), (uint64_t)now,
                                          stream_push_cb);
            n++;
        }

        if (pending) {
            // The last sample sent may still be in flight; wait for its done
            // callback before closing the stream.
            xEventGroupWaitBits(s_events, FRAME_DONE_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
        }

        // Wait for the end to take effect: a begin sent before then could
        // be dropped, leaving the next stream closed.
        xEventGroupClearBits(s_events, STREAM_ENDED_BIT);
        wendy_core_sensor_stream_end(client_id, channel_id, stream_end_cb);
        xEventGroupWaitBits(s_events, STREAM_ENDED_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
        ESP_LOGI(TAG, "stopped stream for client %d channel %" PRIu32, client_id, channel_id);

        taskENTER_CRITICAL(&s_lock);
        s_active_valid = false;
        taskEXIT_CRITICAL(&s_lock);
    }
}

esp_err_t composed_sensor_loop_init(void)
{
    s_events = xEventGroupCreate();
    if (!s_events) {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(composed_sensor_loop_task, "composed_sensor", 4096, NULL, 5, &s_task) != pdPASS) {
        vEventGroupDelete(s_events);
        s_events = NULL;
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

void composed_sensor_loop_start(int client_id, uint32_t channel_id)
{
    taskENTER_CRITICAL(&s_lock);
    s_pending_valid = true;
    s_pending_client_id = client_id;
    s_pending_channel_id = channel_id;
    taskEXIT_CRITICAL(&s_lock);

    xEventGroupSetBits(s_events, START_BIT);
}

void composed_sensor_loop_stop(int client_id, uint32_t channel_id)
{
    bool stop_active = false;

    taskENTER_CRITICAL(&s_lock);
    if (s_pending_valid && s_pending_client_id == client_id && s_pending_channel_id == channel_id) {
        s_pending_valid = false;
    }
    if (s_active_valid && s_active_client_id == client_id && s_active_channel_id == channel_id) {
        stop_active = true;
    }
    taskEXIT_CRITICAL(&s_lock);

    if (stop_active) {
        xEventGroupSetBits(s_events, STOP_BIT);
    }
}
