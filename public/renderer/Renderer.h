//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef RENDERER_H
#define RENDERER_H

#pragma once

#include "platform.h"
#include "renderer/TextureLayout.h"
#include "utils/Color.h"
#include "mathsfury/Matrix4.h"
#include "mathsfury/Vector3.h"
#include "mathsfury/Quaternion.h"
#include "mathsfury/Maths.h"
#include "utils/UtlVector.h"
#include "utils/UtlMap.h"
#include "utils/UtlHandleTable.h"
#include "utils/FixedString.h"
#include "renderer/RendererTypes.h"

class IRenderer
{
public:
	virtual ~IRenderer()
	{
	}

	// Lifecycle
	virtual bool Init(const RendererDesc_t& rendererDesc) = 0;
	virtual void Shutdown() = 0;

	// Frame
	virtual void SetEnvironment() = 0;
	virtual void BeginFrame() = 0;
	virtual void EndFrame() = 0;
	virtual uint32 GetMaxFrameLatency() const = 0;
	virtual const RendererStats_t& GetStats() const = 0;
	virtual RendererMemoryStats_t GetMemoryStats() const = 0;

	// Clear & framebuffer
	virtual void Clear(
		uint32 clearFlags,
		const CColor& color = CColor::Black,
		float32 depth = 1.0f,
		uint32 stencil = 0) = 0;

	virtual void GetFramebufferSize(uint32& width, uint32& height) const = 0;
	virtual float32 GetAspectRatio() const = 0;
	virtual void SetFullViewport() = 0;

	// Viewport
	virtual void SetViewport(const Viewport_t& viewport) = 0;
	virtual Viewport_t GetViewport() const = 0;
	virtual void SetScissor(const Rect_t& rect) = 0;
	virtual void SetDepthBounds(
		bool isEnabled,
		float32 minDepth = 0.0f,
		float32 maxDepth = 1.0f) = 0;
	virtual void SetSRGBWrite(bool isEnabled) = 0;
	virtual bool IsSRGBWriteSupported() const = 0;
	virtual void SetStencilRef(uint32 stencilRef) = 0;

	// Render targets
	virtual RenderTargetHandle CreateRenderTarget(
		uint32 width,
		uint32 height,
		TextureFormat_t::Enum colorFormat,
		TextureFormat_t::Enum depthFormat) = 0;
	virtual RenderTargetHandle CreateRenderTargetCube(
		uint32 size,
		TextureFormat_t::Enum colorFormat,
		TextureFormat_t::Enum depthFormat) = 0;
	virtual void DestroyRenderTarget(RenderTargetHandle hRenderTarget) = 0;
	virtual void SetRenderTarget(
		RenderTargetHandle hRenderTarget,
		uint32 faceIndex = 0) = 0;
	virtual TextureHandle GetRenderTargetColorTexture(
		RenderTargetHandle hRenderTarget) const = 0;
	virtual TextureHandle GetRenderTargetDepthTexture(
		RenderTargetHandle hRenderTarget) const = 0;

	// Intermediate target
	virtual bool BeginIntermediateTarget() = 0;
	virtual void EndIntermediateTarget() = 0;
	virtual TextureHandle GetIntermediateColorTexture() const = 0;
	virtual void BlitIntermediateTarget() = 0;
	virtual bool CopyIntermediateTarget() = 0;
	virtual void BlitRenderTarget(
		RenderTargetHandle hSource,
		RenderTargetHandle hDestination) = 0;
	virtual ReadbackHandle RequestTextureReadback(
		TextureHandle hTexture) = 0;
	virtual ReadbackHandle RequestBufferReadback(
		BufferHandle hBuffer,
		uint64 offset,
		uint64 size) = 0;
	virtual ReadbackStatus_t::Enum GetReadbackStatus(
		ReadbackHandle hReadback) const = 0;
	virtual bool GetReadbackData(
		ReadbackHandle hReadback,
		void* pData,
		uint64 byteCount) = 0;
	virtual void DestroyReadback(
		ReadbackHandle hReadback) = 0;
	virtual TextureHandle GetIntermediateCopyColorTexture() const = 0;
	virtual TextureHandle GetIntermediateCopyDepthTexture() const = 0;

