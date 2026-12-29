//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#include "GLRenderer.h"
#include "GLBatchRenderer.h"
#include "dbg.h"
#include "utils/Utils.h"
#include "utils/UtlMemory.h"
#include "mathsfury/Maths.h"
#include "mathsfury/Vector4.h"
#include <string.h>
#include <GLFW/glfw3.h>

#ifdef SIMD_ENABLED
#include <simde/x86/sse.h>
#endif // SIMD_ENABLED

static const uint32 s_DefaultMaxFrameLatency = 2;
static const uint64 s_ReadbackRetainBytes = 256 * 1024;

static bool HasExtension(const char* pName)
{
	GLint count = 0;
	glGetIntegerv(GL_NUM_EXTENSIONS, &count);
	for (GLint i = 0; i < count; i++)
	{
		const GLubyte* pExtension = glGetStringi(
			GL_EXTENSIONS,
			static_cast<GLuint>(i));
		if (pExtension && strcmp(
			reinterpret_cast<const char*>(pExtension),
			pName) == 0)
		{
			return true;
		}
	}

	return false;
}

static GLenum GetPayloadInternalFormat(TextureFormat_t::Enum format)
{
	switch (format)
	{
		case TextureFormat_t::SARGB8:
			return GL_SRGB8_ALPHA8;
		case TextureFormat_t::ARGB8:
			return GL_RGBA8;
		case TextureFormat_t::BC1:
			return GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
		case TextureFormat_t::SBC1:
			return GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT;
		case TextureFormat_t::BC3:
			return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
		case TextureFormat_t::SBC3:
			return GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT;
		default:
			return 0;
	}
}

static uint32 GetTextureFormatBytesPerPixel(TextureFormat_t::Enum format)
{
	switch (format)
	{
		case TextureFormat_t::R8:
			return 1;
		case TextureFormat_t::RGB8:
			return 3;
		case TextureFormat_t::Depth16:
			return 2;
		default:
			return 4;
	}
}

static uint64 GetUploadedTextureByteSize(
	TextureFormat_t::Enum format,
	uint32 width,
	uint32 height,
	uint32 mipCount,
	uint32 faceCount)
{
	const uint32 bytesPerPixel = GetTextureFormatBytesPerPixel(format);
	uint64 size = 0;
	for (uint32 level = 0; level < mipCount; level++)
	{
		size += uint64(CTextureLayout::GetMipLevelSize(width, level)) *
			CTextureLayout::GetMipLevelSize(height, level) * bytesPerPixel;
	}

	return size * faceCount;
}

static uint32 CompileShaderFromSource(
	GLenum shaderType,
	const CFixedString& source)
{
	const char* pShaderSource = source.AsCharPtr();
	GLuint hShader = glCreateShader(shaderType);
	glShaderSource(hShader, 1, &pShaderSource, GCMGL_NULL);
	glCompileShader(hShader);

	GLint compileStatus;
	glGetShaderiv(hShader, GL_COMPILE_STATUS, &compileStatus);
	if (!compileStatus)
	{
		char buf[1024];
		glGetShaderInfoLog(hShader, sizeof(buf), GCMGL_NULL, buf);
		Error("[CGLRenderer] Failed to compile shader: %s\n", buf);
		glDeleteShader(hShader);

		return 0;
	}

	return hShader;
}

CGLRenderer::CGLRenderer() :
	m_StagingIndex(0),
	m_pWindow(GCMGL_NULL),
	m_IsVSync(false),
	m_HasS3TC(false),
	m_HasS3TCSRGB(false),
	m_IsIndirectDrawSupported(false),
	m_hIndirectBuffer(0),
	m_MaxFrameLatency(s_DefaultMaxFrameLatency),
	m_TargetHeight(0),
	m_BoundAttributeSlots(0),
	m_MaxAnisoLevel(1.0f),
	m_hIntermediateTarget(0),
	m_hIntermediateCopyTarget(0),
	m_IntermediateWidth(0),
	m_IntermediateHeight(0),
	m_IntermediateSampleCount(1),
	m_hMultisampleFramebuffer(0),
	m_hMultisampleColorBuffer(0),
	m_hMultisampleDepthBuffer(0),
	m_MSAASampleCount(1),
	m_MaxMSAASampleCount(1),
	m_IsAlphaToCoverageEnabled(false),
	m_IsIntermediateActive(false),
	m_BufferBytes(0),
	m_TextureBytes(0),
	m_RenderTargetBytes(0),
	m_MultisampleBytes(0)
{
}

CGLRenderer::~CGLRenderer()
{
	Shutdown();
}

bool CGLRenderer::Init(const RendererDesc_t& rendererDesc)
{
	m_IsVSync = rendererDesc.m_IsVSync;
	m_MaxFrameLatency = rendererDesc.m_MaxFrameLatency
		? rendererDesc.m_MaxFrameLatency
		: s_DefaultMaxFrameLatency;
	if (m_MaxFrameLatency < 1)
	{
		m_MaxFrameLatency = 1;
	}

	if (rendererDesc.m_pWindow != GCMGL_NULL)
	{
		m_pWindow = reinterpret_cast<GLFWwindow*>(rendererDesc.m_pWindow);
	}

	if (!gladLoadGL(reinterpret_cast<GLADloadfunc>(glfwGetProcAddress)))
	{
		Error("[CGLRenderer] Failed to initialize GLAD\n");

		return false;
	}

	GLenum err = glGetError();
	if (err != GL_NO_ERROR)
	{
		Warning("[CGLRenderer] OpenGL error during initialisation: %d\n", err);

		return false;
	}

	if (m_pWindow != GCMGL_NULL)
	{
		glfwMakeContextCurrent(m_pWindow);
		glfwSwapInterval(rendererDesc.m_IsVSync ? 1 : 0);
	}

	m_HasS3TC = HasExtension("GL_EXT_texture_compression_s3tc");
	m_HasS3TCSRGB = HasExtension("GL_EXT_texture_sRGB") ||
		HasExtension("GL_EXT_texture_compression_s3tc_srgb");
	m_IsIndirectDrawSupported = GLAD_GL_ARB_draw_indirect &&
		GLAD_GL_ARB_multi_draw_indirect && GLAD_GL_ARB_base_instance;

	glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &m_MaxAnisoLevel);
	if (glGetError() != GL_NO_ERROR || m_MaxAnisoLevel < 1.0f)
	{
		m_MaxAnisoLevel = 1.0f;
	}

	GLint maxSamples = 1;
	glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
	m_MaxMSAASampleCount = maxSamples > 1 ? uint32(maxSamples) : 1;

	if (GLAD_GL_NV_alpha_to_coverage_dither_control)
	{
		glAlphaToCoverageDitherControlNV(
			GL_ALPHA_TO_COVERAGE_DITHER_DISABLE_NV);
	}

	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	GLuint defaultVAO = 0;
	glGenVertexArrays(1, &defaultVAO);
	glBindVertexArray(defaultVAO);
	m_BoundAttributeSlots = 0;

	m_Viewport.m_X = 0.0f;
	m_Viewport.m_Y = 0.0f;
	m_Viewport.m_Width = float32(rendererDesc.m_Width);
	m_Viewport.m_Height = float32(rendererDesc.m_Height);

	m_ViewportScale[0] = m_Viewport.m_Width * 0.5f;
	m_ViewportScale[1] = m_Viewport.m_Height * -0.5f;
	m_ViewportScale[2] = 0.5f;
	m_ViewportScale[3] = 0.0f;
	m_ViewportOffset[0] = m_Viewport.m_X + m_Viewport.m_Width * 0.5f;
	m_ViewportOffset[1] = m_Viewport.m_Y + m_Viewport.m_Height * 0.5f;
	m_ViewportOffset[2] = 0.5f;
	m_ViewportOffset[3] = 0.0f;

	m_TargetHeight = rendererDesc.m_Height;
	SetViewport(m_Viewport);
	SetScissor(Rect_t(0, 0, rendererDesc.m_Width, rendererDesc.m_Height));

	DepthStencilState_t depthStencilState;
	depthStencilState.m_IsDepthTest = true;
	depthStencilState.m_IsDepthWrite = true;
	SetDepthStencilState(depthStencilState);

	glShadeModel(GL_SMOOTH);
	glFrontFace(GL_CCW);

	SetCullMode(CullMode_t::Back);

	glDepthRange(0.0, 1.0);

	glDisable(GL_CLIP_DISTANCE0);
	glDisable(GL_CLIP_DISTANCE1);
	glDisable(GL_CLIP_DISTANCE2);
	glDisable(GL_CLIP_DISTANCE3);
	glDisable(GL_CLIP_DISTANCE4);
	glDisable(GL_CLIP_DISTANCE5);

	SetEnvironment();

	return true;
}

void CGLRenderer::Shutdown()
{
	for (int32 i = m_Readbacks.FirstInorder();
		m_Readbacks.IsValidIndex(i);
		i = m_Readbacks.NextInorder(i))
	{
		Readback_t& readback = m_Readbacks.Element(i);
		if (readback.m_Fence)
		{
			glDeleteSync(readback.m_Fence);
			readback.m_Fence = nullptr;
		}
	}
	m_Readbacks.RemoveAll();

	for (int32 i = 0; i < m_ReadbackBuffers.Count(); i++)
	{
		ReadbackBuffer_t& buffer = m_ReadbackBuffers[i];
		if (buffer.m_hBuffer)
		{
			glDeleteBuffers(1, &buffer.m_hBuffer);
		}
	}
	m_ReadbackBuffers.RemoveAll();

	for (uint32 i = 0; i < 2; i++)
	{
		if (m_StagingVertexBuffer[i].m_hID)
		{
			glDeleteBuffers(1, &m_StagingVertexBuffer[i].m_hID);
			m_StagingVertexBuffer[i].m_hID = 0;
		}

		if (m_StagingIndexBuffer[i].m_hID)
		{
			glDeleteBuffers(1, &m_StagingIndexBuffer[i].m_hID);
			m_StagingIndexBuffer[i].m_hID = 0;
		}

		m_StagingVertexBuffer[i].m_Data.RemoveAll();
		m_StagingIndexBuffer[i].m_Data.RemoveAll();

		if (m_StagingVertexBuffer[i].m_hBuffer)
		{
			m_BufferResources.RemoveHandle(m_StagingVertexBuffer[i].m_hBuffer);
			m_StagingVertexBuffer[i].m_hBuffer = 0;
		}

		if (m_StagingIndexBuffer[i].m_hBuffer)
		{
			m_BufferResources.RemoveHandle(m_StagingIndexBuffer[i].m_hBuffer);
			m_StagingIndexBuffer[i].m_hBuffer = 0;
		}
	}

	if (m_hIndirectBuffer)
	{
		glDeleteBuffers(1, &m_hIndirectBuffer);
		m_hIndirectBuffer = 0;
	}

	for (int32 i = m_TextureResources.FirstInorder();
		m_TextureResources.IsValidIndex(i);
		i = m_TextureResources.NextInorder(i))
	{
		TextureResource_t& textureResource = m_TextureResources.Element(i);
		if (textureResource.m_hID)
		{
			GLuint id = textureResource.m_hID;
			glDeleteTextures(1, &id);
		}
	}
	m_TextureResources.RemoveAll();

	ClearShaderCache();

	for (int32 i = m_ProgramResources.FirstInorder();
		m_ProgramResources.IsValidIndex(i);
		i = m_ProgramResources.NextInorder(i))
	{
		ProgramResource_t& programResource = m_ProgramResources.Element(i);
		if (programResource.m_hID)
		{
			glDeleteProgram(programResource.m_hID);
		}
	}
	m_ProgramResources.RemoveAll();

	for (int32 i = m_RenderTargetResources.FirstInorder();
		m_RenderTargetResources.IsValidIndex(i);
		i = m_RenderTargetResources.NextInorder(i))
	{
		const RenderTargetResource_t& renderTargetResource =
			m_RenderTargetResources.Element(i);
		glDeleteFramebuffers(1, &renderTargetResource.m_hFramebuffer);
	}
	m_RenderTargetResources.RemoveAll();
	m_hIntermediateTarget = 0;
	m_hIntermediateCopyTarget = 0;
	m_IntermediateWidth = 0;
	m_IntermediateHeight = 0;
	m_IntermediateSampleCount = 1;
	m_IsIntermediateActive = false;
	DestroyMultisampleTarget();


	for (int32 i = m_BufferResources.FirstInorder();
		m_BufferResources.IsValidIndex(i);
		i = m_BufferResources.NextInorder(i))
	{
		BufferResource_t& bufferResource = m_BufferResources.Element(i);

		if (bufferResource.m_hID)
		{
			GLuint id = bufferResource.m_hID;
			glDeleteBuffers(1, &id);
			bufferResource.m_hID = 0;
		}

		if (bufferResource.m_pPtr)
		{
			if (bufferResource.m_IsAligned)
			{
				CUtlMemory::AlignedFree(bufferResource.m_pPtr);
			}
			else
			{
				CUtlMemory::Free(bufferResource.m_pPtr);
			}

			bufferResource.m_pPtr = GCMGL_NULL;
		}
	}
	m_BufferResources.RemoveAll();

	m_BufferBytes = 0;
	m_TextureBytes = 0;
	m_RenderTargetBytes = 0;
	m_MultisampleBytes = 0;
}

void CGLRenderer::SetEnvironment()
{
#ifndef GL_TEXTURE_CUBE_MAP_SEAMLESS
#define GL_TEXTURE_CUBE_MAP_SEAMLESS 0x884F
#endif // !GL_TEXTURE_CUBE_MAP_SEAMLESS
	glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
	glEnable(GL_SCISSOR_TEST);

	DepthStencilState_t depthStencilState;
	depthStencilState.m_IsDepthTest = true;
	depthStencilState.m_IsDepthWrite = true;
	SetDepthStencilState(depthStencilState);
}

void CGLRenderer::BeginFrame()
{
	m_IsIntermediateActive = false;
	SetRenderTarget(0);

	m_StateDirtyFlags = StateDirtyFlags_t::All;
	m_StagingIndex = 0;

	SetEnvironment();
}

void CGLRenderer::EndFrame()
{
	if (m_pWindow)
	{
		glfwSwapBuffers(reinterpret_cast<GLFWwindow*>(m_pWindow));
	}
}

uint32 CGLRenderer::GetMaxFrameLatency() const
{
	return m_MaxFrameLatency;
}

