//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#include "GCMRenderer.h"
#include "GCMBatchRenderer.h"
#include "dbg.h"
#include "utils/Utils.h"
#include "utils/UtlMemory.h"
#include "mathsfury/Maths.h"
#include "mathsfury/Vector4.h"
#include <stdio.h>
#include <string.h>
#include <sys/memory.h>
#include <unistd.h>
#include <sysutil/sysutil.h>

#ifdef SIMD_ENABLED
#include <altivec.h>
#undef pixel
#undef bool
#endif // SIMD_ENABLED

#ifdef PS3_SPU_ENABLED
#include "platform/ps3/spu/SPUCommon.h"
#include "spu/SPUBatchTransformManager.h"
#endif // PS3_SPU_ENABLED

static const uint32 s_MaxFrameLatency = 2;
static const uint32 s_ReadbackLabelIndex = 252;
static const uint32 s_FlipLabelIndex = 254;
static const uint32 s_SRGBWriteLabelIndex = 253;
static const uint32 s_StaticHeapSize = 96 * 1024 * 1024;
static const uint32 s_DynamicHeapSize = 16 * 1024 * 1024;
static const uint32 s_VertexAttributeCount = 16;
static const uint32 s_AllVertexAttributeSlots = (1u << s_VertexAttributeCount) - 1;
static const uint8 s_SRGBWriteTextureSlot = 6;
static const uint32 s_MaxMSAASampleCount = 2;
static const uint32 s_ReadbackHeapSize = 4 * 1024 * 1024;
static const uint32 s_MaxTransferLines = 2047;
static const uint32 s_MaxInstancesPerDraw = 1024;
static const uint32 s_MaxReplicatedIndexBytes = 2 * 1024 * 1024;
static const uint32 s_MaxTotalReplicatedIndexBytes = 24 * 1024 * 1024;
static const uint8 s_VertexDataTypeS16Norm = 1;
static const uint8 s_VertexDataTypeF16 = 3;
static const uint8 s_MultisampleDepthTileIndex = 1;

static uint32 GetSwizzledTexelIndex(uint32 x, uint32 y, uint32 log2Size)
{
	uint32 index = 0;
	for (uint32 bit = 0; bit < log2Size; bit++)
	{
		index |= ((x >> bit) & 1) << (2 * bit);
		index |= ((y >> bit) & 1) << (2 * bit + 1);
	}

	return index;
}

static void ConvertTexelToARGB8(
	TextureFormat_t::Enum format,
	const uint8* pSrc,
	uint32 index,
	uint8* pDst)
{
	switch (format)
	{
		case TextureFormat_t::R8:
			pDst[0] = 255;
			pDst[1] = 0;
			pDst[2] = 0;
			pDst[3] = pSrc[index];

			break;
		case TextureFormat_t::RG8:
			pDst[0] = 255;
			pDst[1] = 0;
			pDst[2] = pSrc[index * 2];
			pDst[3] = pSrc[index * 2 + 1];

			break;
		case TextureFormat_t::RGB8:
			pDst[0] = 255;
			pDst[1] = pSrc[index * 3];
			pDst[2] = pSrc[index * 3 + 1];
			pDst[3] = pSrc[index * 3 + 2];

			break;
		case TextureFormat_t::RGBA8:
		case TextureFormat_t::SRGBA8:
			pDst[0] = pSrc[index * 4 + 3];
			pDst[1] = pSrc[index * 4];
			pDst[2] = pSrc[index * 4 + 1];
			pDst[3] = pSrc[index * 4 + 2];

			break;
		default:
			memcpy(pDst, pSrc + index * 4, 4);

			break;
	}
}

static void WriteSquareTextureLevel(
	TextureFormat_t::Enum format,
	const uint8* pSrc,
	uint32 size,
	bool isSwizzled,
	uint8* pDst)
{
	const uint32 log2Size = CMaths::Log2(size);
	for (uint32 y = 0; y < size; y++)
	{
		for (uint32 x = 0; x < size; x++)
		{
			const uint32 srcIndex = y * size + x;
			const uint32 dstIndex = isSwizzled
				? GetSwizzledTexelIndex(x, y, log2Size)
				: srcIndex;

			ConvertTexelToARGB8(format, pSrc, srcIndex, pDst + dstIndex * 4);
		}
	}
}

static void WriteSwizzledLevel(
	const uint8* pSrc,
	uint32 size,
	CUtlVector<uint32>& spread,
	uint8* pDst)
{
	spread.SetCount(static_cast<int32>(size));

	uint32 value = 0;
	for (uint32 i = 0; i < size; i++)
	{
		spread[static_cast<int32>(i)] = value;
		value = ((value | 0xAAAAAAAAu) + 1) & 0x55555555u;
	}

	for (uint32 y = 0; y < size; y++)
	{
		const uint32 rowBits = spread[static_cast<int32>(y)] << 1;
		for (uint32 x = 0; x < size; x++)
		{
			const uint32 dstIndex = spread[static_cast<int32>(x)] | rowBits;
			memcpy(pDst + dstIndex * 4, pSrc + (y * size + x) * 4, 4);
		}
	}
}

static void WriteLinearLevel(
	const uint8* pSrc,
	uint32 width,
	uint32 height,
	uint32 pitch,
	uint8* pDst)
{
	for (uint32 y = 0; y < height; y++)
	{
		memcpy(pDst, pSrc, width * 4);
		pSrc += width * 4;
		pDst += pitch;
	}
}

static void WriteTextureLevel(
	TextureFormat_t::Enum format,
	const uint8* pSrc,
	uint32 width,
	uint32 height,
	uint32 pitch,
	uint8* pDst)
{
	for (uint32 y = 0; y < height; y++)
	{
		for (uint32 x = 0; x < width; x++)
		{
			ConvertTexelToARGB8(format, pSrc, y * width + x, pDst + x * 4);
		}

		pDst += pitch;
	}
}

// 2x2 box filter to half size, an odd last row or column is dropped
static void DownsampleTexels(
	const uint8* pSrc,
	uint32 srcWidth,
	uint32 srcHeight,
	uint32 channelCount,
	uint8* pDst)
{
	const uint32 dstWidth = srcWidth > 1 ? srcWidth / 2 : 1;
	const uint32 dstHeight = srcHeight > 1 ? srcHeight / 2 : 1;
	const uint32 stepX = srcWidth > 1 ? channelCount : 0;
	const uint32 stepY = srcHeight > 1 ? srcWidth * channelCount : 0;
	for (uint32 y = 0; y < dstHeight; y++)
	{
		for (uint32 x = 0; x < dstWidth; x++)
		{
			const uint8* pTexel = pSrc +
				(y * 2 * srcWidth + x * 2) * channelCount;
			for (uint32 i = 0; i < channelCount; i++)
			{
				const uint32 sum = pTexel[i] + pTexel[i + stepX] +
					pTexel[i + stepY] + pTexel[i + stepY + stepX];
				*pDst++ = static_cast<uint8>((sum + 2) / 4);
			}
		}
	}
}

static uint8 GetGCMMaxAniso(uint32 anisoLevel)
{
	if (anisoLevel >= 16) return GCM_TEXTURE_MAX_ANISO_16;
	if (anisoLevel >= 12) return GCM_TEXTURE_MAX_ANISO_12;
	if (anisoLevel >= 10) return GCM_TEXTURE_MAX_ANISO_10;
	if (anisoLevel >= 8) return GCM_TEXTURE_MAX_ANISO_8;
	if (anisoLevel >= 6) return GCM_TEXTURE_MAX_ANISO_6;
	if (anisoLevel >= 4) return GCM_TEXTURE_MAX_ANISO_4;
	if (anisoLevel >= 2) return GCM_TEXTURE_MAX_ANISO_2;

	return GCM_TEXTURE_MAX_ANISO_1;
}

static void EnableZcull()
{
	rsxSetZCullControl(context, GCM_ZCULL_LESS, GCM_ZCULL_LONES);
	rsxSetSCullControl(context, GCM_SCULL_SFUNC_ALWAYS, 0, 0);
	rsxSetZCullEnable(context, GCM_TRUE, GCM_FALSE);
}

static bool HasCommonUniform(
	const UniformBlockLayout_t& layoutA,
	const UniformBlockLayout_t& layoutB)
{
	for (int32 i = 0; i < layoutA.m_UniformNames.Count(); i++)
	{
		for (int32 j = 0; j < layoutB.m_UniformNames.Count(); j++)
		{
			if (layoutA.m_UniformNames[i] == layoutB.m_UniformNames[j])
			{
				return true;
			}
		}
	}

	return false;
}

CGCMRenderer::CGCMRenderer() :
#ifdef PS3_SPU_ENABLED
	m_pSPUBatchTransformManager(GCMGL_NULL),
#endif // PS3_SPU_ENABLED
	m_pHostAddr(GCMGL_NULL),
	m_pMultisampleColor(GCMGL_NULL),
	m_pMultisampleDepth(GCMGL_NULL),
	m_HostSize(0),
	m_StagingIndex(0),
	m_hVertexConstantsProgram(0),
	m_BaseVertex(0),
	m_BoundAttributeSlots(0),
	m_IsTextureCacheDirty(true),
	m_IsVertexCacheDirty(true),
	m_MaxFrameLatency(s_MaxFrameLatency),
	m_FrameCount(0),
	m_SRGBWriteCount(0),
	m_MSAASampleCount(1),
	m_hIntermediateTarget(0),
	m_CullMode(CullMode_t::Back),
	m_HasPendingFrames(false),
	m_IsIntermediateActive(false),
	m_HasIntermediateFailed(false),
	m_IsMultisampleDepthTiled(false),
	m_IsMultisampleEnabled(false),
	m_IsAlphaToCoverageEnabled(false),
	m_BufferBytes(0),
	m_TextureBytes(0),
	m_RenderTargetBytes(0),
	m_MultisampleBytes(0),
	m_ReplicatedIndexBytes(0),
	m_ReadbackSequence(0)
{
	memset(&m_PostProcessState, 0, sizeof(m_PostProcessState));
	memset(&m_MultisampleSurface, 0, sizeof(m_MultisampleSurface));
}

CGCMRenderer::~CGCMRenderer()
{
	Shutdown();
}

bool CGCMRenderer::Init(const RendererDesc_t& rendererDesc)
{
	m_HostSize = 1024 * 1024 * 32; // 32MB
	sys_mem_addr_t hostAddr;
	if (sysMemoryAllocate(m_HostSize, SYS_MEMORY_PAGE_SIZE_1M, &hostAddr) != 0)
	{
		Error("[CGCMRenderer] Failed to allocate host memory\n");

		return false;
	}

	m_pHostAddr = reinterpret_cast<void*>(hostAddr);
	initScreen(
		m_pHostAddr,
		m_HostSize,
		rendererDesc.m_Width,
		rendererDesc.m_Height);

	gcmSetFlipMode(rendererDesc.m_IsVSync ? GCM_FLIP_VSYNC : GCM_FLIP_HSYNC);

	m_MaxFrameLatency = rendererDesc.m_MaxFrameLatency;
	if (m_MaxFrameLatency == 0 || m_MaxFrameLatency > s_MaxFrameLatency)
	{
		m_MaxFrameLatency = s_MaxFrameLatency;
	}
	m_FrameCount = 0;
	*reinterpret_cast<vu32*>(gcmGetLabelAddress(s_ReadbackLabelIndex)) = 0;
	*reinterpret_cast<vu32*>(gcmGetLabelAddress(s_FlipLabelIndex)) = 0;
	*reinterpret_cast<vu32*>(gcmGetLabelAddress(s_SRGBWriteLabelIndex)) = 0;
	m_ReadbackSequence = 0;
	m_SRGBWriteCount = 0;

	rsxSetColorMask(
		context,
		GCM_COLOR_MASK_B |
		GCM_COLOR_MASK_G |
		GCM_COLOR_MASK_R |
		GCM_COLOR_MASK_A);

	rsxSetColorMaskMrt(context, 0);

	if (is_zcull_bound)
	{
		EnableZcull();
	}
	else
	{
		Warning("[CGCMRenderer] Failed to bind Z-cull to the depth buffer\n");
	}

	m_Viewport.m_X = 0.0f;
	m_Viewport.m_Y = 0.0f;
	m_Viewport.m_Width = float32(display_width);
	m_Viewport.m_Height = float32(display_height);
	m_Viewport.m_MinDepth = 0.0f;
	m_Viewport.m_MaxDepth = 1.0f;

	m_ViewportScale[0] = m_Viewport.m_Width * 0.5f;
	m_ViewportScale[1] = m_Viewport.m_Height * -0.5f;
	m_ViewportScale[2] = (m_Viewport.m_MaxDepth - m_Viewport.m_MinDepth) * 0.5f;
	m_ViewportScale[3] = 0.0f;
	m_ViewportOffset[0] = m_Viewport.m_X + m_Viewport.m_Width * 0.5f;
	m_ViewportOffset[1] = m_Viewport.m_Y + m_Viewport.m_Height * 0.5f;
	m_ViewportOffset[2] = (m_Viewport.m_MaxDepth + m_Viewport.m_MinDepth) * 0.5f;
	m_ViewportOffset[3] = 0.0f;

	SetViewport(m_Viewport);

	SetScissor(Rect_t(0, 0, display_width, display_height));

	DepthStencilState_t depthStencilState;
	depthStencilState.m_IsDepthTest = true;
	depthStencilState.m_IsDepthWrite = true;
	SetDepthStencilState(depthStencilState);

	rsxSetShadeModel(context, GCM_SHADE_MODEL_SMOOTH);
	rsxSetFrontFace(context, GCM_FRONTFACE_CCW);

	SetCullMode(CullMode_t::Back);

	rsxSetZMinMaxControl(context, 0, 1, 1);

	for (int32 i = 0; i < 8; i++)
	{
		rsxSetViewportClip(
			context,
			i,
			display_width,
			display_height);
	}

	rsxSetUserClipPlaneControl(
		context,
		GCM_USER_CLIP_PLANE_DISABLE,
		GCM_USER_CLIP_PLANE_DISABLE,
		GCM_USER_CLIP_PLANE_DISABLE,
		GCM_USER_CLIP_PLANE_DISABLE,
		GCM_USER_CLIP_PLANE_DISABLE,
		GCM_USER_CLIP_PLANE_DISABLE);

	SetEnvironment();

	setRenderTarget(curr_fb);

#ifdef PS3_SPU_ENABLED
	void* pSPUBatchTransformManagerMemory = CUtlMemory::Alloc(
		sizeof(CSPUBatchTransformManager));
	if (pSPUBatchTransformManagerMemory)
	{
		m_pSPUBatchTransformManager =
			new(pSPUBatchTransformManagerMemory) CSPUBatchTransformManager();
		if (!m_pSPUBatchTransformManager->Init())
		{
			m_pSPUBatchTransformManager->~CSPUBatchTransformManager();
			CUtlMemory::Free(pSPUBatchTransformManagerMemory);
			m_pSPUBatchTransformManager = GCMGL_NULL;
		}
	}

#endif // PS3_SPU_ENABLED

	if (!m_StaticHeap.Init(s_StaticHeapSize))
	{
		Error("[CGCMRenderer] Failed to allocate static heap\n");

		return false;
	}

	if (!m_DynamicHeap.Init(s_DynamicHeapSize))
	{
		Error("[CGCMRenderer] Failed to allocate dynamic heap\n");

		return false;
	}

	m_PostProcessState = CGCMPostProcessingRenderer::InitState(m_StaticHeap);

	return true;
}

void CGCMRenderer::Shutdown()
{
	if (!m_pHostAddr) return;

#ifdef PS3_SPU_ENABLED
	if (m_pSPUBatchTransformManager)
	{
		m_pSPUBatchTransformManager->Shutdown();
		m_pSPUBatchTransformManager->~CSPUBatchTransformManager();
		CUtlMemory::Free(m_pSPUBatchTransformManager);
		m_pSPUBatchTransformManager = GCMGL_NULL;
	}

#endif // PS3_SPU_ENABLED

	rsxFlushBuffer(context);
	waitFinish();
	m_FrameCount = 0;

	m_Readbacks.RemoveAll();
	m_PendingReadbackFrees.RemoveAll();
	m_ReadbackHeap.Shutdown();
	m_ReadbackSequence = 0;

	DestroyMultisampleTarget();
	m_MSAASampleCount = 1;

	CGCMPostProcessingRenderer::ShutdownState(m_PostProcessState, m_StaticHeap);

	for (uint32 i = 0; i < 2; i++)
	{
		if (m_StagingVertexBuffer[i].m_pPtr)
		{
			m_DynamicHeap.Free(m_StagingVertexBuffer[i].m_Alloc);
			m_StagingVertexBuffer[i].m_pPtr = GCMGL_NULL;
		}
		if (m_StagingIndexBuffer[i].m_pPtr)
		{
			m_DynamicHeap.Free(m_StagingIndexBuffer[i].m_Alloc);
			m_StagingIndexBuffer[i].m_pPtr = GCMGL_NULL;
		}
	}

	for (int32 i = m_TextureResources.FirstInorder();
		m_TextureResources.IsValidIndex(i);
		i = m_TextureResources.NextInorder(i))
	{
		TextureResource_t& textureResource = m_TextureResources.Element(i);
		if (textureResource.m_pBuffer)
		{
			m_StaticHeap.Free(textureResource.m_Alloc);
		}
	}
	m_TextureResources.RemoveAll();

	for (int32 i = m_ProgramResources.FirstInorder();
		m_ProgramResources.IsValidIndex(i);
		i = m_ProgramResources.NextInorder(i))
	{
		ProgramResource_t& programResource = m_ProgramResources.Element(i);
		if (programResource.m_pFragmentProgramAligned)
		{
			m_StaticHeap.Free(programResource.m_FragmentProgramAlloc);
		}
		if (programResource.m_pFragmentProgramBuffer)
		{
			m_StaticHeap.Free(programResource.m_FragmentProgramBufferAlloc);
		}
		if (programResource.m_pVertexProgramAligned)
		{
			CUtlMemory::AlignedFree(programResource.m_pVertexProgramAligned);
		}
	}
	m_ProgramResources.RemoveAll();

	m_RenderTargetResources.RemoveAll();
	m_hIntermediateTarget = 0;
	m_IsIntermediateActive = false;
	m_HasIntermediateFailed = false;


	for (int32 i = m_BufferResources.FirstInorder();
		m_BufferResources.IsValidIndex(i);
		i = m_BufferResources.NextInorder(i))
	{
		BufferResource_t& bufferResource = m_BufferResources.Element(i);

		bool isStaging = false;
		for (int32 j = 0; j < 2; j++)
		{
			if (bufferResource.m_pPtr == m_StagingVertexBuffer[j].m_pPtr ||
				bufferResource.m_pPtr == m_StagingIndexBuffer[j].m_pPtr)
			{
				isStaging = true;

				break;
			}
		}

		if (isStaging)
		{
			continue;
		}

		FreeBufferMemory(bufferResource);
	}
	m_BufferResources.RemoveAll();

	ClearShaderCache();

	m_DynamicHeap.Shutdown();
	m_StaticHeap.Shutdown();

	m_BufferBytes = 0;
	m_TextureBytes = 0;
	m_RenderTargetBytes = 0;
	m_MultisampleBytes = 0;
	m_ReplicatedIndexCache.RemoveAll();
	m_ReplicatedIndexBytes = 0;

	m_pHostAddr = GCMGL_NULL;
	m_HostSize = 0;
}