	// MSAA
	virtual void SetMSAASampleCount(uint32 sampleCount) = 0;
	virtual uint32 GetMSAASampleCount() const = 0;
	virtual uint32 GetMaxMSAASampleCount() const = 0;
	virtual void SetAlphaToCoverageEnabled(bool isEnabled) = 0;

	// Buffers
	virtual BufferHandle CreateVertexBuffer(
		const void* pData,
		uint64 size,
		BufferUsage_t::Enum usage) = 0;
	virtual BufferHandle CreateIndexBuffer(
		const void* pData,
		uint64 size,
		IndexFormat_t::Enum format,
		BufferUsage_t::Enum usage) = 0;
	virtual BufferHandle CreateConstantBuffer(
		uint64 size,
		BufferUsage_t::Enum usage) = 0;
	virtual void UpdateBuffer(
		BufferHandle hBuffer,
		const void* pData,
		uint64 size,
		uint64 offset = 0) = 0;
	virtual bool CopyBuffer(
		BufferHandle hSource,
		BufferHandle hDestination,
		uint64 sourceOffset,
		uint64 destinationOffset,
		uint64 size) = 0;
	virtual void DestroyBuffer(BufferHandle hBuffer) = 0;
	virtual void* MapBuffer(BufferHandle hBuffer) = 0;
	virtual void UnmapBuffer(BufferHandle hBuffer) = 0;
	virtual BufferHandle CreateStagingBuffer(uint64 size) = 0;

	// Shader programs
	virtual ShaderProgramHandle CreateShaderProgram(
		const CFixedString& shaderName) = 0;
	virtual bool HasShaderProgram(const CFixedString& shaderName) const = 0;
	virtual ShaderProgramHandle GetOrCreateShaderProgram(
		const CFixedString& shaderName) = 0;
	virtual void DestroyShaderProgram(ShaderProgramHandle hProgram) = 0;
	virtual void ClearShaderCache() = 0;

	// Textures
	virtual TextureHandle CreateTexture2D(
		uint32 width,
		uint32 height,
		TextureFormat_t::Enum format,
		const void* pData = GCMGL_NULL,
		bool generateMips = false) = 0;
	virtual TextureHandle CreateTextureCube(
		uint32 size,
		TextureFormat_t::Enum format,
		const void** ppFaces = GCMGL_NULL,
		uint32 mipCount = 1) = 0;
	virtual TextureHandle CreateTexture(
		const TextureDesc_t& desc,
		const void* pData,
		uint32 dataSize) = 0;
	virtual void SetTexture(
		TextureHandle hTexture,
		uint32 slot,
		ShaderStage_t stage,
		TextureWrapMode_t::Enum wrapMode = TextureWrapMode_t::Repeat) = 0;
	virtual void SetTextureCompareMode(
		TextureHandle hTexture,
		TextureCompareMode_t::Enum compareMode) = 0;
	virtual void SetTextureAnisoLevel(
		TextureHandle hTexture,
		uint32 anisoLevel) = 0;
	virtual void SetSampler(
		SamplerHandle hSampler,
		uint32 slot,
		ShaderStage_t stage) = 0;
	virtual void UpdateTexture(
		TextureHandle hTexture,
		const void* pData,
		uint32 mipLevel = 0) = 0;
	virtual void DestroyTexture(TextureHandle hTexture) = 0;

	// Program & buffer binding
	virtual void SetShaderProgram(ShaderProgramHandle hProgram) = 0;
	virtual void SetVertexBuffer(
		BufferHandle hBuffer,
		uint32 slot = 0,
		uint32 vertexStride = 0,
		uint32 offset = 0,
		const CVertexLayout* pLayout = GCMGL_NULL) = 0;
	virtual void SetIndexBuffer(BufferHandle hBuffer, uint64 offset = 0) = 0;

