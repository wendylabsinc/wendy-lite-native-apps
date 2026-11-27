#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Format of the composed sensor's samples. The data is still to be defined:
 * for now every sample is the 5 bytes "hello", sent every 2 s (0.5 Hz). */
#define COMPOSED_SENSOR_SCHEMA "composition"
#define COMPOSED_SENSOR_SAMPLE_BYTES 5
#define COMPOSED_SENSOR_PERIOD_MS 2000

/* Starts the internal task that will stream the samples once a stream is
 * requested. */
esp_err_t composed_sensor_loop_init(void);

/* Latches (client_id, channel_id) as the stream to run. Only the most
 * recent call matters if the task hasn't picked up a previous one yet; an
 * already-running stream is left alone until it stops on its own. */
void composed_sensor_loop_start(int client_id, uint32_t channel_id);

/* Stops the stream matching (client_id, channel_id) as soon as possible,
 * or cancels it if it was only latched and not yet started. No-op if
 * neither matches. */
void composed_sensor_loop_stop(int client_id, uint32_t channel_id);

#ifdef __cplusplus
}
#endif
