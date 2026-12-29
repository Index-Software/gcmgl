//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef GCM_RENDERER_H
#define GCM_RENDERER_H

#pragma once

#include "renderer/Renderer.h"
#include "renderer/gcm/GCMPostProcessingRenderer.h"
#include "utils/RSXHeap.h"
#include "rsxutil/rsxutil.h"
#include <rsx/rsx.h>
#include <rsx/gcm_sys.h>
#include <rsx/commands.h>
#include <rsx/rsx_program.h>

#ifdef PS3_SPU_ENABLED
class CSPUBatchTransformManager;
#endif // PS3_SPU_ENABLED

class CGCMRenderer : public virtual CRenderer
{
public:
	CGCMRenderer();
	virtual ~CGCMRenderer() GCMGL_OVERRIDE;

	virtual bool Init(const RendererDesc_t& rendererDesc) GCMGL_OVERRIDE;
	virtual void Shutdown() GCMGL_OVERRIDE;

	virtual void SetEnvironment() GCMGL_OVERRIDE;
	virtual void BeginFrame() GCMGL_OVERRIDE;
	virtual void EndFrame() GCMGL_OVERRIDE;
	virtual uint32 GetMaxFrameLatency() const GCMGL_OVERRIDE;

	// Clear
	virtual void Clear(
		uint32 clearFlags,
		const CColor& color = CColor::Black,
		float32 depth = 1.0f,
		uint32 stencil = 0) GCMGL_OVERRIDE;

	// Viewport & targets
	virtual void GetFramebufferSize(
		uint32& width,
		uint32& height) const GCMGL_OVERRIDE;
	virtual float32 GetAspectRatio() const GCMGL_OVERRIDE;
	virtual void SetFullViewport() GCMGL_OVERRIDE;
	virtual void SetViewport(const Viewport_t& viewport) GCMGL_OVERRIDE;
	virtual Viewport_t GetViewport() const GCMGL_OVERRIDE;
	virtual void SetScissor(const Rect_t& rect) GCMGL_OVERRIDE;
	virtual void SetDepthBounds(
		bool isEnabled,
		float32 minDepth = 0.0f,
		float32 maxDepth = 1.0f) GCMGL_OVERRIDE;
	virtual void SetSRGBWrite(bool isEnabled) GCMGL_OVERRIDE;
	virtual bool IsSRGBWriteSupported() const GCMGL_OVERRIDE;
	virtual void SetStencilRef(uint32 stencilRef) GCMGL_OVERRIDE;

	virtual RenderTargetHandle CreateRenderTarget(
		uint32 width,
		uint32 height,
		TextureFormat_t::Enum colorFormat,
		TextureFormat_t::Enum depthFormat) GCMGL_OVERRIDE;
	virtual RenderTargetHandle CreateRenderTargetCube(
		uint32 size,
		TextureFormat_t::Enum colorFormat,
		TextureFormat_t::Enum depthFormat) GCMGL_OVERRIDE;
	virtual void DestroyRenderTarget(
		RenderTargetHandle hRenderTarget) GCMGL_OVERRIDE;
	virtual void SetRenderTarget(
		RenderTargetHandle hRenderTarget,
		uint32 faceIndex = 0) GCMGL_OVERRIDE;
	virtual TextureHandle GetRenderTargetColorTexture(
		RenderTargetHandle hRenderTarget) const GCMGL_OVERRIDE;
	virtual TextureHandle GetRenderTargetDepthTexture(
		RenderTargetHandle hRenderTarget) const GCMGL_OVERRIDE;

	virtual bool BeginIntermediateTarget() GCMGL_OVERRIDE;
	virtual void EndIntermediateTarget() GCMGL_OVERRIDE;
	virtual TextureHandle GetIntermediateColorTexture() const GCMGL_OVERRIDE;
	virtual void BlitIntermediateTarget() GCMGL_OVERRIDE;
	virtual bool CopyIntermediateTarget() GCMGL_OVERRIDE;
	virtual void BlitRenderTarget(
		RenderTargetHandle hSource,
		RenderTargetHandle hDestination) GCMGL_OVERRIDE;
	virtual ReadbackHandle RequestTextureReadback(
		TextureHandle hTexture) GCMGL_OVERRIDE;
	virtual ReadbackHandle RequestBufferReadback(
		BufferHandle hBuffer,
		uint64 offset,
		uint64 size) GCMGL_OVERRIDE;
	virtual ReadbackStatus_t::Enum GetReadbackStatus(
		ReadbackHandle hReadback) const GCMGL_OVERRIDE;
	virtual bool GetReadbackData(
		ReadbackHandle hReadback,
		void* pData,
		uint64 byteCount) GCMGL_OVERRIDE;
	virtual void DestroyReadback(
		ReadbackHandle hReadback) GCMGL_OVERRIDE;
	virtual TextureHandle GetIntermediateCopyColorTexture() const
		GCMGL_OVERRIDE;
	virtual TextureHandle GetIntermediateCopyDepthTexture() const
		GCMGL_OVERRIDE;