	// Uniform blocks
	virtual UniformBlockLayoutHandle CreateUniformBlockLayout(
		const UniformBlockLayout_t& layout) = 0;
	virtual UniformBlockLayoutHandle GetOrCreateUniformBlockLayout(
		ShaderProgramHandle hProgram,
		const UniformBlockLayout_t& layout) = 0;
	virtual void DestroyUniformBlockLayout(
		UniformBlockLayoutHandle hLayout) = 0;
	virtual void SetConstantBuffer(
		BufferHandle hBuffer,
		UniformBlockLayoutHandle hLayout,
		uint32 slot,
		ShaderStage_t stage) = 0;
	virtual int32 GetUniformBlockBinding(
		ShaderProgramHandle hProgram,
		const char* pBlockName) = 0;

	// Blend, depth & cull state
	virtual void SetBlendState(const BlendState_t& state) = 0;
	virtual void SetDepthStencilState(const DepthStencilState_t& state) = 0;
	virtual void SetCullMode(CullMode_t::Enum mode) = 0;

	// Constants
	virtual void ApplyVertexConstants(ShaderProgramHandle hProgram) = 0;
	virtual void ApplyFragmentConstants(ShaderProgramHandle hProgram) = 0;

	// Frustum
	virtual void ExtractFrustumPlanes(
		const CMatrix4& mvp,
		Plane_t* pPlanes) = 0;
	virtual bool TestAABBFrustum(
		const CVector3& center,
		const CVector3& extent,
		const Plane_t* pPlanes) = 0;

	// Draws
	virtual void Draw(
		uint32 vertexCount,
		uint32 startVertex = 0,
		const CMatrix4* pViewProjection = GCMGL_NULL,
		const CVector3* pAABBCenter = GCMGL_NULL,
		const CVector3* pAABBExtent = GCMGL_NULL) = 0;
	virtual void DrawIndexed(
		uint32 indexCount,
		uint32 startIndex = 0,
		int32 baseVertex = 0,
		const CMatrix4* pViewProjection = GCMGL_NULL,
		const CVector3* pAABBCenter = GCMGL_NULL,
		const CVector3* pAABBExtent = GCMGL_NULL) = 0;
	virtual void DrawBatched(
		uint32 vertexCount,
		const CBatch& batch,
		const CMatrix4& viewProjection,
		uint32 startVertex = 0) = 0;
	virtual void DrawIndexedBatched(
		uint32 indexCount,
		uint32 vertexCount,
		const CBatch& batch,
		const CMatrix4& viewProjection,
		uint32 startIndex = 0,
		int32 baseVertex = 0,
		bool isPerInstanceCull = true) = 0;
	virtual void DrawIndexedInstanced(
		uint32 indexCount,
		uint32 startIndex,
		int32 baseVertex,
		uint32 vertexCount,
		BufferHandle hInstanceBuffer,
		uint32 firstInstance,
		uint32 instanceCount,
		const CVertexLayout& instanceLayout) = 0;
	virtual void DrawIndexedInstances(
		const DrawIndexedInstancesCommand_t* pParams,
		uint32 drawCount,
		BufferHandle hInstanceBuffer,
		const CVertexLayout& instanceLayout) = 0;

	// Pipeline state
	virtual void SetPipelineState(const PipelineState_t& state) = 0;
	virtual void FlushPipelineState() = 0;
};

class CRenderer : public virtual IRenderer
{
public:
	CRenderer();
	virtual ~CRenderer() GCMGL_OVERRIDE
	{
	}

	virtual BufferHandle CreateStagingBuffer(uint64 size) GCMGL_OVERRIDE;