void CGLRenderer::Clear(
	uint32 clearFlags,
	const CColor& color,
	float32 depth,
	uint32 stencil)
{
	GLbitfield clearMask = 0;
	if (clearFlags & ClearColor)
	{
		glClearColor(color.m_R, color.m_G, color.m_B, color.m_A);
		clearMask |= GL_COLOR_BUFFER_BIT;
	}

	if (clearFlags & ClearDepth)
	{
		glDepthMask(GL_TRUE);
		glClearDepth(depth);
		clearMask |= GL_DEPTH_BUFFER_BIT;
	}

	if (clearFlags & ClearStencil)
	{
		glClearStencil(static_cast<GLint>(stencil));
		clearMask |= GL_STENCIL_BUFFER_BIT;
	}

	glClear(clearMask);

	if (clearFlags & ClearDepth)
	{
		glDepthMask(m_PipelineState.m_DepthStencilState.m_IsDepthWrite
			? GL_TRUE
			: GL_FALSE);
	}
}

void CGLRenderer::GetFramebufferSize(uint32& width, uint32& height) const
{
	if (m_pWindow)
	{
		int32 framebufferWidth;
		int32 framebufferHeight;
		glfwGetFramebufferSize(
			m_pWindow,
			&framebufferWidth,
			&framebufferHeight);

		width = uint32(framebufferWidth);
		height = uint32(framebufferHeight);

		return;
	}

	width = 0;
	height = 0;
}

void CGLRenderer::SetFullViewport()
{
	uint32 width;
	uint32 height;
	GetFramebufferSize(width, height);

	SetViewport(
		Viewport_t(0.0f, 0.0f, float32(width), float32(height)));
}

void CGLRenderer::SetViewport(const Viewport_t& viewport)
{
	m_Viewport = viewport;

	glViewport(
		static_cast<GLint>(viewport.m_X),
		static_cast<GLint>(
			float32(m_TargetHeight) - viewport.m_Y - viewport.m_Height),
		static_cast<GLsizei>(viewport.m_Width),
		static_cast<GLsizei>(viewport.m_Height));
}

Viewport_t CGLRenderer::GetViewport() const
{
	return m_Viewport;
}

void CGLRenderer::SetScissor(const Rect_t& rect)
{
	glScissor(
		rect.m_X,
		int32(m_TargetHeight) - rect.m_Y - int32(rect.m_Height),
		static_cast<GLsizei>(rect.m_Width),
		static_cast<GLsizei>(rect.m_Height));
}

void CGLRenderer::SetDepthBounds(
	bool isEnabled,
	float32 minDepth,
	float32 maxDepth)
{
	if (!GLAD_GL_EXT_depth_bounds_test) return;

	if (!isEnabled)
	{
		glDisable(GL_DEPTH_BOUNDS_TEST_EXT);

		return;
	}

	glEnable(GL_DEPTH_BOUNDS_TEST_EXT);
	glDepthBoundsEXT(minDepth, maxDepth);
}

void CGLRenderer::SetSRGBWrite(bool isEnabled)
{
	if (isEnabled)
	{
		glEnable(GL_FRAMEBUFFER_SRGB);

		return;
	}

	glDisable(GL_FRAMEBUFFER_SRGB);
}

bool CGLRenderer::IsSRGBWriteSupported() const
{
	return true;
}

void CGLRenderer::SetStencilRef(uint32 stencilRef)
{
	glStencilFunc(GL_ALWAYS, static_cast<GLint>(stencilRef), 0xFF);
}

RenderTargetHandle CGLRenderer::CreateRenderTarget(
	uint32 width,
	uint32 height,
	TextureFormat_t::Enum colorFormat,
	TextureFormat_t::Enum depthFormat)
{
	uint32 hFramebuffer;
	glGenFramebuffers(1, &hFramebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, hFramebuffer);

	TextureHandle hColorTexture = 0;
	if (colorFormat != TextureFormat_t::Depth16 &&
		colorFormat != TextureFormat_t::Depth24 &&
		colorFormat != TextureFormat_t::Depth32F &&
		colorFormat != TextureFormat_t::Depth24Stencil8)
	{
		hColorTexture = CreateTexture2D(width, height, colorFormat, GCMGL_NULL);
		const int32 colorIndex = (m_TextureResources.IsHandleValid(hColorTexture) ? m_TextureResources.GetIndexFromHandle(hColorTexture) : m_TextureResources.InvalidIndex());
		if (colorIndex != m_TextureResources.InvalidIndex())
		{
			const TextureResource_t& colorTextureResource = m_TextureResources.Element(
				colorIndex);
			glFramebufferTexture2D(
				GL_FRAMEBUFFER,
				GL_COLOR_ATTACHMENT0,
				GL_TEXTURE_2D,
				colorTextureResource.m_hID,
				0);
		}
	}

	TextureHandle hDepthTexture = 0;
	if (depthFormat == TextureFormat_t::Depth16 ||
		depthFormat == TextureFormat_t::Depth24 ||
		depthFormat == TextureFormat_t::Depth32F ||
		depthFormat == TextureFormat_t::Depth24Stencil8)
	{
		hDepthTexture = CreateTexture2D(width, height, depthFormat, GCMGL_NULL);
		const int32 depthIndex = (m_TextureResources.IsHandleValid(hDepthTexture) ? m_TextureResources.GetIndexFromHandle(hDepthTexture) : m_TextureResources.InvalidIndex());
		if (depthIndex != m_TextureResources.InvalidIndex())
		{
			const TextureResource_t& depthTextureResource = m_TextureResources.Element(
				depthIndex);

			GLenum attachment = GL_DEPTH_ATTACHMENT;
			if (depthFormat == TextureFormat_t::Depth24Stencil8)
			{
				attachment = GL_DEPTH_STENCIL_ATTACHMENT;
			}

			glFramebufferTexture2D(
				GL_FRAMEBUFFER,
				attachment,
				GL_TEXTURE_2D,
				depthTextureResource.m_hID,
				0);
		}
	}

	if ((colorFormat != TextureFormat_t::Depth16 &&
			colorFormat != TextureFormat_t::Depth24 &&
			colorFormat != TextureFormat_t::Depth32F &&
			colorFormat != TextureFormat_t::Depth24Stencil8 &&
			hColorTexture == 0) ||
		((depthFormat == TextureFormat_t::Depth16 ||
			depthFormat == TextureFormat_t::Depth24 ||
			depthFormat == TextureFormat_t::Depth32F ||
			depthFormat == TextureFormat_t::Depth24Stencil8) &&
			hDepthTexture == 0))
	{
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glDeleteFramebuffers(1, &hFramebuffer);
		if (hColorTexture != 0)
		{
			DestroyTexture(hColorTexture);
		}

		if (hDepthTexture != 0)
		{
			DestroyTexture(hDepthTexture);
		}

		return 0;
	}

	uint64 renderTargetSize = 0;
	if (hColorTexture != 0)
	{
		const int32 colorIndex = (m_TextureResources.IsHandleValid(hColorTexture) ? m_TextureResources.GetIndexFromHandle(hColorTexture) : m_TextureResources.InvalidIndex());
		if (colorIndex != m_TextureResources.InvalidIndex())
		{
			TextureResource_t& colorTextureResource =
				m_TextureResources.Element(colorIndex);
			colorTextureResource.m_IsRenderTarget = true;
#ifdef GCMGL_STATS
			if (m_TextureBytes >= colorTextureResource.m_Size)
			{
				GCMGL_STATS_SUB(m_TextureBytes, colorTextureResource.m_Size);
			}
			GCMGL_STATS_ADD(m_RenderTargetBytes, colorTextureResource.m_Size);
#endif // GCMGL_STATS
			renderTargetSize += colorTextureResource.m_Size;
		}
	}

	if (hDepthTexture != 0)
	{
		const int32 depthIndex = (m_TextureResources.IsHandleValid(hDepthTexture) ? m_TextureResources.GetIndexFromHandle(hDepthTexture) : m_TextureResources.InvalidIndex());
		if (depthIndex != m_TextureResources.InvalidIndex())
		{
			TextureResource_t& depthTextureResource =
				m_TextureResources.Element(depthIndex);
			depthTextureResource.m_IsRenderTarget = true;
#ifdef GCMGL_STATS
			if (m_TextureBytes >= depthTextureResource.m_Size)
			{
				GCMGL_STATS_SUB(m_TextureBytes, depthTextureResource.m_Size);
			}
			GCMGL_STATS_ADD(m_RenderTargetBytes, depthTextureResource.m_Size);
#endif // GCMGL_STATS
			renderTargetSize += depthTextureResource.m_Size;
		}
	}

	GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE)
	{
		Warning(
			"[CGLRenderer] Invalid framebuffer complete status: 0x%x\n",
			status);
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	RenderTargetResource_t renderTargetResource;
	renderTargetResource.m_hFramebuffer = hFramebuffer;
	renderTargetResource.m_hColorTexture = hColorTexture;
	renderTargetResource.m_hDepthTexture = hDepthTexture;
	renderTargetResource.m_Width = width;
	renderTargetResource.m_Height = height;
	renderTargetResource.m_IsCubemap = false;
	renderTargetResource.m_Size = renderTargetSize;
	RenderTargetHandle hRenderTarget = m_RenderTargetResources.AddHandle(
		renderTargetResource);
	if (hRenderTarget == 0)
	{
		Error("[CGLRenderer] Render target resource table is full\n");

		glDeleteFramebuffers(1, &hFramebuffer);
		if (hColorTexture != 0)
		{
			DestroyTexture(hColorTexture);
		}

		if (hDepthTexture != 0)
		{
			DestroyTexture(hDepthTexture);
		}

		return 0;
	}

	return hRenderTarget;
}

RenderTargetHandle CGLRenderer::CreateRenderTargetCube(
	uint32 size,
	TextureFormat_t::Enum colorFormat,
	TextureFormat_t::Enum depthFormat)
{
	uint32 hFramebuffer;
	glGenFramebuffers(1, &hFramebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, hFramebuffer);

	TextureHandle hColorTexture = 0;
	if (colorFormat != TextureFormat_t::Depth16 &&
		colorFormat != TextureFormat_t::Depth24 &&
		colorFormat != TextureFormat_t::Depth32F &&
		colorFormat != TextureFormat_t::Depth24Stencil8)
	{
		hColorTexture = CreateTextureCube(size, colorFormat, GCMGL_NULL);
		const int32 colorIndex = (m_TextureResources.IsHandleValid(hColorTexture) ? m_TextureResources.GetIndexFromHandle(hColorTexture) : m_TextureResources.InvalidIndex());
		if (colorIndex != m_TextureResources.InvalidIndex())
		{
			const TextureResource_t& colorTextureResource = m_TextureResources.Element(
				colorIndex);
			glFramebufferTexture2D(
				GL_FRAMEBUFFER,
				GL_COLOR_ATTACHMENT0,
				GL_TEXTURE_CUBE_MAP_POSITIVE_X,
				colorTextureResource.m_hID,
				0);
		}
	}

	TextureHandle hDepthTexture = 0;
	if (depthFormat == TextureFormat_t::Depth16 ||
		depthFormat == TextureFormat_t::Depth24 ||
		depthFormat == TextureFormat_t::Depth32F ||
		depthFormat == TextureFormat_t::Depth24Stencil8)
	{
		hDepthTexture = CreateTextureCube(size, depthFormat, GCMGL_NULL);
		const int32 depthIndex = (m_TextureResources.IsHandleValid(hDepthTexture) ? m_TextureResources.GetIndexFromHandle(hDepthTexture) : m_TextureResources.InvalidIndex());
		if (depthIndex != m_TextureResources.InvalidIndex())
		{
			const TextureResource_t& depthTextureResource = m_TextureResources.Element(
				depthIndex);

			GLenum attachment = GL_DEPTH_ATTACHMENT;
			if (depthFormat == TextureFormat_t::Depth24Stencil8)
			{
				attachment = GL_DEPTH_STENCIL_ATTACHMENT;
			}

			glFramebufferTexture2D(
				GL_FRAMEBUFFER,
				attachment,
				GL_TEXTURE_CUBE_MAP_POSITIVE_X,
				depthTextureResource.m_hID,
				0);
		}
	}

	if ((colorFormat != TextureFormat_t::Depth16 &&
			colorFormat != TextureFormat_t::Depth24 &&
			colorFormat != TextureFormat_t::Depth32F &&
			colorFormat != TextureFormat_t::Depth24Stencil8 &&
			hColorTexture == 0) ||
		((depthFormat == TextureFormat_t::Depth16 ||
			depthFormat == TextureFormat_t::Depth24 ||
			depthFormat == TextureFormat_t::Depth32F ||
			depthFormat == TextureFormat_t::Depth24Stencil8) &&
			hDepthTexture == 0))
	{
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		glDeleteFramebuffers(1, &hFramebuffer);
		if (hColorTexture != 0)
		{
			DestroyTexture(hColorTexture);
		}

		if (hDepthTexture != 0)
		{
			DestroyTexture(hDepthTexture);
		}

		return 0;
	}

	uint64 renderTargetSize = 0;
	if (hColorTexture != 0)
	{
		const int32 colorIndex = (m_TextureResources.IsHandleValid(hColorTexture) ? m_TextureResources.GetIndexFromHandle(hColorTexture) : m_TextureResources.InvalidIndex());
		if (colorIndex != m_TextureResources.InvalidIndex())
		{
			TextureResource_t& colorTextureResource =
				m_TextureResources.Element(colorIndex);
			colorTextureResource.m_IsRenderTarget = true;
#ifdef GCMGL_STATS
			if (m_TextureBytes >= colorTextureResource.m_Size)
			{
				GCMGL_STATS_SUB(m_TextureBytes, colorTextureResource.m_Size);
			}
			GCMGL_STATS_ADD(m_RenderTargetBytes, colorTextureResource.m_Size);
#endif // GCMGL_STATS
			renderTargetSize += colorTextureResource.m_Size;
		}
	}

	if (hDepthTexture != 0)
	{
		const int32 depthIndex = (m_TextureResources.IsHandleValid(hDepthTexture) ? m_TextureResources.GetIndexFromHandle(hDepthTexture) : m_TextureResources.InvalidIndex());
		if (depthIndex != m_TextureResources.InvalidIndex())
		{
			TextureResource_t& depthTextureResource =
				m_TextureResources.Element(depthIndex);
			depthTextureResource.m_IsRenderTarget = true;
#ifdef GCMGL_STATS
			if (m_TextureBytes >= depthTextureResource.m_Size)
			{
				GCMGL_STATS_SUB(m_TextureBytes, depthTextureResource.m_Size);
			}
			GCMGL_STATS_ADD(m_RenderTargetBytes, depthTextureResource.m_Size);
#endif // GCMGL_STATS
			renderTargetSize += depthTextureResource.m_Size;
		}
	}

	GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE)
	{
		Warning(
			"[CGLRenderer] Invalid framebuffer complete status: 0x%x\n",
			status);
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);

	RenderTargetResource_t renderTargetResource;
	renderTargetResource.m_hFramebuffer = hFramebuffer;
	renderTargetResource.m_hColorTexture = hColorTexture;
	renderTargetResource.m_hDepthTexture = hDepthTexture;
	renderTargetResource.m_Width = size;
	renderTargetResource.m_Height = size;
	renderTargetResource.m_IsCubemap = true;
	renderTargetResource.m_Size = renderTargetSize;
	RenderTargetHandle hRenderTarget = m_RenderTargetResources.AddHandle(
		renderTargetResource);
	if (hRenderTarget == 0)
	{
		Error("[CGLRenderer] Render target resource table is full\n");

		glDeleteFramebuffers(1, &hFramebuffer);
		if (hColorTexture != 0)
		{
			DestroyTexture(hColorTexture);
		}

		if (hDepthTexture != 0)
		{
			DestroyTexture(hDepthTexture);
		}

		return 0;
	}

	return hRenderTarget;
}

