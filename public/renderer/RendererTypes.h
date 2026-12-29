//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef RENDERER_TYPES_H
#define RENDERER_TYPES_H

#pragma once

#include "platform.h"
#include "mathsfury/Matrix4.h"
#include "mathsfury/Vector3.h"
#include "mathsfury/Quaternion.h"
#include "mathsfury/Maths.h"
#include "utils/UtlVector.h"
#include "utils/FixedString.h"

typedef uint32 BufferHandle;
typedef uint32 ShaderProgramHandle;
typedef uint32 MaterialHandle;
typedef uint32 TextureHandle;
typedef uint32 SamplerHandle;
typedef uint32 RenderTargetHandle;
typedef uint32 UniformBlockLayoutHandle;
typedef uint32 ReadbackHandle;

struct RendererDesc_t
{
	void* m_pWindow = GCMGL_NULL;
	uint32 m_Width = 0;
	uint32 m_Height = 0;
	bool m_IsFullscreen = false;
	bool m_IsVSync = true;
	uint32 m_MaxFrameLatency = 0;
};

enum ClearFlags_t
{
	ClearNone = 0,
	ClearColor = 1 << 0,
	ClearDepth = 1 << 1,
	ClearStencil = 1 << 2,
	ClearAll = ClearColor | ClearDepth | ClearStencil
};

struct Viewport_t
{
	float32 m_X;
	float32 m_Y;
	float32 m_Width;
	float32 m_Height;
	float32 m_MinDepth;
	float32 m_MaxDepth;

	Viewport_t() :
		m_X(0.0f),
		m_Y(0.0f),
		m_Width(1920.0f),
		m_Height(1080.0f),
		m_MinDepth(0.0f),
		m_MaxDepth(1.0f)
	{
	}

	Viewport_t(
		float32 x,
		float32 y,
		float32 w,
		float32 h,
		float32 minD = 0.0f,
		float32 maxD = 1.0f) :
		m_X(x),
		m_Y(y),
		m_Width(w),
		m_Height(h),
		m_MinDepth(minD),
		m_MaxDepth(maxD)
	{
	}
};

struct Rect_t
{
	int32 m_X;
	int32 m_Y;
	uint32 m_Width;
	uint32 m_Height;

	Rect_t() :
		m_X(0),
		m_Y(0),
		m_Width(1920),
		m_Height(1080)
	{
	}

	Rect_t(int32 x, int32 y, uint32 w, uint32 h) :
		m_X(x),
		m_Y(y),
		m_Width(w),
		m_Height(h)
	{
	}
};

struct ReadbackStatus_t
{
	enum Enum
	{
		Pending,
		Ready,
		Failed
	};
};

struct BufferUsage_t
{
	enum Enum
	{
		Static,
		Dynamic,
		Immutable
	};
};

struct IndexFormat_t
{
	enum Enum
	{
		UInt16,
		UInt32
	};
};

struct TextureWrapMode_t
{
	enum Enum
	{
		Repeat,
		MirroredRepeat,
		ClampToEdge
	};
};

struct TextureCompareMode_t
{
	enum Enum
	{
		None,
		RefToTexture
	};
};

enum ShaderStage_t
{
	ShaderStageVertex = 1 << 0,
	ShaderStageFragment = 1 << 1,
	ShaderStageAll = ShaderStageVertex | ShaderStageFragment
};

struct VertexFormat_t
{
	enum Enum
	{
		Unspecified = 0,
		Float = 1,
		Float2 = 2,
		Float3 = 3,
		Float4 = 4,
		UByte4_Norm = 5,
		Short4_Norm = 6,
		Half2 = 7
	};
};