	virtual void SetMSAASampleCount(uint32 sampleCount) GCMGL_OVERRIDE;
	virtual uint32 GetMSAASampleCount() const GCMGL_OVERRIDE;
	virtual uint32 GetMaxMSAASampleCount() const GCMGL_OVERRIDE;
	virtual void SetAlphaToCoverageEnabled(bool isEnabled) GCMGL_OVERRIDE;
	virtual RendererMemoryStats_t GetMemoryStats() const GCMGL_OVERRIDE;

	// Buffers
	virtual BufferHandle CreateVertexBuffer(
		const void* pData,
		uint64 size,
		BufferUsage_t::Enum usage) GCMGL_OVERRIDE;
	virtual BufferHandle CreateIndexBuffer(
		const void* pData,
		uint64 size,
		IndexFormat_t::Enum format,
		BufferUsage_t::Enum usage) GCMGL_OVERRIDE;
	virtual BufferHandle CreateConstantBuffer(
		uint64 size,
		BufferUsage_t::Enum usage) GCMGL_OVERRIDE;
	virtual void UpdateBuffer(
		BufferHandle hBuffer,
		const void* pData,
		uint64 size,
		uint64 offset = 0) GCMGL_OVERRIDE;
	virtual bool CopyBuffer(
		BufferHandle hSource,
		BufferHandle hDestination,
		uint64 sourceOffset,
		uint64 destinationOffset,
		uint64 size) GCMGL_OVERRIDE;
	virtual void DestroyBuffer(BufferHandle hBuffer) GCMGL_OVERRIDE;
	virtual void* MapBuffer(BufferHandle hBuffer) GCMGL_OVERRIDE;
	virtual void UnmapBuffer(BufferHandle hBuffer) GCMGL_OVERRIDE;

	// Shaders
	virtual ShaderProgramHandle CreateShaderProgram(
		const CFixedString& shaderName) GCMGL_OVERRIDE;
	virtual bool HasShaderProgram(
		const CFixedString& shaderName) const GCMGL_OVERRIDE;
	virtual void DestroyShaderProgram(
		ShaderProgramHandle hProgram) GCMGL_OVERRIDE;

	// Textures
	virtual TextureHandle CreateTexture2D(
		uint32 width,
		uint32 height,
		TextureFormat_t::Enum format,
		const void* pData = GCMGL_NULL,
		bool generateMips = false) GCMGL_OVERRIDE;
	virtual TextureHandle CreateTextureCube(
		uint32 size,
		TextureFormat_t::Enum format,
		const void** ppFaces = GCMGL_NULL,
		uint32 mipCount = 1) GCMGL_OVERRIDE;
	virtual TextureHandle CreateTexture(
		const TextureDesc_t& desc,
		const void* pData,
		uint32 dataSize) GCMGL_OVERRIDE;
	virtual void SetTexture(
		TextureHandle hTexture,
		uint32 slot,
		ShaderStage_t stage,
		TextureWrapMode_t::Enum wrapMode = TextureWrapMode_t::Repeat) GCMGL_OVERRIDE;
	virtual void SetTextureCompareMode(
		TextureHandle hTexture,
		TextureCompareMode_t::Enum compareMode) GCMGL_OVERRIDE;
	virtual void SetTextureAnisoLevel(
		TextureHandle hTexture,
		uint32 anisoLevel) GCMGL_OVERRIDE;
	virtual void SetSampler(
		SamplerHandle hSampler,
		uint32 slot,
		ShaderStage_t stage) GCMGL_OVERRIDE;
	virtual void UpdateTexture(
		TextureHandle hTexture,
		const void* pData,
		uint32 mipLevel = 0) GCMGL_OVERRIDE;
	virtual void DestroyTexture(TextureHandle hTexture) GCMGL_OVERRIDE;