void CGLRenderer::DestroyRenderTarget(RenderTargetHandle hRenderTarget)
{
	const int32 index = (m_RenderTargetResources.IsHandleValid(hRenderTarget) ? m_RenderTargetResources.GetIndexFromHandle(hRenderTarget) : m_RenderTargetResources.InvalidIndex());
	if (index != m_RenderTargetResources.InvalidIndex())
	{
		const RenderTargetResource_t& renderTargetResource =
			m_RenderTargetResources.Element(index);
#ifdef GCMGL_STATS
		if (m_RenderTargetBytes >= renderTargetResource.m_Size)
		{
			GCMGL_STATS_SUB(m_RenderTargetBytes, renderTargetResource.m_Size);
		}
#endif // GCMGL_STATS
		glDeleteFramebuffers(1, &renderTargetResource.m_hFramebuffer);
		if (renderTargetResource.m_hColorTexture != 0)
		{
			DestroyTexture(renderTargetResource.m_hColorTexture);
		}
		if (renderTargetResource.m_hDepthTexture != 0)
		{
			DestroyTexture(renderTargetResource.m_hDepthTexture);
		}
		m_RenderTargetResources.RemoveHandle(hRenderTarget);
	}
}

void CGLRenderer::SetRenderTarget(
	RenderTargetHandle hRenderTarget,
	uint32 faceIndex)
{
	const bool isMultisampled = m_IsIntermediateActive &&
		m_hMultisampleFramebuffer != 0;
	if (hRenderTarget == 0 && m_IsIntermediateActive && !isMultisampled)
	{
		hRenderTarget = m_hIntermediateTarget;
	}

	if (hRenderTarget == 0)
	{
		glBindFramebuffer(
			GL_FRAMEBUFFER,
			isMultisampled ? m_hMultisampleFramebuffer : 0);

		uint32 width;
		uint32 height;
		GetFramebufferSize(width, height);

		m_TargetHeight = height;
		SetFullViewport();
		SetScissor(Rect_t(0, 0, width, height));

		return;
	}

	const int32 index = (m_RenderTargetResources.IsHandleValid(hRenderTarget) ? m_RenderTargetResources.GetIndexFromHandle(hRenderTarget) : m_RenderTargetResources.InvalidIndex());
	if (index != m_RenderTargetResources.InvalidIndex())
	{
		const RenderTargetResource_t& renderTargetResource =
			m_RenderTargetResources.Element(index);
		glBindFramebuffer(GL_FRAMEBUFFER, renderTargetResource.m_hFramebuffer);

		if (renderTargetResource.m_IsCubemap)
		{
			if (renderTargetResource.m_hColorTexture != 0)
			{
				const int32 colorIndex = (m_TextureResources.IsHandleValid(
					renderTargetResource.m_hColorTexture) ? m_TextureResources.GetIndexFromHandle(
					renderTargetResource.m_hColorTexture) : m_TextureResources.InvalidIndex());
				if (colorIndex != m_TextureResources.InvalidIndex())
				{
					glFramebufferTexture2D(
						GL_FRAMEBUFFER,
						GL_COLOR_ATTACHMENT0,
						GL_TEXTURE_CUBE_MAP_POSITIVE_X + faceIndex,
						m_TextureResources.Element(colorIndex).m_hID,
						0);
				}
			}
			if (renderTargetResource.m_hDepthTexture != 0)
			{
				const int32 depthIndex = (m_TextureResources.IsHandleValid(
					renderTargetResource.m_hDepthTexture) ? m_TextureResources.GetIndexFromHandle(
					renderTargetResource.m_hDepthTexture) : m_TextureResources.InvalidIndex());
				if (depthIndex != m_TextureResources.InvalidIndex())
				{
					const TextureResource_t& depthResource = m_TextureResources.Element(
						depthIndex);
					GLenum attachment = GL_DEPTH_ATTACHMENT;
					if (depthResource.m_Format == TextureFormat_t::Depth24Stencil8)
					{
						attachment = GL_DEPTH_STENCIL_ATTACHMENT;
					}
					glFramebufferTexture2D(
						GL_FRAMEBUFFER,
						attachment,
						GL_TEXTURE_CUBE_MAP_POSITIVE_X + faceIndex,
						depthResource.m_hID,
						0);
				}
			}
		}

		Viewport_t viewport(
			0.0f,
			0.0f,
			float32(renderTargetResource.m_Width),
			float32(renderTargetResource.m_Height));
		m_TargetHeight = renderTargetResource.m_Height;
		SetViewport(viewport);
		SetScissor(Rect_t(
			0,
			0,
			renderTargetResource.m_Width,
			renderTargetResource.m_Height));
	}
}

TextureHandle CGLRenderer::GetRenderTargetColorTexture(
	RenderTargetHandle hRenderTarget) const
{
	const int32 index = (m_RenderTargetResources.IsHandleValid(hRenderTarget) ? m_RenderTargetResources.GetIndexFromHandle(hRenderTarget) : m_RenderTargetResources.InvalidIndex());
	if (index != m_RenderTargetResources.InvalidIndex())
	{
		return m_RenderTargetResources.Element(index).m_hColorTexture;
	}

	return 0;
}

TextureHandle CGLRenderer::GetRenderTargetDepthTexture(
	RenderTargetHandle hRenderTarget) const
{
	const int32 index = (m_RenderTargetResources.IsHandleValid(hRenderTarget) ? m_RenderTargetResources.GetIndexFromHandle(hRenderTarget) : m_RenderTargetResources.InvalidIndex());
	if (index != m_RenderTargetResources.InvalidIndex())
	{
		return m_RenderTargetResources.Element(index).m_hDepthTexture;
	}

	return 0;
}

bool CGLRenderer::BeginIntermediateTarget()
{
	uint32 width;
	uint32 height;
	GetFramebufferSize(width, height);
	if (width == 0 || height == 0)
	{
		return false;
	}

	if (width != m_IntermediateWidth ||
		height != m_IntermediateHeight ||
		m_MSAASampleCount != m_IntermediateSampleCount)
	{
		if (m_hIntermediateTarget != 0)
		{
			DestroyRenderTarget(m_hIntermediateTarget);
		}
		if (m_hIntermediateCopyTarget != 0)
		{
			DestroyRenderTarget(m_hIntermediateCopyTarget);
			m_hIntermediateCopyTarget = 0;
		}
		DestroyMultisampleTarget();

		m_IntermediateWidth = width;
		m_IntermediateHeight = height;
		m_IntermediateSampleCount = m_MSAASampleCount;

		const bool isMultisampled = m_MSAASampleCount > 1 &&
			CreateMultisampleTarget(width, height, m_MSAASampleCount);

		m_hIntermediateTarget = CreateRenderTarget(
			width,
			height,
			TextureFormat_t::SRGBA8,
			isMultisampled
				? TextureFormat_t::RGBA8
				: TextureFormat_t::Depth24Stencil8);

		const int32 index = (m_RenderTargetResources.IsHandleValid(m_hIntermediateTarget) ? m_RenderTargetResources.GetIndexFromHandle(m_hIntermediateTarget) : m_RenderTargetResources.InvalidIndex());
		glBindFramebuffer(
			GL_FRAMEBUFFER,
			m_RenderTargetResources.Element(index).m_hFramebuffer);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		{
			Warning("[CGLRenderer] Failed to create the intermediate target\n");

			DestroyRenderTarget(m_hIntermediateTarget);
			m_hIntermediateTarget = 0;
			DestroyMultisampleTarget();
		}
		else
		{
			const TextureHandle hColor = GetIntermediateColorTexture();
			const int32 colorIndex = m_TextureResources.IsHandleValid(hColor)
				? m_TextureResources.GetIndexFromHandle(hColor)
				: m_TextureResources.InvalidIndex();
			glBindTexture(
				GL_TEXTURE_2D,
				m_TextureResources.Element(colorIndex).m_hID);
			glTexParameteri(
				GL_TEXTURE_2D,
				GL_TEXTURE_SRGB_DECODE_EXT,
				GL_SKIP_DECODE_EXT);
			glBindTexture(GL_TEXTURE_2D, 0);
		}
	}

	m_IsIntermediateActive = m_hIntermediateTarget != 0;
	SetRenderTarget(0);

	return m_IsIntermediateActive;
}

void CGLRenderer::EndIntermediateTarget()
{
	if (!m_IsIntermediateActive)
	{
		return;
	}

	if (m_hMultisampleFramebuffer != 0)
	{
		const int32 index = (m_RenderTargetResources.IsHandleValid(m_hIntermediateTarget) ? m_RenderTargetResources.GetIndexFromHandle(m_hIntermediateTarget) : m_RenderTargetResources.InvalidIndex());
		const GLint width = GLint(m_IntermediateWidth);
		const GLint height = GLint(m_IntermediateHeight);

		glDisable(GL_SCISSOR_TEST);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, m_hMultisampleFramebuffer);
		glBindFramebuffer(
			GL_DRAW_FRAMEBUFFER,
			m_RenderTargetResources.Element(index).m_hFramebuffer);
		glBlitFramebuffer(
			0,
			0,
			width,
			height,
			0,
			0,
			width,
			height,
			GL_COLOR_BUFFER_BIT,
			GL_NEAREST);
		glEnable(GL_SCISSOR_TEST);
	}

	m_IsIntermediateActive = false;
	SetRenderTarget(0);
}

TextureHandle CGLRenderer::GetIntermediateColorTexture() const
{
	return GetRenderTargetColorTexture(m_hIntermediateTarget);
}

void CGLRenderer::BlitIntermediateTarget()
{
	const int32 index = (m_RenderTargetResources.IsHandleValid(m_hIntermediateTarget) ? m_RenderTargetResources.GetIndexFromHandle(m_hIntermediateTarget) : m_RenderTargetResources.InvalidIndex());
	if (index == m_RenderTargetResources.InvalidIndex() || m_IsIntermediateActive)
	{
		return;
	}

	const GLint width = GLint(m_IntermediateWidth);
	const GLint height = GLint(m_IntermediateHeight);

	glDisable(GL_SCISSOR_TEST);
	glBindFramebuffer(
		GL_READ_FRAMEBUFFER,
		m_RenderTargetResources.Element(index).m_hFramebuffer);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
	glBlitFramebuffer(
		0,
		0,
		width,
		height,
		0,
		0,
		width,
		height,
		GL_COLOR_BUFFER_BIT,
		GL_NEAREST);
	glEnable(GL_SCISSOR_TEST);

	SetRenderTarget(0);
}

bool CGLRenderer::CopyIntermediateTarget()
{
	if (!m_IsIntermediateActive)
	{
		return false;
	}

	if (m_hIntermediateCopyTarget == 0)
	{
		m_hIntermediateCopyTarget = CreateRenderTarget(
			m_IntermediateWidth,
			m_IntermediateHeight,
			TextureFormat_t::SRGBA8,
			TextureFormat_t::Depth24Stencil8);
	}

	const int32 source = (m_RenderTargetResources.IsHandleValid(m_hIntermediateTarget) ? m_RenderTargetResources.GetIndexFromHandle(m_hIntermediateTarget) : m_RenderTargetResources.InvalidIndex());
	const int32 copy = (m_RenderTargetResources.IsHandleValid(m_hIntermediateCopyTarget) ? m_RenderTargetResources.GetIndexFromHandle(m_hIntermediateCopyTarget) : m_RenderTargetResources.InvalidIndex());
	if (source == m_RenderTargetResources.InvalidIndex() ||
		copy == m_RenderTargetResources.InvalidIndex())
	{
		SetRenderTarget(0);

		return false;
	}

	const GLint width = GLint(m_IntermediateWidth);
	const GLint height = GLint(m_IntermediateHeight);

	glDisable(GL_SCISSOR_TEST);
	glBindFramebuffer(
		GL_READ_FRAMEBUFFER,
		m_hMultisampleFramebuffer != 0
			? m_hMultisampleFramebuffer
			: m_RenderTargetResources.Element(source).m_hFramebuffer);
	glBindFramebuffer(
		GL_DRAW_FRAMEBUFFER,
		m_RenderTargetResources.Element(copy).m_hFramebuffer);
	glBlitFramebuffer(
		0,
		0,
		width,
		height,
		0,
		0,
		width,
		height,
		GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT,
		GL_NEAREST);
	glEnable(GL_SCISSOR_TEST);

	SetRenderTarget(0);

	return true;
}

int32 CGLRenderer::AcquireReadbackBuffer()
{
	for (int32 i = 0; i < m_ReadbackBuffers.Count(); i++)
	{
		if (!m_ReadbackBuffers[i].m_IsInUse)
		{
			m_ReadbackBuffers[i].m_IsInUse = true;

			return i;
		}
	}

	const int32 index = m_ReadbackBuffers.AddToTail(ReadbackBuffer_t());
	m_ReadbackBuffers[index].m_IsInUse = true;

	return index;
}

void CGLRenderer::EnsureReadbackBuffer(
	ReadbackBuffer_t& buffer,
	uint32 target,
	uint64 byteCount)
{
	if (!buffer.m_hBuffer)
	{
		glGenBuffers(1, &buffer.m_hBuffer);
		buffer.m_BufferCapacity = 0;
	}

	glBindBuffer(target, buffer.m_hBuffer);
	if (buffer.m_BufferCapacity < byteCount)
	{
		glBufferData(
			target,
			GLsizeiptr(byteCount),
			nullptr,
			GL_STREAM_READ);
		buffer.m_BufferCapacity = byteCount;
	}
}

