# SensorLink Demo Source

Wendy Lite native app written in C that acts as a SensorLink source. It
advertises four channels -- video, audio and two sensors -- and streams them to
any SensorLink client that subscribes. It needs no camera, microphone or sensor
hardware. The video is four JPEG test frames, embedded in the firmware image
and sent as MJPEG. The audio is an 800 Hz test tone, computed at boot. The
sensors send a synthetic temperature and a placeholder sample.

Use it as a starting point for your own SensorLink source, or to test a
SensorLink client without the hardware.

## Supported boards

The app uses no board-specific I/O, so it runs on any board Wendy Lite
supports. The board comes from `sdkconfig.defaults.wendy`, which the Wendy CLI
generates. As committed, it is `seeed_xiao`, an ESP32-S3.

## Building

```sh
wendy run
```

## Viewing and listening

After enrolling the device, view the camera channel with the Wendy CLI:

```sh
wendy device camera view --device wendy-lite:<device-hostname>.local
```

Listen to the audio channel:

```sh
wendy device audio listen --device wendy-lite:<device-hostname>.local --id 1
```

`wendy device audio list` shows the audio channels. To save the raw PCM instead
of playing it, add `--stdout > tone.s16le`.

## Streaming

`app_main` registers a SensorLink source delegate with
`wendy_core_register_sensor_link_source()`. Its manifest advertises four
channels:

| Channel | Name          | Format                                                             |
|---------|---------------|--------------------------------------------------------------------|
| 0       | `camera`      | MJPEG video, 800x600                                               |
| 1       | `tone`        | PCM_S16LE audio, 16 kHz, mono                                      |
| 2       | `temperature` | sensor, schema `wendy.temperature.celsius.f32le.v1`, 1 Hz, 4 bytes |
| 3       | `composed`    | sensor, schema `composition`, every 2 s, 5 bytes                   |

Each channel is a separate input, so a client can stream any of them at once.
wendy_core holds at most four streams (`WCOM_SENSOR_MAX_STREAMS`), counting
every client: one client can stream all four channels, but a fifth stream has
its begin refused until a slot frees. The camera is not paced: it sends as fast
as the link allows. On Wi-Fi that leaves the tone short, and it drops audio
(see [Test tone](#test-tone)). Subscribing to any other channel fails, and a
request that names one starts nothing.

Each channel has its own loop, in its own task: `video_loop` for channel 0,
`audio_loop` for channel 1, `simple_sensor_loop` for channel 2 and
`composed_sensor_loop` for channel 3. On subscribe, the loop opens the stream with
`wendy_core_sensor_stream_begin()`. If the stream is refused, it logs a warning
and waits for the next subscription. Otherwise it pushes buffers through
`wendy_core_sensor_stream_push()`, one in flight at a time. An unsubscribe or a
dropped client stops the loop. It then closes the stream with
`wendy_core_sensor_stream_end()` and waits for the close to complete, so a quick
resubscribe always starts a new stream.

`video_loop` pushes frames as fast as the link takes them, cycling through the
four embedded images.

`video_capture` stands in for a camera driver: it exposes the interface a real
one would, but serves the embedded frames instead of an image sensor, handing
out the next one on every capture. Nothing above it knows the difference --
`video_loop` streams whatever it is given, and would drive a real sensor
unchanged.

Frames are never copied. `video_capture_retrieve_jpeg_frame()` hands out a
pointer to where the frame already lives, and every successful call must be
paired with exactly one `video_capture_release_frame()`. Here that release does
nothing -- the frames are in flash and there is nothing to give back -- but
honouring the pairing is what keeps the same caller correct against a real
camera, whose frames must go back to the driver.

## Test tone

`audio_loop` streams an 800 Hz sine at about -6 dBFS. At 16 kHz, one period is
exactly 20 samples. So `audio_loop_init()` computes one 20 ms buffer of 320
samples at boot, which is exactly 16 periods. The buffer ends where it starts,
so sending it over and over gives a continuous tone, with no click between
buffers. Every push points at the same buffer, and nothing is copied.

A microphone delivers samples in real time. A computed tone has to pace itself,
or it would flood the link. The loop pushes one buffer every 20 ms, on a
schedule counted from the start of the stream, so a late wakeup never adds up
to drift. Each buffer's `ts_us` is the time of its first sample. If the link
stalls and the loop falls more than 100 ms behind, the loop drops the late
audio instead of sending a burst to catch up, as a microphone would lose
samples. It logs a warning at most once a second while this goes on.

To change the tone, edit `AUDIO_TONE_HZ` in
[main/audio_loop.c](main/audio_loop.c). The build fails if the buffer does not
hold a whole number of periods of the new frequency.

## Sensor channels

Both sensor channels send one sample per frame, as soon as it is taken: the
first right after subscribe, then one per period on a schedule counted from
the start of the stream. Each frame's `ts_us` is the time its sample was taken.
If the link stalls past the next sample, the loop skips the missed samples
instead of sending them in a burst, and logs a warning.

`simple_sensor_loop` (channel 2) sends a temperature once a second, in the
standard Wendy schema `wendy.temperature.celsius.f32le.v1`: one little-endian
float32 in degrees Celsius. The value is synthetic, a slow drift of ±1.5 °C
around 22 °C, one cycle a minute. It follows the boot clock, so the curve
carries on where it was across resubscribes.

`composed_sensor_loop` (channel 3) is a placeholder for data that is still to
be defined. Its schema is `composition`, and for now every sample is the 5
bytes `hello`, without a terminating NUL, sent every 2 s. The manifest gives it
`rate_hz` 0: the field is a whole number, so 0.5 Hz cannot be stated, and 0 is
the value for a source with no integer rate. The real period is
`COMPOSED_SENSOR_PERIOD_MS` in
[main/composed_sensor_loop.h](main/composed_sensor_loop.h).

## Embedded frames

`main/frames/frame_0.jpg` .. `frame_3.jpg` are 800x600 SMPTE colour bars,
generated by GStreamer and embedded via `EMBED_FILES` in
[main/CMakeLists.txt](main/CMakeLists.txt). They are committed on purpose, so
building this project never requires GStreamer.

To regenerate them (only needed when changing the pattern, geometry or quality):

```sh
./tools/gen-frames.sh
```

JPEG quality is hardcoded at 65, which puts each frame at ~29 kB -- smpte needs
a quality well below jpegenc's default of 85 to stay inside the 30 kB budget.
`PATTERN`, `QUALITY`, `WIDTH`, `HEIGHT`, `FRAME_COUNT` and `MAX_BYTES` are knobs
at the top of the script. It prints the size of every frame it wrote and exits
non-zero if any of them busts the budget.

Access the frames from C via [main/frames.h](main/frames.h):

```c
#include "frames.h"

for (size_t i = 0; i < frames_count(); i++) {
    struct frame_span f = frames_get(i);
    // f.data points into memory-mapped flash, f.size is the JPEG length.
    // Valid for the lifetime of the app -- do not free it.
}
```

`frames_get()` returns an empty span (`{NULL, 0}`) for an out-of-range index.
`app_main` logs each frame's size and SOI marker at boot as a smoke test.
