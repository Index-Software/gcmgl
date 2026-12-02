#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <malloc.h>
#include <ppu-types.h>

#include <sysutil/video.h>

#include "rsxutil.h"

#define GCM_LABEL_INDEX		255

videoResolution vResolution;
gcmContextData *context = NULL;

u32 curr_fb = 0;
u32 first_fb = 1;
u32 is_triple_buffered = 0;

static u32 is_flip_pending = 0;

u32 display_width;
u32 display_height;

u32 depth_pitch;
u32 depth_offset;
u32 *depth_buffer;
u32 is_zcull_bound = 0;
u32 is_depth_tiled = 0;

u32 color_pitch;
u32 color_offset[FRAME_BUFFER_COUNT];
u32 *color_buffer[FRAME_BUFFER_COUNT];

f32 aspect_ratio;

static u32 sFallbackResolutionIds[] = {
	VIDEO_RESOLUTION_720,
	VIDEO_RESOLUTION_1080,
	VIDEO_RESOLUTION_960x1080,
	VIDEO_RESOLUTION_480,
	VIDEO_RESOLUTION_576
};
static size_t RESOLUTION_ID_COUNT =
	sizeof(sFallbackResolutionIds) / sizeof(u32);

static u32 sLabelVal = 1;

void waitFinish()
{
	rsxSetWriteBackendLabel(context, GCM_LABEL_INDEX, sLabelVal);
	rsxSetWaitLabel(context, GCM_LABEL_INDEX, sLabelVal);

	rsxFlushBuffer(context);

	while (*(vu32*)gcmGetLabelAddress(GCM_LABEL_INDEX) != sLabelVal)
		usleep(30);

	++sLabelVal;
}

void initVideoConfiguration(u32 requested_width, u32 requested_height)
{
    s32 rval = 0;
    s32 resId = 0;
	u32 preferredResolution = VIDEO_RESOLUTION_720;
	if (requested_height >= 1000)
	{
		preferredResolution = (requested_width > 960)
			? VIDEO_RESOLUTION_1080
			: VIDEO_RESOLUTION_960x1080;
	}
	else if (requested_height <= 480)
	{
		preferredResolution = VIDEO_RESOLUTION_480;
	}
	else if (requested_height <= 576)
	{
		preferredResolution = VIDEO_RESOLUTION_576;
	}
	bool foundResolution = false;

    for (size_t i = 0; i <= RESOLUTION_ID_COUNT; i++) {
		u32 candidateResolution = (i == 0)
			? preferredResolution
			: sFallbackResolutionIds[i - 1];
		if (i > 0 && candidateResolution == preferredResolution)
		{
			continue;
		}

        rval = videoGetResolutionAvailability(
			VIDEO_PRIMARY,
			candidateResolution,
			VIDEO_ASPECT_AUTO,
			0);
        if (rval != 1) continue;

        resId = candidateResolution;
        rval = videoGetResolution(resId, &vResolution);
		if (!rval)
		{
			foundResolution = true;
			break;
		}
    }

    if (!foundResolution)
    {
		printf("Error: no usable video resolution is available.\n");

        exit(1);
    }

    videoConfiguration config = {
        (u8)resId,
        VIDEO_BUFFER_FORMAT_XRGB,
        VIDEO_ASPECT_AUTO,
        {0,0,0,0,0,0,0,0,0},
        (u32)vResolution.width*4
    };

    rval = videoConfigure(VIDEO_PRIMARY, &config, NULL, 0);
    if(rval) {
        printf("Error: videoConfigure failed.\n");
        exit(1);
    }

    videoState state;

    rval = videoGetState(VIDEO_PRIMARY, 0, &state);
    switch(state.displayMode.aspect) {
        case VIDEO_ASPECT_4_3:
            aspect_ratio = 4.0f/3.0f;
            break;
        case VIDEO_ASPECT_16_9:
            aspect_ratio = 16.0f/9.0f;
            break;
        default:
            printf("unknown aspect ratio %x\n", state.displayMode.aspect);
            aspect_ratio = 16.0f/9.0f;
            break;
    }

    display_height = vResolution.height;
    display_width = vResolution.width;
}