	// Render state
	virtual UniformBlockLayoutHandle CreateUniformBlockLayout(
		const UniformBlockLayout_t& layout) GCMGL_OVERRIDE;
	virtual void SetConstantBuffer(
		BufferHandle hBuffer,
		UniformBlockLayoutHandle hLayout,
		uint32 slot,
		ShaderStage_t stage) GCMGL_OVERRIDE;
	virtual int32 GetUniformBlockBinding(
		ShaderProgramHandle hProgram,
		const char* pBlockName) GCMGL_OVERRIDE;

	virtual void SetBlendState(const BlendState_t& state) GCMGL_OVERRIDE;
	virtual void SetDepthStencilState(
		const DepthStencilState_t& state) GCMGL_OVERRIDE;
	virtual void SetCullMode(CullMode_t::Enum mode) GCMGL_OVERRIDE;

	virtual void ApplyVertexConstants(
		ShaderProgramHandle hProgram) GCMGL_OVERRIDE;
	virtual void ApplyFragmentConstants(
		ShaderProgramHandle hProgram) GCMGL_OVERRIDE;

	// Drawing
	virtual void Draw(
		uint32 vertexCount,
		uint32 startVertex = 0,
		const CMatrix4* pViewProjection = GCMGL_NULL,
		const CVector3* pAABBCenter = GCMGL_NULL,
		const CVector3* pAABBExtent = GCMGL_NULL) GCMGL_OVERRIDE;
	virtual void DrawIndexed(
		uint32 indexCount,
		uint32 startIndex = 0,
		int32 baseVertex = 0,
		const CMatrix4* pViewProjection = GCMGL_NULL,
		const CVector3* pAABBCenter = GCMGL_NULL,
		const CVector3* pAABBExtent = GCMGL_NULL) GCMGL_OVERRIDE;
	virtual void DrawIndexedInstanced(
		uint32 indexCount,
		uint32 startIndex,
		int32 baseVertex,
		uint32 vertexCount,
		BufferHandle hInstanceBuffer,
		uint32 firstInstance,
		uint32 instanceCount,
		const CVertexLayout& instanceLayout) GCMGL_OVERRIDE;
	virtual void DrawIndexedInstances(
		const DrawIndexedInstancesCommand_t* pParams,
		uint32 drawCount,
		BufferHandle hInstanceBuffer,
		const CVertexLayout& instanceLayout) GCMGL_OVERRIDE;

	// Pipeline
	uint32 GetVertexSemanticAttributeIndex(
		VertexSemantic_t::Enum vertexSemantic);
	virtual void BindVertexAttributes(
		const CVertexLayout* pLayout,
		uint32 vertexStride,
		uint32 offset) GCMGL_OVERRIDE;
	virtual void FlushProgramState() GCMGL_OVERRIDE;
protected:
#ifdef PS3_SPU_ENABLED
	void MarkUniformsDirty(ShaderProgramHandle hProgram);
#endif // PS3_SPU_ENABLED

	struct BufferResource_t
	{
		void* m_pPtr;
		uint32 m_Offset;
		uint32 m_Size;
		RSXAllocation_t m_Alloc;
		IndexFormat_t::Enum m_IndexFormat;
	};

	void FreeBufferMemory(BufferResource_t& bufferResource);

	struct StagingBuffer_t
	{
		StagingBuffer_t() :
			m_pPtr(GCMGL_NULL),
			m_Size(0),
			m_hBuffer(0)
		{
		}

		void* m_pPtr;
		uint32 m_Size;
		BufferHandle m_hBuffer;
		RSXAllocation_t m_Alloc;
	};

	StagingBuffer_t m_StagingVertexBuffer[2];
	StagingBuffer_t m_StagingIndexBuffer[2];
	CUtlHandleTable<BufferResource_t, BufferHandle> m_BufferResources;

	static const uint32 s_StaticHeapSize = 96 * 1024 * 1024;
	static const uint32 s_DynamicHeapSize = 16 * 1024 * 1024;
	CRSXHeap m_StaticHeap;
	CRSXHeap m_DynamicHeap;

	static const uint32 s_MaxInstancesPerDraw = 1024;
	static const uint32 s_MaxReplicatedIndexBytes = 2 * 1024 * 1024;
	static const uint32 s_MaxTotalReplicatedIndexBytes =

	struct ReplicatedIndexCacheKey_t
	{
		BufferHandle m_hIndexBuffer;
		uint64 m_IndexOffset;
		uint32 m_IndexCount;
		uint32 m_VertexCount;