void CGCMRenderer::SetEnvironment()
{
	rsxSetColorMask(context,
		GCM_COLOR_MASK_B |
		GCM_COLOR_MASK_G |
		GCM_COLOR_MASK_R |
		GCM_COLOR_MASK_A);

	rsxSetColorMaskMrt(context, 0);

	SetViewport(m_Viewport);

	DepthStencilState_t depthStencilState;
	depthStencilState.m_IsDepthTest = true;
	depthStencilState.m_IsDepthWrite = true;
	SetDepthStencilState(depthStencilState);

	rsxSetFrontFace(context, GCM_FRONTFACE_CCW);

	SetCullMode(CullMode_t::Back);
}

void CGCMRenderer::BeginFrame()
{
	m_IsIntermediateActive = false;
	SetMultisampleEnabled(false);

	const uint32 framesInFlight = m_MaxFrameLatency - 1;
	if (m_FrameCount > framesInFlight)
	{
		WaitFrame(m_FrameCount - framesInFlight);
	}
	m_HasPendingFrames = framesInFlight > 0 && m_FrameCount > 0;

	m_StateDirtyFlags = StateDirtyFlags_t::All;
	m_BoundAttributeSlots = s_AllVertexAttributeSlots;

	m_IsTextureCacheDirty = true;
	m_IsVertexCacheDirty = true;

	SetEnvironment();

	if (m_PostProcessState.m_pVertexProgram &&
		m_PostProcessState.m_pQuadVertices &&
		m_PostProcessState.m_pFragmentProgramBuffer)
	{
		CGCMPostProcessingRenderer::Begin(m_PostProcessState);
	}
	else
	{
		waitPendingFlip();
		setRenderTarget(curr_fb);
	}
}

void CGCMRenderer::EndFrame()
{
	SetMultisampleEnabled(false);

	if (m_PostProcessState.m_pVertexProgram &&
		m_PostProcessState.m_pQuadVertices &&
		m_PostProcessState.m_pFragmentProgramBuffer)
	{
		waitPendingFlip();
		CGCMPostProcessingRenderer::End(m_PostProcessState, m_Stats);
	}

	m_hVertexConstantsProgram = 0;

	flip();
	m_FrameCount++;
	rsxSetWriteBackendLabel(context, s_FlipLabelIndex, m_FrameCount);
	rsxFlushBuffer(context);
}

uint32 CGCMRenderer::GetMaxFrameLatency() const
{
	return m_MaxFrameLatency;
}

void CGCMRenderer::Clear(
	uint32 clearFlags,
	const CColor& color,
	float32 depth,
	uint32 stencil)
{
	uint32 gcmClearFlags = 0;
	if (clearFlags & ClearColor)
	{
		rsxSetClearColor(
			context,
			CColor::PackARGB(color));
		gcmClearFlags |= GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A;
	}

	if (clearFlags & ClearDepth)
	{
		rsxSetDepthWriteEnable(context, GCM_TRUE);
		rsxSetClearDepthStencil(
			context,
			static_cast<uint32>(depth * 0xFFFFFF) << 8 | stencil);
		gcmClearFlags |= GCM_CLEAR_Z;

		if (is_zcull_bound)
		{
			rsxSetClearZCullSurface(context, GCM_TRUE, GCM_FALSE);
		}
	}

	if (clearFlags & ClearStencil)
	{
		gcmClearFlags |= GCM_CLEAR_S;
	}

	rsxClearSurface(context, gcmClearFlags);

	if (clearFlags & ClearDepth)
	{
		rsxSetDepthWriteEnable(
			context,
			m_PipelineState.m_DepthStencilState.m_IsDepthWrite ? GCM_TRUE : GCM_FALSE);
	}
}

void CGCMRenderer::GetFramebufferSize(uint32& width, uint32& height) const
{
	width = display_width;
	height = display_height;
}

float32 CGCMRenderer::GetAspectRatio() const
{
	return aspect_ratio;
}

void CGCMRenderer::SetFullViewport()
{
	uint32 width;
	uint32 height;
	GetFramebufferSize(width, height);

	SetViewport(
		Viewport_t(0.0f, 0.0f, float32(width), float32(height)));
}

void CGCMRenderer::SetViewport(const Viewport_t& viewport)
{
	m_Viewport = viewport;
	m_ViewportScale[0] = viewport.m_Width * 0.5f;
	m_ViewportScale[1] = viewport.m_Height * -0.5f;
	m_ViewportScale[2] = (viewport.m_MaxDepth - viewport.m_MinDepth) * 0.5f;
	m_ViewportScale[3] = 0.0f;
	m_ViewportOffset[0] = viewport.m_X + viewport.m_Width * 0.5f;
	m_ViewportOffset[1] = viewport.m_Y + viewport.m_Height * 0.5f;
	m_ViewportOffset[2] = (viewport.m_MaxDepth + viewport.m_MinDepth) * 0.5f;
	m_ViewportOffset[3] = 0.0f;

	rsxSetViewport(
		context,
		uint16(viewport.m_X),
		uint16(viewport.m_Y),
		uint16(viewport.m_Width),
		uint16(viewport.m_Height),
		viewport.m_MinDepth,
		viewport.m_MaxDepth,
		m_ViewportScale,
		m_ViewportOffset);
}

Viewport_t CGCMRenderer::GetViewport() const
{
	return m_Viewport;
}

void CGCMRenderer::SetScissor(const Rect_t& rect)
{
	rsxSetScissor(
		context,
		uint16(rect.m_X),
		uint16(rect.m_Y),
		uint16(rect.m_Width),
		uint16(rect.m_Height));
}

void CGCMRenderer::SetDepthBounds(
	bool isEnabled,
	float32 minDepth,
	float32 maxDepth)
{
	rsxSetDepthBoundsTestEnable(context, isEnabled ? GCM_TRUE : GCM_FALSE);
	if (isEnabled)
	{
		rsxSetDepthBounds(context, minDepth, maxDepth);
	}
}

void CGCMRenderer::SetSRGBWrite(bool isEnabled)
{
	if (!isEnabled)
	{
		rsxTextureControl(
			context,
			s_SRGBWriteTextureSlot,
			GCM_FALSE,
			0,
			0,
			GCM_TEXTURE_MAX_ANISO_1);
		SetBlendState(m_PipelineState.m_BlendState);

		return;
	}

	m_SRGBWriteCount++;
	rsxSetWriteBackendLabel(
		context,
		s_SRGBWriteLabelIndex,
		m_SRGBWriteCount);
	rsxSetWaitLabel(context, s_SRGBWriteLabelIndex, m_SRGBWriteCount);
	rsxSetBlendEnable(context, GCM_FALSE);
	BindColorTarget(s_SRGBWriteTextureSlot);
}

bool CGCMRenderer::IsSRGBWriteSupported() const
{
	return false;
}

void CGCMRenderer::SetStencilRef(uint32 stencilRef)
{
	rsxSetStencilFunc(context, GCM_ALWAYS, stencilRef, 0xFF);
	rsxSetStencilOp(context, GCM_KEEP, GCM_KEEP, GCM_KEEP);

	rsxSetBackStencilFunc(context, GCM_ALWAYS, stencilRef, 0xFF);
	rsxSetBackStencilOp(context, GCM_KEEP, GCM_KEEP, GCM_KEEP);
}

RenderTargetHandle CGCMRenderer::CreateRenderTarget(
	uint32 width,
	uint32 height,
	TextureFormat_t::Enum colorFormat,
	TextureFormat_t::Enum depthFormat)
{
	m_IsTextureCacheDirty = true;

	uint32 colorPitch = (width * 4 + 63) & ~63;
	RSXAllocation_t colorAlloc;
	colorAlloc.m_pPtr = GCMGL_NULL;
	TextureHandle hColorTexture = 0;
	if (colorFormat != TextureFormat_t::Depth16 &&
		colorFormat != TextureFormat_t::Depth24 &&
		colorFormat != TextureFormat_t::Depth32F &&
		colorFormat != TextureFormat_t::Depth24Stencil8)
	{
		colorAlloc = m_StaticHeap.Alloc(colorPitch * height, 64);
		if (!colorAlloc.m_pPtr)
		{
			Warning(
				"[CGCMRenderer] Failed to allocate render target color buffer\n");

			return 0;
		}

		if (colorAlloc.m_pPtr)
		{
			memset(colorAlloc.m_pPtr, 0, colorPitch * height);
			TextureResource_t colorTextureResource;
			colorTextureResource.m_pBuffer = colorAlloc.m_pPtr;
			colorTextureResource.m_Offset = colorAlloc.m_Offset;
			colorTextureResource.m_Width = width;
			colorTextureResource.m_Height = height;
			colorTextureResource.m_Format = colorFormat;
			colorTextureResource.m_Alloc = colorAlloc;
			colorTextureResource.m_Size = colorPitch * height;
			colorTextureResource.m_IsCubemap = false;
			colorTextureResource.m_IsRenderTarget = true;
			hColorTexture = m_TextureResources.AddHandle(colorTextureResource);
			if (hColorTexture == 0)
			{
				Error("[CGCMRenderer] Texture resource table is full\n");

				m_StaticHeap.Free(colorAlloc);

				return 0;
			}
		}
	}

	uint32 depthPitch = (width * 4 + 63) & ~63;
	RSXAllocation_t depthAlloc;
	depthAlloc.m_pPtr = GCMGL_NULL;
	TextureHandle hDepthTexture = 0;
	if (depthFormat == TextureFormat_t::Depth16 ||
		depthFormat == TextureFormat_t::Depth24 ||
		depthFormat == TextureFormat_t::Depth32F ||
		depthFormat == TextureFormat_t::Depth24Stencil8)
	{
		depthAlloc = m_StaticHeap.Alloc(depthPitch * height, 64);
		if (!depthAlloc.m_pPtr)
		{
			if (hColorTexture != 0) DestroyTexture(hColorTexture);

			Warning(
				"[CGCMRenderer] Failed to allocate render target depth buffer\n");

			return 0;
		}

		if (depthAlloc.m_pPtr)
		{
			memset(depthAlloc.m_pPtr, 0, depthPitch * height);
			TextureResource_t depthTextureResource;
			depthTextureResource.m_pBuffer = depthAlloc.m_pPtr;
			depthTextureResource.m_Offset = depthAlloc.m_Offset;
			depthTextureResource.m_Width = width;
			depthTextureResource.m_Height = height;
			depthTextureResource.m_Format = depthFormat;
			depthTextureResource.m_Alloc = depthAlloc;
			depthTextureResource.m_Size = depthPitch * height;
			depthTextureResource.m_IsCubemap = false;
			depthTextureResource.m_IsRenderTarget = true;
			hDepthTexture = m_TextureResources.AddHandle(depthTextureResource);
			if (hDepthTexture == 0)
			{
				Error("[CGCMRenderer] Texture resource table is full\n");

				m_StaticHeap.Free(depthAlloc);
				if (hColorTexture != 0) DestroyTexture(hColorTexture);

				return 0;
			}
		}
	}

	__sync_synchronize();

	RenderTargetResource_t renderTargetResource;
	renderTargetResource.m_hColorTexture = hColorTexture;
	renderTargetResource.m_hDepthTexture = hDepthTexture;
	renderTargetResource.m_Width = width;
	renderTargetResource.m_Height = height;
	renderTargetResource.m_IsCubemap = false;
	renderTargetResource.m_Size = 0;
	if (hColorTexture != 0)
	{
		renderTargetResource.m_Size += uint64(colorPitch) * height;
	}
	if (hDepthTexture != 0)
	{
		renderTargetResource.m_Size += uint64(depthPitch) * height;
	}

	memset(&renderTargetResource.m_Surface, 0, sizeof(gcmSurface));

	if (hColorTexture != 0)
	{
		if (colorFormat == TextureFormat_t::RGBA8)
		{
			renderTargetResource.m_Surface.colorFormat = GCM_SURFACE_A8R8G8B8;
		}
		else
		{
			renderTargetResource.m_Surface.colorFormat = GCM_SURFACE_X8R8G8B8;
		}
		renderTargetResource.m_Surface.colorTarget = GCM_SURFACE_TARGET_0;
		renderTargetResource.m_Surface.colorLocation[0] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorOffset[0] = colorAlloc.m_Offset;
		renderTargetResource.m_Surface.colorPitch[0] = colorPitch;
		renderTargetResource.m_Surface.colorLocation[1] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorLocation[2] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorLocation[3] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorOffset[1] = 0;
		renderTargetResource.m_Surface.colorOffset[2] = 0;
		renderTargetResource.m_Surface.colorOffset[3] = 0;
		renderTargetResource.m_Surface.colorPitch[1] = colorPitch;
		renderTargetResource.m_Surface.colorPitch[2] = colorPitch;
		renderTargetResource.m_Surface.colorPitch[3] = colorPitch;
	}
	else
	{
		renderTargetResource.m_Surface.colorFormat = GCM_SURFACE_X8R8G8B8;
		renderTargetResource.m_Surface.colorTarget = GCM_SURFACE_TARGET_NONE;
		renderTargetResource.m_Surface.colorLocation[0] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorOffset[0] = 0;
		renderTargetResource.m_Surface.colorPitch[0] = 64;
		renderTargetResource.m_Surface.colorLocation[1] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorLocation[2] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorLocation[3] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorOffset[1] = 0;
		renderTargetResource.m_Surface.colorOffset[2] = 0;
		renderTargetResource.m_Surface.colorOffset[3] = 0;
		renderTargetResource.m_Surface.colorPitch[1] = 64;
		renderTargetResource.m_Surface.colorPitch[2] = 64;
		renderTargetResource.m_Surface.colorPitch[3] = 64;
	}

	if (hDepthTexture != 0)
	{
		renderTargetResource.m_Surface.depthFormat = GCM_SURFACE_ZETA_Z24S8;
		renderTargetResource.m_Surface.depthLocation = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.depthOffset = depthAlloc.m_Offset;
		renderTargetResource.m_Surface.depthPitch = depthPitch;
	}
	else
	{
		renderTargetResource.m_Surface.depthFormat = GCM_SURFACE_ZETA_Z24S8;
		renderTargetResource.m_Surface.depthLocation = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.depthOffset = 0;
		renderTargetResource.m_Surface.depthPitch = 64;
	}

	renderTargetResource.m_Surface.type = GCM_SURFACE_TYPE_LINEAR;
	renderTargetResource.m_Surface.antiAlias = GCM_SURFACE_CENTER_1;
	renderTargetResource.m_Surface.width = width;
	renderTargetResource.m_Surface.height = height;
	renderTargetResource.m_Surface.x = 0;
	renderTargetResource.m_Surface.y = 0;
	RenderTargetHandle hRenderTarget = m_RenderTargetResources.AddHandle(
		renderTargetResource);
	if (hRenderTarget == 0)
	{
		Error("[CGCMRenderer] Render target resource table is full\n");

		if (hColorTexture != 0) DestroyTexture(hColorTexture);
		if (hDepthTexture != 0) DestroyTexture(hDepthTexture);

		return 0;
	}

	GCMGL_STATS_ADD(m_RenderTargetBytes, renderTargetResource.m_Size);

	return hRenderTarget;
}

RenderTargetHandle CGCMRenderer::CreateRenderTargetCube(
	uint32 size,
	TextureFormat_t::Enum colorFormat,
	TextureFormat_t::Enum depthFormat)
{
	m_IsTextureCacheDirty = true;

	uint32 colorPitch = (size * 4 + 63) & ~63;
	RSXAllocation_t colorAlloc;
	colorAlloc.m_pPtr = GCMGL_NULL;
	TextureHandle hColorTexture = 0;
	if (colorFormat != TextureFormat_t::Depth16 &&
		colorFormat != TextureFormat_t::Depth24 &&
		colorFormat != TextureFormat_t::Depth32F &&
		colorFormat != TextureFormat_t::Depth24Stencil8)
	{
		colorAlloc = m_StaticHeap.Alloc(colorPitch * size * 6, 64);
		if (!colorAlloc.m_pPtr)
		{
			Warning(
				"[CGCMRenderer] Failed to allocate cubemap render target color buffer\n");

			return 0;
		}

		if (colorAlloc.m_pPtr)
		{
			memset(colorAlloc.m_pPtr, 0, colorPitch * size * 6);
			TextureResource_t colorTextureResource;
			colorTextureResource.m_pBuffer = colorAlloc.m_pPtr;
			colorTextureResource.m_Offset = colorAlloc.m_Offset;
			colorTextureResource.m_Width = size;
			colorTextureResource.m_Height = size;
			colorTextureResource.m_Format = colorFormat;
			colorTextureResource.m_Alloc = colorAlloc;
			colorTextureResource.m_Size = colorPitch * size * 6;
			colorTextureResource.m_IsCubemap = true;
			colorTextureResource.m_IsRenderTarget = true;
			hColorTexture = m_TextureResources.AddHandle(colorTextureResource);
			if (hColorTexture == 0)
			{
				Error("[CGCMRenderer] Texture resource table is full\n");

				m_StaticHeap.Free(colorAlloc);

				return 0;
			}
		}
	}

	uint32 depthPitch = (size * 4 + 63) & ~63;
	RSXAllocation_t depthAlloc;
	depthAlloc.m_pPtr = GCMGL_NULL;
	TextureHandle hDepthTexture = 0;
	if (depthFormat == TextureFormat_t::Depth16 ||
		depthFormat == TextureFormat_t::Depth24 ||
		depthFormat == TextureFormat_t::Depth32F ||
		depthFormat == TextureFormat_t::Depth24Stencil8)
	{
		depthAlloc = m_StaticHeap.Alloc(depthPitch * size * 6, 64);
		if (!depthAlloc.m_pPtr)
		{
			if (hColorTexture != 0) DestroyTexture(hColorTexture);

			Warning(
				"[CGCMRenderer] Failed to allocate cubemap render target depth buffer\n");

			return 0;
		}

		if (depthAlloc.m_pPtr)
		{
			memset(depthAlloc.m_pPtr, 0, depthPitch * size * 6);
			TextureResource_t depthTextureResource;
			depthTextureResource.m_pBuffer = depthAlloc.m_pPtr;
			depthTextureResource.m_Offset = depthAlloc.m_Offset;
			depthTextureResource.m_Width = size;
			depthTextureResource.m_Height = size;
			depthTextureResource.m_Format = depthFormat;
			depthTextureResource.m_Alloc = depthAlloc;
			depthTextureResource.m_Size = depthPitch * size * 6;
			depthTextureResource.m_IsCubemap = true;
			depthTextureResource.m_IsRenderTarget = true;
			hDepthTexture = m_TextureResources.AddHandle(depthTextureResource);
			if (hDepthTexture == 0)
			{
				Error("[CGCMRenderer] Texture resource table is full\n");

				m_StaticHeap.Free(depthAlloc);
				if (hColorTexture != 0) DestroyTexture(hColorTexture);

				return 0;
			}
		}
	}

	__sync_synchronize();

	RenderTargetResource_t renderTargetResource;
	renderTargetResource.m_hColorTexture = hColorTexture;
	renderTargetResource.m_hDepthTexture = hDepthTexture;
	renderTargetResource.m_Width = size;
	renderTargetResource.m_Height = size;
	renderTargetResource.m_IsCubemap = true;
	renderTargetResource.m_Size = 0;
	if (hColorTexture != 0)
	{
		renderTargetResource.m_Size += uint64(colorPitch) * size * 6;
	}
	if (hDepthTexture != 0)
	{
		renderTargetResource.m_Size += uint64(depthPitch) * size * 6;
	}

	memset(&renderTargetResource.m_Surface, 0, sizeof(gcmSurface));

	if (hColorTexture != 0)
	{
		if (colorFormat == TextureFormat_t::RGBA8)
		{
			renderTargetResource.m_Surface.colorFormat = GCM_SURFACE_A8R8G8B8;
		}
		else
		{
			renderTargetResource.m_Surface.colorFormat = GCM_SURFACE_X8R8G8B8;
		}
		renderTargetResource.m_Surface.colorTarget = GCM_SURFACE_TARGET_0;
		renderTargetResource.m_Surface.colorLocation[0] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorOffset[0] = colorAlloc.m_Offset;
		renderTargetResource.m_Surface.colorPitch[0] = colorPitch;
		renderTargetResource.m_Surface.colorLocation[1] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorLocation[2] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorLocation[3] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorOffset[1] = 0;
		renderTargetResource.m_Surface.colorOffset[2] = 0;
		renderTargetResource.m_Surface.colorOffset[3] = 0;
		renderTargetResource.m_Surface.colorPitch[1] = colorPitch;
		renderTargetResource.m_Surface.colorPitch[2] = colorPitch;
		renderTargetResource.m_Surface.colorPitch[3] = colorPitch;
	}
	else
	{
		renderTargetResource.m_Surface.colorFormat = GCM_SURFACE_X8R8G8B8;
		renderTargetResource.m_Surface.colorTarget = GCM_SURFACE_TARGET_NONE;
		renderTargetResource.m_Surface.colorLocation[0] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorOffset[0] = 0;
		renderTargetResource.m_Surface.colorPitch[0] = 64;
		renderTargetResource.m_Surface.colorLocation[1] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorLocation[2] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorLocation[3] = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.colorOffset[1] = 0;
		renderTargetResource.m_Surface.colorOffset[2] = 0;
		renderTargetResource.m_Surface.colorOffset[3] = 0;
		renderTargetResource.m_Surface.colorPitch[1] = 64;
		renderTargetResource.m_Surface.colorPitch[2] = 64;
		renderTargetResource.m_Surface.colorPitch[3] = 64;
	}

	if (hDepthTexture != 0)
	{
		if (depthFormat == TextureFormat_t::Depth16)
		{
			renderTargetResource.m_Surface.depthFormat = GCM_SURFACE_ZETA_Z16;
		}
		else
		{
			renderTargetResource.m_Surface.depthFormat = GCM_SURFACE_ZETA_Z24S8;
		}
		renderTargetResource.m_Surface.depthLocation = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.depthOffset = depthAlloc.m_Offset;
		renderTargetResource.m_Surface.depthPitch = depthPitch;
	}
	else
	{
		renderTargetResource.m_Surface.depthFormat = GCM_SURFACE_ZETA_Z24S8;
		renderTargetResource.m_Surface.depthLocation = GCM_LOCATION_RSX;
		renderTargetResource.m_Surface.depthOffset = 0;
		renderTargetResource.m_Surface.depthPitch = 64;
	}

	renderTargetResource.m_Surface.type = GCM_SURFACE_TYPE_LINEAR;
	renderTargetResource.m_Surface.antiAlias = GCM_SURFACE_CENTER_1;
	renderTargetResource.m_Surface.width = size;
	renderTargetResource.m_Surface.height = size;
	renderTargetResource.m_Surface.x = 0;
	renderTargetResource.m_Surface.y = 0;

	RenderTargetHandle hRenderTarget = m_RenderTargetResources.AddHandle(
		renderTargetResource);
	if (hRenderTarget == 0)
	{
		Error("[CGCMRenderer] Render target resource table is full\n");

		if (hColorTexture != 0) DestroyTexture(hColorTexture);
		if (hDepthTexture != 0) DestroyTexture(hDepthTexture);

		return 0;
	}

	GCMGL_STATS_ADD(m_RenderTargetBytes, renderTargetResource.m_Size);

	return hRenderTarget;
}