void setRenderTarget(u32 index)
{
	gcmSurface sf;

	sf.colorFormat		= GCM_SURFACE_X8R8G8B8;
	sf.colorTarget		= GCM_SURFACE_TARGET_0;
	sf.colorLocation[0]	= GCM_LOCATION_RSX;
	sf.colorOffset[0]	= color_offset[index];
	sf.colorPitch[0]	= color_pitch;

	sf.colorLocation[1]	= GCM_LOCATION_RSX;
	sf.colorLocation[2]	= GCM_LOCATION_RSX;
	sf.colorLocation[3]	= GCM_LOCATION_RSX;
	sf.colorOffset[1]	= 0;
	sf.colorOffset[2]	= 0;
	sf.colorOffset[3]	= 0;
	sf.colorPitch[1]	= color_pitch;
	sf.colorPitch[2]	= color_pitch;
	sf.colorPitch[3]	= color_pitch;

	sf.depthFormat		= GCM_SURFACE_ZETA_Z24S8;
	sf.depthLocation	= GCM_LOCATION_RSX;
	sf.depthOffset		= depth_offset;
	sf.depthPitch		= depth_pitch;

	sf.type				= GCM_SURFACE_TYPE_LINEAR;
	sf.antiAlias		= GCM_SURFACE_CENTER_1;

	sf.width			= display_width;
	sf.height			= display_height;
	sf.x				= 0;
	sf.y				= 0;

	rsxSetSurface(context,&sf);
}

void setDrawEnv()
{
	rsxSetColorMask(context,GCM_COLOR_MASK_B |
							GCM_COLOR_MASK_G |
							GCM_COLOR_MASK_R |
							GCM_COLOR_MASK_A);

	rsxSetColorMaskMrt(context,0);

	u16 x,y,w,h;
	f32 min, max;
	f32 scale[4],offset[4];

	x = 0;
	y = 0;
	w = display_width;
	h = display_height;
	min = 0.0f;
	max = 1.0f;
	scale[0] = w*0.5f;
	scale[1] = h*-0.5f;
	scale[2] = (max - min)*0.5f;
	scale[3] = 0.0f;
	offset[0] = x + w*0.5f;
	offset[1] = y + h*0.5f;
	offset[2] = (max + min)*0.5f;
	offset[3] = 0.0f;

	rsxSetViewport(context,x, y, w, h, min, max, scale, offset);
	rsxSetScissor(context,x,y,w,h);

	rsxSetDepthTestEnable(context,GCM_TRUE);
	rsxSetDepthFunc(context,GCM_LESS);
	rsxSetShadeModel(context,GCM_SHADE_MODEL_SMOOTH);
	rsxSetDepthWriteEnable(context,1);
	rsxSetFrontFace(context,GCM_FRONTFACE_CCW);

	rsxSetCullFaceEnable(context, GCM_FALSE);

	rsxSetZMinMaxControl(context, 0, 1, 1);

	for (int i = 0; i < 8; ++i) {
		rsxSetViewportClip(context, i, display_width, display_height);
	}

	rsxSetUserClipPlaneControl(context,
							   GCM_USER_CLIP_PLANE_DISABLE,
							   GCM_USER_CLIP_PLANE_DISABLE,
							   GCM_USER_CLIP_PLANE_DISABLE,
							   GCM_USER_CLIP_PLANE_DISABLE,
							   GCM_USER_CLIP_PLANE_DISABLE,
							   GCM_USER_CLIP_PLANE_DISABLE);
}

u32 getZcullDepthSize(u32 pitch, u32 height)
{
	const u32 zcull_height = (height + GCM_ZCULL_ALIGN_HEIGHT - 1) &
		~(GCM_ZCULL_ALIGN_HEIGHT - 1);

	return (pitch*zcull_height + GCM_TILE_ALIGN_SIZE - 1) &
		~(GCM_TILE_ALIGN_SIZE - 1);
}