		ReplicatedIndexCacheKey_t() :
			m_hIndexBuffer(0),
			m_IndexOffset(0),
			m_IndexCount(0),
			m_VertexCount(0)
		{
		}

		bool operator==(const ReplicatedIndexCacheKey_t& other) const
		{
			return m_hIndexBuffer == other.m_hIndexBuffer &&
				m_IndexOffset == other.m_IndexOffset &&
				m_IndexCount == other.m_IndexCount &&
				m_VertexCount == other.m_VertexCount;
		}

		bool operator<(const ReplicatedIndexCacheKey_t& other) const
		{
			if (m_hIndexBuffer != other.m_hIndexBuffer)
			{
				return m_hIndexBuffer < other.m_hIndexBuffer;
			}
			if (m_IndexOffset != other.m_IndexOffset)
			{
				return m_IndexOffset < other.m_IndexOffset;
			}
			if (m_IndexCount != other.m_IndexCount)
			{
				return m_IndexCount < other.m_IndexCount;
			}

			return m_VertexCount < other.m_VertexCount;
		}
	};

	struct ReplicatedIndexCache_t
	{
		BufferHandle m_hReplicatedBuffer;
		uint32 m_CopyCount;
		uint32 m_ReplicatedSize;
		IndexFormat_t::Enum m_ReplicatedFormat;
		bool m_HasWarnedStaticHeapOOM;

		ReplicatedIndexCache_t() :
			m_hReplicatedBuffer(0),
			m_CopyCount(0),
			m_ReplicatedSize(0),
			m_ReplicatedFormat(IndexFormat_t::UInt16),
			m_HasWarnedStaticHeapOOM(false)
		{
		}
	};
	CUtlMap<ReplicatedIndexCacheKey_t, ReplicatedIndexCache_t, 1024>
		m_ReplicatedIndexCache;

#ifdef PS3_SPU_ENABLED
	CSPUBatchTransformManager* m_pSPUBatchTransformManager;
#endif // PS3_SPU_ENABLED
	int32 m_StagingIndex;

	ShaderProgramHandle m_hVertexConstantsProgram;

	int32 m_BaseVertex;
	uint32 m_BoundAttributeSlots;

	bool m_IsTextureCacheDirty;
	bool m_IsVertexCacheDirty;

	void UnbindVertexAttributes(uint32 slots);
	void UnbindInstanceAttributes(uint32 instanceSlots);
	void SetBaseVertex(int32 baseVertex);
	void InvalidateCachesIfDirty();

	void WaitPendingFrames();

	GCMPostProcessState_t m_PostProcessState;
private:
	static const uint32 s_MaxFrameLatency = 2;
	static const uint32 s_FlipLabelIndex = 254;
	static const uint32 s_MaxMSAASampleCount = 2;
	static const uint8 s_MultisampleDepthTileIndex = 1;

	struct PendingReadbackFree_t
	{
		RSXAllocation_t m_Alloc;
		uint32 m_LabelValue;
	};

	struct Readback_t
	{
		Readback_t() :
			m_ByteCount(0),
			m_LabelValue(0),
			m_Width(0),
			m_Height(0),
			m_Pitch(0),
			m_IsImage(false),
			m_IsFlipY(false)
		{
		}

		RSXAllocation_t m_Alloc;
		uint64 m_ByteCount;
		uint32 m_LabelValue;
		uint32 m_Width;
		uint32 m_Height;
		uint32 m_Pitch;
		bool m_IsImage;
		bool m_IsFlipY;
	};

	void WaitFrame(uint32 frame);
	bool IsReadbackLabelReached(uint32 targetLabel) const;
	RSXAllocation_t AllocReadbackMemory(uint64 byteCount);
	void TransferLinesToMain(
		uint32 dstOffset,
		uint32 dstPitch,
		uint32 srcOffset,
		uint32 srcPitch,
		uint32 lineBytes,
		uint32 lineCount);
	ReadbackHandle SubmitReadback(const Readback_t& request);

	struct BoundUniform_t
	{
		BufferHandle m_hBuffer;
		uint32 m_Slot;
		ShaderStage_t m_Stage;
	};

	struct UniformShadow_t
	{
		UniformShadow_t() :
			m_IsVertexDirty(false),
			m_IsFragmentDirty(false)
		{
		}

		CUtlVector<uint8> m_VertexData;
		CUtlVector<uint8> m_FragmentData;
		bool m_IsVertexDirty;
		bool m_IsFragmentDirty;
	};