void CGCMRenderer::DestroyRenderTarget(RenderTargetHandle hRenderTarget)
{
	WaitPendingFrames();

	const int32 index = (m_RenderTargetResources.IsHandleValid(hRenderTarget) ? m_RenderTargetResources.GetIndexFromHandle(hRenderTarget) : m_RenderTargetResources.InvalidIndex());
	if (index != m_RenderTargetResources.InvalidIndex())
	{
		const RenderTargetResource_t& res = m_RenderTargetResources.Element(index);
#ifdef GCMGL_STATS
		if (m_RenderTargetBytes >= res.m_Size)
		{
			GCMGL_STATS_SUB(m_RenderTargetBytes, res.m_Size);
		}
#endif // GCMGL_STATS
		if (res.m_hColorTexture != 0)
		{
			DestroyTexture(res.m_hColorTexture);
		}
		if (res.m_hDepthTexture != 0)
		{
			DestroyTexture(res.m_hDepthTexture);
		}
		m_RenderTargetResources.RemoveHandle(hRenderTarget);
	}
}

void CGCMRenderer::SetRenderTarget(
	RenderTargetHandle hRenderTarget,
	uint32 faceIndex)
{
	m_IsTextureCacheDirty = true;

	if (hRenderTarget == 0 && m_IsIntermediateActive && m_pMultisampleColor)
	{
		rsxSetSurface(context, &m_MultisampleSurface);
		SetMultisampleEnabled(true);
		SetSurfaceBounds(display_width, display_height);

		return;
	}

	SetMultisampleEnabled(false);

	if (hRenderTarget == 0 && m_IsIntermediateActive)
	{
		hRenderTarget = m_hIntermediateTarget;
	}

	if (hRenderTarget == 0)
	{
		if (m_PostProcessState.m_pVertexProgram &&
			m_PostProcessState.m_pQuadVertices &&
			m_PostProcessState.m_pFragmentProgramBuffer)
		{
			CGCMPostProcessingRenderer::Begin(m_PostProcessState);
		}
		else
		{
			setRenderTarget(curr_fb);
		}

		SetSurfaceBounds(display_width, display_height);

		return;
	}

	const int32 index = (m_RenderTargetResources.IsHandleValid(hRenderTarget) ? m_RenderTargetResources.GetIndexFromHandle(hRenderTarget) : m_RenderTargetResources.InvalidIndex());
	if (index != m_RenderTargetResources.InvalidIndex())
	{
		RenderTargetResource_t renderTargetResource = m_RenderTargetResources.Element(
			index);

		if (renderTargetResource.m_IsCubemap)
		{
			uint32 size = renderTargetResource.m_Width;
			uint32 faceOffset = size * size * 4 * faceIndex;

			if (renderTargetResource.m_hColorTexture != 0)
			{
				const TextureResource_t& colorRes = m_TextureResources.Element(
					(m_TextureResources.IsHandleValid(renderTargetResource.m_hColorTexture) ? m_TextureResources.GetIndexFromHandle(renderTargetResource.m_hColorTexture) : m_TextureResources.InvalidIndex()));
				renderTargetResource.m_Surface.colorOffset[0] =
					colorRes.m_Offset + faceOffset;
			}

			if (renderTargetResource.m_hDepthTexture != 0)
			{
				const TextureResource_t& depthRes = m_TextureResources.Element(
					(m_TextureResources.IsHandleValid(renderTargetResource.m_hDepthTexture) ? m_TextureResources.GetIndexFromHandle(renderTargetResource.m_hDepthTexture) : m_TextureResources.InvalidIndex()));
				renderTargetResource.m_Surface.depthOffset = depthRes.m_Offset + faceOffset;
			}
		}

		rsxSetSurface(
			context,
			const_cast<gcmSurface*>(&renderTargetResource.m_Surface));

		SetSurfaceBounds(
			renderTargetResource.m_Width,
			renderTargetResource.m_Height);
	}
}

TextureHandle CGCMRenderer::GetRenderTargetColorTexture(
	RenderTargetHandle hRenderTarget) const
{
	const int32 index = (m_RenderTargetResources.IsHandleValid(hRenderTarget) ? m_RenderTargetResources.GetIndexFromHandle(hRenderTarget) : m_RenderTargetResources.InvalidIndex());
	if (index != m_RenderTargetResources.InvalidIndex())
	{
		return m_RenderTargetResources.Element(index).m_hColorTexture;
	}

	return 0;
}

TextureHandle CGCMRenderer::GetRenderTargetDepthTexture(
	RenderTargetHandle hRenderTarget) const
{
	const int32 index = (m_RenderTargetResources.IsHandleValid(hRenderTarget) ? m_RenderTargetResources.GetIndexFromHandle(hRenderTarget) : m_RenderTargetResources.InvalidIndex());
	if (index != m_RenderTargetResources.InvalidIndex())
	{
		return m_RenderTargetResources.Element(index).m_hDepthTexture;
	}

	return 0;
}

bool CGCMRenderer::BeginIntermediateTarget()
{
	if (m_hIntermediateTarget == 0 && !m_HasIntermediateFailed)
	{
		uint32 width;
		uint32 height;
		GetFramebufferSize(width, height);

		m_hIntermediateTarget = CreateRenderTarget(
			width,
			height,
			TextureFormat_t::RGBA8,
			TextureFormat_t::RGBA8);
		m_HasIntermediateFailed = m_hIntermediateTarget == 0;

		if (m_hIntermediateTarget != 0)
		{
			gcmSurface& surface = m_RenderTargetResources.Element(
				(m_RenderTargetResources.IsHandleValid(m_hIntermediateTarget) ? m_RenderTargetResources.GetIndexFromHandle(m_hIntermediateTarget) : m_RenderTargetResources.InvalidIndex())).m_Surface;
			surface.depthOffset = depth_offset;
			surface.depthPitch = depth_pitch;
		}
	}

	m_IsIntermediateActive = m_hIntermediateTarget != 0;
	SetRenderTarget(0);

	return m_IsIntermediateActive;
}

void CGCMRenderer::EndIntermediateTarget()
{
	if (!m_IsIntermediateActive)
	{
		return;
	}

	m_IsIntermediateActive = false;

	if (m_pMultisampleColor)
	{
		SetRenderTarget(m_hIntermediateTarget);
		CGCMPostProcessingRenderer::Resolve(
			m_PostProcessState,
			m_Stats,
			m_MultisampleSurface.colorOffset[0],
			m_MultisampleSurface.colorPitch[0],
			display_width * s_MaxMSAASampleCount,
			display_height,
			true);
		RestorePipelineState();
	}

	SetRenderTarget(0);
}

TextureHandle CGCMRenderer::GetIntermediateColorTexture() const
{
	return GetRenderTargetColorTexture(m_hIntermediateTarget);
}

bool CGCMRenderer::CopyIntermediateTarget()
{
	return false;
}

bool CGCMRenderer::IsReadbackLabelReached(uint32 targetLabel) const
{
	const uint32 completed =
		*reinterpret_cast<const vu32*>(gcmGetLabelAddress(s_ReadbackLabelIndex));

	return static_cast<int32>(completed - targetLabel) >= 0;
}

RSXAllocation_t CGCMRenderer::AllocReadbackMemory(uint64 byteCount)
{
	for (int32 i = m_PendingReadbackFrees.Count() - 1; i >= 0; i--)
	{
		if (IsReadbackLabelReached(m_PendingReadbackFrees[i].m_LabelValue))
		{
			m_ReadbackHeap.Free(m_PendingReadbackFrees[i].m_Alloc);
			m_PendingReadbackFrees.FastRemove(i);
		}
	}

	RSXAllocation_t alloc;
	if (m_ReadbackHeap.GetSize() == 0 &&
		!m_ReadbackHeap.Init(s_ReadbackHeapSize, RSXHeapLocation_t::Main))
	{
		Error("[CGCMRenderer] Failed to allocate readback memory\n");

		return alloc;
	}

	if (byteCount <= s_ReadbackHeapSize)
	{
		alloc = m_ReadbackHeap.Alloc(uint32(byteCount), 128);
	}
	if (!alloc.m_pPtr)
	{
		Warning("[CGCMRenderer] Out of readback memory\n");
	}

	return alloc;
}

void CGCMRenderer::TransferLinesToMain(
	uint32 dstOffset,
	uint32 dstPitch,
	uint32 srcOffset,
	uint32 srcPitch,
	uint32 lineBytes,
	uint32 lineCount)
{
	while (lineCount > 0)
	{
		const uint32 lines = lineCount > s_MaxTransferLines
			? s_MaxTransferLines
			: lineCount;
		rsxSetTransferData(
			context,
			GCM_TRANSFER_LOCAL_TO_MAIN,
			dstOffset,
			dstPitch,
			srcOffset,
			srcPitch,
			lineBytes,
			lines);
		dstOffset += lines * dstPitch;
		srcOffset += lines * srcPitch;
		lineCount -= lines;
	}
}

ReadbackHandle CGCMRenderer::SubmitReadback(const Readback_t& request)
{
	Readback_t readback = request;
	m_ReadbackSequence++;
	if (m_ReadbackSequence == 0)
	{
		m_ReadbackSequence = 1;
	}
	readback.m_LabelValue = m_ReadbackSequence;

	const ReadbackHandle hReadback = m_Readbacks.AddHandle(readback);
	if (hReadback == 0)
	{
		PendingReadbackFree_t pending = { readback.m_Alloc, readback.m_LabelValue };
		m_PendingReadbackFrees.AddToTail(pending);
	}
	rsxSetWriteBackendLabel(
		context, s_ReadbackLabelIndex, readback.m_LabelValue);
	rsxFlushBuffer(context);

	return hReadback;
}

void CGCMRenderer::BlitRenderTarget(
	RenderTargetHandle hSource,
	RenderTargetHandle hDestination)
{
	const RenderTargetResource_t* pSource =
		m_RenderTargetResources.GetHandle(hSource);
	const RenderTargetResource_t* pDestination =
		m_RenderTargetResources.GetHandle(hDestination);
	const TextureResource_t* pSourceColor = pSource
		? m_TextureResources.GetHandle(pSource->m_hColorTexture)
		: GCMGL_NULL;
	const TextureResource_t* pDestinationColor = pDestination
		? m_TextureResources.GetHandle(pDestination->m_hColorTexture)
		: GCMGL_NULL;
	if ((hSource != 0 && !pSourceColor) || !pDestinationColor)
	{
		Warning("[CGCMRenderer] Invalid blit render target\n");

		return;
	}

	const bool isPostProcess = m_PostProcessState.m_pVertexProgram &&
		m_PostProcessState.m_pQuadVertices &&
		m_PostProcessState.m_pFragmentProgramBuffer;
	uint32 sourceOffset = isPostProcess
		? m_PostProcessState.m_OffscreenColorOffset
		: color_offset[curr_fb];
	uint32 sourcePitch = color_pitch;
	uint32 sourceWidth = display_width;
	uint32 sourceHeight = display_height;
	if (pSourceColor)
	{
		sourceOffset = pSourceColor->m_Offset;
		sourceWidth = pSourceColor->m_Width;
		sourceHeight = pSourceColor->m_Height;
		sourcePitch = (sourceWidth * 4 + 63u) & ~63u;
	}
	const uint32 width = pDestinationColor->m_Width;
	const uint32 height = pDestinationColor->m_Height;
	const uint32 pitch = (width * 4 + 63u) & ~63u;
	if ((sourcePitch & 63u) != 0 || sourcePitch > 65535u || pitch > 65535u)
	{
		Warning("[CGCMRenderer] Unsupported blit pitch\n");

		return;
	}

	gcmTransferScale scale;
	memset(&scale, 0, sizeof(scale));
	scale.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
	scale.format = GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8;
	scale.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
	scale.clipW = uint16(width);
	scale.clipH = uint16(height);
	scale.outW = uint16(width);
	scale.outH = uint16(height);
	scale.ratioX = rsxGetFixedSint32(float32(sourceWidth) / float32(width));
	scale.ratioY = rsxGetFixedSint32(float32(sourceHeight) / float32(height));
	scale.inW = uint16(sourceWidth);
	scale.inH = uint16(sourceHeight);
	scale.pitch = uint16(sourcePitch);
	scale.origin = GCM_TRANSFER_ORIGIN_CENTER;
	scale.interp = GCM_TRANSFER_INTERPOLATOR_LINEAR;
	scale.offset = sourceOffset;

	gcmTransferSurface surface;
	memset(&surface, 0, sizeof(surface));
	surface.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
	surface.pitch = uint16(pitch);
	surface.offset = pDestinationColor->m_Offset;

	rsxSetTransferScaleMode(
		context, GCM_TRANSFER_LOCAL_TO_LOCAL, GCM_TRANSFER_SURFACE);
	rsxSetTransferScaleSurface(context, &scale, &surface);
	m_IsTextureCacheDirty = true;
}

ReadbackHandle CGCMRenderer::RequestTextureReadback(TextureHandle hTexture)
{
	const TextureResource_t* pTexture = m_TextureResources.GetHandle(hTexture);
	if (!pTexture || !pTexture->m_pBuffer || pTexture->m_IsCubemap ||
		pTexture->m_IsSwizzled ||
		CTextureLayout::IsCompressedFormat(pTexture->m_Format) ||
		pTexture->m_Format == TextureFormat_t::Depth16 ||
		pTexture->m_Format == TextureFormat_t::Depth24 ||
		pTexture->m_Format == TextureFormat_t::Depth32F ||
		pTexture->m_Format == TextureFormat_t::Depth24Stencil8)
	{
		Warning("[CGCMRenderer] Invalid readback texture: %u\n", hTexture);

		return 0;
	}

	Readback_t readback;
	readback.m_Width = pTexture->m_Width;
	readback.m_Height = pTexture->m_Height;
	readback.m_Pitch = readback.m_Width * 4;
	readback.m_ByteCount = uint64(readback.m_Pitch) * readback.m_Height;
	readback.m_IsImage = true;
	// Rendered content reads bottom-up, matching GL
	readback.m_IsFlipY = pTexture->m_IsRenderTarget;
	readback.m_Alloc = AllocReadbackMemory(readback.m_ByteCount);
	if (!readback.m_Alloc.m_pPtr)
	{
		return 0;
	}

	TransferLinesToMain(
		readback.m_Alloc.m_Offset,
		readback.m_Pitch,
		pTexture->m_Offset,
		pTexture->m_IsRenderTarget
			? ((readback.m_Width * 4 + 63u) & ~63u)
			: readback.m_Pitch,
		readback.m_Pitch,
		readback.m_Height);

	return SubmitReadback(readback);
}

ReadbackHandle CGCMRenderer::RequestBufferReadback(
	BufferHandle hBuffer,
	uint64 offset,
	uint64 size)
{
	const BufferResource_t* pBuffer = m_BufferResources.GetHandle(hBuffer);
	if (!pBuffer || size == 0 || !pBuffer->m_pPtr ||
		offset > pBuffer->m_Size || size > pBuffer->m_Size - offset)
	{
		Warning("[CGCMRenderer] Invalid readback buffer: %u\n", hBuffer);

		return 0;
	}

	Readback_t readback;
	readback.m_ByteCount = size;
	readback.m_Alloc = AllocReadbackMemory(size);
	if (!readback.m_Alloc.m_pPtr)
	{
		return 0;
	}

	if (pBuffer->m_Alloc.m_pPtr)
	{
		const uint32 chunkBytes = 4096;
		const uint32 dstOffset = readback.m_Alloc.m_Offset;
		const uint32 srcOffset = pBuffer->m_Offset + uint32(offset);
		const uint32 lines = uint32(size) / chunkBytes;
		const uint32 copied = lines * chunkBytes;
		TransferLinesToMain(
			dstOffset,
			chunkBytes,
			srcOffset,
			chunkBytes,
			chunkBytes,
			lines);
		const uint32 tail = uint32(size) - copied;
		if (tail > 0)
		{
			TransferLinesToMain(
				dstOffset + copied, tail, srcOffset + copied, tail, tail, 1);
		}
	}
	else
	{
		memcpy(
			readback.m_Alloc.m_pPtr,
			static_cast<const uint8*>(pBuffer->m_pPtr) + offset,
			static_cast<size_t>(size));
	}

	return SubmitReadback(readback);
}