struct VertexSemantic_t
{
	enum Enum
	{
		Unspecified = 0,
		Position = 1,
		Weight = 2,
		Normal = 3,
		Color0 = 4,
		Color1 = 5,
		Fog = 6,
		PointSize = 7,
		EdgeFlag = 8,
		TexCoord0 = 9,
		TexCoord1 = 10,
		TexCoord2 = 11,
		TexCoord3 = 12,
		TexCoord4 = 13,
		TexCoord5 = 14,
		TexCoord6 = 15,
		Tangent = 16,
		TexCoord7 = 17,
		Binormal = 18
	};
};

struct VertexAttribute_t
{
	CFixedString m_Name;
	VertexFormat_t::Enum m_Format = VertexFormat_t::Unspecified;
	uint32 m_Offset = 0;
	uint32 m_Location = 0;
	VertexSemantic_t::Enum m_VertexSemantic = VertexSemantic_t::Unspecified;
};

class CVertexLayout
{
public:
	CVertexLayout();

	void AddAttribute(
		const CFixedString& name,
		uint32 format,
		uint32 offset,
		uint32 location = 0);
	void AddAttribute(
		const CFixedString& name,
		uint32 format,
		uint32 offset,
		VertexSemantic_t::Enum vertexSemantic,
		uint32 location = 0);

	void SetStride(uint32 vertexStride);

	uint32 GetStride() const
	{
		return m_VertexStride;
	}

	const CUtlVector<VertexAttribute_t>& GetAttributes() const
	{
		return m_Attributes;
	}
private:
	CUtlVector<VertexAttribute_t> m_Attributes;
	uint32 m_VertexStride;
};

struct BlendState_t
{
	bool m_IsEnabled = false;
	bool m_IsAdditive = false;
	bool m_IsPremultiplied = false;
};

struct DepthStencilState_t
{
	bool m_IsDepthTest = false;
	bool m_IsDepthWrite = false;
};

struct CullMode_t
{
	enum Enum
	{
		None,
		Back,
		Front
	};
};

struct PipelineState_t
{
	uint64 m_IndexOffset;
	const CVertexLayout* m_pVertexLayout;
	ShaderProgramHandle m_hShaderProgram;
	BufferHandle m_hVertexBuffer;
	BufferHandle m_hIndexBuffer;
	uint32 m_VertexStride;
	uint32 m_VertexOffset;
	DepthStencilState_t m_DepthStencilState;
	BlendState_t m_BlendState;

	bool operator==(const PipelineState_t& other) const;
};

struct DrawIndexedInstancesCommand_t
{
	uint32 m_IndexCount = 0;
	uint32 m_InstanceCount = 0;
	uint32 m_StartIndex = 0;
	int32 m_BaseVertex = 0;
	uint32 m_FirstInstance = 0;
	uint32 m_VertexCount = 0;
};

struct RendererStats_t
{
	uint64 m_DrawCalls;
	uint64 m_Triangles;

	RendererStats_t() :
		m_DrawCalls(0),
		m_Triangles(0)
	{
	}
};

struct RendererMemoryStats_t
{
	uint64 m_BufferBytes;
	uint64 m_TextureBytes;
	uint64 m_RenderTargetBytes;
	uint64 m_HeapUsedBytes;
	uint64 m_HeapSizeBytes;
	uint64 m_HeapLargestFreeBytes;
	uint64 m_ReplicatedIndexBytes;

	RendererMemoryStats_t() :
		m_BufferBytes(0),
		m_TextureBytes(0),
		m_RenderTargetBytes(0),
		m_HeapUsedBytes(0),
		m_HeapSizeBytes(0),
		m_HeapLargestFreeBytes(0),
		m_ReplicatedIndexBytes(0)
	{
	}
};

#ifdef GCMGL_STATS
#define GCMGL_STATS_ADD(target, value) ((target) += (value))
#define GCMGL_STATS_SUB(target, value) ((target) -= (value))
static const bool s_IsRendererStatsEnabled = true;
#else // GCMGL_STATS
#define GCMGL_STATS_ADD(target, value) (static_cast<void>(0))
#define GCMGL_STATS_SUB(target, value) (static_cast<void>(0))
static const bool s_IsRendererStatsEnabled = false;
#endif // !GCMGL_STATS