	struct ProgramResource_t
	{
		CUtlMap<CFixedString, rsxProgramConst*> m_VertexProgramConstCache;
		CUtlMap<CFixedString, rsxProgramConst*> m_FragmentProgramConstCache;
		CUtlMap<uint32, UniformShadow_t> m_UniformShadows;
		CUtlMap<uint32, BoundUniform_t> m_UniformBuffers;
		void* m_pVertexProgramAligned;
		const rsxVertexProgram* m_pVertexProgram;
		void* m_pVertexProgramUCode;
		void* m_pFragmentProgramAligned;
		const rsxFragmentProgram* m_pFragmentProgram;
		void* m_pFragmentProgramBuffer;
		uint32 m_VertexProgramSize;
		uint32 m_FragmentProgramOffset;
		uint32 m_FragmentProgramSize;
		RSXAllocation_t m_FragmentProgramAlloc;
		RSXAllocation_t m_FragmentProgramBufferAlloc;
	};

	CUtlHandleTable<ProgramResource_t, ShaderProgramHandle> m_ProgramResources;

	struct TextureResource_t
	{
		RSXAllocation_t m_Alloc;
		void* m_pBuffer;
		uint64 m_Size;
		uint32 m_Offset;
		uint32 m_Width;
		uint32 m_Height;
		uint32 m_MipCount;
		uint32 m_ZFunc;
		TextureFormat_t::Enum m_Format;
		uint8 m_MaxAniso;
		bool m_IsCubemap;
		bool m_IsSwizzled;
		bool m_IsRenderTarget;

		TextureResource_t() :
			m_pBuffer(GCMGL_NULL),
			m_Size(0),
			m_Offset(0),
			m_Width(0),
			m_Height(0),
			m_MipCount(1),
			m_ZFunc(GCM_TEXTURE_ZFUNC_NEVER),
			m_Format(TextureFormat_t::RGBA8),
			m_MaxAniso(GCM_TEXTURE_MAX_ANISO_1),
			m_IsCubemap(false),
			m_IsSwizzled(false),
			m_IsRenderTarget(false)
		{
		}
	};

	struct RenderTargetResource_t
	{
		gcmSurface m_Surface;
		TextureHandle m_hColorTexture;
		TextureHandle m_hDepthTexture;
		uint32 m_Width;
		uint32 m_Height;
		uint64 m_Size;
		bool m_IsCubemap;
	};

	void UnbindOverlappingUniforms(
		CUtlMap<uint32, BoundUniform_t>& boundUniforms,
		const UniformBlockLayout_t& layout,
		ShaderStage_t stage);

	void SetSurfaceBounds(uint32 width, uint32 height);
	void SetMultisampleEnabled(bool isEnabled);
	void BindColorTarget(uint8 slot);
	void RestorePipelineState();
	bool CreateMultisampleTarget();
	void DestroyMultisampleTarget();

	CUtlHandleTable<TextureResource_t, TextureHandle> m_TextureResources;
	CUtlHandleTable<RenderTargetResource_t, RenderTargetHandle>
		m_RenderTargetResources;

	gcmSurface m_MultisampleSurface;
	Viewport_t m_Viewport;
	float32 m_ViewportScale[4];
	float32 m_ViewportOffset[4];

	void* m_pHostAddr;
	void* m_pMultisampleColor;
	void* m_pMultisampleDepth;
	uint32 m_HostSize;
	uint32 m_MaxFrameLatency;
	uint32 m_FrameCount;
	uint32 m_SRGBWriteCount;
	uint32 m_MSAASampleCount;
	RenderTargetHandle m_hIntermediateTarget;
	CullMode_t::Enum m_CullMode;
	bool m_HasPendingFrames;
	bool m_IsIntermediateActive;
	bool m_HasIntermediateFailed;
	bool m_IsMultisampleDepthTiled;
	bool m_IsMultisampleEnabled;
	bool m_IsAlphaToCoverageEnabled;
	uint64 m_BufferBytes;
	uint64 m_TextureBytes;
	uint64 m_RenderTargetBytes;
	uint64 m_MultisampleBytes;
	uint32 m_ReplicatedIndexBytes;
	CUtlHandleTable<Readback_t, ReadbackHandle> m_Readbacks;
	CUtlVector<PendingReadbackFree_t> m_PendingReadbackFrees;
	CRSXHeap m_ReadbackHeap;
	uint32 m_ReadbackSequence;
};

#endif // GCM_RENDERER_H