ReadbackHandle CGLRenderer::SubmitReadback(int32 bufferIndex, uint64 byteCount)
{
	GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	if (!fence)
	{
		m_ReadbackBuffers[bufferIndex].m_IsInUse = false;

		return 0;
	}

	Readback_t readback;
	readback.m_Fence = fence;
	readback.m_ByteCount = byteCount;
	readback.m_BufferIndex = bufferIndex;
	const ReadbackHandle hReadback = m_Readbacks.AddHandle(readback);
	if (hReadback == 0)
	{
		glDeleteSync(fence);
		m_ReadbackBuffers[bufferIndex].m_IsInUse = false;

		return 0;
	}

	glFlush();

	return hReadback;
}

void CGLRenderer::BlitRenderTarget(
	RenderTargetHandle hSource,
	RenderTargetHandle hDestination)
{
	const RenderTargetResource_t* pSource =
		m_RenderTargetResources.GetHandle(hSource);
	const RenderTargetResource_t* pDestination =
		m_RenderTargetResources.GetHandle(hDestination);
	if ((hSource != 0 && !pSource) || !pDestination)
	{
		Warning("[CGLRenderer] Invalid blit render target\n");

		return;
	}

	uint32 width;
	uint32 height;
	GetFramebufferSize(width, height);
	if (pSource)
	{
		width = pSource->m_Width;
		height = pSource->m_Height;
	}

	GLint readFramebuffer;
	GLint drawFramebuffer;
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);
	const GLboolean isSrgbWrite = glIsEnabled(GL_FRAMEBUFFER_SRGB);
	const GLboolean isScissor = glIsEnabled(GL_SCISSOR_TEST);
	// No sRGB conversion: filtering runs in the stored encoded space
	glDisable(GL_FRAMEBUFFER_SRGB);
	glDisable(GL_SCISSOR_TEST);
	glBindFramebuffer(
		GL_READ_FRAMEBUFFER, pSource ? pSource->m_hFramebuffer : 0);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, pDestination->m_hFramebuffer);
	glBlitFramebuffer(
		0,
		0,
		GLint(width),
		GLint(height),
		0,
		0,
		GLint(pDestination->m_Width),
		GLint(pDestination->m_Height),
		GL_COLOR_BUFFER_BIT,
		GL_LINEAR);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(readFramebuffer));
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(drawFramebuffer));
	if (isSrgbWrite == GL_TRUE)
	{
		glEnable(GL_FRAMEBUFFER_SRGB);
	}
	if (isScissor == GL_TRUE)
	{
		glEnable(GL_SCISSOR_TEST);
	}
}

ReadbackHandle CGLRenderer::RequestTextureReadback(TextureHandle hTexture)
{
	const TextureResource_t* pTexture = m_TextureResources.GetHandle(hTexture);
	if (!pTexture || pTexture->m_Target != GL_TEXTURE_2D ||
		pTexture->m_Format == TextureFormat_t::Depth16 ||
		pTexture->m_Format == TextureFormat_t::Depth24 ||
		pTexture->m_Format == TextureFormat_t::Depth32F ||
		pTexture->m_Format == TextureFormat_t::Depth24Stencil8)
	{
		Warning("[CGLRenderer] Invalid readback texture: %u\n", hTexture);

		return 0;
	}

	const uint64 byteCount =
		uint64(pTexture->m_Width) * pTexture->m_Height * 4;
	const int32 bufferIndex = AcquireReadbackBuffer();
	GLint textureBinding;
	GLint pixelPackBuffer;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &textureBinding);
	glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pixelPackBuffer);
	EnsureReadbackBuffer(
		m_ReadbackBuffers[bufferIndex], GL_PIXEL_PACK_BUFFER, byteCount);
	glBindTexture(GL_TEXTURE_2D, pTexture->m_hID);
	glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	glBindTexture(GL_TEXTURE_2D, GLuint(textureBinding));
	glBindBuffer(GL_PIXEL_PACK_BUFFER, GLuint(pixelPackBuffer));

	return SubmitReadback(bufferIndex, byteCount);
}

ReadbackHandle CGLRenderer::RequestBufferReadback(
	BufferHandle hBuffer,
	uint64 offset,
	uint64 size)
{
	const BufferResource_t* pBuffer = m_BufferResources.GetHandle(hBuffer);
	if (!pBuffer)
	{
		Warning("[CGLRenderer] Invalid readback buffer: %u\n", hBuffer);

		return 0;
	}

	const BufferResource_t& buffer = *pBuffer;
	if (size == 0 || !buffer.m_hID || offset > buffer.m_Size ||
		size > buffer.m_Size - offset)
	{
		Warning("[CGLRenderer] Invalid readback buffer: %u\n", hBuffer);

		return 0;
	}

	const int32 bufferIndex = AcquireReadbackBuffer();
	ReadbackBuffer_t& readbackBuffer = m_ReadbackBuffers[bufferIndex];
	GLint readBuffer;
	GLint writeBuffer;
	glGetIntegerv(GL_COPY_READ_BUFFER, &readBuffer);
	glGetIntegerv(GL_COPY_WRITE_BUFFER, &writeBuffer);
	EnsureReadbackBuffer(readbackBuffer, GL_COPY_WRITE_BUFFER, size);
	glBindBuffer(GL_COPY_READ_BUFFER, buffer.m_hID);
	glCopyBufferSubData(
		GL_COPY_READ_BUFFER,
		GL_COPY_WRITE_BUFFER,
		static_cast<GLintptr>(offset),
		0,
		static_cast<GLsizeiptr>(size));
	glBindBuffer(GL_COPY_READ_BUFFER, GLuint(readBuffer));
	glBindBuffer(GL_COPY_WRITE_BUFFER, GLuint(writeBuffer));

	return SubmitReadback(bufferIndex, size);
}

ReadbackStatus_t::Enum CGLRenderer::GetReadbackStatus(
	ReadbackHandle hReadback) const
{
	const Readback_t* pReadback = m_Readbacks.GetHandle(hReadback);
	if (!pReadback || !pReadback->m_Fence)
	{
		return ReadbackStatus_t::Failed;
	}

	const GLenum status = glClientWaitSync(pReadback->m_Fence, 0, 0);
	if (status == GL_WAIT_FAILED)
	{
		return ReadbackStatus_t::Failed;
	}

	return status == GL_TIMEOUT_EXPIRED
		? ReadbackStatus_t::Pending
		: ReadbackStatus_t::Ready;
}

bool CGLRenderer::GetReadbackData(
	ReadbackHandle hReadback,
	void* pData,
	uint64 byteCount)
{
	const Readback_t* pReadback = m_Readbacks.GetHandle(hReadback);
	if (!pReadback || !pData || pReadback->m_BufferIndex < 0 ||
		byteCount < pReadback->m_ByteCount ||
		GetReadbackStatus(hReadback) != ReadbackStatus_t::Ready)
	{
		return false;
	}

	const ReadbackBuffer_t& buffer = m_ReadbackBuffers[pReadback->m_BufferIndex];
	if (!buffer.m_hBuffer)
	{
		return false;
	}

	GLint readBuffer;
	glGetIntegerv(GL_COPY_READ_BUFFER, &readBuffer);
	glBindBuffer(GL_COPY_READ_BUFFER, buffer.m_hBuffer);
	const void* pMapped = glMapBufferRange(
		GL_COPY_READ_BUFFER,
		0,
		GLsizeiptr(pReadback->m_ByteCount),
		GL_MAP_READ_BIT);
	bool isRead = false;
	if (pMapped)
	{
		memcpy(pData, pMapped, static_cast<size_t>(pReadback->m_ByteCount));
		isRead = glUnmapBuffer(GL_COPY_READ_BUFFER) == GL_TRUE;
	}
	glBindBuffer(GL_COPY_READ_BUFFER, GLuint(readBuffer));

	return isRead;
}

void CGLRenderer::DestroyReadback(
	ReadbackHandle hReadback)
{
	Readback_t* pReadback = m_Readbacks.GetHandle(hReadback);
	if (!pReadback)
	{
		return;
	}

	if (pReadback->m_Fence)
	{
		glDeleteSync(pReadback->m_Fence);
		pReadback->m_Fence = nullptr;
	}
	if (pReadback->m_BufferIndex >= 0)
	{
		ReadbackBuffer_t& buffer = m_ReadbackBuffers[pReadback->m_BufferIndex];
		if (buffer.m_hBuffer &&
			buffer.m_BufferCapacity > s_ReadbackRetainBytes)
		{
			glDeleteBuffers(1, &buffer.m_hBuffer);
			buffer.m_hBuffer = 0;
			buffer.m_BufferCapacity = 0;
		}
		buffer.m_IsInUse = false;
	}

	m_Readbacks.RemoveHandle(hReadback);
}

TextureHandle CGLRenderer::GetIntermediateCopyColorTexture() const
{
	return GetRenderTargetColorTexture(m_hIntermediateCopyTarget);
}

TextureHandle CGLRenderer::GetIntermediateCopyDepthTexture() const
{
	return GetRenderTargetDepthTexture(m_hIntermediateCopyTarget);
}

void CGLRenderer::SetMSAASampleCount(uint32 sampleCount)
{
	uint32 maxSampleCount = m_MaxMSAASampleCount;
	if (sampleCount < maxSampleCount)
	{
		maxSampleCount = sampleCount;
	}

	uint32 clampedCount = 1;
	while (clampedCount * 2 <= maxSampleCount)
	{
		clampedCount *= 2;
	}

	m_MSAASampleCount = clampedCount;
}

uint32 CGLRenderer::GetMSAASampleCount() const
{
	return m_MSAASampleCount;
}

uint32 CGLRenderer::GetMaxMSAASampleCount() const
{
	return m_MaxMSAASampleCount;
}

void CGLRenderer::SetAlphaToCoverageEnabled(bool isEnabled)
{
	if (isEnabled == m_IsAlphaToCoverageEnabled)
	{
		return;
	}

	m_IsAlphaToCoverageEnabled = isEnabled;
	if (isEnabled)
	{
		glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	}
	else
	{
		glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
	}
}


RendererMemoryStats_t CGLRenderer::GetMemoryStats() const
{
#ifdef GCMGL_STATS
	RendererMemoryStats_t memoryStats;
	memoryStats.m_BufferBytes = m_BufferBytes;
	memoryStats.m_TextureBytes = m_TextureBytes;
	memoryStats.m_RenderTargetBytes = m_RenderTargetBytes;

	return memoryStats;
#else // GCMGL_STATS
	return RendererMemoryStats_t();
#endif // !GCMGL_STATS
}

BufferHandle CGLRenderer::CreateVertexBuffer(
	const void* pData,
	uint64 size,
	BufferUsage_t::Enum usage)
{
	void* pPtr = CUtlMemory::AlignedAlloc(size, 16);
	if (!pPtr)
	{
		Error("[CGLRenderer] Failed to allocate vertex buffer memory\n");

		return 0;
	}

	if (pData)
	{
		memcpy(pPtr, pData, static_cast<size_t>(size));
	}
	else
	{
		memset(pPtr, 0, static_cast<size_t>(size));
	}

	uint32 id;
	glGenBuffers(1, &id);
	glBindBuffer(GL_ARRAY_BUFFER, id);
	glBufferData(
		GL_ARRAY_BUFFER,
		static_cast<GLsizeiptr>(size),
		pPtr,
		usage == BufferUsage_t::Static ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW);

	const BufferResource_t bufferResource = {
		size,
		pPtr,
		id,
		GL_ARRAY_BUFFER,
		true,
		false
	};
	const BufferHandle hBuffer = m_BufferResources.AddHandle(bufferResource);
	if (hBuffer == 0)
	{
		Error("[CGLRenderer] Buffer resource table is full\n");

		glDeleteBuffers(1, &id);
		CUtlMemory::AlignedFree(pPtr);

		return 0;
	}

	GCMGL_STATS_ADD(m_BufferBytes, size);

	return hBuffer;
}

BufferHandle CGLRenderer::CreateIndexBuffer(
	const void* pData,
	uint64 size,
	IndexFormat_t::Enum format,
	BufferUsage_t::Enum usage)
{
	void* pPtr = CUtlMemory::AlignedAlloc(size, 16);
	if (!pPtr)
	{
		Error("[CGLRenderer] Failed to allocate index buffer memory\n");

		return 0;
	}

	if (pData)
	{
		memcpy(pPtr, pData, static_cast<size_t>(size));
	}
	else
	{
		memset(pPtr, 0, static_cast<size_t>(size));
	}

	uint32 id;
	glGenBuffers(1, &id);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, id);
	glBufferData(
		GL_ELEMENT_ARRAY_BUFFER,
		static_cast<GLsizeiptr>(size),
		pPtr,
		usage == BufferUsage_t::Static ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW);

	const BufferResource_t bufferResource = {
		size,
		pPtr,
		id,
		GL_ELEMENT_ARRAY_BUFFER,
		true,
		false,
		format
	};
	const BufferHandle hBuffer = m_BufferResources.AddHandle(bufferResource);
	if (hBuffer == 0)
	{
		Error("[CGLRenderer] Buffer resource table is full\n");

		glDeleteBuffers(1, &id);
		CUtlMemory::AlignedFree(pPtr);

		return 0;
	}

	GCMGL_STATS_ADD(m_BufferBytes, size);

	return hBuffer;
}

BufferHandle CGLRenderer::CreateConstantBuffer(
	uint64 size,
	BufferUsage_t::Enum usage)
{
	void* pPtr = CUtlMemory::Alloc(size);
	if (!pPtr)
	{
		Error("[CGLRenderer] Failed to allocate constant buffer memory\n");

		return 0;
	}

	memset(pPtr, 0, static_cast<size_t>(size));

	uint32 id;
	glGenBuffers(1, &id);
	glBindBuffer(GL_UNIFORM_BUFFER, id);
	glBufferData(
		GL_UNIFORM_BUFFER,
		static_cast<GLsizeiptr>(size),
		GCMGL_NULL,
		usage == BufferUsage_t::Static ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW);

	const BufferResource_t bufferResource = {
		size,
		pPtr,
		id,
		GL_UNIFORM_BUFFER,
		false,
		true
	};
	const BufferHandle hBuffer = m_BufferResources.AddHandle(bufferResource);
	if (hBuffer == 0)
	{
		Error("[CGLRenderer] Buffer resource table is full\n");

		glDeleteBuffers(1, &id);
		CUtlMemory::Free(pPtr);

		return 0;
	}

	GCMGL_STATS_ADD(m_BufferBytes, size);

	return hBuffer;
}