u32 bindZcull(u32 offset, u32 width, u32 height, u32 aa_format)
{
	const u32 zcull_width = (width + GCM_ZCULL_ALIGN_WIDTH - 1) &
		~(GCM_ZCULL_ALIGN_WIDTH - 1);
	const u32 zcull_height = (height + GCM_ZCULL_ALIGN_HEIGHT - 1) &
		~(GCM_ZCULL_ALIGN_HEIGHT - 1);

	is_zcull_bound = gcmBindZcull(
		0,
		offset,
		zcull_width,
		zcull_height,
		0,
		GCM_ZCULL_Z24S8,
		aa_format,
		GCM_ZCULL_LESS,
		GCM_ZCULL_LONES,
		GCM_SCULL_SFUNC_ALWAYS,
		0,
		0) == 0;

	return is_zcull_bound;
}

void unbindZcull()
{
	if (is_zcull_bound)
	{
		gcmUnbindZcull(0);
		is_zcull_bound = 0;
	}
}

static void initDepthBuffer()
{
	const u32 depth_size = getZcullDepthSize(depth_pitch, display_height);

	depth_buffer = (u32*)rsxMemalign(GCM_TILE_ALIGN_OFFSET, depth_size);
	rsxAddressToOffset(depth_buffer,&depth_offset);

	// Z-cull needs the depth buffer in a tile region with 64 multiple sizes
	is_zcull_bound = 0;
	is_depth_tiled = gcmSetTileInfo(
			0,
			GCM_LOCATION_RSX,
			depth_offset,
			depth_size,
			depth_pitch,
			GCM_COMPMODE_DISABLED,
			0,
			0) == 0 &&
		gcmBindTile(0) == 0;
	if (!is_depth_tiled)
	{
		return;
	}

	if (!bindZcull(
			depth_offset,
			display_width,
			display_height,
			GCM_SURFACE_CENTER_1))
	{
		gcmUnbindTile(0);
		is_depth_tiled = 0;
	}
}

void initScreen(
	void *host_addr,
	u32 size,
	u32 requested_width,
	u32 requested_height)
{
    u32 zs_depth = 4;
    u32 color_depth = 4;

	rsxInit(&context,DEFUALT_CB_SIZE,size,host_addr);

	initVideoConfiguration(requested_width, requested_height);

	waitFinish();

	gcmSetFlipMode(GCM_FLIP_VSYNC);

	color_pitch = display_width*color_depth;
	depth_pitch = gcmGetTiledPitchSize(display_width*zs_depth);
	if (depth_pitch < display_width*zs_depth)
	{
		depth_pitch = display_width*zs_depth;
	}

	for (u32 i=0;i < FRAME_BUFFER_COUNT;i++) {
		color_buffer[i] = (u32*)rsxMemalign(64,(display_height*color_pitch));
		rsxAddressToOffset(color_buffer[i],&color_offset[i]);
		gcmSetDisplayBuffer(i,color_offset[i],color_pitch,display_width,display_height);
	}

	initDepthBuffer();
}

void waitFlip()
{
	while(gcmGetFlipStatus()!=0)
		usleep(200);
	gcmResetFlipStatus();
}

void waitPendingFlip()
{
	if (is_flip_pending)
	{
		gcmSetWaitFlip(context);
		is_flip_pending = 0;
	}
}

void flip()
{
	//if(!first_fb) waitFlip();
	//else gcmResetFlipStatus();
	rsxFlushBuffer(context);

	gcmSetFlip(context, curr_fb);
	rsxFlushBuffer(context);

	is_flip_pending = 1;
	if (!is_triple_buffered)
	{
		waitPendingFlip();
	}
	//rsxFlushBuffer(context);

	curr_fb ^= 1;
	setRenderTarget(curr_fb);

	first_fb = 0;
}