ReadbackStatus_t::Enum CGCMRenderer::GetReadbackStatus(
	ReadbackHandle hReadback) const
{
	const Readback_t* pReadback = m_Readbacks.GetHandle(hReadback);
	if (!pReadback)
	{
		return ReadbackStatus_t::Failed;
	}

	return IsReadbackLabelReached(pReadback->m_LabelValue)
		? ReadbackStatus_t::Ready
		: ReadbackStatus_t::Pending;
}

bool CGCMRenderer::GetReadbackData(
	ReadbackHandle hReadback,
	void* pData,
	uint64 byteCount)
{
	const Readback_t* pReadback = m_Readbacks.GetHandle(hReadback);
	if (!pReadback || !pData || byteCount < pReadback->m_ByteCount ||
		GetReadbackStatus(hReadback) != ReadbackStatus_t::Ready)
	{
		return false;
	}

	__sync_synchronize();

	const uint8* pSource =
		static_cast<const uint8*>(pReadback->m_Alloc.m_pPtr);
	if (!pReadback->m_IsImage)
	{
		memcpy(pData, pSource, static_cast<size_t>(pReadback->m_ByteCount));

		return true;
	}

	uint8* pDestination = static_cast<uint8*>(pData);
	for (uint32 y = 0; y < pReadback->m_Height; y++)
	{
		const uint32 row = pReadback->m_IsFlipY
			? (pReadback->m_Height - 1 - y)
			: y;
		const uint8* pPixel = pSource + uint64(row) * pReadback->m_Pitch;
		for (uint32 x = 0; x < pReadback->m_Width; x++)
		{
			pDestination[0] = pPixel[1];
			pDestination[1] = pPixel[2];
			pDestination[2] = pPixel[3];
			pDestination[3] = pPixel[0];
			pPixel += 4;
			pDestination += 4;
		}
	}

	return true;
}

void CGCMRenderer::DestroyReadback(ReadbackHandle hReadback)
{
	const Readback_t* pReadback = m_Readbacks.GetHandle(hReadback);
	if (!pReadback)
	{
		return;
	}

	PendingReadbackFree_t pending = {
		pReadback->m_Alloc, pReadback->m_LabelValue };
	m_PendingReadbackFrees.AddToTail(pending);
	m_Readbacks.RemoveHandle(hReadback);
}

TextureHandle CGCMRenderer::GetIntermediateCopyColorTexture() const
{
	return 0;
}

TextureHandle CGCMRenderer::GetIntermediateCopyDepthTexture() const
{
	return 0;
}

void CGCMRenderer::BlitIntermediateTarget()
{
	const TextureHandle hColor = GetIntermediateColorTexture();
	const int32 index = m_TextureResources.IsHandleValid(hColor)
		? m_TextureResources.GetIndexFromHandle(hColor)
		: m_TextureResources.InvalidIndex();
	if (index == m_TextureResources.InvalidIndex() || m_IsIntermediateActive)
	{
		return;
	}

	if (!CGCMPostProcessingRenderer::HasResolve(m_PostProcessState))
	{
		Warning("[CGCMRenderer] Intermediate target blit is not supported\n");

		return;
	}

	const TextureResource_t& colorResource = m_TextureResources.Element(index);

	SetRenderTarget(0);
	CGCMPostProcessingRenderer::Resolve(
		m_PostProcessState,
		m_Stats,
		colorResource.m_Offset,
		(colorResource.m_Width * 4 + 63) & ~63,
		colorResource.m_Width,
		colorResource.m_Height,
		false);
	RestorePipelineState();
}

void CGCMRenderer::SetMSAASampleCount(uint32 sampleCount)
{
	if (m_IsIntermediateActive)
	{
		return;
	}

	const uint32 clampedCount =
		sampleCount >= s_MaxMSAASampleCount &&
			GetMaxMSAASampleCount() >= s_MaxMSAASampleCount
		? s_MaxMSAASampleCount
		: 1;
	if (clampedCount == m_MSAASampleCount)
	{
		return;
	}

	m_MSAASampleCount = clampedCount;
	DestroyMultisampleTarget();
	if (m_MSAASampleCount > 1)
	{
		CreateMultisampleTarget();
	}
}

uint32 CGCMRenderer::GetMSAASampleCount() const
{
	return m_pMultisampleColor ? m_MSAASampleCount : 1;
}

uint32 CGCMRenderer::GetMaxMSAASampleCount() const
{
	return CGCMPostProcessingRenderer::HasResolve(m_PostProcessState)
		? s_MaxMSAASampleCount
		: 1;
}

RendererMemoryStats_t CGCMRenderer::GetMemoryStats() const
{
#ifdef GCMGL_STATS
	RendererMemoryStats_t memoryStats;
	memoryStats.m_BufferBytes = m_BufferBytes;
	memoryStats.m_TextureBytes = m_TextureBytes;
	memoryStats.m_RenderTargetBytes = m_RenderTargetBytes;
	memoryStats.m_HeapUsedBytes = m_StaticHeap.GetUsedSize();
	memoryStats.m_HeapSizeBytes = m_StaticHeap.GetSize();
	memoryStats.m_HeapLargestFreeBytes = m_StaticHeap.GetLargestFreeSize();
	memoryStats.m_ReplicatedIndexBytes = m_ReplicatedIndexBytes;

	return memoryStats;
#else // GCMGL_STATS
	return RendererMemoryStats_t();
#endif // !GCMGL_STATS
}

BufferHandle CGCMRenderer::CreateVertexBuffer(
	const void* pData,
	uint64 size,
	BufferUsage_t::Enum usage)
{
	m_IsVertexCacheDirty = true;

	RSXAllocation_t rsxAllocation = m_StaticHeap.Alloc(uint32(size), 64);
	if (!rsxAllocation.m_pPtr)
	{
		Error("[CGCMRenderer] Failed to allocate vertex buffer memory\n");

		return 0;
	}

	if (pData)
	{
		memcpy(rsxAllocation.m_pPtr, pData, uint32(size));
	}
	else
	{
		memset(rsxAllocation.m_pPtr, 0, uint32(size));
	}

	const BufferResource_t bufferResource = {
		rsxAllocation.m_pPtr,
		rsxAllocation.m_Offset,
		uint32(size),
		rsxAllocation
	};
	const BufferHandle hBuffer = m_BufferResources.AddHandle(bufferResource);
	if (hBuffer == 0)
	{
		Error("[CGCMRenderer] Buffer resource table is full\n");

		m_StaticHeap.Free(rsxAllocation);

		return 0;
	}

	GCMGL_STATS_ADD(m_BufferBytes, size);

	return hBuffer;
}

BufferHandle CGCMRenderer::CreateIndexBuffer(
	const void* pData,
	uint64 size,
	IndexFormat_t::Enum format,
	BufferUsage_t::Enum usage)
{
	m_IsVertexCacheDirty = true;

	RSXAllocation_t rsxAllocation = m_StaticHeap.Alloc(uint32(size), 64);
	if (!rsxAllocation.m_pPtr)
	{
		Error("[CGCMRenderer] Failed to allocate index buffer memory\n");

		return 0;
	}

	if (pData)
	{
		memcpy(rsxAllocation.m_pPtr, pData, uint32(size));
	}
	else
	{
		memset(rsxAllocation.m_pPtr, 0, uint32(size));
	}

	const BufferResource_t bufferResource = {
		rsxAllocation.m_pPtr,
		rsxAllocation.m_Offset,
		uint32(size),
		rsxAllocation,
		format
	};
	const BufferHandle hBuffer = m_BufferResources.AddHandle(bufferResource);
	if (hBuffer == 0)
	{
		Error("[CGCMRenderer] Buffer resource table is full\n");

		m_StaticHeap.Free(rsxAllocation);

		return 0;
	}

	GCMGL_STATS_ADD(m_BufferBytes, size);

	return hBuffer;
}

BufferHandle CGCMRenderer::CreateConstantBuffer(
	uint64 size,
	BufferUsage_t::Enum usage)
{
	void* pData = CUtlMemory::AlignedAlloc(size, 16);
	if (!pData)
	{
		Error("[CGCMRenderer] Failed to allocate constant buffer memory\n");

		return 0;
	}
	memset(pData, 0, size_t(size));

	const BufferResource_t bufferResource = {
		pData,
		0xffffffff,
		uint32(size),
		RSXAllocation_t()
	};
	const BufferHandle hBuffer = m_BufferResources.AddHandle(bufferResource);
	if (hBuffer == 0)
	{
		Error("[CGCMRenderer] Buffer resource table is full\n");

		CUtlMemory::AlignedFree(pData);

		return 0;
	}

	GCMGL_STATS_ADD(m_BufferBytes, size);

	return hBuffer;
}

void CGCMRenderer::FreeBufferMemory(BufferResource_t& bufferResource)
{
	if (bufferResource.m_Alloc.m_pPtr)
	{
		m_StaticHeap.Free(bufferResource.m_Alloc);
	}
	else if (bufferResource.m_pPtr)
	{
		CUtlMemory::AlignedFree(bufferResource.m_pPtr);
	}

	bufferResource.m_pPtr = GCMGL_NULL;
	bufferResource.m_Alloc = RSXAllocation_t();
}

void CGCMRenderer::UpdateBuffer(
	BufferHandle hBuffer,
	const void* pData,
	uint64 size,
	uint64 offset)
{
	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid buffer handle: %d\n", hBuffer);

		return;
	}

	BufferResource_t& bufferResource = m_BufferResources.Element(bufferIndex);
	uint32 updateSize = (size == 0) ? bufferResource.m_Size : uint32(size);

	if (offset + uint64(updateSize) > bufferResource.m_Size)
	{
		Error(
			"[CGCMRenderer] UpdateBuffer range %llu+%llu exceeds buffer size %llu\n",
			static_cast<unsigned long long>(offset),
			static_cast<unsigned long long>(updateSize),
			static_cast<unsigned long long>(bufferResource.m_Size));

		return;
	}

	memcpy(
		reinterpret_cast<uint8*>(bufferResource.m_pPtr) + offset,
		pData,
		updateSize);

	if (bufferResource.m_Alloc.m_pPtr)
	{
		__sync_synchronize();

		m_IsVertexCacheDirty = true;
	}
}

bool CGCMRenderer::CopyBuffer(
	BufferHandle hSource,
	BufferHandle hDestination,
	uint64 sourceOffset,
	uint64 destinationOffset,
	uint64 size)
{
	const int32 sourceIndex = (m_BufferResources.IsHandleValid(hSource) ? m_BufferResources.GetIndexFromHandle(hSource) : m_BufferResources.InvalidIndex());
	const int32 destinationIndex = (m_BufferResources.IsHandleValid(hDestination) ? m_BufferResources.GetIndexFromHandle(hDestination) : m_BufferResources.InvalidIndex());
	if (hSource == hDestination ||
		sourceIndex == m_BufferResources.InvalidIndex() ||
		destinationIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid copy buffers: %d, %d\n", hSource, hDestination);

		return false;
	}

	const BufferResource_t& source = m_BufferResources.Element(sourceIndex);
	const BufferResource_t& destination =
		m_BufferResources.Element(destinationIndex);
	if (!source.m_pPtr || size == 0 ||
		sourceOffset > source.m_Size || size > source.m_Size - sourceOffset ||
		destinationOffset > destination.m_Size ||
		size > destination.m_Size - destinationOffset)
	{
		Warning("[CGCMRenderer] Invalid copy range\n");

		return false;
	}

	UpdateBuffer(
		hDestination,
		reinterpret_cast<const uint8*>(source.m_pPtr) + sourceOffset,
		size,
		destinationOffset);

	return true;
}

void CGCMRenderer::DestroyBuffer(BufferHandle hBuffer)
{
	WaitPendingFrames();

	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid buffer handle: %d\n", hBuffer);

		return;
	}

#ifdef GCMGL_STATS
	if (m_BufferBytes >= m_BufferResources.Element(bufferIndex).m_Size)
	{
		GCMGL_STATS_SUB(m_BufferBytes, m_BufferResources.Element(bufferIndex).m_Size);
	}
#endif // GCMGL_STATS

	FreeBufferMemory(m_BufferResources.Element(bufferIndex));

	m_BufferResources.RemoveHandle(hBuffer);


	for (int32 i = m_ReplicatedIndexCache.Count() - 1; i >= 0; i--)
	{
		if (m_ReplicatedIndexCache.Key(i).m_hIndexBuffer == hBuffer)
		{
			const BufferHandle hReplicated =
				m_ReplicatedIndexCache.Element(i).m_hReplicatedBuffer;
			if (m_ReplicatedIndexBytes >=
				m_ReplicatedIndexCache.Element(i).m_ReplicatedSize)
			{
				m_ReplicatedIndexBytes -=
					m_ReplicatedIndexCache.Element(i).m_ReplicatedSize;
			}
			m_ReplicatedIndexCache.RemoveAt(i);
			if (hReplicated) DestroyBuffer(hReplicated);
		}
	}
}

void* CGCMRenderer::MapBuffer(BufferHandle hBuffer)
{
	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid buffer handle: %d\n", hBuffer);

		return GCMGL_NULL;
	}

	m_IsVertexCacheDirty = true;

	return m_BufferResources.Element(bufferIndex).m_pPtr;
}

void CGCMRenderer::UnmapBuffer(BufferHandle hBuffer)
{
	Warning("[CGCMRenderer] UnmapBuffer not implemented\n");
}

ShaderProgramHandle CGCMRenderer::CreateShaderProgram(
	const CFixedString& shaderName)
{
	CFixedString vertexProgramPath =
		CFixedString("shaders/cg/") + shaderName + CFixedString(".vpo");
	CUtlVector<uint8> vertexProgramBin = CUtils::ReadBinaryFile(
		vertexProgramPath);
	if (vertexProgramBin.Count() == 0)
	{
		Warning(
			"[CGCMRenderer] Failed to read vertex program binary: %s\n",
			vertexProgramPath.Get());

		return 0;
	}

	void* pVertexProgramAligned = CUtlMemory::AlignedAlloc(
		vertexProgramBin.Count(),
		64);
	if (!pVertexProgramAligned)
	{
		Warning(
			"[CGCMRenderer] Failed to allocate vertex program memory\n");

		return 0;
	}

	memcpy(
		pVertexProgramAligned,
		vertexProgramBin.Base(),
		uint32(vertexProgramBin.Count()));

	const rsxVertexProgram* pVertexProgram =
		reinterpret_cast<const rsxVertexProgram*>(pVertexProgramAligned);
	void* pVertexProgramUCode;
	uint32 vertexProgramSize;
	rsxVertexProgramGetUCode(
		const_cast<rsxVertexProgram*>(pVertexProgram),
		&pVertexProgramUCode,
		&vertexProgramSize);

	CFixedString fragmentProgramPath =
		CFixedString("shaders/cg/") + shaderName + CFixedString(".fpo");
	CUtlVector<uint8> fragmentProgramBin = CUtils::ReadBinaryFile(
		fragmentProgramPath);
	if (fragmentProgramBin.Count() == 0)
	{
		Warning(
			"[CGCMRenderer] Failed to read fragment program binary: %s\n",
			fragmentProgramPath.Get());

		CUtlMemory::AlignedFree(pVertexProgramAligned);

		return 0;
	}

	RSXAllocation_t fragmentProgramAlloc = m_StaticHeap.Alloc(
		uint32(fragmentProgramBin.Count()), 64);
	if (!fragmentProgramAlloc.m_pPtr)
	{
		Warning(
			"[CGCMRenderer] Failed to allocate fragment program memory\n");

		CUtlMemory::AlignedFree(pVertexProgramAligned);

		return 0;
	}
	void* pFragmentProgramAligned = fragmentProgramAlloc.m_pPtr;
	memcpy(
		pFragmentProgramAligned,
		fragmentProgramBin.Base(),
		uint32(fragmentProgramBin.Count()));

	const rsxFragmentProgram* pFragmentProgram =
		reinterpret_cast<const rsxFragmentProgram*>(pFragmentProgramAligned);
	void* pFragmentProgramCode;
	uint32 fragmentProgramSize;
	rsxFragmentProgramGetUCode(
		const_cast<rsxFragmentProgram*>(pFragmentProgram),
		&pFragmentProgramCode,
		&fragmentProgramSize);

	RSXAllocation_t fragmentProgramBufferAlloc = m_StaticHeap.Alloc(
		fragmentProgramSize, 64);
	if (!fragmentProgramBufferAlloc.m_pPtr)
	{
		Warning(
			"[CGCMRenderer] Failed to allocate fragment program buffer memory\n");

		m_StaticHeap.Free(fragmentProgramAlloc);
		CUtlMemory::AlignedFree(pVertexProgramAligned);

		return 0;
	}
	void* pFragmentProgramBuffer = fragmentProgramBufferAlloc.m_pPtr;
	memcpy(pFragmentProgramBuffer, pFragmentProgramCode, fragmentProgramSize);
	const uint32 fragmentProgramOffset = fragmentProgramBufferAlloc.m_Offset;

	ProgramResource_t programResource;
	programResource.m_pVertexProgramAligned = pVertexProgramAligned;
	programResource.m_pVertexProgram = pVertexProgram;
	programResource.m_pVertexProgramUCode = pVertexProgramUCode;
	programResource.m_pFragmentProgramAligned = pFragmentProgramAligned;
	programResource.m_pFragmentProgram = pFragmentProgram;
	programResource.m_pFragmentProgramBuffer = pFragmentProgramBuffer;
	programResource.m_VertexProgramSize = vertexProgramSize;
	programResource.m_FragmentProgramOffset = fragmentProgramOffset;
	programResource.m_FragmentProgramSize = fragmentProgramSize;
	programResource.m_FragmentProgramAlloc = fragmentProgramAlloc;
	programResource.m_FragmentProgramBufferAlloc = fragmentProgramBufferAlloc;
	const ShaderProgramHandle hProgram = m_ProgramResources.AddHandle(
		programResource);
	if (hProgram == 0)
	{
		CUtlMemory::AlignedFree(pVertexProgramAligned);
		m_StaticHeap.Free(fragmentProgramAlloc);
		m_StaticHeap.Free(fragmentProgramBufferAlloc);
	}

	return hProgram;
}

bool CGCMRenderer::HasShaderProgram(const CFixedString& shaderName) const
{
	const CFixedString path = CFixedString("shaders/cg/") + shaderName;

	return CUtils::FileExists(path + CFixedString(".vpo")) &&
		CUtils::FileExists(path + CFixedString(".fpo"));
}