void CGLRenderer::UpdateBuffer(
	BufferHandle hBuffer,
	const void* pData,
	uint64 size,
	uint64 offset)
{
	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid buffer handle: %d\n", hBuffer);

		return;
	}

	BufferResource_t& bufferResource = m_BufferResources.Element(bufferIndex);
	if (offset + size > bufferResource.m_Size)
	{
		Error(
			"[CGLRenderer] UpdateBuffer range %llu+%llu exceeds buffer size %llu\n",
			static_cast<unsigned long long>(offset),
			static_cast<unsigned long long>(size),
			static_cast<unsigned long long>(bufferResource.m_Size));

		return;
	}

	void* pDst = reinterpret_cast<uint8*>(bufferResource.m_pPtr) + offset;
	if (bufferResource.m_Target == GL_UNIFORM_BUFFER && size != 0 &&
		memcmp(pDst, pData, static_cast<size_t>(size)) == 0)
	{
		return;
	}
	memcpy(pDst, pData, static_cast<size_t>(size));

	if (bufferResource.m_hID && bufferResource.m_Target != GL_UNIFORM_BUFFER)
	{
		glBindBuffer(bufferResource.m_Target, bufferResource.m_hID);
		glBufferSubData(
			bufferResource.m_Target,
			static_cast<GLintptr>(offset),
			static_cast<GLsizeiptr>(size),
			pData);
	}
	else if (bufferResource.m_Target == GL_UNIFORM_BUFFER)
	{
		bufferResource.m_IsDirty = true;
	}
}

void CGLRenderer::DestroyBuffer(BufferHandle hBuffer)
{
	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid buffer handle: %d\n", hBuffer);

		return;
	}

	BufferResource_t& bufferResource = m_BufferResources.Element(bufferIndex);
#ifdef GCMGL_STATS
	if (m_BufferBytes >= bufferResource.m_Size)
	{
		GCMGL_STATS_SUB(m_BufferBytes, bufferResource.m_Size);
	}
#endif // GCMGL_STATS

	if (bufferResource.m_hID)
	{
		glDeleteBuffers(1, &bufferResource.m_hID);
	}

	if (bufferResource.m_pPtr)
	{
		if (bufferResource.m_IsAligned)
		{
			CUtlMemory::AlignedFree(bufferResource.m_pPtr);
		}
		else
		{
			CUtlMemory::Free(bufferResource.m_pPtr);
		}
	}

	m_BufferResources.RemoveHandle(hBuffer);
}

bool CGLRenderer::CopyBuffer(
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
		Warning("[CGLRenderer] Invalid copy buffers: %d, %d\n", hSource, hDestination);

		return false;
	}

	const BufferResource_t& source = m_BufferResources.Element(sourceIndex);
	BufferResource_t& destination = m_BufferResources.Element(destinationIndex);
	if (!source.m_hID || !destination.m_hID || !source.m_pPtr ||
		!destination.m_pPtr || size == 0 ||
		sourceOffset > source.m_Size || size > source.m_Size - sourceOffset ||
		destinationOffset > destination.m_Size ||
		size > destination.m_Size - destinationOffset)
	{
		Warning("[CGLRenderer] Invalid copy range\n");

		return false;
	}

	memcpy(
		reinterpret_cast<uint8*>(destination.m_pPtr) + destinationOffset,
		reinterpret_cast<const uint8*>(source.m_pPtr) + sourceOffset,
		static_cast<size_t>(size));

	GLint prevReadBuffer;
	GLint prevWriteBuffer;
	glGetIntegerv(GL_COPY_READ_BUFFER, &prevReadBuffer);
	glGetIntegerv(GL_COPY_WRITE_BUFFER, &prevWriteBuffer);
	glBindBuffer(GL_COPY_READ_BUFFER, source.m_hID);
	glBindBuffer(GL_COPY_WRITE_BUFFER, destination.m_hID);
	glCopyBufferSubData(
		GL_COPY_READ_BUFFER,
		GL_COPY_WRITE_BUFFER,
		static_cast<GLintptr>(sourceOffset),
		static_cast<GLintptr>(destinationOffset),
		static_cast<GLsizeiptr>(size));
	glBindBuffer(GL_COPY_READ_BUFFER, GLuint(prevReadBuffer));
	glBindBuffer(GL_COPY_WRITE_BUFFER, GLuint(prevWriteBuffer));

	return true;
}

void* CGLRenderer::MapBuffer(BufferHandle hBuffer)
{
	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid buffer handle: %d\n", hBuffer);

		return GCMGL_NULL;
	}

	return m_BufferResources.Element(bufferIndex).m_pPtr;
}

void CGLRenderer::UnmapBuffer(BufferHandle hBuffer)
{
	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid buffer handle: %d\n", hBuffer);

		return;
	}

	BufferResource_t& bufferResource = m_BufferResources.Element(bufferIndex);
	if (bufferResource.m_pPtr && bufferResource.m_hID)
	{
		glBindBuffer(bufferResource.m_Target, bufferResource.m_hID);
		glBufferData(
			bufferResource.m_Target,
			static_cast<GLsizeiptr>(bufferResource.m_Size),
			bufferResource.m_pPtr,
			GL_STATIC_DRAW);
	}
}

ShaderProgramHandle CGLRenderer::CreateShaderProgram(
	const CFixedString& shaderName)
{
	CFixedString vertexProgramPath =
		CFixedString("shaders/glsl/") + shaderName + CFixedString(".vert");
	CFixedString vertexProgramSource = CUtils::ReadFile(
		vertexProgramPath.AsCharPtr());
	if (vertexProgramSource.IsEmpty())
	{
		Error(
			"[CGLRenderer] Failed to read vertex shader source: %s\n",
			vertexProgramPath.AsCharPtr());

		return 0;
	}

	CFixedString fragmentProgramPath =
		CFixedString("shaders/glsl/") + shaderName + CFixedString(".frag");
	CFixedString fragmentProgramSource = CUtils::ReadFile(
		fragmentProgramPath.AsCharPtr());
	if (fragmentProgramSource.IsEmpty())
	{
		Error(
			"[CGLRenderer] Failed to read fragment shader source: %s\n",
			fragmentProgramPath.AsCharPtr());

		return 0;
	}

	uint32 vertexShader = CompileShaderFromSource(
		GL_VERTEX_SHADER,
		vertexProgramSource);
	if (!vertexShader)
	{
		return 0;
	}

	uint32 fragmentShader = CompileShaderFromSource(
		GL_FRAGMENT_SHADER,
		fragmentProgramSource);
	if (!fragmentShader)
	{
		glDeleteShader(vertexShader);

		return 0;
	}

	GLuint glProgram = glCreateProgram();
	glAttachShader(glProgram, vertexShader);
	glAttachShader(glProgram, fragmentShader);
	glLinkProgram(glProgram);

	GLint linkStatus;
	glGetProgramiv(glProgram, GL_LINK_STATUS, &linkStatus);
	if (!linkStatus)
	{
		char buf[1024];
		glGetProgramInfoLog(glProgram, sizeof(buf), GCMGL_NULL, buf);
		Error("[CGLRenderer] Failed to link shader program: %s\n", buf);
		glDeleteProgram(glProgram);
		glDeleteShader(vertexShader);
		glDeleteShader(fragmentShader);

		return 0;
	}

	glDetachShader(glProgram, vertexShader);
	glDeleteShader(vertexShader);
	glDetachShader(glProgram, fragmentShader);
	glDeleteShader(fragmentShader);

	ProgramResource_t programResource;
	programResource.m_hID = glProgram;

	GLint numBlocks = 0;
	glGetProgramiv(glProgram, GL_ACTIVE_UNIFORM_BLOCKS, &numBlocks);
	for (int32 i = 0; i < numBlocks; i++)
	{
		GLint binding = 0;
		glGetActiveUniformBlockiv(
			glProgram,
			i,
			GL_UNIFORM_BLOCK_BINDING,
			&binding);

		GLchar blockName[256];
		glGetActiveUniformBlockName(
			glProgram,
			i,
			sizeof(blockName),
			GCMGL_NULL,
			blockName);
		programResource.m_UniformBindingMap.Insert(
			CFixedString(blockName),
			static_cast<int32>(binding));

		GLint numUniformsInBlock = 0;
		glGetActiveUniformBlockiv(
			glProgram,
			i,
			GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS,
			&numUniformsInBlock);

		CUtlVector<GLint> uniformIndices;
		uniformIndices.SetCount(numUniformsInBlock);
		glGetActiveUniformBlockiv(
			glProgram,
			i,
			GL_UNIFORM_BLOCK_ACTIVE_UNIFORM_INDICES,
			uniformIndices.Base());

		for (int32 j = 0; j < numUniformsInBlock; j++)
		{
			GLchar name[256];
			GLint size;
			GLenum type;
			glGetActiveUniform(
				glProgram,
				static_cast<GLuint>(uniformIndices[j]),
				sizeof(name),
				GCMGL_NULL,
				&size,
				&type,
				name);

			char* pDot = strrchr(name, '.');
			char* pBaseName = pDot ? pDot + 1 : name;

			programResource.m_UniformBindingMap.Insert(
				CFixedString(pBaseName),
				static_cast<int32>(binding));

			// Slang _0 suffix
			size_t len = strlen(pBaseName);
			if (len > 2 && pBaseName[len - 2] == '_' && pBaseName[len - 1] == '0')
			{
				pBaseName[len - 2] = '\0';
				programResource.m_UniformBindingMap.Insert(
					CFixedString(pBaseName),
					static_cast<int32>(binding));
			}
		}
	}

	const ShaderProgramHandle hProgram = m_ProgramResources.AddHandle(
		programResource);
	if (hProgram == 0)
	{
		glDeleteProgram(glProgram);
	}

	return hProgram;
}

bool CGLRenderer::HasShaderProgram(const CFixedString& shaderName) const
{
	const CFixedString path = CFixedString("shaders/glsl/") + shaderName;

	return CUtils::FileExists(path + CFixedString(".vert")) &&
		CUtils::FileExists(path + CFixedString(".frag"));
}

void CGLRenderer::DestroyShaderProgram(ShaderProgramHandle hProgram)
{
	ProgramResource_t* pProgram = m_ProgramResources.GetHandle(hProgram);
	if (!pProgram)
	{
		Warning("[CGLRenderer] Invalid shader program handle: %u\n", hProgram);

		return;
	}

	glDeleteProgram(pProgram->m_hID);

	InvalidateProgramUniformLayouts(hProgram);
	m_ProgramResources.RemoveHandle(hProgram);
}

TextureHandle CGLRenderer::CreateTexture2D(
	uint32 width,
	uint32 height,
	TextureFormat_t::Enum format,
	const void* pData,
	bool generateMips)
{
	if (CTextureLayout::IsPayloadFormat(format))
	{
		Warning("[CGLRenderer] Use CreateTexture for payload formats\n");

		return 0;
	}

	const bool hasMips =
		generateMips && pData && CTextureLayout::CanGenerateMips(format);
	if (generateMips && !hasMips)
	{
		Warning("[CGLRenderer] Mipmaps need RGB8, RGBA8 or SRGBA8 data\n");
	}

	GLuint id;
	glGenTextures(1, &id);
	glBindTexture(GL_TEXTURE_2D, id);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

	GLenum internalFormat;
	GLenum glFormat;
	GLenum glType;

	switch (format)
	{
		case TextureFormat_t::R8:
			internalFormat = GL_R8;
			glFormat = GL_RED;
			glType = GL_UNSIGNED_BYTE;

			break;
		case TextureFormat_t::RGB8:
			internalFormat = GL_RGB8;
			glFormat = GL_RGB;
			glType = GL_UNSIGNED_BYTE;

			break;
		case TextureFormat_t::RGBA8:
			internalFormat = GL_RGBA8;
			glFormat = GL_RGBA;
			glType = GL_UNSIGNED_BYTE;

			break;
		case TextureFormat_t::SRGBA8:
			internalFormat = GL_SRGB8_ALPHA8;
			glFormat = GL_RGBA;
			glType = GL_UNSIGNED_BYTE;

			break;
		case TextureFormat_t::Depth16:
			internalFormat = GL_DEPTH_COMPONENT16;
			glFormat = GL_DEPTH_COMPONENT;
			glType = GL_UNSIGNED_SHORT;

			break;
		case TextureFormat_t::Depth24:
			internalFormat = GL_DEPTH_COMPONENT24;
			glFormat = GL_DEPTH_COMPONENT;
			glType = GL_UNSIGNED_INT;

			break;
		case TextureFormat_t::Depth32F:
			internalFormat = GL_DEPTH_COMPONENT32F;
			glFormat = GL_DEPTH_COMPONENT;
			glType = GL_FLOAT;

			break;
		case TextureFormat_t::Depth24Stencil8:
			internalFormat = GL_DEPTH24_STENCIL8;
			glFormat = GL_DEPTH_STENCIL;
			glType = GL_UNSIGNED_INT_24_8;

			break;
		default:
			internalFormat = GL_RGBA8;
			glFormat = GL_RGBA;
			glType = GL_UNSIGNED_BYTE;

			break;
	}

	glTexImage2D(
		GL_TEXTURE_2D,
		0,
		internalFormat,
		static_cast<GLsizei>(width),
		static_cast<GLsizei>(height),
		0,
		glFormat,
		glType,
		pData);

	if (hasMips)
	{
		glGenerateMipmap(GL_TEXTURE_2D);
		glTexParameteri(
			GL_TEXTURE_2D,
			GL_TEXTURE_MIN_FILTER,
			GL_LINEAR_MIPMAP_LINEAR);
	}

	const uint32 textureMipCount = hasMips
		? GetFullMipCount(width, height)
		: 1;
	const uint64 textureSize = GetUploadedTextureByteSize(
		format, width, height, textureMipCount, 1);

	const TextureResource_t textureResource = {
		textureSize,
		id,
		GL_TEXTURE_2D,
		width,
		height,
		textureMipCount,
		format,
		false,
		false
	};
	const TextureHandle hTexture = m_TextureResources.AddHandle(textureResource);
	if (hTexture == 0)
	{
		Error("[CGLRenderer] Texture resource table is full\n");

		glDeleteTextures(1, &id);

		return 0;
	}

	GCMGL_STATS_ADD(m_TextureBytes, textureSize);

	return hTexture;
}

