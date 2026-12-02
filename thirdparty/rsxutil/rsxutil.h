#pragma once

#include <rsx/rsx.h>
#include <rsx/gcm_sys.h>
#include <rsx/commands.h>
#include <sysutil/video.h>

#define FRAME_BUFFER_COUNT	2
#define DEFUALT_CB_SIZE		0x100000

extern videoResolution vResolution;
extern gcmContextData *context;

extern u32 curr_fb;
extern u32 first_fb;
extern u32 is_triple_buffered;

extern u32 display_width;
extern u32 display_height;

extern u32 depth_pitch;
extern u32 depth_offset;
extern u32 *depth_buffer;
extern u32 is_zcull_bound;
extern u32 is_depth_tiled;

extern u32 color_pitch;
extern u32 color_offset[FRAME_BUFFER_COUNT];
extern u32 *color_buffer[FRAME_BUFFER_COUNT];

extern f32 aspect_ratio;

void initVideoConfiguration(u32 requested_width, u32 requested_height);
void setRenderTarget(u32 index);
void setDrawEnv();
void initScreen(
	void *host_addr,
	u32 size,
	u32 requested_width,
	u32 requested_height);
void waitFlip();
void waitPendingFlip();
void flip();
void waitFinish();
u32 getZcullDepthSize(u32 pitch, u32 height);
u32 bindZcull(u32 offset, u32 width, u32 height, u32 aa_format);
void unbindZcull();