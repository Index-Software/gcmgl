//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef GL_RENDERER_H
#define GL_RENDERER_H

#pragma once

#include "renderer/Renderer.h"
#include <glad/gl.h>

struct GLFWwindow;

class CGLRenderer : public virtual CRenderer
{
public:
	CGLRenderer();
	virtual ~CGLRenderer() GCMGL_OVERRIDE;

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
	uint32 GetVertexSemanticAttributeIndex(VertexSemantic_t::Enum vertexSemantic);
	virtual void BindVertexAttributes(
		const CVertexLayout* pLayout,
		uint32 vertexStride,
		uint32 offset) GCMGL_OVERRIDE;
	virtual void FlushProgramState() GCMGL_OVERRIDE;
protected:
	struct BufferResource_t
	{
		uint64 m_Size;
		void* m_pPtr;
		uint32 m_hID;
		uint32 m_Target;
		bool m_IsAligned;
		bool m_IsDirty;
		IndexFormat_t::Enum m_IndexFormat;
	};

	struct StagingBuffer_t
	{
		StagingBuffer_t() :
			m_hID(0),
			m_hBuffer(0)
		{
		}

		CUtlVector<uint8> m_Data;
		uint32 m_hID;
		BufferHandle m_hBuffer;
	};

	struct BoundUniform_t
	{
		BufferHandle m_hBuffer;
		uint32 m_Slot;
		ShaderStage_t m_Stage;
	};

	struct ProgramResource_t
	{
		uint32 m_hID;
		CUtlMap<CFixedString, int32> m_AttributeLocations;
		CUtlMap<CFixedString, int32> m_UniformBindingMap;
		CUtlMap<uint32, int32> m_UniformBlockIndices;
		CUtlMap<uint32, BoundUniform_t> m_UniformBuffers;
	};

	StagingBuffer_t m_StagingVertexBuffer[2];
	StagingBuffer_t m_StagingIndexBuffer[2];
	CUtlHandleTable<BufferResource_t, BufferHandle> m_BufferResources;
	int32 m_StagingIndex;
private:
	struct ReadbackBuffer_t
	{
		ReadbackBuffer_t() :
			m_BufferCapacity(0),
			m_hBuffer(0),
			m_IsInUse(false)
		{
		}

		uint64 m_BufferCapacity;
		uint32 m_hBuffer;
		bool m_IsInUse;
	};

	struct Readback_t
	{
		Readback_t() :
			m_Fence(nullptr),
			m_ByteCount(0),
			m_BufferIndex(-1)
		{
		}

		GLsync m_Fence;
		uint64 m_ByteCount;
		int32 m_BufferIndex;
	};

	struct TextureResource_t
	{
		uint64 m_Size;
		uint32 m_hID;
		uint32 m_Target;
		uint32 m_Width;
		uint32 m_Height;
		uint32 m_MipCount;
		TextureFormat_t::Enum m_Format;
		bool m_IsCubemap;
		bool m_IsRenderTarget;
	};

	int32 AcquireReadbackBuffer();
	void EnsureReadbackBuffer(
		ReadbackBuffer_t& buffer,
		uint32 target,
		uint64 byteCount);
	ReadbackHandle SubmitReadback(int32 bufferIndex, uint64 byteCount);

	struct RenderTargetResource_t
	{
		uint64 m_Size;
		uint32 m_hFramebuffer;
		TextureHandle m_hColorTexture;
		TextureHandle m_hDepthTexture;
		uint32 m_Width;
		uint32 m_Height;
		bool m_IsCubemap;
	};

	void UnbindOverlappingUniforms(
		CUtlMap<uint32, BoundUniform_t>& boundUniforms,
		const UniformBlockLayout_t& layout);
	uint32 BindInstanceAttributes(
		const CVertexLayout& instanceLayout,
		uint32 baseOffset);
	void UnbindInstanceAttributes(uint32 instanceSlots);
	void DestroyMultisampleTarget();
	bool CreateMultisampleTarget(
		uint32 width,
		uint32 height,
		uint32 sampleCount);

	Viewport_t m_Viewport;
	float32 m_ViewportScale[4];
	float32 m_ViewportOffset[4];

	CUtlHandleTable<ProgramResource_t, ShaderProgramHandle> m_ProgramResources;
	CUtlHandleTable<TextureResource_t, TextureHandle> m_TextureResources;
	CUtlHandleTable<RenderTargetResource_t, RenderTargetHandle>
		m_RenderTargetResources;
	CUtlVector<DrawIndexedInstancesCommand_t> m_IndirectCommands;
	GLFWwindow* m_pWindow;
	bool m_IsVSync;
	bool m_HasS3TC;
	bool m_HasS3TCSRGB;
	bool m_IsIndirectDrawSupported;
	uint32 m_hIndirectBuffer;
	uint32 m_MaxFrameLatency;
	uint32 m_TargetHeight;
	uint32 m_BoundAttributeSlots;
	float32 m_MaxAnisoLevel;
	RenderTargetHandle m_hIntermediateTarget;
	RenderTargetHandle m_hIntermediateCopyTarget;
	uint32 m_IntermediateWidth;
	uint32 m_IntermediateHeight;
	uint32 m_IntermediateSampleCount;
	uint32 m_hMultisampleFramebuffer;
	uint32 m_hMultisampleColorBuffer;
	uint32 m_hMultisampleDepthBuffer;
	uint32 m_MSAASampleCount;
	uint32 m_MaxMSAASampleCount;
	bool m_IsAlphaToCoverageEnabled;
	bool m_IsIntermediateActive;
	uint64 m_BufferBytes;
	uint64 m_TextureBytes;
	uint64 m_RenderTargetBytes;
	uint64 m_MultisampleBytes;
	CUtlHandleTable<Readback_t, ReadbackHandle> m_Readbacks;
	CUtlVector<ReadbackBuffer_t> m_ReadbackBuffers;
};

#endif // GL_RENDERER_H