TextureHandle CGLRenderer::CreateTextureCube(
	uint32 size,
	TextureFormat_t::Enum format,
	const void** ppFaces,
	uint32 mipCount)
{
	if (CTextureLayout::IsPayloadFormat(format))
	{
		Warning("[CGLRenderer] Use CreateTexture for payload formats\n");

		return 0;
	}

	GLuint id;
	glGenTextures(1, &id);
	glBindTexture(GL_TEXTURE_CUBE_MAP, id);
	bool isDepth = (format == TextureFormat_t::Depth16 ||
		format == TextureFormat_t::Depth24 ||
		format == TextureFormat_t::Depth32F ||
		format == TextureFormat_t::Depth24Stencil8);
	const bool generateMips = mipCount == 1 && ppFaces && !isDepth;
	glTexParameteri(
		GL_TEXTURE_CUBE_MAP,
		GL_TEXTURE_MIN_FILTER,
		!isDepth && (mipCount > 1 || generateMips)
			? GL_LINEAR_MIPMAP_LINEAR
			: GL_LINEAR);
	glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

	GLenum internalFormat;
	GLenum glFormat;
	GLenum glType;

	switch (format)
	{
		case TextureFormat_t::R8:
			internalFormat = GL_R8;
			glFormat = GL_RED;
			glType = GL_UNSIGNED_BYTE;

			break;
		case TextureFormat_t::RGB8:
			internalFormat = GL_RGB8;
			glFormat = GL_RGB;
			glType = GL_UNSIGNED_BYTE;

			break;
		case TextureFormat_t::RGBA8:
			internalFormat = GL_RGBA8;
			glFormat = GL_RGBA;
			glType = GL_UNSIGNED_BYTE;

			break;
		case TextureFormat_t::SRGBA8:
			internalFormat = GL_SRGB8_ALPHA8;
			glFormat = GL_RGBA;
			glType = GL_UNSIGNED_BYTE;

			break;
		case TextureFormat_t::Depth16:
			internalFormat = GL_DEPTH_COMPONENT16;
			glFormat = GL_DEPTH_COMPONENT;
			glType = GL_UNSIGNED_SHORT;

			break;
		case TextureFormat_t::Depth24:
			internalFormat = GL_DEPTH_COMPONENT24;
			glFormat = GL_DEPTH_COMPONENT;
			glType = GL_UNSIGNED_INT;

			break;
		case TextureFormat_t::Depth32F:
			internalFormat = GL_DEPTH_COMPONENT32F;
			glFormat = GL_DEPTH_COMPONENT;
			glType = GL_FLOAT;

			break;
		case TextureFormat_t::Depth24Stencil8:
			internalFormat = GL_DEPTH24_STENCIL8;
			glFormat = GL_DEPTH_STENCIL;
			glType = GL_UNSIGNED_INT_24_8;

			break;
		default:
			internalFormat = GL_RGBA8;
			glFormat = GL_RGBA;
			glType = GL_UNSIGNED_BYTE;

			break;
	}

	for (uint32 level = 0; level < mipCount; level++)
	{
		const uint32 levelSize = GetMipLevelSize(size, level);
		for (uint32 face = 0; face < 6; face++)
		{
			glTexImage2D(
				GL_TEXTURE_CUBE_MAP_POSITIVE_X + face,
				static_cast<GLint>(level),
				internalFormat,
				static_cast<GLsizei>(levelSize),
				static_cast<GLsizei>(levelSize),
				0,
				glFormat,
				glType,
				ppFaces ? ppFaces[level * 6 + face] : GCMGL_NULL);
		}
	}

	if (mipCount > 1)
	{
		glTexParameteri(
			GL_TEXTURE_CUBE_MAP,
			GL_TEXTURE_MAX_LEVEL,
			static_cast<GLint>(mipCount - 1));
	}
	else if (generateMips)
	{
		glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
	}

	const uint32 textureMipCount = generateMips
		? GetFullMipCount(size, size)
		: mipCount;
	const uint64 textureSize = GetUploadedTextureByteSize(
		format, size, size, textureMipCount, 6);

	const TextureResource_t textureResource = {
		textureSize,
		id,
		GL_TEXTURE_CUBE_MAP,
		size,
		size,
		textureMipCount,
		format,
		!isDepth,
		false
	};
	const TextureHandle hTexture = m_TextureResources.AddHandle(textureResource);
	if (hTexture == 0)
	{
		Error("[CGLRenderer] Texture resource table is full\n");

		glDeleteTextures(1, &id);

		return 0;
	}

	GCMGL_STATS_ADD(m_TextureBytes, textureSize);

	return hTexture;
}

TextureHandle CGLRenderer::CreateTexture(
	const TextureDesc_t& desc,
	const void* pData,
	uint32 dataSize)
{
	if (!ValidateTextureDesc(desc, pData, dataSize, "[CGLRenderer]"))
	{
		return 0;
	}

	const bool isCompressed =
		CTextureLayout::IsCompressedFormat(desc.m_Format);
	if (isCompressed &&
		(!m_HasS3TC ||
		(CTextureLayout::IsSRGBFormat(desc.m_Format) && !m_HasS3TCSRGB)))
	{
		Warning("[CGLRenderer] S3TC texture compression is not supported\n");

		return 0;
	}

	const bool isCube = desc.m_Kind == TextureKind_t::Cube;
	const GLenum target = isCube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
	const GLenum internalFormat = GetPayloadInternalFormat(desc.m_Format);
	if (internalFormat == 0)
	{
		Warning("[CGLRenderer] No internal format for texture format %d\n",
			static_cast<int32>(desc.m_Format));

		return 0;
	}

	const uint32 faceCount = isCube ? 6 : 1;
	const uint32 faceStride = CTextureLayout::GetTextureFaceStride(desc);
	const uint8* pBytes = static_cast<const uint8*>(pData);

	while (glGetError() != GL_NO_ERROR)
	{
	}

	GLuint id;
	glGenTextures(1, &id);
	glBindTexture(target, id);

	for (uint32 face = 0; face < faceCount; face++)
	{
		const uint8* pFace = pBytes + face * faceStride;
		const GLenum faceTarget = isCube
			? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face
			: GL_TEXTURE_2D;
		uint32 levelOffset = 0;
		for (uint32 level = 0; level < desc.m_MipCount; level++)
		{
			const GLsizei levelWidth = static_cast<GLsizei>(
				GetMipLevelSize(desc.m_Width, level));
			const GLsizei levelHeight = static_cast<GLsizei>(
				GetMipLevelSize(desc.m_Height, level));
			const uint32 levelSize = CTextureLayout::GetTextureLevelByteSize(
				desc.m_Format,
				desc.m_Width,
				desc.m_Height,
				level);

			if (isCompressed)
			{
				glCompressedTexImage2D(
					faceTarget,
					static_cast<GLint>(level),
					internalFormat,
					levelWidth,
					levelHeight,
					0,
					static_cast<GLsizei>(levelSize),
					pFace + levelOffset);
			}
			else
			{
				glTexImage2D(
					faceTarget,
					static_cast<GLint>(level),
					static_cast<GLint>(internalFormat),
					levelWidth,
					levelHeight,
					0,
					GL_BGRA,
					GL_UNSIGNED_INT_8_8_8_8,
					pFace + levelOffset);
			}

			levelOffset += levelSize;
		}
	}

	glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri(
		target,
		GL_TEXTURE_MAX_LEVEL,
		static_cast<GLint>(desc.m_MipCount - 1));
	glTexParameteri(
		target,
		GL_TEXTURE_MIN_FILTER,
		desc.m_MipCount > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
	glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

	const GLenum error = glGetError();
	if (error != GL_NO_ERROR)
	{
		Warning("[CGLRenderer] Failed to create texture, GL error %d\n", error);
		glDeleteTextures(1, &id);

		return 0;
	}

	const uint64 textureSize =
		uint64(CTextureLayout::GetTextureFaceByteSize(desc)) * faceCount;

	const TextureResource_t textureResource = {
		textureSize,
		id,
		target,
		desc.m_Width,
		desc.m_Height,
		desc.m_MipCount,
		desc.m_Format,
		isCube,
		false
	};
	const TextureHandle hTexture = m_TextureResources.AddHandle(textureResource);
	if (hTexture == 0)
	{
		Error("[CGLRenderer] Texture resource table is full\n");

		glDeleteTextures(1, &id);

		return 0;
	}

	GCMGL_STATS_ADD(m_TextureBytes, textureSize);

	return hTexture;
}

void CGLRenderer::SetTexture(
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
		Warning("[CGLRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

	const TextureResource_t& textureResource = m_TextureResources.Element(
		textureIndex);

	glActiveTexture(GL_TEXTURE0 + slot);

	uint32 target = textureResource.m_Target
		? textureResource.m_Target
		: GL_TEXTURE_2D;
	glBindTexture(target, textureResource.m_hID);

	GLint glWrapMode = GL_REPEAT;
	if (wrapMode == TextureWrapMode_t::ClampToEdge)
	{
		glWrapMode = GL_CLAMP_TO_EDGE;
	}
	else if (wrapMode == TextureWrapMode_t::MirroredRepeat)
	{
		glWrapMode = GL_MIRRORED_REPEAT;
	}

	glTexParameteri(target, GL_TEXTURE_WRAP_S, glWrapMode);
	glTexParameteri(target, GL_TEXTURE_WRAP_T, glWrapMode);
	if (target == GL_TEXTURE_CUBE_MAP || target == GL_TEXTURE_3D)
	{
		glTexParameteri(target, GL_TEXTURE_WRAP_R, glWrapMode);
	}
}

void CGLRenderer::SetTextureCompareMode(
	TextureHandle hTexture,
	TextureCompareMode_t::Enum compareMode)
{
	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

	const TextureResource_t& textureResource = m_TextureResources.Element(
		textureIndex);

	uint32 target = textureResource.m_Target
		? textureResource.m_Target
		: GL_TEXTURE_2D;
	glBindTexture(target, textureResource.m_hID);

	if (compareMode == TextureCompareMode_t::RefToTexture)
	{
		glTexParameteri(
			target,
			GL_TEXTURE_COMPARE_MODE,
			GL_COMPARE_REF_TO_TEXTURE);
		glTexParameteri(target, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
	}
	else
	{
		glTexParameteri(target, GL_TEXTURE_COMPARE_MODE, GL_NONE);
	}
	glBindTexture(target, 0);
}

void CGLRenderer::SetTextureAnisoLevel(
	TextureHandle hTexture,
	uint32 anisoLevel)
{
	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

	if (m_MaxAnisoLevel <= 1.0f)
	{
		return;
	}

	const TextureResource_t& textureResource = m_TextureResources.Element(
		textureIndex);

	uint32 target = textureResource.m_Target
		? textureResource.m_Target
		: GL_TEXTURE_2D;
	glBindTexture(target, textureResource.m_hID);

	float32 level = anisoLevel > 1 ? float32(anisoLevel) : 1.0f;
	if (level > m_MaxAnisoLevel)
	{
		level = m_MaxAnisoLevel;
	}
	glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY, level);
	glBindTexture(target, 0);
}

void CGLRenderer::SetSampler(
	SamplerHandle hSampler,
	uint32 slot,
	ShaderStage_t stage)
{
	Msg("SetSampler not implemented\n");
}

void CGLRenderer::UpdateTexture(
	TextureHandle hTexture,
	const void* pData,
	uint32 mipLevel)
{
	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid texture handle: %d\n", hTexture);

		return;
	}

	const TextureResource_t& textureResource =
		m_TextureResources.Element(textureIndex);
	if (textureResource.m_IsCubemap ||
		textureResource.m_Target != GL_TEXTURE_2D)
	{
		Warning("[CGLRenderer] UpdateTexture only supports 2D textures\n");

		return;
	}

	if (!pData)
	{
		Warning("[CGLRenderer] UpdateTexture data is null\n");

		return;
	}

	if (mipLevel >= textureResource.m_MipCount)
	{
		Warning(
			"[CGLRenderer] UpdateTexture mip level %u out of range\n",
			mipLevel);

		return;
	}

	if (!CTextureLayout::IsPayloadFormat(textureResource.m_Format))
	{
		Warning("[CGLRenderer] UpdateTexture needs a payload format\n");

		return;
	}

	const bool isCompressed =
		CTextureLayout::IsCompressedFormat(textureResource.m_Format);
	if (isCompressed &&
		(!m_HasS3TC ||
		(CTextureLayout::IsSRGBFormat(textureResource.m_Format) &&
			!m_HasS3TCSRGB)))
	{
		Warning("[CGLRenderer] S3TC texture compression is not supported\n");

		return;
	}

	const GLenum internalFormat =
		GetPayloadInternalFormat(textureResource.m_Format);
	if (isCompressed && internalFormat == 0)
	{
		Warning(
			"[CGLRenderer] No internal format for texture format %d\n",
			static_cast<int32>(textureResource.m_Format));

		return;
	}

	const GLsizei levelWidth = static_cast<GLsizei>(
		GetMipLevelSize(textureResource.m_Width, mipLevel));
	const GLsizei levelHeight = static_cast<GLsizei>(
		GetMipLevelSize(textureResource.m_Height, mipLevel));
	glBindTexture(GL_TEXTURE_2D, textureResource.m_hID);
	if (isCompressed)
	{
		const uint32 levelSize = CTextureLayout::GetTextureLevelByteSize(
			textureResource.m_Format,
			textureResource.m_Width,
			textureResource.m_Height,
			mipLevel);
		glCompressedTexSubImage2D(
			GL_TEXTURE_2D,
			static_cast<GLint>(mipLevel),
			0,
			0,
			levelWidth,
			levelHeight,
			internalFormat,
			static_cast<GLsizei>(levelSize),
			pData);
	}
	else
	{
		glTexSubImage2D(
			GL_TEXTURE_2D,
			static_cast<GLint>(mipLevel),
			0,
			0,
			levelWidth,
			levelHeight,
			GL_BGRA,
			GL_UNSIGNED_INT_8_8_8_8,
			pData);
	}
}

void CGLRenderer::DestroyTexture(TextureHandle hTexture)
{
	int32 textureIndex = (m_TextureResources.IsHandleValid(hTexture) ? m_TextureResources.GetIndexFromHandle(hTexture) : m_TextureResources.InvalidIndex());
	if (textureIndex == m_TextureResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid texture handle: %d\n", hTexture);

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

	uint32 id = m_TextureResources.Element(textureIndex).m_hID;
	if (id)
	{
		glDeleteTextures(1, &id);
	}

	m_TextureResources.RemoveHandle(hTexture);
}

void CGLRenderer::SetConstantBuffer(
	BufferHandle hBuffer,
	UniformBlockLayoutHandle hLayout,
	uint32 slot,
	ShaderStage_t stage)
{
	if (hBuffer == 0) return;

	int32 bufferIndex = (m_BufferResources.IsHandleValid(hBuffer) ? m_BufferResources.GetIndexFromHandle(hBuffer) : m_BufferResources.InvalidIndex());
	if (bufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning("[CGLRenderer] Invalid buffer handle: %d\n", hBuffer);

		return;
	}

	const UniformBlockLayout_t* pLayout = m_UniformBlockLayouts.GetHandle(hLayout);
	if (!pLayout)
	{
		Warning("[CGLRenderer] Invalid uniform layout handle: %u\n", hLayout);

		return;
	}

	ProgramResource_t* pProgram = m_ProgramResources.GetHandle(
		m_PipelineState.m_hShaderProgram);
	if (!pProgram)
	{
		Warning("[CGLRenderer] Invalid shader program bound\n");

		return;
	}

	CUtlMap<uint32, BoundUniform_t>& boundUniforms =
		pProgram->m_UniformBuffers;
	if (boundUniforms.Find(hLayout) == boundUniforms.InvalidIndex())
	{
		UnbindOverlappingUniforms(boundUniforms, *pLayout);
	}

	BoundUniform_t& boundUniform = boundUniforms[hLayout];
	boundUniform.m_hBuffer = hBuffer;
	boundUniform.m_Slot = slot;
	boundUniform.m_Stage = stage;

	m_StateDirtyFlags = m_StateDirtyFlags | StateDirtyFlags_t::Uniforms;
}

void CGLRenderer::UnbindOverlappingUniforms(
	CUtlMap<uint32, BoundUniform_t>& boundUniforms,
	const UniformBlockLayout_t& layout)
{
	bool hasRemoved = true;
	while (hasRemoved)
	{
		hasRemoved = false;

		for (int32 i = boundUniforms.FirstInorder();
			boundUniforms.IsValidIndex(i);
			i = boundUniforms.NextInorder(i))
		{
			const uint32 hOtherLayout = boundUniforms.Key(i);
			const UniformBlockLayout_t* pOtherLayout =
				m_UniformBlockLayouts.GetHandle(hOtherLayout);
			if (!pOtherLayout)
			{
				continue;
			}

			if (pOtherLayout->m_Binding == layout.m_Binding)
			{
				boundUniforms.Remove(hOtherLayout);
				hasRemoved = true;

				break;
			}
		}
	}
}

int32 CGLRenderer::GetUniformBlockBinding(
	ShaderProgramHandle hProgram,
	const char* pBlockName)
{
	int32 programIndex = (m_ProgramResources.IsHandleValid(hProgram) ? m_ProgramResources.GetIndexFromHandle(hProgram) : m_ProgramResources.InvalidIndex());
	if (programIndex == m_ProgramResources.InvalidIndex())
	{
		return -1;
	}

	const ProgramResource_t& programResource = m_ProgramResources.Element(
		programIndex);
	int32 bindIndex = programResource.m_UniformBindingMap.Find(
		CFixedString(pBlockName));
	if (bindIndex != programResource.m_UniformBindingMap.InvalidIndex())
	{
		return programResource.m_UniformBindingMap.Element(bindIndex);
	}

	return -1;
}

void CGLRenderer::SetBlendState(const BlendState_t& state)
{
	m_PipelineState.m_BlendState = state;

	if (state.m_IsEnabled)
	{
		glEnable(GL_BLEND);
		if (state.m_IsAdditive)
		{
			glBlendFunc(GL_ONE, GL_ONE);
		}
		else if (state.m_IsPremultiplied)
		{
			glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		}
		else
		{
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		}
	}
	else
	{
		glDisable(GL_BLEND);
	}
}

void CGLRenderer::SetDepthStencilState(const DepthStencilState_t& state)
{
	m_PipelineState.m_DepthStencilState = state;

	if (state.m_IsDepthTest)
	{
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(GL_LEQUAL);
	}
	else
	{
		glDisable(GL_DEPTH_TEST);
	}

	glDepthMask(state.m_IsDepthWrite ? GL_TRUE : GL_FALSE);
}

void CGLRenderer::SetCullMode(CullMode_t::Enum mode)
{
	if (mode != CullMode_t::None)
	{
		glEnable(GL_CULL_FACE);
	}
	else
	{
		glDisable(GL_CULL_FACE);
	}

	if (mode == CullMode_t::Front)
	{
		glCullFace(GL_FRONT);
	}
	else if (mode == CullMode_t::Back)
	{
		glCullFace(GL_BACK);
	}
}

void CGLRenderer::ApplyVertexConstants(ShaderProgramHandle hProgram)
{
	if (hProgram == 0)
	{
		Warning("[CGLRenderer] Invalid shader program handle: %d\n", hProgram);

		return;
	}

	ProgramResource_t* pProgram = m_ProgramResources.GetHandle(hProgram);
	if (!pProgram)
	{
		Warning("[CGLRenderer] Invalid shader program handle: %u\n", hProgram);

		return;
	}

	CUtlMap<uint32, BoundUniform_t>& uniforms = pProgram->m_UniformBuffers;
	if (uniforms.Count() == 0)
	{
		return;
	}

	ProgramResource_t& programResource = *pProgram;
	if (programResource.m_UniformBlockIndices.Count() == 0)
	{
		GLint numBlocks = 0;
		glGetProgramiv(
			programResource.m_hID,
			GL_ACTIVE_UNIFORM_BLOCKS,
			&numBlocks);
		for (GLint blockIndex = 0; blockIndex < numBlocks; blockIndex++)
		{
			GLint binding = 0;
			glGetActiveUniformBlockiv(
				programResource.m_hID,
				blockIndex,
				GL_UNIFORM_BLOCK_BINDING,
				&binding);
			glUniformBlockBinding(programResource.m_hID, blockIndex, binding);
			programResource.m_UniformBlockIndices.Insert(
				uint32(blockIndex),
				binding);
		}
	}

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

		const UniformBlockLayout_t& uniformLayout = m_UniformBlockLayouts.Element(
			layoutIndex);

		BufferResource_t& bufferResource = m_BufferResources.Element(
			bufferIndex);
		if (bufferResource.m_IsDirty)
		{
			glBindBuffer(GL_UNIFORM_BUFFER, bufferResource.m_hID);
			glBufferSubData(
				GL_UNIFORM_BUFFER,
				0,
				static_cast<GLsizeiptr>(bufferResource.m_Size),
				bufferResource.m_pPtr);
			bufferResource.m_IsDirty = false;
		}

		glBindBufferBase(
			GL_UNIFORM_BUFFER,
			uniformLayout.m_Binding,
			bufferResource.m_hID);
	}
}

void CGLRenderer::ApplyFragmentConstants(ShaderProgramHandle hProgram)
{
	if (hProgram == 0)
	{
		Warning("[CGLRenderer] Invalid shader program handle: %d\n", hProgram);

		return;
	}

	ProgramResource_t* pProgram = m_ProgramResources.GetHandle(hProgram);
	if (!pProgram)
	{
		Warning("[CGLRenderer] Invalid shader program handle: %u\n", hProgram);

		return;
	}

	CUtlMap<uint32, BoundUniform_t>& uniforms = pProgram->m_UniformBuffers;
	if (uniforms.Count() == 0)
	{
		return;
	}

	ProgramResource_t& programResource = *pProgram;
	if (programResource.m_UniformBlockIndices.Count() == 0)
	{
		GLint numBlocks = 0;
		glGetProgramiv(programResource.m_hID, GL_ACTIVE_UNIFORM_BLOCKS, &numBlocks);
		for (GLint blockIndex = 0; blockIndex < numBlocks; blockIndex++)
		{
			GLint binding = 0;
			glGetActiveUniformBlockiv(
				programResource.m_hID,
				blockIndex,
				GL_UNIFORM_BLOCK_BINDING,
				&binding);
			glUniformBlockBinding(programResource.m_hID, blockIndex, binding);
			programResource.m_UniformBlockIndices.Insert(
				uint32(blockIndex),
				binding);
		}
	}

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

		const UniformBlockLayout_t& uniformLayout = m_UniformBlockLayouts.Element(
			layoutIndex);
		BufferResource_t& bufferResource = m_BufferResources.Element(
			bufferIndex);
		if (bufferResource.m_IsDirty)
		{
			glBindBuffer(GL_UNIFORM_BUFFER, bufferResource.m_hID);
			glBufferSubData(
				GL_UNIFORM_BUFFER,
				0,
				static_cast<GLsizeiptr>(bufferResource.m_Size),
				bufferResource.m_pPtr);
			bufferResource.m_IsDirty = false;
		}

		glBindBufferBase(
			GL_UNIFORM_BUFFER,
			uniformLayout.m_Binding,
			bufferResource.m_hID);
	}
}

