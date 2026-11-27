#include "cam_loop.h"

#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "cam_capture.h"
#include "mic.h"
#include "wendy_core.h"
#include "wendy_core_sensor.h"

static const char *TAG = "cam_loop";

#define FRAME_DONE_BIT (1 << 0)
#define STOP_BIT (1 << 1)
#define START_BIT (1 << 2)
#define CONTROL_DONE_BIT (1 << 3)

static TaskHandle_t s_task;
static EventGroupHandle_t s_events;

// Guards the pending/active target fields below.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static bool s_pending_valid;
static int s_pending_client_id;
static uint32_t s_pending_channel_id;

static bool s_active_valid;
static bool s_stopping;
static int s_active_client_id;
static uint32_t s_active_channel_id;

static void stream_end_cb(int client_id, uint32_t channel_id, enum wendy_core_sensor_result result)
{
    xEventGroupSetBits(s_events, CONTROL_DONE_BIT);
}

// Waits until the com task has closed the stream, so a rapid
// unsubscribe/resubscribe cannot have its begin refused.
static void stream_end(int client_id, uint32_t channel_id)
{
    xEventGroupClearBits(s_events, CONTROL_DONE_BIT);
    wendy_core_sensor_stream_end(client_id, channel_id, stream_end_cb);
    xEventGroupWaitBits(s_events, CONTROL_DONE_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
}

// Runs exactly once per push, on refusal too.
static void frame_done_cb(int client_id, uint32_t channel_id, enum wendy_core_sensor_result result)
{
    xEventGroupSetBits(s_events, FRAME_DONE_BIT);
}

static void cam_loop_task(void *arg)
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
            // Latched start was cancelled by a race with cam_loop_stop()
            // before we got here.
            continue;
        }

        ESP_LOGI(TAG, "starting stream for client %d channel %" PRIu32, client_id, channel_id);
        if (channel_id == 1 && mic_start() != ESP_OK) {
            ESP_LOGE(TAG, "microphone capture could not start");
            taskENTER_CRITICAL(&s_lock);
            s_active_valid = false;
            taskEXIT_CRITICAL(&s_lock);
            continue;
        }
        enum wendy_core_sensor_result begun = wendy_core_sensor_stream_begin(client_id, channel_id);
        if (begun != WENDY_CORE_SENSOR_OK) {
            ESP_LOGW(TAG, "stream begin refused for client %d channel %" PRIu32 ": %d",
                     client_id, channel_id, begun);
            if (channel_id == 1) {
                mic_stop();
            }
            taskENTER_CRITICAL(&s_lock);
            s_active_valid = false;
            taskEXIT_CRITICAL(&s_lock);
            continue;
        }

        const uint8_t *pending_jpeg = NULL;
        static int16_t pcm[MIC_READ_SAMPLES];
        bool audio_pending = false;

        for (;;) {
            if (xEventGroupGetBits(s_events) & STOP_BIT) {
                break;
            }

            if (audio_pending) {
                xEventGroupWaitBits(s_events, FRAME_DONE_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
                audio_pending = false;
                if (xEventGroupGetBits(s_events) & STOP_BIT) {
                    break;
                }
            }
            if (channel_id == 1) {
                size_t bytes_read = 0;
                esp_err_t err = mic_read(pcm, MIC_READ_SAMPLES, &bytes_read);
                if (err != ESP_OK || bytes_read == 0) {
                    if (err != ESP_ERR_TIMEOUT) {
                        ESP_LOGW(TAG, "microphone read failed: %s", esp_err_to_name(err));
                        vTaskDelay(pdMS_TO_TICKS(20));
                    }
                    continue;
                }
                if (xEventGroupGetBits(s_events) & STOP_BIT) {
                    break;
                }
                xEventGroupClearBits(s_events, FRAME_DONE_BIT);
                audio_pending = true;
                uint64_t timestamp = esp_timer_get_time() -
                    (bytes_read / sizeof(int16_t)) * 1000000ULL / MIC_SAMPLE_RATE_HZ;
                wendy_core_sensor_stream_push(client_id, channel_id, pcm, bytes_read,
                                              timestamp, frame_done_cb);
                continue;
            }

            // Return the transmitted frame before requesting another one.
            // Holding a frame while capture waits can starve the driver's
            // two-buffer pool, and ages the next frame behind a slow send.
            if (pending_jpeg) {
                EventBits_t bits = xEventGroupWaitBits(s_events, FRAME_DONE_BIT | STOP_BIT,
                                                      pdFALSE, pdFALSE, portMAX_DELAY);
                if (bits & STOP_BIT) {
                    break;
                }
                cam_capture_release_frame(pending_jpeg);
                pending_jpeg = NULL;
            }

            const uint8_t *jpeg;
            size_t jpeg_len;
            int width, height;
            esp_err_t err = cam_capture_retrieve_jpeg_frame(&jpeg, &jpeg_len, &width, &height);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "cam_capture_retrieve_jpeg_frame failed: %s", esp_err_to_name(err));
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }

            if (xEventGroupGetBits(s_events) & STOP_BIT) {
                cam_capture_release_frame(jpeg);
                break;
            }

            pending_jpeg = jpeg;
            xEventGroupClearBits(s_events, FRAME_DONE_BIT);
            wendy_core_sensor_stream_push(client_id, channel_id, jpeg, jpeg_len, esp_timer_get_time(), frame_done_cb);
        }

        if (pending_jpeg) {
            // The last frame sent may still be in flight; wait for its done
            // callback before handing the buffer back.
            xEventGroupWaitBits(s_events, FRAME_DONE_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
            cam_capture_release_frame(pending_jpeg);
        }

        if (audio_pending) {
            xEventGroupWaitBits(s_events, FRAME_DONE_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
        }
        if (channel_id == 1) {
            mic_stop();
        }
        stream_end(client_id, channel_id);
        ESP_LOGI(TAG, "stopped stream for client %d channel %" PRIu32, client_id, channel_id);

        taskENTER_CRITICAL(&s_lock);
        s_active_valid = false;
        taskEXIT_CRITICAL(&s_lock);
    }
}