struct UniformBlockLayout_t
{
	CUtlVector<CFixedString> m_UniformNames;
	CUtlVector<uint32> m_UniformOffsets;
	CUtlVector<uint32> m_UniformSizes;
	uint32 m_Binding;
	uint32 m_Size;
};

struct ALIGN16 BatchChunkTransform_t
{
	CQuaternion m_Rotation;
	CVector3 m_Position;
	CVector3 m_Scale;

	BatchChunkTransform_t() :
		m_Rotation(),
		m_Position(0.0f, 0.0f, 0.0f),
		m_Scale(1.0f, 1.0f, 1.0f)
	{
	}

	BatchChunkTransform_t(
		const CVector3& position,
		const CQuaternion& rotation,
		const CVector3& scale) :
		m_Rotation(rotation),
		m_Position(position),
		m_Scale(scale)
	{
	}

	CMatrix4 ToMatrix() const
	{
		return m_Rotation.ToTransformMatrix(m_Position, m_Scale);
	}
};

struct BatchChunk_t
{
	CUtlVector<BatchChunkTransform_t> m_BatchChunkTransforms;
	CVector3 m_Center;
	CVector3 m_Extent;
};

class CBatch
{
public:
	CUtlVector<BatchChunk_t> m_BatchChunks;

	CBatch() :
		m_pCameraPos(GCMGL_NULL)
	{
	}

	void Add(
		const CVector3& position,
		const CQuaternion& rotation = CQuaternion(),
		const CVector3& scale = CVector3(1.0f, 1.0f, 1.0f))
	{
		m_BatchChunkTransforms.AddToTail(
			BatchChunkTransform_t(position, rotation, scale));
	}

	void Build(float32 chunkSize = 500.0f)
	{
		m_BatchChunks.RemoveAll();
		if (m_BatchChunkTransforms.Count() == 0) return;

		CVector3 minBounds = m_BatchChunkTransforms[0].m_Position;
		CVector3 maxBounds = minBounds;
		for (int32 i = 1; i < m_BatchChunkTransforms.Count(); i++)
		{
			const CVector3& position = m_BatchChunkTransforms[i].m_Position;
			if (position.m_X < minBounds.m_X) minBounds.m_X = position.m_X;
			if (position.m_X > maxBounds.m_X) maxBounds.m_X = position.m_X;
			if (position.m_Y < minBounds.m_Y) minBounds.m_Y = position.m_Y;
			if (position.m_Y > maxBounds.m_Y) maxBounds.m_Y = position.m_Y;
			if (position.m_Z < minBounds.m_Z) minBounds.m_Z = position.m_Z;
			if (position.m_Z > maxBounds.m_Z) maxBounds.m_Z = position.m_Z;
		}

		const int32 numChunksX = int32(
			(maxBounds.m_X - minBounds.m_X) / chunkSize) + 1;
		const int32 numChunksY = int32(
			(maxBounds.m_Y - minBounds.m_Y) / chunkSize) + 1;
		const int32 numChunksZ = int32(
			(maxBounds.m_Z - minBounds.m_Z) / chunkSize) + 1;
		const int32 numChunks = numChunksX * numChunksY * numChunksZ;
		m_BatchChunks.SetCount(numChunks);
		for (int32 y = 0; y < numChunksY; y++)
		{
			for (int32 z = 0; z < numChunksZ; z++)
			{
				for (int32 x = 0; x < numChunksX; x++)
				{
					BatchChunk_t& batchChunk =
						m_BatchChunks[
							y * numChunksX * numChunksZ + z * numChunksX + x];
					batchChunk.m_Center = CVector3(
						minBounds.m_X + (x + 0.5f) * chunkSize,
						minBounds.m_Y + (y + 0.5f) * chunkSize,
						minBounds.m_Z + (z + 0.5f) * chunkSize);
					batchChunk.m_Extent = CVector3(
						chunkSize * 0.5f,
						chunkSize * 0.5f,
						chunkSize * 0.5f);
					batchChunk.m_BatchChunkTransforms.RemoveAll();
				}
			}
		}

		for (int32 i = 0; i < m_BatchChunkTransforms.Count(); i++)
		{
			const CVector3& position = m_BatchChunkTransforms[i].m_Position;
			const int32 x = CMaths::Max(0, CMaths::Min(numChunksX - 1,
				int32((position.m_X - minBounds.m_X) / chunkSize)));
			const int32 y = CMaths::Max(0, CMaths::Min(numChunksY - 1,
				int32((position.m_Y - minBounds.m_Y) / chunkSize)));
			const int32 z = CMaths::Max(0, CMaths::Min(numChunksZ - 1,
				int32((position.m_Z - minBounds.m_Z) / chunkSize)));
			m_BatchChunks[
				y * numChunksX * numChunksZ + z * numChunksX + x]
					.m_BatchChunkTransforms.AddToTail(
						m_BatchChunkTransforms[i]);
		}
		m_BatchChunkTransforms.RemoveAll();
	}

