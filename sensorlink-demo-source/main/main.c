#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"
#include "frames.h"

#include "wendy_core.h"
#include "wendy_com.h"

#include "audio_loop.h"
#include "video_loop.h"

#define CAMERA_CHANNEL_ID 0
#define AUDIO_CHANNEL_ID 1

static const char *TAG = "main";

static enum wcom_sensor_link_result sensor_link_get_manifest(struct wcom_sensor_descriptor *sensors,
                                                               size_t max_sensors,
                                                               size_t *sensor_count)
{
    *sensor_count = 0;

    // The frames embedded by tools/gen-frames.sh, advertised as a camera.
    if (*sensor_count < max_sensors) {
        sensors[(*sensor_count)++] = (struct wcom_sensor_descriptor){
            .channel_id = CAMERA_CHANNEL_ID,
            .input_id = 0,
            .name = "camera",
            .format_kind = WCOM_SENSOR_FORMAT_VIDEO,
            .format.video = {
                .codec = wendy_lite_sensorlink_VideoFormat_Codec_MJPEG,
                .width = 800,
                .height = 600,
                .fps = 0,
            },
        };
    }

    // The 800 Hz test tone computed by audio_loop. A separate input, so it
    // can stream alongside the camera.
    if (*sensor_count < max_sensors) {
        sensors[(*sensor_count)++] = (struct wcom_sensor_descriptor){
            .channel_id = AUDIO_CHANNEL_ID,
            .input_id = 1,
            .name = "tone",
            .format_kind = WCOM_SENSOR_FORMAT_AUDIO,
            .format.audio = {
                .codec = wendy_lite_sensorlink_AudioFormat_Codec_PCM_S16LE,
                .sample_rate = AUDIO_SAMPLE_RATE_HZ,
                .channels = AUDIO_CHANNELS,
            },
        };
    }

    return WCOM_SENSOR_LINK_OK;
}

static bool all_channels_known(const uint32_t *channel_ids, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (channel_ids[i] != CAMERA_CHANNEL_ID && channel_ids[i] != AUDIO_CHANNEL_ID) {
            return false;
        }
    }
    return true;
}

static enum wcom_sensor_link_result sensor_link_subscribe(int client_id, const uint32_t *channel_ids, size_t count)
{
    // Check the whole request first, so a refused one starts nothing.
    if (!all_channels_known(channel_ids, count)) {
        return WCOM_SENSOR_LINK_FAIL;
    }
    for (size_t i = 0; i < count; i++) {
        if (channel_ids[i] == CAMERA_CHANNEL_ID) {
            video_loop_start(client_id, channel_ids[i]);
        } else {
            audio_loop_start(client_id, channel_ids[i]);
        }
    }
    return WCOM_SENSOR_LINK_OK;
}

static enum wcom_sensor_link_result sensor_link_unsubscribe(int client_id, const uint32_t *channel_ids, size_t count)
{
    if (!all_channels_known(channel_ids, count)) {
        return WCOM_SENSOR_LINK_FAIL;
    }
    for (size_t i = 0; i < count; i++) {
        if (channel_ids[i] == CAMERA_CHANNEL_ID) {
            video_loop_stop(client_id, channel_ids[i]);
        } else {
            audio_loop_stop(client_id, channel_ids[i]);
        }
    }
    return WCOM_SENSOR_LINK_OK;
}

static void sensor_link_disconnected(int client_id)
{
    video_loop_stop(client_id, CAMERA_CHANNEL_ID);
    audio_loop_stop(client_id, AUDIO_CHANNEL_ID);
}

static const struct wcom_sensor_link_delegate sensor_link_delegate = {
    .on_sensor_link_get_manifest = sensor_link_get_manifest,
    .on_sensor_link_subscribe = sensor_link_subscribe,
    .on_sensor_link_unsubscribe = sensor_link_unsubscribe,
    .on_sensor_link_disconnected = sensor_link_disconnected,
};

// Walks the frames embedded by EMBED_FILES. Every JPEG must open with the
// SOI marker 0xFF 0xD8, so this also proves the linker symbols resolved to
// the right offsets and that flash .rodata is readable as-is.
static void log_frames(void)
{
    for (size_t i = 0; i < frames_count(); i++) {
        struct frame_span f = frames_get(i);
        if (f.data == NULL || f.size < 2) {
            ESP_LOGE(TAG, "frame %u is missing", (unsigned)i);
            continue;
        }
        ESP_LOGI(TAG, "frame %u: %u bytes, starts %02x %02x%s",
                 (unsigned)i, (unsigned)f.size, f.data[0], f.data[1],
                 (f.data[0] == 0xFF && f.data[1] == 0xD8) ? "" : " -- not a JPEG!");
    }
}

void app_main(void)
{
    // The loops must be up before wendy_core_init(): from then on a client
    // can subscribe, and subscribing starts them.
    ESP_ERROR_CHECK(video_loop_init());
    ESP_ERROR_CHECK(audio_loop_init());

    wendy_core_register_sensor_link_source(&sensor_link_delegate);
    ESP_ERROR_CHECK(wendy_core_init());

    log_frames();

    // Nothing left to do here. The loops run in their own tasks, and
    // returning from app_main ends only this one.
}