esp_err_t cam_loop_init(void)
{
    s_events = xEventGroupCreate();
    if (!s_events) {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(cam_loop_task, "cam_loop", 4096, NULL, 5, &s_task) != pdPASS) {
        vEventGroupDelete(s_events);
        s_events = NULL;
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

bool cam_loop_start(int client_id, uint32_t channel_id)
{
    taskENTER_CRITICAL(&s_lock);
    if (s_pending_valid || s_active_valid) {
        bool same = (s_pending_valid && s_pending_client_id == client_id && s_pending_channel_id == channel_id) ||
                    (s_active_valid && s_active_client_id == client_id && s_active_channel_id == channel_id);
        bool accepted = same && !s_stopping;
        taskEXIT_CRITICAL(&s_lock);
        return accepted;
    }
    xEventGroupClearBits(s_events, STOP_BIT);
    s_stopping = false;
    s_pending_valid = true;
    s_pending_client_id = client_id;
    s_pending_channel_id = channel_id;
    taskEXIT_CRITICAL(&s_lock);

    xEventGroupSetBits(s_events, START_BIT);
    return true;
}

void cam_loop_stop(int client_id, uint32_t channel_id)
{
    bool stop_active = false;

    taskENTER_CRITICAL(&s_lock);
    if (s_pending_valid && s_pending_client_id == client_id && s_pending_channel_id == channel_id) {
        s_pending_valid = false;
    }
    if (s_active_valid && s_active_client_id == client_id && s_active_channel_id == channel_id) {
        s_stopping = true;
        stop_active = true;
    }
    taskEXIT_CRITICAL(&s_lock);

    if (stop_active) {
        xEventGroupSetBits(s_events, STOP_BIT);
    }
}