	void Clear()
	{
		m_BatchChunks.RemoveAll();
		m_BatchChunkTransforms.RemoveAll();
	}

	uint32 GetCount() const
	{
		uint32 count = 0;
		for (int32 i = 0; i < m_BatchChunks.Count(); i++)
		{
			count += uint32(m_BatchChunks[i].m_BatchChunkTransforms.Count());
		}

		return count;
	}
private:
	CUtlVector<BatchChunkTransform_t> m_BatchChunkTransforms;
public:
	const CVector3* m_pCameraPos;
};

struct BatchThreadData_t
{
	char* m_pDstVertexData;
	uint32* m_pDstIndexData;
	const char* m_pSrcVertexData;
	const uint32* m_pSrcIndices;
	const CUtlVector<BatchChunkTransform_t>* m_pBatchChunkTransforms;
	uint32 m_ThreadStart;
	uint32 m_ThreadEnd;
	uint32 m_ChunkStart;
	uint32 m_VertexCount;
	uint32 m_IndexCount;
	uint32 m_VertexLayoutStride;
	uint32 m_VertexPosOffset;
	bool m_HasVertexPos;
};

struct Plane_t
{
	CVector3 m_Normal;
	float32 m_Distance;

	Plane_t() :
		m_Normal(0.0f, 0.0f, 0.0f),
		m_Distance(0.0f)
	{
	}
};

struct CullThreadData_t
{
	const BatchChunkTransform_t* m_pSrcTransforms;
	CUtlVector<BatchChunkTransform_t>* m_pDstTransforms;
	const Plane_t* m_pPlanes;
	uint32 m_Start;
	uint32 m_End;
};

struct FrustumVisibility_t
{
	enum Enum
	{
		Outside,
		Partial,
		Inside
	};
};

struct StateDirtyFlags_t
{
	enum Enum
	{
		None = 0,
		Program = 1 << 0,
		VertexBuffer = 1 << 1,
		IndexBuffer = 1 << 2,
		BlendState = 1 << 3,
		DepthStencilState = 1 << 4,
		Uniforms = 1 << 5,
		All = 0xFFFFFFFF
	};
};

INLINE StateDirtyFlags_t::Enum operator|(
	StateDirtyFlags_t::Enum a,
	StateDirtyFlags_t::Enum b)
{
	return static_cast<StateDirtyFlags_t::Enum>(uint32(a) | uint32(b));
}

INLINE StateDirtyFlags_t::Enum operator&(
	StateDirtyFlags_t::Enum a,
	StateDirtyFlags_t::Enum b)
{
	return static_cast<StateDirtyFlags_t::Enum>(uint32(a) & uint32(b));
}

#endif // RENDERER_TYPES_H