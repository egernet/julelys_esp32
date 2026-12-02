#ifndef STREAM_RECEIVER_H
#define STREAM_RECEIVER_H

#include <stdint.h>

/* UDP port the manager streams frames to. */
#define STREAM_PORT 2412

/* Wire format, one packet per LED row:
 *
 *   offset  size  field
 *   0       2     frame_seq  (big endian, wraps at 65535)
 *   2       1     row        (0 .. NUMBER_OF_LINES-1)
 *   3       1     flags      (bit0 = last row of this frame)
 *   4       N*4   RGBW       (NUMBER_OF_LEDS_LINES * 4 bytes)
 *
 * A full 8x55 frame is 8 packets of 224 bytes (8x100 is 404 bytes), which keeps every packet
 * inside the 1500 byte MTU. Losing one packet costs a single row for a
 * single frame instead of the whole image.
 */
#define STREAM_HEADER_LEN 4
#define STREAM_FLAG_END_OF_FRAME 0x01

/* A packet more than this many frames behind the one being assembled is not
 * late, it is from a restarted sender. About 2 seconds at 30 FPS. */
#define STREAM_RESYNC_FRAMES 64

/* A 4 byte packet "JLST" on STREAM_PORT asks for the board's status. The
 * reply goes back to the sender as one line of JSON:
 *   {"version":"v1.2-3-gabc","rssi":-61,"channel":6,"fps":30,"stale":0,"partial":0,"heap":130184,"uptime":3600}
 * rssi is in dBm (0 when not connected); fps, stale and partial cover the last
 * 5 second report window, uptime is in seconds. */
#define STREAM_STATUS_REQUEST "JLST"
#define STREAM_STATUS_REQUEST_LEN 4

void startupStreamTask();

#endif /* STREAM_RECEIVER_H */