void CGLRenderer::Draw(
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

	FlushPipelineState();

	glDrawArrays(
		GL_TRIANGLES,
		static_cast<GLint>(startVertex),
		static_cast<GLsizei>(vertexCount));

	GCMGL_STATS_ADD(m_Stats.m_DrawCalls, 1);
	GCMGL_STATS_ADD(m_Stats.m_Triangles, vertexCount / 3);
}

void CGLRenderer::DrawIndexed(
	uint32 indexCount,
	uint32 startIndex,
	int32 baseVertex,
	const CMatrix4* pViewProjection,
	const CVector3* pAABBCenter,
	const CVector3* pAABBExtent)
{
	if (m_PipelineState.m_hIndexBuffer == 0)
	{
		Warning("[CGLRenderer] Invalid index buffer bound\n");

		return;
	}

	if (m_PipelineState.m_hShaderProgram == 0)
	{
		Warning("[CGLRenderer] Invalid shader program bound\n");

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
			"[CGLRenderer] Invalid index buffer handle: %d\n",
			m_PipelineState.m_hIndexBuffer);

		return;
	}

	const BufferResource_t& indexResource =
		m_BufferResources.Element(indexBufferIndex);
	const uint64 indexOffset = m_PipelineState.m_IndexOffset +
		uint64(startIndex) * GetIndexSize(indexResource.m_IndexFormat);

	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexResource.m_hID);

	FlushPipelineState();

	glDrawElementsBaseVertex(
		GL_TRIANGLES,
		static_cast<GLsizei>(indexCount),
		indexResource.m_IndexFormat == IndexFormat_t::UInt16
			? GL_UNSIGNED_SHORT
			: GL_UNSIGNED_INT,
		reinterpret_cast<void*>(static_cast<uintptr_t>(indexOffset)),
		baseVertex);

	GCMGL_STATS_ADD(m_Stats.m_DrawCalls, 1);
	GCMGL_STATS_ADD(m_Stats.m_Triangles, indexCount / 3);
}


void CGLRenderer::DrawIndexedInstanced(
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

	const ShaderProgramHandle hProgram = m_PipelineState.m_hShaderProgram;
	if (!hProgram) return;

	if (m_PipelineState.m_hIndexBuffer == 0)
	{
		Warning("[CGLRenderer] Invalid index buffer bound\n");

		return;
	}

	int32 indexBufferIndex = (m_BufferResources.IsHandleValid(
		m_PipelineState.m_hIndexBuffer) ? m_BufferResources.GetIndexFromHandle(
		m_PipelineState.m_hIndexBuffer) : m_BufferResources.InvalidIndex());
	if (indexBufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning(
			"[CGLRenderer] Invalid index buffer handle: %d\n",
			m_PipelineState.m_hIndexBuffer);

		return;
	}

	int32 instanceBufferIndex = (m_BufferResources.IsHandleValid(hInstanceBuffer) ? m_BufferResources.GetIndexFromHandle(hInstanceBuffer) : m_BufferResources.InvalidIndex());
	if (instanceBufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning(
			"[CGLRenderer] Invalid instance buffer handle: %d\n",
			hInstanceBuffer);

		return;
	}

	FlushPipelineState();
	ApplyVertexConstants(hProgram);
	ApplyFragmentConstants(hProgram);

	const BufferResource_t& indexResource =
		m_BufferResources.Element(indexBufferIndex);
	const BufferResource_t& instanceResource =
		m_BufferResources.Element(instanceBufferIndex);
	const uint64 indexOffset = m_PipelineState.m_IndexOffset +
		uint64(startIndex) * GetIndexSize(indexResource.m_IndexFormat);

	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexResource.m_hID);
	glBindBuffer(GL_ARRAY_BUFFER, instanceResource.m_hID);

	const uint32 instanceSlots = BindInstanceAttributes(
		instanceLayout, firstInstance * instanceLayout.GetStride());

	glDrawElementsInstancedBaseVertex(
		GL_TRIANGLES,
		static_cast<GLsizei>(indexCount),
		indexResource.m_IndexFormat == IndexFormat_t::UInt16
			? GL_UNSIGNED_SHORT
			: GL_UNSIGNED_INT,
		reinterpret_cast<void*>(static_cast<uintptr_t>(indexOffset)),
		static_cast<GLsizei>(instanceCount),
		baseVertex);

	GCMGL_STATS_ADD(m_Stats.m_DrawCalls, 1);
	GCMGL_STATS_ADD(
		m_Stats.m_Triangles, uint64(indexCount / 3) * instanceCount);

	UnbindInstanceAttributes(instanceSlots);
}