	virtual ShaderProgramHandle GetOrCreateShaderProgram(
		const CFixedString& shaderName) GCMGL_OVERRIDE;
	virtual void ClearShaderCache() GCMGL_OVERRIDE;
	virtual float32 GetAspectRatio() const GCMGL_OVERRIDE;
	virtual const RendererStats_t& GetStats() const GCMGL_OVERRIDE;

	virtual void SetShaderProgram(ShaderProgramHandle hProgram) GCMGL_OVERRIDE;
	virtual void SetVertexBuffer(
		BufferHandle hBuffer,
		uint32 slot = 0,
		uint32 vertexStride = 0,
		uint32 offset = 0,
		const CVertexLayout* pLayout = GCMGL_NULL) GCMGL_OVERRIDE;
	virtual void SetIndexBuffer(
		BufferHandle hBuffer,
		uint64 offset = 0) GCMGL_OVERRIDE;

	virtual UniformBlockLayoutHandle CreateUniformBlockLayout(
		const UniformBlockLayout_t& layout) GCMGL_OVERRIDE;
	virtual UniformBlockLayoutHandle GetOrCreateUniformBlockLayout(
		ShaderProgramHandle hProgram,
		const UniformBlockLayout_t& layout) GCMGL_OVERRIDE;
	virtual void DestroyUniformBlockLayout(
		UniformBlockLayoutHandle hLayout) GCMGL_OVERRIDE;

	virtual void SetPipelineState(const PipelineState_t& state) GCMGL_OVERRIDE;
	virtual void FlushPipelineState() GCMGL_OVERRIDE;
protected:
	virtual void SetBlendState(const BlendState_t& state) = 0;
	virtual void SetDepthStencilState(const DepthStencilState_t& state) = 0;

	virtual void ExtractFrustumPlanes(
		const CMatrix4& mvp,
		Plane_t* pPlanes) GCMGL_OVERRIDE;
	virtual bool TestAABBFrustum(
		const CVector3& center,
		const CVector3& extent,
		const Plane_t* pPlanes) GCMGL_OVERRIDE;
	virtual FrustumVisibility_t::Enum GetAABBFrustumVisibility(
		const CVector3& center,
		const CVector3& extent,
		const Plane_t* pPlanes);

	virtual void BindVertexAttributes(
		const CVertexLayout* pLayout,
		uint32 vertexStride,
		uint32 offset) = 0;
	virtual void FlushProgramState() = 0;

	void InvalidateProgramUniformLayouts(ShaderProgramHandle hProgram);

	static uint32 GetIndexSize(IndexFormat_t::Enum format)
	{
		return format == IndexFormat_t::UInt16
			? uint32(sizeof(uint16))
			: uint32(sizeof(uint32));
	}

	static uint32 GetMipLevelSize(uint32 size, uint32 level)
	{
		return CTextureLayout::GetMipLevelSize(size, level);
	}

	static bool CanGenerateMips(TextureFormat_t::Enum format)
	{
		return CTextureLayout::CanGenerateMips(format);
	}

	static uint32 GetFullMipCount(uint32 width, uint32 height)
	{
		return CTextureLayout::GetFullMipCount(width, height);
	}

	static bool ValidateTextureDesc(
		const TextureDesc_t& desc,
		const void* pData,
		uint32 dataSize,
		const char* pTag);

	struct UniformLayoutCacheEntry_t
	{
		ShaderProgramHandle m_hProgram;
		uint32 m_Binding;
		UniformBlockLayoutHandle m_hLayout;
	};

	PipelineState_t m_PipelineState;
	CUtlMap<CFixedString, ShaderProgramHandle> m_ShaderCache;
	CUtlHandleTable<UniformBlockLayout_t, UniformBlockLayoutHandle>
		m_UniformBlockLayouts;
	CUtlVector<UniformLayoutCacheEntry_t> m_UniformLayoutCache;
	StateDirtyFlags_t::Enum m_StateDirtyFlags;
	RendererStats_t m_Stats;
};

IRenderer* CreateRenderer();
void DestroyRenderer(IRenderer* pRenderer);

#endif // RENDERER_H