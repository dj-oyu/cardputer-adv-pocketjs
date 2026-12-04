#ifndef AYATSURI_POSE_TRACK_H
#define AYATSURI_POSE_TRACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* AYTR v1 owns no input bytes. Each interpolated pose keeps shared vertices
 * shared across material boundaries, with a depth and RGB565 colour per face. */
typedef struct ay_pose_track ay_pose_track;
typedef struct {
    uint16_t width,height,poses,loop_start,period_ms;
} ay_pose_track_info;
typedef struct {
    unsigned scale_percent,center_x,center_y;
} ay_pose_track_view;
typedef bool (*ay_pose_track_inflate)(void *,uint8_t *,size_t,const uint8_t *,size_t);

ay_pose_track *ay_pose_track_open(const uint8_t *bytes,size_t length,ay_pose_track_info *info);
ay_pose_track *ay_pose_track_open_with_inflate(const uint8_t *,size_t,ay_pose_track_info *,
                                              ay_pose_track_inflate,void *);
void ay_pose_track_close(ay_pose_track *);
bool ay_pose_track_render(ay_pose_track *,unsigned pose,uint16_t clear,uint16_t *pixels,size_t capacity);
bool ay_pose_track_render_view(ay_pose_track *,unsigned pose,const ay_pose_track_view *,
                              uint16_t clear,uint16_t *pixels,size_t capacity);

#endif