void CGCMRenderer::DestroyShaderProgram(ShaderProgramHandle hProgram)
{
	WaitPendingFrames();

	int32 programIndex = (m_ProgramResources.IsHandleValid(hProgram) ? m_ProgramResources.GetIndexFromHandle(hProgram) : m_ProgramResources.InvalidIndex());
	if (programIndex == m_ProgramResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid shader program handle: %d\n", hProgram);

		return;
	}

	ProgramResource_t& programResource = m_ProgramResources.Element(
		programIndex);
	if (programResource.m_pVertexProgramAligned)
	{
		CUtlMemory::AlignedFree(programResource.m_pVertexProgramAligned);
	}
	if (programResource.m_pFragmentProgramAligned)
	{
		m_StaticHeap.Free(programResource.m_FragmentProgramAlloc);
	}
	if (programResource.m_pFragmentProgramBuffer)
	{
		m_StaticHeap.Free(programResource.m_FragmentProgramBufferAlloc);
	}

	InvalidateProgramUniformLayouts(hProgram);
	m_ProgramResources.RemoveHandle(hProgram);
}

TextureHandle CGCMRenderer::CreateTexture2D(
	uint32 width,
	uint32 height,
	TextureFormat_t::Enum format,
	const void* pData,
	bool generateMips)
{
	if (CTextureLayout::IsPayloadFormat(format))
	{
		Warning("[CGCMRenderer] Use CreateTexture for payload formats\n");

		return 0;
	}

	m_IsTextureCacheDirty = true;

	const bool hasMips =
		generateMips && pData && CTextureLayout::CanGenerateMips(format);
	if (generateMips && !hasMips)
	{
		Warning("[CGCMRenderer] Mipmaps need RGB8, RGBA8 or SRGBA8 data\n");
	}

	const uint32 mipCount = hasMips ? GetFullMipCount(width, height) : 1;

	uint32 rowCount = 0;
	for (uint32 level = 0; level < mipCount; level++)
	{
		rowCount += GetMipLevelSize(height, level);
	}

	// 4 bytes per pixel (ARGB8)
	const uint32 pitch = width * 4;
	const uint32 textureBufferSize = pitch * rowCount;
	RSXAllocation_t rsxAllocation = m_StaticHeap.Alloc(textureBufferSize, 128);
	if (!rsxAllocation.m_pPtr)
	{
		Warning("[CGCMRenderer] Failed to allocate texture buffer memory\n");

		return 0;
	}

	void* pTextureBuffer = rsxAllocation.m_pPtr;

	if (pData)
	{
		uint8* pDst = reinterpret_cast<uint8*>(pTextureBuffer);
		const uint8* pSrc = reinterpret_cast<const uint8*>(pData);
		WriteTextureLevel(format, pSrc, width, height, pitch, pDst);

		if (mipCount > 1)
		{
			// Reading from the RSX is slow
			const uint32 channelCount =
				format == TextureFormat_t::RGB8 ? 3 : 4;
			CUtlVector<uint8> levels;
			levels.SetCount(
				(rowCount - height) * GetMipLevelSize(width, 1) * channelCount);

			uint8* pLevel = levels.Base();
			for (uint32 level = 1; level < mipCount; level++)
			{
				const uint32 srcHeight = GetMipLevelSize(height, level - 1);
				DownsampleTexels(
					pSrc,
					GetMipLevelSize(width, level - 1),
					srcHeight,
					channelCount,
					pLevel);
				pDst += srcHeight * pitch;

				const uint32 levelWidth = GetMipLevelSize(width, level);
				const uint32 levelHeight = GetMipLevelSize(height, level);
				WriteTextureLevel(
					format,
					pLevel,
					levelWidth,
					levelHeight,
					pitch,
					pDst);

				pSrc = pLevel;
				pLevel += levelWidth * levelHeight * channelCount;
			}
		}
	}

	uint32 textureOffset;
	rsxAddressToOffset(pTextureBuffer, &textureOffset);

	TextureResource_t textureResource;
	textureResource.m_Alloc = rsxAllocation;
	textureResource.m_pBuffer = pTextureBuffer;
	textureResource.m_Offset = textureOffset;
	textureResource.m_Width = width;
	textureResource.m_Height = height;
	textureResource.m_MipCount = mipCount;
	textureResource.m_Format = format;
	textureResource.m_Size = textureBufferSize;
	const TextureHandle hTexture = m_TextureResources.AddHandle(textureResource);
	if (hTexture == 0)
	{
		Error("[CGCMRenderer] Texture resource table is full\n");

		m_StaticHeap.Free(rsxAllocation);

		return 0;
	}

	GCMGL_STATS_ADD(m_TextureBytes, textureBufferSize);

	return hTexture;
}

TextureHandle CGCMRenderer::CreateTextureCube(
	uint32 size,
	TextureFormat_t::Enum format,
	const void** ppFaces,
	uint32 mipCount)
{
	if (CTextureLayout::IsPayloadFormat(format))
	{
		Warning("[CGCMRenderer] Use CreateTexture for payload formats\n");

		return 0;
	}

	m_IsTextureCacheDirty = true;

	const bool isSwizzled = CMaths::IsPowerOfTwo(size);
	if (!isSwizzled && mipCount > 1)
	{
		Warning("[CGCMRenderer] Mipmapped cubemaps need a power of two size\n");
		mipCount = 1;
	}

	// whole mip, 4 bytes per pixel (ARGB8)
	uint32 faceSize = 0;
	for (uint32 level = 0; level < mipCount; level++)
	{
		const uint32 levelSize = GetMipLevelSize(size, level);
		faceSize += levelSize * levelSize * 4;
	}

	const uint32 faceAlignment = GCM_TEXTURE_SWIZZLED_CUBEMAP_FACE_ALIGN_OFFSET;
	const uint32 faceStride = isSwizzled
		? (faceSize + faceAlignment - 1) & ~(faceAlignment - 1)
		: faceSize;

	RSXAllocation_t rsxAllocation = m_StaticHeap.Alloc(faceStride * 6, 128);
	if (!rsxAllocation.m_pPtr)
	{
		Warning("[CGCMRenderer] Failed to allocate texture buffer memory\n");

		return 0;
	}

	uint8* pTextureBuffer = reinterpret_cast<uint8*>(rsxAllocation.m_pPtr);
	for (uint32 face = 0; face < 6; face++)
	{
		uint8* pDst = pTextureBuffer + face * faceStride;
		for (uint32 level = 0; level < mipCount; level++)
		{
			const uint32 levelSize = GetMipLevelSize(size, level);
			if (ppFaces && ppFaces[level * 6 + face])
			{
				WriteSquareTextureLevel(
					format,
					reinterpret_cast<const uint8*>(ppFaces[level * 6 + face]),
					levelSize,
					isSwizzled,
					pDst);
			}

			pDst += levelSize * levelSize * 4;
		}
	}

	uint32 textureOffset;
	rsxAddressToOffset(pTextureBuffer, &textureOffset);

	TextureResource_t textureResource;
	textureResource.m_Alloc = rsxAllocation;
	textureResource.m_pBuffer = pTextureBuffer;
	textureResource.m_Offset = textureOffset;
	textureResource.m_Width = size;
	textureResource.m_Height = size;
	textureResource.m_MipCount = mipCount;
	textureResource.m_Format = format;
	textureResource.m_IsCubemap = true;
	textureResource.m_IsSwizzled = isSwizzled;
	textureResource.m_Size = faceStride * 6;
	const TextureHandle hTexture = m_TextureResources.AddHandle(textureResource);
	if (hTexture == 0)
	{
		Error("[CGCMRenderer] Texture resource table is full\n");

		m_StaticHeap.Free(rsxAllocation);

		return 0;
	}

	GCMGL_STATS_ADD(m_TextureBytes, faceStride * 6);

	return hTexture;
}

TextureHandle CGCMRenderer::CreateTexture(
	const TextureDesc_t& desc,
	const void* pData,
	uint32 dataSize)
{
	if (!ValidateTextureDesc(desc, pData, dataSize, "[CGCMRenderer]"))
	{
		return 0;
	}

	m_IsTextureCacheDirty = true;

	const bool isCube = desc.m_Kind == TextureKind_t::Cube;
	const bool isCompressed =
		CTextureLayout::IsCompressedFormat(desc.m_Format);
	const bool isSwizzled = isCompressed ||
		(desc.m_Width == desc.m_Height && CMaths::IsPowerOfTwo(desc.m_Width));
	const uint32 faceCount = isCube ? 6 : 1;
	const uint32 srcFaceStride = CTextureLayout::GetTextureFaceStride(desc);

	const uint32 pitch = desc.m_Width * 4;
	uint32 rowCount = 0;
	for (uint32 level = 0; level < desc.m_MipCount; level++)
	{
		rowCount += GetMipLevelSize(desc.m_Height, level);
	}

	const uint32 dstFaceStride = isSwizzled ? srcFaceStride : pitch * rowCount;
	const uint32 textureBufferSize = dstFaceStride * faceCount;
	RSXAllocation_t rsxAllocation = m_StaticHeap.Alloc(textureBufferSize, 128);
	if (!rsxAllocation.m_pPtr)
	{
		Warning("[CGCMRenderer] Failed to allocate texture buffer memory\n");

		return 0;
	}

	uint8* pTextureBuffer = reinterpret_cast<uint8*>(rsxAllocation.m_pPtr);
	const uint8* pBytes = static_cast<const uint8*>(pData);
	if (isCompressed)
	{
		memcpy(pTextureBuffer, pBytes,
			CTextureLayout::GetTexturePayloadByteSize(desc));
	}
	else
	{
		CUtlVector<uint32> spread;
		for (uint32 face = 0; face < faceCount; face++)
		{
			const uint8* pSrc = pBytes + face * srcFaceStride;
			uint8* pDst = pTextureBuffer + face * dstFaceStride;
			for (uint32 level = 0; level < desc.m_MipCount; level++)
			{
				const uint32 levelWidth = GetMipLevelSize(desc.m_Width, level);
				const uint32 levelHeight =
					GetMipLevelSize(desc.m_Height, level);
				if (isSwizzled)
				{
					WriteSwizzledLevel(pSrc, levelWidth, spread, pDst);
					pDst += levelWidth * levelHeight * 4;
				}
				else
				{
					WriteLinearLevel(
						pSrc, levelWidth, levelHeight, pitch, pDst);
					pDst += pitch * levelHeight;
				}

				pSrc += levelWidth * levelHeight * 4;
			}
		}
	}

	uint32 textureOffset;
	rsxAddressToOffset(pTextureBuffer, &textureOffset);

	TextureResource_t textureResource;
	textureResource.m_Alloc = rsxAllocation;
	textureResource.m_pBuffer = pTextureBuffer;
	textureResource.m_Offset = textureOffset;
	textureResource.m_Width = desc.m_Width;
	textureResource.m_Height = desc.m_Height;
	textureResource.m_MipCount = desc.m_MipCount;
	textureResource.m_Format = desc.m_Format;
	textureResource.m_IsCubemap = isCube;
	textureResource.m_IsSwizzled = isSwizzled;
	textureResource.m_Size = textureBufferSize;
	const TextureHandle hTexture = m_TextureResources.AddHandle(textureResource);
	if (hTexture == 0)
	{
		Error("[CGCMRenderer] Texture resource table is full\n");

		m_StaticHeap.Free(rsxAllocation);

		return 0;
	}

	GCMGL_STATS_ADD(m_TextureBytes, textureBufferSize);

	return hTexture;
}