void CGLRenderer::DrawIndexedInstances(
	const DrawIndexedInstancesCommand_t* pParams,
	uint32 drawCount,
	BufferHandle hInstanceBuffer,
	const CVertexLayout& instanceLayout)
{
	if (drawCount == 0) return;

	if (!m_IsIndirectDrawSupported)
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

		return;
	}

	const ShaderProgramHandle hProgram = m_PipelineState.m_hShaderProgram;
	if (!hProgram) return;

	if (m_PipelineState.m_hIndexBuffer == 0)
	{
		Warning("[CGLRenderer] Invalid index buffer bound\n");

		return;
	}

	int32 indexBufferIndex = (m_BufferResources.IsHandleValid(
		m_PipelineState.m_hIndexBuffer) ? m_BufferResources.GetIndexFromHandle(
		m_PipelineState.m_hIndexBuffer) : m_BufferResources.InvalidIndex());
	if (indexBufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning(
			"[CGLRenderer] Invalid index buffer handle: %d\n",
			m_PipelineState.m_hIndexBuffer);

		return;
	}

	int32 instanceBufferIndex = (m_BufferResources.IsHandleValid(hInstanceBuffer) ? m_BufferResources.GetIndexFromHandle(hInstanceBuffer) : m_BufferResources.InvalidIndex());
	if (instanceBufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning(
			"[CGLRenderer] Invalid instance buffer handle: %d\n",
			hInstanceBuffer);

		return;
	}

	const BufferResource_t& indexResource =
		m_BufferResources.Element(indexBufferIndex);
	const uint32 indexOffset = static_cast<uint32>(
		m_PipelineState.m_IndexOffset /
		GetIndexSize(indexResource.m_IndexFormat));

	m_IndirectCommands.RemoveAll();
	uint64 totalTriangles = 0;
	for (uint32 i = 0; i < drawCount; i++)
	{
		const DrawIndexedInstancesCommand_t& params = pParams[i];
		if (params.m_IndexCount == 0 || params.m_InstanceCount == 0 ||
			params.m_VertexCount == 0) continue;

		DrawIndexedInstancesCommand_t command = params;
		command.m_StartIndex += indexOffset;
		m_IndirectCommands.AddToTail(command);
		totalTriangles += uint64(params.m_IndexCount / 3) *
			params.m_InstanceCount;
	}

	if (m_IndirectCommands.Count() == 0) return;

	FlushPipelineState();
	ApplyVertexConstants(hProgram);
	ApplyFragmentConstants(hProgram);

	const BufferResource_t& instanceResource =
		m_BufferResources.Element(instanceBufferIndex);

	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexResource.m_hID);
	glBindBuffer(GL_ARRAY_BUFFER, instanceResource.m_hID);

	const uint32 instanceSlots = BindInstanceAttributes(
		instanceLayout, 0);

	if (m_hIndirectBuffer == 0)
	{
		glGenBuffers(1, &m_hIndirectBuffer);
	}

	const uint64 commandBytes = uint64(m_IndirectCommands.Count()) *
		sizeof(DrawIndexedInstancesCommand_t);
	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m_hIndirectBuffer);

	glBufferData(
		GL_DRAW_INDIRECT_BUFFER,
		static_cast<GLsizeiptr>(commandBytes),
		GCMGL_NULL,
		GL_STREAM_DRAW);
	glBufferSubData(
		GL_DRAW_INDIRECT_BUFFER,
		0,
		static_cast<GLsizeiptr>(commandBytes),
		m_IndirectCommands.Base());

	glMultiDrawElementsIndirect(
		GL_TRIANGLES,
		indexResource.m_IndexFormat == IndexFormat_t::UInt16
			? GL_UNSIGNED_SHORT
			: GL_UNSIGNED_INT,
		GCMGL_NULL,
		static_cast<GLsizei>(m_IndirectCommands.Count()),
		static_cast<GLsizei>(sizeof(DrawIndexedInstancesCommand_t)));

	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);

	GCMGL_STATS_ADD(m_Stats.m_DrawCalls, 1);
	GCMGL_STATS_ADD(m_Stats.m_Triangles, totalTriangles);

	UnbindInstanceAttributes(instanceSlots);
}

uint32 CGLRenderer::GetVertexSemanticAttributeIndex(
	VertexSemantic_t::Enum vertexSemantic)
{
	switch (vertexSemantic)
	{
		case VertexSemantic_t::Position: return 0;
		case VertexSemantic_t::Normal: return 1;
		case VertexSemantic_t::TexCoord0: return 2;
		case VertexSemantic_t::Color0: return 3;
		case VertexSemantic_t::TexCoord1: return 4;
		case VertexSemantic_t::TexCoord2: return 5;
		case VertexSemantic_t::TexCoord3: return 6;
		case VertexSemantic_t::TexCoord4: return 7;
		case VertexSemantic_t::TexCoord5: return 8;
		case VertexSemantic_t::TexCoord6: return 9;
		case VertexSemantic_t::TexCoord7: return 10;
		default: return 0xFFFFFFFFu;
	}
}

void CGLRenderer::BindVertexAttributes(
	const CVertexLayout* pLayout,
	uint32 vertexStride,
	uint32 offset)
{
	if (!pLayout)
	{
		Warning("[CGLRenderer] Invalid vertex layout\n");

		return;
	}

	if (m_PipelineState.m_hVertexBuffer == 0)
	{
		Warning("[CGLRenderer] Invalid vertex buffer bound\n");

		return;
	}

	int32 vertexBufferIndex = (m_BufferResources.IsHandleValid(
		m_PipelineState.m_hVertexBuffer) ? m_BufferResources.GetIndexFromHandle(
		m_PipelineState.m_hVertexBuffer) : m_BufferResources.InvalidIndex());
	if (vertexBufferIndex == m_BufferResources.InvalidIndex())
	{
		Warning(
			"[CGLRenderer] Invalid vertex buffer handle: %d\n",
			m_PipelineState.m_hVertexBuffer);

		return;
	}

	int32 programIndex = (m_ProgramResources.IsHandleValid(
		m_PipelineState.m_hShaderProgram) ? m_ProgramResources.GetIndexFromHandle(
		m_PipelineState.m_hShaderProgram) : m_ProgramResources.InvalidIndex());
	if (programIndex == m_ProgramResources.InvalidIndex())
	{
		Warning(
			"[CGLRenderer] Invalid shader program handle: %d\n",
			m_PipelineState.m_hShaderProgram);

		return;
	}

	glBindBuffer(
		GL_ARRAY_BUFFER,
		m_BufferResources.Element(vertexBufferIndex).m_hID);

	const CUtlVector<VertexAttribute_t>& attributes = pLayout->GetAttributes();
	ProgramResource_t& programResource = m_ProgramResources.Element(programIndex);

	uint32 usedSlots = 0;
	for (int32 attributeIndex = 0;
		attributeIndex < attributes.Count();
		attributeIndex++)
	{
		const VertexAttribute_t& attribute = attributes[attributeIndex];
		if (attribute.m_Name.IsEmpty()) continue;

		GLint loc = static_cast<GLint>(attribute.m_Location);
		if (attribute.m_VertexSemantic == VertexSemantic_t::Unspecified)
		{
			continue;
		}

		uint32 semanticLoc =
			GetVertexSemanticAttributeIndex(attribute.m_VertexSemantic);
		if (semanticLoc != 0xFFFFFFFFu)
		{
			loc = static_cast<GLint>(semanticLoc);
		}

		const uint32 slotBit = 1u << loc;
		if ((m_BoundAttributeSlots & slotBit) == 0)
		{
			glEnableVertexAttribArray(static_cast<GLuint>(loc));
		}

		usedSlots |= slotBit;

		GLint components;
		GLenum dataType;
		GLboolean normalized;

		switch (attribute.m_Format)
		{
			case VertexFormat_t::Float:
				components = 1;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
			case VertexFormat_t::Float2:
				components = 2;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
			case VertexFormat_t::Float3:
				components = 3;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
			case VertexFormat_t::Float4:
				components = 4;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
			case VertexFormat_t::UByte4_Norm:
				components = 4;
				dataType = GL_UNSIGNED_BYTE;
				normalized = GL_TRUE;

				break;
			case VertexFormat_t::Short4_Norm:
				components = 4;
				dataType = GL_SHORT;
				normalized = GL_TRUE;

				break;
			case VertexFormat_t::Half2:
				components = 2;
				dataType = GL_HALF_FLOAT;
				normalized = GL_FALSE;

				break;
			default:
				components = 3;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
		}

		uint32 attributeOffset = attribute.m_Offset + offset;
		glVertexAttribPointer(
			static_cast<GLuint>(loc),
			components,
			dataType,
			normalized,
			static_cast<GLsizei>(
				vertexStride ? vertexStride : pLayout->GetStride()),
			reinterpret_cast<const void*>(
				static_cast<uintptr_t>(attributeOffset)));
	}

	const uint32 staleSlots = m_BoundAttributeSlots & ~usedSlots;
	for (uint32 loc = 0; (staleSlots >> loc) != 0; loc++)
	{
		if ((staleSlots & (1u << loc)) != 0)
		{
			glDisableVertexAttribArray(loc);
		}
	}

	m_BoundAttributeSlots = usedSlots;
}

void CGLRenderer::FlushProgramState()
{
	int32 programIndex = (m_ProgramResources.IsHandleValid(
		m_PipelineState.m_hShaderProgram) ? m_ProgramResources.GetIndexFromHandle(
		m_PipelineState.m_hShaderProgram) : m_ProgramResources.InvalidIndex());
	if (programIndex == m_ProgramResources.InvalidIndex())
	{
		Warning(
			"[CGLRenderer] Invalid shader program handle: %d\n",
			m_PipelineState.m_hShaderProgram);

		glUseProgram(0);

		return;
	}

	glUseProgram(m_ProgramResources.Element(programIndex).m_hID);
}

uint32 CGLRenderer::BindInstanceAttributes(
	const CVertexLayout& instanceLayout,
	uint32 baseOffset)
{
	const uint32 instanceStride = instanceLayout.GetStride();
	const CUtlVector<VertexAttribute_t>& attributes =
		instanceLayout.GetAttributes();
	uint32 instanceSlots = 0;
	for (int32 i = 0; i < attributes.Count(); i++)
	{
		const VertexAttribute_t& attribute = attributes[i];
		if (attribute.m_Name.IsEmpty()) continue;

		uint32 semanticLoc =
			GetVertexSemanticAttributeIndex(attribute.m_VertexSemantic);
		int32 loc = semanticLoc != 0xFFFFFFFFu
			? static_cast<int32>(semanticLoc)
			: static_cast<int32>(attribute.m_Location);
		if (loc < 0) continue;

		GLint components;
		GLenum dataType;
		GLboolean normalized;
		switch (attribute.m_Format)
		{
			case VertexFormat_t::Float:
				components = 1;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
			case VertexFormat_t::Float2:
				components = 2;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
			case VertexFormat_t::Float3:
				components = 3;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
			case VertexFormat_t::UByte4_Norm:
				components = 4;
				dataType = GL_UNSIGNED_BYTE;
				normalized = GL_TRUE;

				break;
			case VertexFormat_t::Short4_Norm:
				components = 4;
				dataType = GL_SHORT;
				normalized = GL_TRUE;

				break;
			case VertexFormat_t::Half2:
				components = 2;
				dataType = GL_HALF_FLOAT;
				normalized = GL_FALSE;

				break;
			default:
				components = 4;
				dataType = GL_FLOAT;
				normalized = GL_FALSE;

				break;
		}

		glEnableVertexAttribArray(static_cast<GLuint>(loc));
		glVertexAttribPointer(
			static_cast<GLuint>(loc),
			components,
			dataType,
			normalized,
			static_cast<GLsizei>(instanceStride),
			reinterpret_cast<void*>(
				static_cast<uintptr_t>(attribute.m_Offset + baseOffset)));
		glVertexAttribDivisor(static_cast<GLuint>(loc), 1);
		instanceSlots |= 1u << loc;
	}

	return instanceSlots;
}

void CGLRenderer::UnbindInstanceAttributes(uint32 instanceSlots)
{
	for (uint32 loc = 0; (instanceSlots >> loc) != 0; loc++)
	{
		if ((instanceSlots & (1u << loc)) != 0)
		{
			glVertexAttribDivisor(loc, 0);
			glDisableVertexAttribArray(loc);
		}
	}

	if ((m_BoundAttributeSlots & instanceSlots) != 0)
	{
		m_BoundAttributeSlots &= ~instanceSlots;
		m_StateDirtyFlags = m_StateDirtyFlags | StateDirtyFlags_t::VertexBuffer;
	}
}

void CGLRenderer::DestroyMultisampleTarget()
{
#ifdef GCMGL_STATS
	if (m_RenderTargetBytes >= m_MultisampleBytes)
	{
		GCMGL_STATS_SUB(m_RenderTargetBytes, m_MultisampleBytes);
	}
	m_MultisampleBytes = 0;
#endif // GCMGL_STATS

	if (m_hMultisampleFramebuffer != 0)
	{
		glDeleteFramebuffers(1, &m_hMultisampleFramebuffer);
		m_hMultisampleFramebuffer = 0;
	}

	if (m_hMultisampleColorBuffer != 0)
	{
		glDeleteRenderbuffers(1, &m_hMultisampleColorBuffer);
		m_hMultisampleColorBuffer = 0;
	}

	if (m_hMultisampleDepthBuffer != 0)
	{
		glDeleteRenderbuffers(1, &m_hMultisampleDepthBuffer);
		m_hMultisampleDepthBuffer = 0;
	}
}

bool CGLRenderer::CreateMultisampleTarget(
	uint32 width,
	uint32 height,
	uint32 sampleCount)
{
	glGenRenderbuffers(1, &m_hMultisampleColorBuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, m_hMultisampleColorBuffer);
	glRenderbufferStorageMultisample(
		GL_RENDERBUFFER,
		GLsizei(sampleCount),
		GL_SRGB8_ALPHA8,
		GLsizei(width),
		GLsizei(height));

	glGenRenderbuffers(1, &m_hMultisampleDepthBuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, m_hMultisampleDepthBuffer);
	glRenderbufferStorageMultisample(
		GL_RENDERBUFFER,
		GLsizei(sampleCount),
		GL_DEPTH24_STENCIL8,
		GLsizei(width),
		GLsizei(height));
	glBindRenderbuffer(GL_RENDERBUFFER, 0);

	glGenFramebuffers(1, &m_hMultisampleFramebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, m_hMultisampleFramebuffer);
	glFramebufferRenderbuffer(
		GL_FRAMEBUFFER,
		GL_COLOR_ATTACHMENT0,
		GL_RENDERBUFFER,
		m_hMultisampleColorBuffer);
	glFramebufferRenderbuffer(
		GL_FRAMEBUFFER,
		GL_DEPTH_STENCIL_ATTACHMENT,
		GL_RENDERBUFFER,
		m_hMultisampleDepthBuffer);

	const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	if (status != GL_FRAMEBUFFER_COMPLETE)
	{
		Warning(
			"[CGLRenderer] Failed to create the %ux MSAA target: 0x%x\n",
			sampleCount,
			status);

		DestroyMultisampleTarget();

		return false;
	}

#ifdef GCMGL_STATS
	if (m_MultisampleBytes > 0 &&
		m_RenderTargetBytes >= m_MultisampleBytes)
	{
		GCMGL_STATS_SUB(m_RenderTargetBytes, m_MultisampleBytes);
	}
	m_MultisampleBytes = uint64(width) * height * sampleCount * 8;
	GCMGL_STATS_ADD(m_RenderTargetBytes, m_MultisampleBytes);
#endif // GCMGL_STATS

	return true;
}

IRenderer* CreateRenderer()
{
	void* pRendererMemory = CUtlMemory::Alloc(sizeof(CGLBatchRenderer));
	if (pRendererMemory)
	{
		return new(pRendererMemory) CGLBatchRenderer();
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