void CGCMRenderer::SetTexture(
	TextureHandle hTexture,
	uint32 slot,
	ShaderStage_t stage,
	TextureWrapMode_t::Enum wrapMode)
{
	if (stage != ShaderStageFragment)
	{
		return;
	}

	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

	const TextureResource_t& textureResource = m_TextureResources.Element(
		textureIndex);

	uint32 gcmTextureFormat;
	uint32 texturePitch;

	switch (textureResource.m_Format)
	{
		case TextureFormat_t::R8:
			gcmTextureFormat = GCM_TEXTURE_FORMAT_B8 | GCM_TEXTURE_FORMAT_LIN;
			texturePitch = textureResource.m_Width * 1;

			break;
		case TextureFormat_t::RG8:
			gcmTextureFormat = GCM_TEXTURE_FORMAT_G8B8 | GCM_TEXTURE_FORMAT_LIN;
			texturePitch = textureResource.m_Width * 2;

			break;
		case TextureFormat_t::Depth24:
		case TextureFormat_t::Depth24Stencil8:
			gcmTextureFormat = GCM_TEXTURE_FORMAT_DEPTH24_D8 | GCM_TEXTURE_FORMAT_LIN;
			texturePitch = (textureResource.m_Width * 4 + 63) & ~63;

			break;
		case TextureFormat_t::BC1:
		case TextureFormat_t::SBC1:
			gcmTextureFormat = GCM_TEXTURE_FORMAT_DXT1 | GCM_TEXTURE_FORMAT_LIN;
			texturePitch = 0;

			break;
		case TextureFormat_t::BC3:
		case TextureFormat_t::SBC3:
			gcmTextureFormat =
				GCM_TEXTURE_FORMAT_DXT45 | GCM_TEXTURE_FORMAT_LIN;
			texturePitch = 0;

			break;
		case TextureFormat_t::RGB8:
		case TextureFormat_t::RGBA8:
		case TextureFormat_t::SRGBA8:
		case TextureFormat_t::ARGB8:
		case TextureFormat_t::SARGB8:
		default:
			gcmTextureFormat = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
			texturePitch = textureResource.m_Width * 4;

			break;
	}

	if (textureResource.m_IsSwizzled)
	{
		gcmTextureFormat &= ~GCM_TEXTURE_FORMAT_LIN;
		texturePitch = 0;
	}

	gcmTexture gcmTex;
	memset(&gcmTex, 0, sizeof(gcmTexture));
	gcmTex.format = static_cast<uint8>(gcmTextureFormat);
	gcmTex.mipmap = static_cast<uint8>(textureResource.m_MipCount);
	gcmTex.dimension = GCM_TEXTURE_DIMS_2D;
	gcmTex.cubemap =
		static_cast<uint8>(textureResource.m_IsCubemap ? GCM_TRUE : GCM_FALSE);
	gcmTex.remap =
		((GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
				  (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
				  (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
				  (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
				  (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
				  (GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
				  (GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
				  (GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT));
	gcmTex.width = static_cast<uint16>(textureResource.m_Width);
	gcmTex.height = static_cast<uint16>(textureResource.m_Height);
	gcmTex.depth = 1;
	gcmTex.location = GCM_LOCATION_RSX;
	gcmTex.pitch = texturePitch;
	gcmTex.offset = textureResource.m_Offset;

	rsxLoadTexture(context, slot, &gcmTex);

	rsxTextureControl(
		context,
		slot,
		GCM_TRUE,
		0 << 8,
		12 << 8,
		textureResource.m_MaxAniso);
	rsxTextureFilter(
		context,
		slot,
		0,
		textureResource.m_MipCount > 1
			? GCM_TEXTURE_LINEAR_MIPMAP_LINEAR
			: GCM_TEXTURE_LINEAR,
		GCM_TEXTURE_LINEAR,
		GCM_TEXTURE_CONVOLUTION_QUINCUNX);

	uint8 gcmWrapMode = GCM_TEXTURE_REPEAT;
	if (wrapMode == TextureWrapMode_t::ClampToEdge)
	{
		gcmWrapMode = GCM_TEXTURE_CLAMP_TO_EDGE;
	}
	else if (wrapMode == TextureWrapMode_t::MirroredRepeat)
	{
		gcmWrapMode = GCM_TEXTURE_MIRRORED_REPEAT;
	}

	const bool isSRGB = CTextureLayout::IsSRGBFormat(textureResource.m_Format);
	const uint8 gamma = isSRGB
		? GCM_TEXTURE_GAMMA_R | GCM_TEXTURE_GAMMA_G | GCM_TEXTURE_GAMMA_B
		: 0;

	rsxTextureWrapMode(
		context,
		slot,
		gcmWrapMode,
		gcmWrapMode,
		gcmWrapMode,
		0,
		textureResource.m_ZFunc,
		gamma);
}

void CGCMRenderer::SetTextureCompareMode(
	TextureHandle hTexture,
	TextureCompareMode_t::Enum compareMode)
{
	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

	TextureResource_t& textureResource = m_TextureResources.Element(
		textureIndex);

	if (compareMode == TextureCompareMode_t::RefToTexture)
	{
		textureResource.m_ZFunc = GCM_TEXTURE_ZFUNC_GEQUAL;
	}
	else
	{
		textureResource.m_ZFunc = GCM_TEXTURE_ZFUNC_NEVER;
	}
}

void CGCMRenderer::SetTextureAnisoLevel(
	TextureHandle hTexture,
	uint32 anisoLevel)
{
	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

	m_TextureResources.Element(textureIndex).m_MaxAniso =
		GetGCMMaxAniso(anisoLevel);
}

void CGCMRenderer::SetSampler(
	SamplerHandle hSampler,
	uint32 slot,
	ShaderStage_t stage)
{
	Warning("[CGCMRenderer] SetSampler not implemented\n");
}

void CGCMRenderer::UpdateTexture(
	TextureHandle hTexture,
	const void* pData,
	uint32 mipLevel)
{
	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

	const TextureResource_t& textureResource =
		m_TextureResources.Element(textureIndex);
	if (textureResource.m_IsCubemap)
	{
		Warning("[CGCMRenderer] UpdateTexture only supports 2D textures\n");

		return;
	}

	if (!pData)
	{
		Warning("[CGCMRenderer] UpdateTexture data is null\n");

		return;
	}

	if (mipLevel >= textureResource.m_MipCount)
	{
		Warning(
			"[CGCMRenderer] UpdateTexture mip level %u out of range\n",
			mipLevel);

		return;
	}

	if (!CTextureLayout::IsPayloadFormat(textureResource.m_Format))
	{
		Warning("[CGCMRenderer] UpdateTexture needs a payload format\n");

		return;
	}

	const bool isCompressed =
		CTextureLayout::IsCompressedFormat(textureResource.m_Format);
	const uint32 levelWidth = GetMipLevelSize(
		textureResource.m_Width,
		mipLevel);
	const uint32 levelHeight = GetMipLevelSize(
		textureResource.m_Height,
		mipLevel);
	const uint32 pitch = textureResource.m_Width * 4;
	uint32 dstOffset = 0;
	for (uint32 level = 0; level < mipLevel; level++)
	{
		if (isCompressed)
		{
			dstOffset += CTextureLayout::GetTextureLevelByteSize(
				textureResource.m_Format,
				textureResource.m_Width,
				textureResource.m_Height,
				level);
		}
		else if (textureResource.m_IsSwizzled)
		{
			dstOffset += GetMipLevelSize(textureResource.m_Width, level) *
				GetMipLevelSize(textureResource.m_Height, level) * 4;
		}
		else
		{
			dstOffset += pitch *
				GetMipLevelSize(textureResource.m_Height, level);
		}
	}

	uint8* pDst =
		reinterpret_cast<uint8*>(textureResource.m_pBuffer) + dstOffset;
	const uint8* pSrc = static_cast<const uint8*>(pData);
	if (isCompressed)
	{
		const uint32 levelSize = CTextureLayout::GetTextureLevelByteSize(
			textureResource.m_Format,
			textureResource.m_Width,
			textureResource.m_Height,
			mipLevel);
		memcpy(pDst, pSrc, levelSize);
	}
	else if (textureResource.m_IsSwizzled)
	{
		CUtlVector<uint32> spread;
		WriteSwizzledLevel(pSrc, levelWidth, spread, pDst);
	}
	else
	{
		WriteLinearLevel(pSrc, levelWidth, levelHeight, pitch, pDst);
	}

	__sync_synchronize();
	m_IsTextureCacheDirty = true;
}

void CGCMRenderer::DestroyTexture(TextureHandle hTexture)
{
	WaitPendingFrames();

	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

#ifdef GCMGL_STATS
	const TextureResource_t& textureResource =
		m_TextureResources.Element(textureIndex);
	if (!textureResource.m_IsRenderTarget &&
		m_TextureBytes >= textureResource.m_Size)
	{
		GCMGL_STATS_SUB(m_TextureBytes, textureResource.m_Size);
	}
#endif // GCMGL_STATS

	void* pTextureBuffer = m_TextureResources.Element(textureIndex).m_pBuffer;
	if (pTextureBuffer) m_StaticHeap.Free(
		m_TextureResources.Element(textureIndex).m_Alloc);

	m_TextureResources.RemoveHandle(hTexture);
}

UniformBlockLayoutHandle CGCMRenderer::CreateUniformBlockLayout(
	const UniformBlockLayout_t& layout)
{
	const int32 count = layout.m_UniformNames.Count();
	if (layout.m_UniformOffsets.Count() != count ||
		layout.m_UniformSizes.Count() != count)
	{
		return CRenderer::CreateUniformBlockLayout(layout);
	}

	UniformBlockLayout_t expandedLayout;
	expandedLayout.m_Binding = layout.m_Binding;
	expandedLayout.m_Size = layout.m_Size;
	for (int32 i = 0; i < count; i++)
	{
		const uint32 size = layout.m_UniformSizes[i];
		if (size <= sizeof(CVector4) || size == sizeof(CMatrix4))
		{
			expandedLayout.m_UniformNames.AddToTail(layout.m_UniformNames[i]);
			expandedLayout.m_UniformOffsets.AddToTail(
				layout.m_UniformOffsets[i]);
			expandedLayout.m_UniformSizes.AddToTail(size);
		}

		if (size <= sizeof(CVector4))
		{
			continue;
		}

		const uint32 elementCount = size / sizeof(CVector4);
		for (uint32 element = 0; element < elementCount; element++)
		{
			char suffix[16];
			sprintf(suffix, "[%u]", static_cast<unsigned>(element));
			expandedLayout.m_UniformNames.AddToTail(
				layout.m_UniformNames[i] + CFixedString(suffix));
			expandedLayout.m_UniformOffsets.AddToTail(
				layout.m_UniformOffsets[i] + element * sizeof(CVector4));
			expandedLayout.m_UniformSizes.AddToTail(sizeof(CVector4));
		}
	}

	return CRenderer::CreateUniformBlockLayout(expandedLayout);
}

void CGCMRenderer::SetConstantBuffer(
	BufferHandle hBuffer,
	UniformBlockLayoutHandle hLayout,
	uint32 slot,
	ShaderStage_t stage)
{
	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid buffer handle: %d\n", hBuffer);

		return;
	}

	int32 layoutIndex = (m_UniformBlockLayouts.IsHandleValid(hLayout) ? m_UniformBlockLayouts.GetIndexFromHandle(hLayout) : m_UniformBlockLayouts.InvalidIndex());
	if (layoutIndex == m_UniformBlockLayouts.InvalidIndex())
	{
		Warning(
			"[CGCMRenderer] Invalid uniform block layout handle: %d\n",
			hLayout);

		return;
	}

	if (m_PipelineState.m_hShaderProgram == 0)
	{
		Warning("[CGCMRenderer] Invalid shader program bound\n");

		return;
	}

	ProgramResource_t* pProgram = m_ProgramResources.GetHandle(
		m_PipelineState.m_hShaderProgram);
	if (!pProgram)
	{
		Warning("[CGCMRenderer] Invalid shader program bound\n");

		return;
	}

	CUtlMap<uint32, BoundUniform_t>& boundUniforms =
		pProgram->m_UniformBuffers;
	if (boundUniforms.Find(hLayout) == boundUniforms.InvalidIndex())
	{
		const UniformBlockLayout_t& newLayout = m_UniformBlockLayouts.Element(
			layoutIndex);
		UnbindOverlappingUniforms(boundUniforms, newLayout, stage);

		UniformShadow_t& uniformShadow =
			pProgram->m_UniformShadows[hLayout];
		uniformShadow.m_IsVertexDirty = true;
		uniformShadow.m_IsFragmentDirty = true;
	}

	BoundUniform_t boundUniform = {
		hBuffer,
		slot,
		stage
	};
	boundUniforms.Insert(hLayout, boundUniform);

	m_StateDirtyFlags = m_StateDirtyFlags | StateDirtyFlags_t::Uniforms;
}

void CGCMRenderer::UnbindOverlappingUniforms(
	CUtlMap<uint32, BoundUniform_t>& boundUniforms,
	const UniformBlockLayout_t& layout,
	ShaderStage_t stage)
{
	bool hasRemoved = true;
	while (hasRemoved)
	{
		hasRemoved = false;

		for (int32 i = boundUniforms.FirstInorder();
			boundUniforms.IsValidIndex(i);
			i = boundUniforms.NextInorder(i))
		{
			if (!(boundUniforms.Element(i).m_Stage & stage)) continue;

			const uint32 hOtherLayout = boundUniforms.Key(i);
			int32 otherLayoutIndex = (m_UniformBlockLayouts.IsHandleValid(hOtherLayout) ? m_UniformBlockLayouts.GetIndexFromHandle(hOtherLayout) : m_UniformBlockLayouts.InvalidIndex());
			if (otherLayoutIndex == m_UniformBlockLayouts.InvalidIndex())
			{
				continue;
			}

			if (HasCommonUniform(
				layout,
				m_UniformBlockLayouts.Element(otherLayoutIndex)))
			{
				boundUniforms.Remove(hOtherLayout);
				hasRemoved = true;

				break;
			}
		}
	}
}

int32 CGCMRenderer::GetUniformBlockBinding(
	ShaderProgramHandle hProgram,
	const char* pBlockName)
{
	return -1;
}

void CGCMRenderer::SetBlendState(const BlendState_t& state)
{
	m_PipelineState.m_BlendState = state;

	if (state.m_IsEnabled)
	{
		rsxSetBlendEnable(context, GCM_TRUE);
		if (state.m_IsAdditive)
		{
			rsxSetBlendFunc(
				context,
				GCM_ONE,
				GCM_ONE,
				GCM_ONE,
				GCM_ZERO);
		}
		else if (state.m_IsPremultiplied)
		{
			rsxSetBlendFunc(
				context,
				GCM_ONE,
				GCM_ONE_MINUS_SRC_ALPHA,
				GCM_ONE,
				GCM_ZERO);
		}
		else
		{
			rsxSetBlendFunc(
				context,
				GCM_SRC_ALPHA,
				GCM_ONE_MINUS_SRC_ALPHA,
				GCM_ONE,
				GCM_ZERO);
		}
		rsxSetBlendEquation(context, GCM_FUNC_ADD, GCM_FUNC_ADD);
	}
	else
	{
		rsxSetBlendEnable(context, GCM_FALSE);
	}
}

void CGCMRenderer::SetDepthStencilState(const DepthStencilState_t& state)
{
	m_PipelineState.m_DepthStencilState = state;

	rsxSetDepthTestEnable(context, state.m_IsDepthTest ? GCM_TRUE : GCM_FALSE);
	rsxSetDepthFunc(context, GCM_LEQUAL);
	rsxSetDepthWriteEnable(
		context,
		state.m_IsDepthWrite ? GCM_TRUE : GCM_FALSE);
}

void CGCMRenderer::SetCullMode(CullMode_t::Enum mode)
{
	m_CullMode = mode;

	rsxSetCullFaceEnable(
		context,
		mode != CullMode_t::None ? GCM_TRUE : GCM_FALSE);

	if (mode == CullMode_t::Front)
	{
		rsxSetCullFace(context, GCM_CULL_FRONT);
	}
	else if (mode == CullMode_t::Back)
	{
		rsxSetCullFace(context, GCM_CULL_BACK);
	}
}

void CGCMRenderer::ApplyVertexConstants(ShaderProgramHandle hProgram)
{
	if (hProgram == 0)
	{
		Warning("[CGCMRenderer] Invalid shader program bound\n");

		return;
	}

	ProgramResource_t* pProgram = m_ProgramResources.GetHandle(hProgram);
	if (!pProgram)
	{
		Warning("[CGCMRenderer] Invalid shader program handle: %u\n", hProgram);

		return;
	}

	CUtlMap<uint32, BoundUniform_t>& uniforms = pProgram->m_UniformBuffers;
	if (uniforms.Count() == 0)
	{
		return;
	}

	ProgramResource_t& programResource = *pProgram;

	const bool areRegistersStale = (m_hVertexConstantsProgram != hProgram);
	m_hVertexConstantsProgram = hProgram;

	for (int32 uniformIndex = uniforms.FirstInorder();
		uniforms.IsValidIndex(uniformIndex);
		uniformIndex = uniforms.NextInorder(uniformIndex))
	{
		const BoundUniform_t& boundUniform = uniforms.Element(uniformIndex);
		if (!(boundUniform.m_Stage & ShaderStageVertex)) continue;

		uint32 hLayout = uniforms.Key(uniformIndex);
		int32 layoutIndex = (m_UniformBlockLayouts.IsHandleValid(hLayout) ? m_UniformBlockLayouts.GetIndexFromHandle(hLayout) : m_UniformBlockLayouts.InvalidIndex());
		if (layoutIndex == m_UniformBlockLayouts.InvalidIndex()) continue;

		int32 bufferIndex = (m_BufferResources.IsHandleValid(boundUniform.m_hBuffer) ? m_BufferResources.GetIndexFromHandle(boundUniform.m_hBuffer) : m_BufferResources.InvalidIndex());
		if (bufferIndex == m_BufferResources.InvalidIndex()) continue;

		UniformShadow_t& uniformShadow = programResource.m_UniformShadows[hLayout];
		const UniformBlockLayout_t& uniformLayout = m_UniformBlockLayouts.Element(
			layoutIndex);
		if (uniformShadow.m_VertexData.Count() < int32(uniformLayout.m_Size))
		{
			uniformShadow.m_VertexData.SetCount(
				int32(uniformLayout.m_Size));
			uniformShadow.m_IsVertexDirty = true;
		}

		const float32* pBufferData = reinterpret_cast<const float32*>(
			m_BufferResources.Element(bufferIndex).m_pPtr);

		bool hasChanged = areRegistersStale ||
			uniformShadow.m_IsVertexDirty ||
			(memcmp(
				uniformShadow.m_VertexData.Base(),
				pBufferData,
				uniformLayout.m_Size) != 0);
		if (!hasChanged) continue;

		memcpy(
			uniformShadow.m_VertexData.Base(),
			pBufferData,
			uniformLayout.m_Size);

		if (uniformLayout.m_UniformNames.IsEmpty()) continue;

		CUtlMap<CFixedString, rsxProgramConst*>& constCache =
			programResource.m_VertexProgramConstCache;
		const uint8* pShadowData = uniformShadow.m_VertexData.Base();

		bool hasUniformMetadata =
			uniformLayout.m_UniformOffsets.Count() ==
			uniformLayout.m_UniformNames.Count() &&
			uniformLayout.m_UniformSizes.Count() == uniformLayout.m_UniformNames.Count();

		for (int32 uniformNameIndex = 0;
			uniformNameIndex < uniformLayout.m_UniformNames.Count();
			uniformNameIndex++)
		{
			const CFixedString& uniformName =
				uniformLayout.m_UniformNames[uniformNameIndex];

			int32 constCacheIndex = constCache.Find(uniformName);
			rsxProgramConst* pConst = (constCacheIndex != constCache.InvalidIndex()) ?
				constCache.Element(constCacheIndex) :
				rsxVertexProgramGetConst(
					const_cast<rsxVertexProgram*>(
						programResource.m_pVertexProgram),
					uniformName.Get());

			if (constCacheIndex == constCache.InvalidIndex())
			{
				constCache.Insert(uniformName, pConst);
			}

			if (!pConst)
			{
				//if (constCacheIndex == constCache.InvalidIndex())
				//{
					//Warning(
						//"[CGCMRenderer] Const: %s not found in prog: %u\n",
						//uniformName.Get(),
						//hProgram);
				//}

				continue;
			}

			const uint8* pElementBytes = pShadowData +
				(hasUniformMetadata ?
					uniformLayout.m_UniformOffsets[uniformNameIndex] :
					uint32(uniformNameIndex) *
						(uniformLayout.m_Size /
							uniformLayout.m_UniformNames.Count()));
			const float32* pElementData = reinterpret_cast<const float32*>(
				pElementBytes);

			if ((hasUniformMetadata ?
					uniformLayout.m_UniformSizes[uniformNameIndex] :
					(uniformLayout.m_Size /
						uniformLayout.m_UniformNames.Count())) ==
				sizeof(CMatrix4))
			{
				float32 transposed[16];
				for (uint32 row = 0; row < 4; row++)
				{
					for (uint32 col = 0; col < 4; col++)
					{
						transposed[row * 4 + col] = pElementData[col * 4 + row];
					}
				}

				rsxSetVertexProgramParameter(
					context,
					const_cast<rsxVertexProgram*>(
						programResource.m_pVertexProgram),
					pConst,
					transposed);
			}
			else
			{
				rsxSetVertexProgramParameter(
					context,
					const_cast<rsxVertexProgram*>(
						programResource.m_pVertexProgram),
					pConst,
					pElementData);
			}
		}

		uniformShadow.m_IsVertexDirty = false;
	}
}

void CGCMRenderer::ApplyFragmentConstants(ShaderProgramHandle hProgram)
{
	if (hProgram == 0)
	{
		Warning("[CGCMRenderer] Invalid shader program bound\n");

		return;
	}

	ProgramResource_t* pProgram = m_ProgramResources.GetHandle(hProgram);
	if (!pProgram)
	{
		Warning("[CGCMRenderer] Invalid shader program handle: %u\n", hProgram);

		return;
	}

	CUtlMap<uint32, BoundUniform_t>& uniforms = pProgram->m_UniformBuffers;
	if (uniforms.Count() == 0)
	{
		return;
	}

	ProgramResource_t& programResource = *pProgram;

	for (int32 uniformIndex = uniforms.FirstInorder();
		uniforms.IsValidIndex(uniformIndex);
		uniformIndex = uniforms.NextInorder(uniformIndex))
	{
		const BoundUniform_t& boundUniform = uniforms.Element(uniformIndex);
		if (!(boundUniform.m_Stage & ShaderStageFragment)) continue;

		uint32 hLayout = uniforms.Key(uniformIndex);
		int32 layoutIndex = (m_UniformBlockLayouts.IsHandleValid(hLayout) ? m_UniformBlockLayouts.GetIndexFromHandle(hLayout) : m_UniformBlockLayouts.InvalidIndex());
		if (layoutIndex == m_UniformBlockLayouts.InvalidIndex()) continue;

		int32 bufferIndex = (m_BufferResources.IsHandleValid(boundUniform.m_hBuffer) ? m_BufferResources.GetIndexFromHandle(boundUniform.m_hBuffer) : m_BufferResources.InvalidIndex());
		if (bufferIndex == m_BufferResources.InvalidIndex()) continue;

		UniformShadow_t& uniformShadow = programResource.m_UniformShadows[hLayout];
		const UniformBlockLayout_t& uniformLayout = m_UniformBlockLayouts.Element(
			layoutIndex);
		if (uniformShadow.m_FragmentData.Count() < int32(uniformLayout.m_Size))
		{
			uniformShadow.m_FragmentData.SetCount(
				int32(uniformLayout.m_Size));
			uniformShadow.m_IsFragmentDirty = true;
		}

		const float32* pBufferData = reinterpret_cast<const float32*>(
			m_BufferResources.Element(bufferIndex).m_pPtr);

		bool hasChanged = uniformShadow.m_IsFragmentDirty ||
			(memcmp(
				uniformShadow.m_FragmentData.Base(),
				pBufferData,
				uniformLayout.m_Size) != 0);
		if (!hasChanged) continue;

		memcpy(
			uniformShadow.m_FragmentData.Base(),
			pBufferData,
			uniformLayout.m_Size);

		if (uniformLayout.m_UniformNames.IsEmpty()) continue;

		rsxProgramConst* pFragmentConsts = rsxFragmentProgramGetConsts(
			const_cast<rsxFragmentProgram*>(programResource.m_pFragmentProgram));

		CUtlMap<CFixedString, rsxProgramConst*>& constCache =
			programResource.m_FragmentProgramConstCache;
		const uint8* pShadowData = uniformShadow.m_FragmentData.Base();

		bool hasUniformMetadata =
			uniformLayout.m_UniformOffsets.Count() ==
			uniformLayout.m_UniformNames.Count() &&
			uniformLayout.m_UniformSizes.Count() == uniformLayout.m_UniformNames.Count();

		for (int32 uniformNameIndex = 0;
			uniformNameIndex < uniformLayout.m_UniformNames.Count();
			uniformNameIndex++)
		{
			if (!pFragmentConsts) continue;

			const CFixedString& uniformName =
				uniformLayout.m_UniformNames[uniformNameIndex];

			int32 constCacheIndex = constCache.Find(uniformName);
			rsxProgramConst* pConst = (constCacheIndex != constCache.InvalidIndex()) ?
				constCache.Element(constCacheIndex) :
				rsxFragmentProgramGetConst(
					const_cast<rsxFragmentProgram*>(
						programResource.m_pFragmentProgram),
					uniformName.Get());

			if (constCacheIndex == constCache.InvalidIndex())
			{
				constCache.Insert(uniformName, pConst);
			}

			if (!pConst) continue;

			const float32* pElementData = reinterpret_cast<const float32*>(
				pShadowData +
				(hasUniformMetadata ?
					uniformLayout.m_UniformOffsets[uniformNameIndex] :
					uint32(uniformNameIndex) *
						(uniformLayout.m_Size /
							uniformLayout.m_UniformNames.Count())));

			float32 transposed[16];
			if ((hasUniformMetadata ?
					uniformLayout.m_UniformSizes[uniformNameIndex] :
					(uniformLayout.m_Size /
						uniformLayout.m_UniformNames.Count())) ==
				sizeof(CMatrix4))
			{
				for (uint32 row = 0; row < 4; row++)
				{
					for (uint32 col = 0; col < 4; col++)
					{
						transposed[row * 4 + col] = pElementData[col * 4 + row];
					}
				}

				pElementData = transposed;
			}

			int32 index = int32(pConst - pFragmentConsts);
			rsxSetFragmentProgramParameter(
				context,
				const_cast<rsxFragmentProgram*>(
					programResource.m_pFragmentProgram),
				&pFragmentConsts[index],
				pElementData,
				programResource.m_FragmentProgramOffset,
				GCM_LOCATION_RSX);
		}

		rsxLoadFragmentProgramLocation(
			context,
			const_cast<rsxFragmentProgram*>(programResource.m_pFragmentProgram),
			programResource.m_FragmentProgramOffset,
			GCM_LOCATION_RSX);

		uniformShadow.m_IsFragmentDirty = false;
	}
}

void CGCMRenderer::Draw(
	uint32 vertexCount,
	uint32 startVertex,
	const CMatrix4* pViewProjection,
	const CVector3* pAABBCenter,
	const CVector3* pAABBExtent)
{
	if (pViewProjection && pAABBCenter && pAABBExtent)
	{
		Plane_t frustumPlanes[6];
		ExtractFrustumPlanes(*pViewProjection, frustumPlanes);
		if (!TestAABBFrustum(*pAABBCenter, *pAABBExtent, frustumPlanes))
		{
			return;
		}
	}

	SetBaseVertex(0);
	FlushPipelineState();
	InvalidateCachesIfDirty();

	rsxDrawVertexArray(context, GCM_TYPE_TRIANGLES, startVertex, vertexCount);

	GCMGL_STATS_ADD(m_Stats.m_DrawCalls, 1);
	GCMGL_STATS_ADD(m_Stats.m_Triangles, vertexCount / 3);
}

void CGCMRenderer::DrawIndexed(
	uint32 indexCount,
	uint32 startIndex,
	int32 baseVertex,
	const CMatrix4* pViewProjection,
	const CVector3* pAABBCenter,
	const CVector3* pAABBExtent)
{
	if (m_PipelineState.m_hIndexBuffer == 0)
	{
		Warning("[CGCMRenderer] Invalid index buffer bound\n");

		return;
	}

	if (m_PipelineState.m_hShaderProgram == 0)
	{
		Warning("[CGCMRenderer] Invalid shader program bound\n");

		return;
	}

	if (pViewProjection && pAABBCenter && pAABBExtent)
	{
		Plane_t frustumPlanes[6];
		ExtractFrustumPlanes(*pViewProjection, frustumPlanes);
		if (!TestAABBFrustum(*pAABBCenter, *pAABBExtent, frustumPlanes))
		{
			return;
		}
	}

	int32 indexBufferIndex = (m_BufferResources.IsHandleValid(
		m_PipelineState.m_hIndexBuffer) ? m_BufferResources.GetIndexFromHandle(
		m_PipelineState.m_hIndexBuffer) : m_BufferResources.InvalidIndex());
	if (indexBufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning(
			"[CGCMRenderer] Invalid index buffer handle: %d\n",
			m_PipelineState.m_hIndexBuffer);

		return;
	}

	SetBaseVertex(baseVertex);
	FlushPipelineState();
	InvalidateCachesIfDirty();

	const BufferResource_t& indexResource =
		m_BufferResources.Element(indexBufferIndex);
	const uint32 indexOffset =
		indexResource.m_Offset +
		(startIndex * GetIndexSize(indexResource.m_IndexFormat)) +
		uint32(m_PipelineState.m_IndexOffset);
	rsxDrawIndexArray(
		context,
		GCM_TYPE_TRIANGLES,
		indexOffset,
		indexCount,
		indexResource.m_IndexFormat == IndexFormat_t::UInt16
			? GCM_INDEX_TYPE_16B
			: GCM_INDEX_TYPE_32B,
		GCM_LOCATION_RSX);

	GCMGL_STATS_ADD(m_Stats.m_DrawCalls, 1);
	GCMGL_STATS_ADD(m_Stats.m_Triangles, indexCount / 3);
}


void CGCMRenderer::DrawIndexedInstanced(
	uint32 indexCount,
	uint32 startIndex,
	int32 baseVertex,
	uint32 vertexCount,
	BufferHandle hInstanceBuffer,
	uint32 firstInstance,
	uint32 instanceCount,
	const CVertexLayout& instanceLayout)
{
	if (instanceCount == 0 || indexCount == 0 || vertexCount == 0) return;

	if (vertexCount > 65535)
	{
		Warning(
			"[CGCMRenderer] Vertex count %u exceeds frequency divider range\n",
			vertexCount);

		return;
	}

	const ShaderProgramHandle hProgram = m_PipelineState.m_hShaderProgram;
	if (!hProgram) return;

	const BufferHandle hVertexBuffer = m_PipelineState.m_hVertexBuffer;
	const BufferHandle hIndexBuffer = m_PipelineState.m_hIndexBuffer;
	if (!hVertexBuffer || !hIndexBuffer || !hInstanceBuffer) return;
	if (!m_PipelineState.m_pVertexLayout) return;

	int32 vertexBufferIndex = (m_BufferResources.IsHandleValid(hVertexBuffer) ? m_BufferResources.GetIndexFromHandle(hVertexBuffer) : m_BufferResources.InvalidIndex());
	int32 indexBufferIndex = (m_BufferResources.IsHandleValid(hIndexBuffer) ? m_BufferResources.GetIndexFromHandle(hIndexBuffer) : m_BufferResources.InvalidIndex());
	int32 instanceBufferIndex = (m_BufferResources.IsHandleValid(hInstanceBuffer) ? m_BufferResources.GetIndexFromHandle(hInstanceBuffer) : m_BufferResources.InvalidIndex());
	if (vertexBufferIndex == m_BufferResources.InvalidIndex() ||
		indexBufferIndex == m_BufferResources.InvalidIndex() ||
		instanceBufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGCMRenderer] Invalid buffer handle for instanced draw\n");

		return;
	}

	const IndexFormat_t::Enum sourceFormat =
		m_BufferResources.Element(indexBufferIndex).m_IndexFormat;
	const uint64 indexOffset = m_PipelineState.m_IndexOffset +
		uint64(startIndex) * GetIndexSize(sourceFormat);
	const uint32 drawInstanceCount = instanceCount < s_MaxInstancesPerDraw
		? instanceCount
		: s_MaxInstancesPerDraw;
	uint32 neededCopies = 1;
	while (neededCopies < drawInstanceCount)
	{
		neededCopies <<= 1;
	}

	ReplicatedIndexCacheKey_t cacheKey;
	cacheKey.m_hIndexBuffer = hIndexBuffer;
	cacheKey.m_IndexOffset = indexOffset;
	cacheKey.m_IndexCount = indexCount;
	cacheKey.m_VertexCount = vertexCount;
	int32 cacheIndex = m_ReplicatedIndexCache.Find(cacheKey);
	const bool hasCacheEntry =
		cacheIndex != m_ReplicatedIndexCache.InvalidIndex();
	const uint32 existingCopies = hasCacheEntry
		? m_ReplicatedIndexCache.Element(cacheIndex).m_CopyCount
		: 0;
	const uint32 existingSize = hasCacheEntry
		? m_ReplicatedIndexCache.Element(cacheIndex).m_ReplicatedSize
		: 0;

	uint32 budgetedCopies = neededCopies;
	while (budgetedCopies > 1)
	{
		const IndexFormat_t::Enum budgetedFormat =
			uint64(budgetedCopies) * vertexCount <= 65536
				? IndexFormat_t::UInt16
				: IndexFormat_t::UInt32;
		const uint64 budgetedSize = uint64(budgetedCopies) * indexCount *
			GetIndexSize(budgetedFormat);
		if (budgetedSize <= s_MaxReplicatedIndexBytes &&
			m_ReplicatedIndexBytes - existingSize + budgetedSize <=
				s_MaxTotalReplicatedIndexBytes)
		{
			break;
		}
		budgetedCopies >>= 1;
	}

	bool needsBuild = budgetedCopies > existingCopies;
	if (needsBuild)
	{
		uint32 buildCopies = budgetedCopies;
		IndexFormat_t::Enum replicatedFormat = IndexFormat_t::UInt16;
		uint32 replicatedSize = 0;
		RSXAllocation_t replicatedAlloc;
		while (buildCopies > existingCopies)
		{
			replicatedFormat =
				uint64(buildCopies) * vertexCount <= 65536
					? IndexFormat_t::UInt16
					: IndexFormat_t::UInt32;
			replicatedSize = uint32(uint64(buildCopies) * indexCount *
				GetIndexSize(replicatedFormat));
			replicatedAlloc = m_StaticHeap.Alloc(replicatedSize, 128);
			if (replicatedAlloc.m_pPtr) break;
			if (buildCopies == 1) break;

			buildCopies >>= 1;
		}

		if (!replicatedAlloc.m_pPtr)
		{
			bool hasWarned = false;
			ReplicatedIndexCache_t* pExistingEntry = GCMGL_NULL;
			if (hasCacheEntry)
			{
				pExistingEntry = &m_ReplicatedIndexCache.Element(cacheIndex);
				hasWarned = pExistingEntry->m_HasWarnedStaticHeapOOM;
			}
			if (!hasWarned)
			{
				Warning(
					"[CGCMRenderer] Static heap OOM for replicated index buffer\n");
				if (pExistingEntry)
				{
					pExistingEntry->m_HasWarnedStaticHeapOOM = true;
				}
				else
				{
					ReplicatedIndexCache_t warnedEntry;
					warnedEntry.m_HasWarnedStaticHeapOOM = true;
					m_ReplicatedIndexCache.Insert(cacheKey, warnedEntry);
				}
			}
			if (existingCopies == 0)
			{
				return;
			}
		}
		if (replicatedAlloc.m_pPtr)
		{
			const uint8* pIndexData = reinterpret_cast<const uint8*>(
				m_BufferResources.Element(indexBufferIndex).m_pPtr) + indexOffset;
			const uint16* pShortIndices =
				reinterpret_cast<const uint16*>(pIndexData);
			const uint32* pIndices = reinterpret_cast<const uint32*>(pIndexData);
			uint8* pDst = reinterpret_cast<uint8*>(replicatedAlloc.m_pPtr);
			uint16* pDstShort = reinterpret_cast<uint16*>(pDst);
			uint32* pDstInt = reinterpret_cast<uint32*>(pDst);
			for (uint32 copy = 0; copy < buildCopies; copy++)
			{
				for (uint32 j = 0; j < indexCount; j++)
				{
					const uint32 index = sourceFormat == IndexFormat_t::UInt16
						? pShortIndices[j]
						: pIndices[j];
					const uint32 replicatedIndex = index + copy * vertexCount;
					if (replicatedFormat == IndexFormat_t::UInt16)
					{
						pDstShort[copy * indexCount + j] =
							uint16(replicatedIndex);
					}
					else
					{
						pDstInt[copy * indexCount + j] = replicatedIndex;
					}
				}
			}

			__sync_synchronize();

			BufferResource_t replicatedResource;
			replicatedResource.m_pPtr = replicatedAlloc.m_pPtr;
			replicatedResource.m_Offset = replicatedAlloc.m_Offset;
			replicatedResource.m_Size = replicatedSize;
			replicatedResource.m_Alloc = replicatedAlloc;
			replicatedResource.m_IndexFormat = replicatedFormat;
			const BufferHandle hReplicated = m_BufferResources.AddHandle(
				replicatedResource);
			if (hReplicated == 0)
			{
				m_StaticHeap.Free(replicatedAlloc);

				return;
			}
			GCMGL_STATS_ADD(m_BufferBytes, replicatedSize);
			m_IsVertexCacheDirty = true;

			if (cacheIndex != m_ReplicatedIndexCache.InvalidIndex())
			{
				const BufferHandle hOldReplicated =
					m_ReplicatedIndexCache.Element(cacheIndex).m_hReplicatedBuffer;
				ReplicatedIndexCache_t& cacheEntry =
					m_ReplicatedIndexCache.Element(cacheIndex);
				cacheEntry.m_hReplicatedBuffer = hReplicated;
				cacheEntry.m_CopyCount = buildCopies;
				cacheEntry.m_ReplicatedSize = replicatedSize;
				cacheEntry.m_ReplicatedFormat = replicatedFormat;
				m_ReplicatedIndexBytes =
					m_ReplicatedIndexBytes - existingSize + replicatedSize;

				if (hOldReplicated) DestroyBuffer(hOldReplicated);
			}
			else
			{
				ReplicatedIndexCache_t cacheEntry;
				cacheEntry.m_hReplicatedBuffer = hReplicated;
				cacheEntry.m_CopyCount = buildCopies;
				cacheEntry.m_ReplicatedSize = replicatedSize;
				cacheEntry.m_ReplicatedFormat = replicatedFormat;
				if (m_ReplicatedIndexCache.Insert(cacheKey, cacheEntry) == -1)
				{
					DestroyBuffer(hReplicated);

					return;
				}
				m_ReplicatedIndexBytes += replicatedSize;
			}

			cacheIndex = m_ReplicatedIndexCache.Find(cacheKey);
			if (cacheIndex == m_ReplicatedIndexCache.InvalidIndex())
			{
				return;
			}

			vertexBufferIndex = (m_BufferResources.IsHandleValid(hVertexBuffer) ? m_BufferResources.GetIndexFromHandle(hVertexBuffer) : m_BufferResources.InvalidIndex());
			indexBufferIndex = (m_BufferResources.IsHandleValid(hIndexBuffer) ? m_BufferResources.GetIndexFromHandle(hIndexBuffer) : m_BufferResources.InvalidIndex());
			instanceBufferIndex = (m_BufferResources.IsHandleValid(hInstanceBuffer) ? m_BufferResources.GetIndexFromHandle(hInstanceBuffer) : m_BufferResources.InvalidIndex());
			if (vertexBufferIndex == m_BufferResources.InvalidIndex() ||
				indexBufferIndex == m_BufferResources.InvalidIndex() ||
				instanceBufferIndex == m_BufferResources.InvalidIndex())
			{
				return;
			}
		}
	}

	const ReplicatedIndexCache_t cache =
		m_ReplicatedIndexCache.Element(cacheIndex);
	int32 replicatedBufferIndex = (m_BufferResources.IsHandleValid(
		cache.m_hReplicatedBuffer) ? m_BufferResources.GetIndexFromHandle(
		cache.m_hReplicatedBuffer) : m_BufferResources.InvalidIndex());
	if (replicatedBufferIndex == m_BufferResources.InvalidIndex())
	{
		return;
	}

	SetBaseVertex(baseVertex);
	FlushPipelineState();
	ApplyVertexConstants(hProgram);
	ApplyFragmentConstants(hProgram);
	InvalidateCachesIfDirty();

	const BufferResource_t& vertexResource =
		m_BufferResources.Element(vertexBufferIndex);
	const uint32 vertexStride = m_PipelineState.m_VertexStride
		? m_PipelineState.m_VertexStride
		: m_PipelineState.m_pVertexLayout->GetStride();
	uint16 moduloMask = 0;
	const CUtlVector<VertexAttribute_t>& vertexAttributes =
		m_PipelineState.m_pVertexLayout->GetAttributes();
	for (int32 i = 0; i < vertexAttributes.Count(); i++)
	{
		const VertexAttribute_t& attribute = vertexAttributes[i];
		if (attribute.m_Name.IsEmpty()) continue;
		if (attribute.m_VertexSemantic == VertexSemantic_t::Unspecified)
		{
			continue;
		}

		const uint32 attributeLocation = GetVertexSemanticAttributeIndex(
			attribute.m_VertexSemantic);
		if (attributeLocation == 0xFFFFFFFF) continue;

		uint32 components;
		uint8 dataType;
		switch (attribute.m_Format)
		{
			case VertexFormat_t::Float:
				components = 1;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
			case VertexFormat_t::Float2:
				components = 2;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
			case VertexFormat_t::Float3:
				components = 3;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
			case VertexFormat_t::UByte4_Norm:
				components = 4;
				dataType = GCM_VERTEX_DATA_TYPE_U8;

				break;
			case VertexFormat_t::Short4_Norm:
				components = 4;
				dataType = s_VertexDataTypeS16Norm;

				break;
			case VertexFormat_t::Half2:
				components = 2;
				dataType = s_VertexDataTypeF16;

				break;
			default:
				components = 4;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
		}

		void* pAttributePtr =
			reinterpret_cast<char*>(vertexResource.m_pPtr) +
			m_PipelineState.m_VertexOffset + attribute.m_Offset +
			baseVertex * int32(vertexStride);
		uint32 attributeOffset;
		rsxAddressToOffset(pAttributePtr, &attributeOffset);
		rsxBindVertexArrayAttrib(
			context,
			uint8(attributeLocation),
			uint16(vertexCount),
			attributeOffset,
			uint8(vertexStride),
			uint8(components),
			dataType,
			GCM_LOCATION_RSX);
		moduloMask |= uint16(1u << attributeLocation);
	}

	const BufferResource_t& instanceResource =
		m_BufferResources.Element(instanceBufferIndex);
	const BufferResource_t& replicatedResource =
		m_BufferResources.Element(replicatedBufferIndex);
	const uint32 instanceStride = instanceLayout.GetStride();
	const CUtlVector<VertexAttribute_t>& instanceAttributes =
		instanceLayout.GetAttributes();
	uint32 remaining = instanceCount;
	uint32 currentFirst = firstInstance;
	while (remaining > 0)
	{
		const uint32 subCount = remaining < cache.m_CopyCount
			? remaining
			: cache.m_CopyCount;
		uint16 dividerMask = moduloMask;
		uint32 instanceSlots = 0;
		for (int32 i = 0; i < instanceAttributes.Count(); i++)
		{
			const VertexAttribute_t& attribute = instanceAttributes[i];
			if (attribute.m_Name.IsEmpty()) continue;
			if (attribute.m_VertexSemantic == VertexSemantic_t::Unspecified)
			{
				continue;
			}

			const uint32 attributeLocation = GetVertexSemanticAttributeIndex(
				attribute.m_VertexSemantic);
			if (attributeLocation == 0xFFFFFFFF) continue;

			uint32 components = 4;
			switch (attribute.m_Format)
			{
				case VertexFormat_t::Float:
					components = 1;

					break;
				case VertexFormat_t::Float2:
					components = 2;

					break;
				case VertexFormat_t::Float3:
					components = 3;

					break;
				default:
					components = 4;

					break;
			}

			rsxBindVertexArrayAttrib(
				context,
				uint8(attributeLocation),
				uint16(vertexCount),
				instanceResource.m_Offset +
					currentFirst * instanceStride + attribute.m_Offset,
				uint8(instanceStride),
				uint8(components),
				GCM_VERTEX_DATA_TYPE_F32,
				GCM_LOCATION_RSX);
			instanceSlots |= 1u << attributeLocation;
			dividerMask &= uint16(~(1u << attributeLocation));
		}

		rsxSetFrequencyDividerOperation(context, dividerMask);
		rsxInvalidateVertexCache(context);
		rsxInvalidateTextureCache(context, GCM_INVALIDATE_TEXTURE);
		rsxDrawIndexArray(
			context,
			GCM_TYPE_TRIANGLES,
			replicatedResource.m_Offset,
			subCount * indexCount,
			cache.m_ReplicatedFormat == IndexFormat_t::UInt16
				? GCM_INDEX_TYPE_16B
				: GCM_INDEX_TYPE_32B,
			GCM_LOCATION_RSX);

		GCMGL_STATS_ADD(m_Stats.m_DrawCalls, 1);
		GCMGL_STATS_ADD(
			m_Stats.m_Triangles, uint64(indexCount / 3) * subCount);

		UnbindInstanceAttributes(instanceSlots);
		remaining -= subCount;
		currentFirst += subCount;
	}

	rsxSetFrequencyDividerOperation(context, uint16(0xFFFF));
	m_StateDirtyFlags = m_StateDirtyFlags | StateDirtyFlags_t::VertexBuffer;

	rsxFlushBuffer(context);
}

void CGCMRenderer::DrawIndexedInstances(
	const DrawIndexedInstancesCommand_t* pParams,
	uint32 drawCount,
	BufferHandle hInstanceBuffer,
	const CVertexLayout& instanceLayout)
{
	for (uint32 i = 0; i < drawCount; i++)
	{
		const DrawIndexedInstancesCommand_t& params = pParams[i];
		if (params.m_IndexCount == 0 || params.m_InstanceCount == 0 ||
			params.m_VertexCount == 0) continue;

		DrawIndexedInstanced(
			params.m_IndexCount,
			params.m_StartIndex,
			params.m_BaseVertex,
			params.m_VertexCount,
			hInstanceBuffer,
			params.m_FirstInstance,
			params.m_InstanceCount,
			instanceLayout);
	}
}

uint32 CGCMRenderer::GetVertexSemanticAttributeIndex(
	VertexSemantic_t::Enum vertexSemantic)
{
	switch (vertexSemantic)
	{
		case VertexSemantic_t::Position: return GCM_VERTEX_ATTRIB_POS;
		case VertexSemantic_t::Weight: return GCM_VERTEX_ATTRIB_WEIGHT;
		case VertexSemantic_t::Normal: return GCM_VERTEX_ATTRIB_NORMAL;
		case VertexSemantic_t::Color0: return GCM_VERTEX_ATTRIB_COLOR0;
		case VertexSemantic_t::Color1: return GCM_VERTEX_ATTRIB_COLOR1;
		case VertexSemantic_t::Fog: return GCM_VERTEX_ATTRIB_FOG;
		case VertexSemantic_t::PointSize: return GCM_VERTEX_ATTRIB_POINT_SIZE;
		case VertexSemantic_t::EdgeFlag: return GCM_VERTEX_ATTRIB_EDGEFLAG;
		case VertexSemantic_t::TexCoord0: return GCM_VERTEX_ATTRIB_TEX0;
		case VertexSemantic_t::TexCoord1: return GCM_VERTEX_ATTRIB_TEX1;
		case VertexSemantic_t::TexCoord2: return GCM_VERTEX_ATTRIB_TEX2;
		case VertexSemantic_t::TexCoord3: return GCM_VERTEX_ATTRIB_TEX3;
		case VertexSemantic_t::TexCoord4: return GCM_VERTEX_ATTRIB_TEX4;
		case VertexSemantic_t::TexCoord5: return GCM_VERTEX_ATTRIB_TEX5;
		case VertexSemantic_t::TexCoord6: return GCM_VERTEX_ATTRIB_TEX6;
		case VertexSemantic_t::Tangent: return GCM_VERTEX_ATTRIB_TANGENT;
		case VertexSemantic_t::TexCoord7: return GCM_VERTEX_ATTRIB_TEX7;
		case VertexSemantic_t::Binormal: return GCM_VERTEX_ATTRIB_BINORMAL;
		default: return 0xFFFFFFFF;
	}
}

void CGCMRenderer::BindVertexAttributes(
	const CVertexLayout* pLayout,
	uint32 vertexStride,
	uint32 offset)
{
	if (!pLayout)
	{
		Warning("[CGCMRenderer] Invalid vertex layout\n");

		return;
	}

	if (m_PipelineState.m_hVertexBuffer == 0)
	{
		Warning("[CGCMRenderer] Invalid vertex buffer bound\n");

		return;
	}

	int32 vertexBufferIndex = (m_BufferResources.IsHandleValid(
		m_PipelineState.m_hVertexBuffer) ? m_BufferResources.GetIndexFromHandle(
		m_PipelineState.m_hVertexBuffer) : m_BufferResources.InvalidIndex());
	if (vertexBufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning(
			"[CGCMRenderer] Invalid vertex buffer handle: %d\n",
			m_PipelineState.m_hVertexBuffer);

		return;
	}

	if (m_PipelineState.m_hShaderProgram == 0)
	{
		Warning("[CGCMRenderer] Invalid shader program bound\n");

		return;
	}

	if ((m_ProgramResources.IsHandleValid(m_PipelineState.m_hShaderProgram) ? m_ProgramResources.GetIndexFromHandle(m_PipelineState.m_hShaderProgram) : m_ProgramResources.InvalidIndex()) ==
		m_ProgramResources.InvalidIndex())
	{
		Warning(
			"[CGCMRenderer] Invalid shader program handle: %d\n",
			m_PipelineState.m_hShaderProgram);

		return;
	}

	const CUtlVector<VertexAttribute_t>& attributes = pLayout->GetAttributes();
	uint32 usedSlots = 0;
	for (int32 attributeIndex = 0;
		attributeIndex < attributes.Count();
		attributeIndex++)
	{
		const VertexAttribute_t& attribute = attributes[attributeIndex];
		if (attribute.m_Name.IsEmpty()) continue;

		const uint32 stride =
			vertexStride ? vertexStride : pLayout->GetStride();
		void* pAttributePtr =
			reinterpret_cast<char*>(
				m_BufferResources.Element(vertexBufferIndex).m_pPtr) +
			offset + attribute.m_Offset + m_BaseVertex * int32(stride);
		uint32 attributeLocation = 0xFFFFFFFF;
		uint32 attributeOffset;
		uint32 components;
		uint8 dataType;

		if (attribute.m_VertexSemantic != VertexSemantic_t::Unspecified)
		{
			attributeLocation = GetVertexSemanticAttributeIndex(
				attribute.m_VertexSemantic);
		}

		if (attributeLocation == 0xFFFFFFFF) continue;

		switch (attribute.m_Format)
		{
			case VertexFormat_t::Float:
				components = 1;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
			case VertexFormat_t::Float2:
				components = 2;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
			case VertexFormat_t::Float3:
				components = 3;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
			case VertexFormat_t::Float4:
				components = 4;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
			case VertexFormat_t::UByte4_Norm:
				components = 4;
				dataType = GCM_VERTEX_DATA_TYPE_U8;

				break;
			case VertexFormat_t::Short4_Norm:
				components = 4;
				dataType = s_VertexDataTypeS16Norm;

				break;
			case VertexFormat_t::Half2:
				components = 2;
				dataType = s_VertexDataTypeF16;

				break;
			default:
				components = 3;
				dataType = GCM_VERTEX_DATA_TYPE_F32;

				break;
		}

		rsxAddressToOffset(pAttributePtr, &attributeOffset);

		rsxBindVertexArrayAttrib(
			context,
			attributeLocation,
			0,
			attributeOffset,
			uint16(stride),
			uint8(components),
			dataType,
			GCM_LOCATION_RSX);
		usedSlots |= 1u << attributeLocation;
	}

	UnbindVertexAttributes(m_BoundAttributeSlots & ~usedSlots);
	m_BoundAttributeSlots = usedSlots;
}

void CGCMRenderer::UnbindVertexAttributes(uint32 slots)
{
	for (uint32 i = 0; i < s_VertexAttributeCount; i++)
	{
		if ((slots & (1u << i)) == 0) continue;

		rsxBindVertexArrayAttrib(
			context,
			uint8(i),
			0,
			0,
			0,
			0,
			GCM_VERTEX_DATA_TYPE_F32,
			GCM_LOCATION_RSX);
	}
}

void CGCMRenderer::UnbindInstanceAttributes(uint32 instanceSlots)
{
	UnbindVertexAttributes(instanceSlots);

	if ((m_BoundAttributeSlots & instanceSlots) != 0)
	{
		m_BoundAttributeSlots &= ~instanceSlots;
		m_StateDirtyFlags = m_StateDirtyFlags | StateDirtyFlags_t::VertexBuffer;
	}
}

void CGCMRenderer::SetBaseVertex(int32 baseVertex)
{
	if (m_BaseVertex == baseVertex) return;

	m_BaseVertex = baseVertex;
	m_StateDirtyFlags = m_StateDirtyFlags | StateDirtyFlags_t::VertexBuffer;
}

void CGCMRenderer::InvalidateCachesIfDirty()
{
	if (m_IsVertexCacheDirty)
	{
		rsxInvalidateVertexCache(context);
		m_IsVertexCacheDirty = false;
	}

	if (m_IsTextureCacheDirty)
	{
		rsxInvalidateTextureCache(context, GCM_INVALIDATE_TEXTURE);
		m_IsTextureCacheDirty = false;
	}
}

void CGCMRenderer::FlushProgramState()
{
	if (m_PipelineState.m_hShaderProgram == 0)
	{
		Warning("[CGCMRenderer] Invalid shader program bound\n");

		return;
	}

	int32 programIndex = (m_ProgramResources.IsHandleValid(
		m_PipelineState.m_hShaderProgram) ? m_ProgramResources.GetIndexFromHandle(
		m_PipelineState.m_hShaderProgram) : m_ProgramResources.InvalidIndex());
	if (programIndex == m_ProgramResources.InvalidIndex())
	{
		Warning(
			"[CGCMRenderer] Invalid shader program handle: %d\n",
			m_PipelineState.m_hShaderProgram);

		return;
	}

	const ProgramResource_t& programResource = m_ProgramResources.Element(
		programIndex);
	rsxLoadVertexProgram(
		context,
		const_cast<rsxVertexProgram*>(programResource.m_pVertexProgram),
		programResource.m_pVertexProgramUCode);
	rsxLoadFragmentProgramLocation(
		context,
		const_cast<rsxFragmentProgram*>(programResource.m_pFragmentProgram),
		programResource.m_FragmentProgramOffset,
		GCM_LOCATION_RSX);

	m_hVertexConstantsProgram = 0;
}

void CGCMRenderer::WaitFrame(uint32 frame)
{
	const vu32* pLabel = reinterpret_cast<const vu32*>(
		gcmGetLabelAddress(s_FlipLabelIndex));
	while (*pLabel < frame)
	{
		usleep(30);
	}
}

void CGCMRenderer::WaitPendingFrames()
{
	if (!m_HasPendingFrames) return;

	WaitFrame(m_FrameCount);
	m_HasPendingFrames = false;
}

#ifdef PS3_SPU_ENABLED
void CGCMRenderer::MarkUniformsDirty(ShaderProgramHandle hProgram)
{
	ProgramResource_t* pProgram = m_ProgramResources.GetHandle(hProgram);
	if (!pProgram)
	{
		return;
	}

	CUtlMap<uint32, UniformShadow_t>& uniformShadows =
		pProgram->m_UniformShadows;
	for (int32 i = uniformShadows.FirstInorder();
		uniformShadows.IsValidIndex(i);
		i = uniformShadows.NextInorder(i))
	{
		uniformShadows.Element(i).m_IsVertexDirty = true;
		uniformShadows.Element(i).m_IsFragmentDirty = true;
	}
}
#endif // PS3_SPU_ENABLED

void CGCMRenderer::SetSurfaceBounds(uint32 width, uint32 height)
{
	SetViewport(Viewport_t(0.0f, 0.0f, float32(width), float32(height)));

	SetScissor(Rect_t(0, 0, width, height));

	for (int32 i = 0; i < 8; i++)
	{
		rsxSetViewportClip(context, i, width, height);
	}
}

void CGCMRenderer::SetMultisampleEnabled(bool isEnabled)
{
	if (isEnabled == m_IsMultisampleEnabled)
	{
		return;
	}

	m_IsMultisampleEnabled = isEnabled;
	rsxSetAntialiasingControl(
		context,
		isEnabled ? GCM_TRUE : GCM_FALSE,
		m_IsAlphaToCoverageEnabled ? GCM_TRUE : GCM_FALSE,
		GCM_FALSE,
		0xFFFF);
}

void CGCMRenderer::SetAlphaToCoverageEnabled(bool isEnabled)
{
	if (isEnabled == m_IsAlphaToCoverageEnabled)
	{
		return;
	}

	m_IsAlphaToCoverageEnabled = isEnabled;
	rsxSetAntialiasingControl(
		context,
		m_IsMultisampleEnabled ? GCM_TRUE : GCM_FALSE,
		m_IsAlphaToCoverageEnabled ? GCM_TRUE : GCM_FALSE,
		GCM_FALSE,
		0xFFFF);
}


void CGCMRenderer::BindColorTarget(uint8 slot)
{
	const bool isMultisampled = m_IsIntermediateActive && m_pMultisampleColor;

	gcmTexture texture;
	memset(&texture, 0, sizeof(texture));
	texture.format = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
	texture.mipmap = 1;
	texture.dimension = GCM_TEXTURE_DIMS_2D;
	texture.remap =
		(GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
		(GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
		(GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
		(GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
		(GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
		(GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
		(GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
		(GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT);
	texture.width = uint16(display_width);
	texture.height = uint16(display_height);
	texture.depth = 1;
	texture.location = GCM_LOCATION_RSX;
	texture.pitch = color_pitch;
	texture.offset = m_PostProcessState.m_pVertexProgram &&
			m_PostProcessState.m_pQuadVertices &&
			m_PostProcessState.m_pFragmentProgramBuffer
		? m_PostProcessState.m_OffscreenColorOffset
		: color_offset[curr_fb];

	if (isMultisampled)
	{
		texture.width = uint16(display_width * s_MaxMSAASampleCount);
		texture.pitch = m_MultisampleSurface.colorPitch[0];
		texture.offset = m_MultisampleSurface.colorOffset[0];
	}
	else if (m_IsIntermediateActive)
	{
		const gcmSurface& surface = m_RenderTargetResources.Element(
			(m_RenderTargetResources.IsHandleValid(m_hIntermediateTarget) ? m_RenderTargetResources.GetIndexFromHandle(m_hIntermediateTarget) : m_RenderTargetResources.InvalidIndex())).m_Surface;
		texture.pitch = surface.colorPitch[0];
		texture.offset = surface.colorOffset[0];
	}

	const uint8 filter = isMultisampled
		? GCM_TEXTURE_LINEAR
		: GCM_TEXTURE_NEAREST;

	rsxLoadTexture(context, slot, &texture);
	rsxTextureControl(
		context,
		slot,
		GCM_TRUE,
		0,
		0,
		GCM_TEXTURE_MAX_ANISO_1);
	rsxTextureFilter(
		context,
		slot,
		0,
		filter,
		filter,
		GCM_TEXTURE_CONVOLUTION_QUINCUNX);
	rsxTextureWrapMode(
		context,
		slot,
		GCM_TEXTURE_CLAMP_TO_EDGE,
		GCM_TEXTURE_CLAMP_TO_EDGE,
		GCM_TEXTURE_CLAMP_TO_EDGE,
		0,
		GCM_TEXTURE_ZFUNC_LESS,
		0);
	m_IsTextureCacheDirty = true;
}

void CGCMRenderer::RestorePipelineState()
{
	SetDepthStencilState(m_PipelineState.m_DepthStencilState);
	SetBlendState(m_PipelineState.m_BlendState);
	SetCullMode(m_CullMode);

	m_StateDirtyFlags = StateDirtyFlags_t::All;
	m_BoundAttributeSlots = s_AllVertexAttributeSlots;
	m_hVertexConstantsProgram = 0;
	m_IsTextureCacheDirty = true;
	m_IsVertexCacheDirty = true;
}

bool CGCMRenderer::CreateMultisampleTarget()
{
	const uint32 rowSize = display_width * s_MaxMSAASampleCount * 4;
	const uint32 colorPitch = (rowSize + 63) & ~63;
	uint32 depthPitch = gcmGetTiledPitchSize(rowSize);
	if (depthPitch < rowSize)
	{
		depthPitch = colorPitch;
	}
	const uint32 depthSize = getZcullDepthSize(depthPitch, display_height);

	void* pColor = rsxMemalign(128, colorPitch * display_height);
	void* pDepth = rsxMemalign(GCM_TILE_ALIGN_OFFSET, depthSize);
	if (!pColor || !pDepth)
	{
		if (pColor) rsxFree(pColor);
		if (pDepth) rsxFree(pDepth);

		Warning(
			"[CGCMRenderer] Failed to allocate the %ux MSAA target\n",
			m_MSAASampleCount);

		return false;
	}

	uint32 colorOffset;
	uint32 depthOffset;
	rsxAddressToOffset(pColor, &colorOffset);
	rsxAddressToOffset(pDepth, &depthOffset);

	gcmSurface& surface = m_MultisampleSurface;
	memset(&surface, 0, sizeof(surface));
	surface.type = GCM_SURFACE_TYPE_LINEAR;
	surface.antiAlias = GCM_SURFACE_DIAGONAL_CENTERED_2;
	surface.colorFormat = GCM_SURFACE_A8R8G8B8;
	surface.colorTarget = GCM_SURFACE_TARGET_0;
	for (int32 i = 0; i < GCM_MAX_MRT_COUNT; i++)
	{
		surface.colorLocation[i] = GCM_LOCATION_RSX;
		surface.colorPitch[i] = colorPitch;
	}
	surface.colorOffset[0] = colorOffset;
	surface.depthFormat = GCM_SURFACE_ZETA_Z24S8;
	surface.depthLocation = GCM_LOCATION_RSX;
	surface.depthOffset = depthOffset;
	surface.depthPitch = depthPitch;
	surface.width = display_width;
	surface.height = display_height;

	m_pMultisampleColor = pColor;
	m_pMultisampleDepth = pDepth;

#ifdef GCMGL_STATS
	if (m_MultisampleBytes > 0 &&
		m_RenderTargetBytes >= m_MultisampleBytes)
	{
		GCMGL_STATS_SUB(m_RenderTargetBytes, m_MultisampleBytes);
	}
	m_MultisampleBytes = uint64(colorPitch) * display_height + depthSize;
	GCMGL_STATS_ADD(m_RenderTargetBytes, m_MultisampleBytes);
#endif // GCMGL_STATS

	waitFinish();
	unbindZcull();

	m_IsMultisampleDepthTiled = gcmSetTileInfo(
			s_MultisampleDepthTileIndex,
			GCM_LOCATION_RSX,
			depthOffset,
			depthSize,
			depthPitch,
			GCM_COMPMODE_DISABLED,
			0,
			0) == 0 &&
		gcmBindTile(s_MultisampleDepthTileIndex) == 0;
	if (m_IsMultisampleDepthTiled &&
		bindZcull(
			depthOffset,
			display_width,
			display_height,
			GCM_SURFACE_DIAGONAL_CENTERED_2))
	{
		EnableZcull();
		rsxSetZCullInvalidate(context);
	}
	else
	{
		Warning(
			"[CGCMRenderer] Failed to bind Z-cull to the MSAA depth buffer\n");
	}

	return true;
}

void CGCMRenderer::DestroyMultisampleTarget()
{
	if (!m_pMultisampleColor)
	{
		return;
	}

#ifdef GCMGL_STATS
	if (m_RenderTargetBytes >= m_MultisampleBytes)
	{
		GCMGL_STATS_SUB(m_RenderTargetBytes, m_MultisampleBytes);
	}
	m_MultisampleBytes = 0;
#endif // GCMGL_STATS

	waitFinish();
	unbindZcull();

	if (m_IsMultisampleDepthTiled)
	{
		gcmUnbindTile(s_MultisampleDepthTileIndex);
		m_IsMultisampleDepthTiled = false;
	}

	rsxFree(m_pMultisampleColor);
	rsxFree(m_pMultisampleDepth);
	m_pMultisampleColor = GCMGL_NULL;
	m_pMultisampleDepth = GCMGL_NULL;
	memset(&m_MultisampleSurface, 0, sizeof(m_MultisampleSurface));

	if (!is_depth_tiled)
	{
		return;
	}

	if (bindZcull(
			depth_offset,
			display_width,
			display_height,
			GCM_SURFACE_CENTER_1))
	{
		EnableZcull();
		rsxSetZCullInvalidate(context);
	}
	else
	{
		Warning("[CGCMRenderer] Failed to bind Z-cull to the depth buffer\n");
	}
}

IRenderer* CreateRenderer()
{
	void* pRendererMemory = CUtlMemory::Alloc(sizeof(CGCMBatchRenderer));
	if (pRendererMemory)
	{
		return new(pRendererMemory) CGCMBatchRenderer();
	}

	return GCMGL_NULL;
}

void DestroyRenderer(IRenderer* pRenderer)
{
	if (pRenderer)
	{
		pRenderer->~IRenderer();
		CUtlMemory::Free(pRenderer);
	}
}