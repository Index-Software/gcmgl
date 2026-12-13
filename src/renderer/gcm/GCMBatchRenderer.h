//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef GCM_BATCH_RENDERER_H
#define GCM_BATCH_RENDERER_H

#pragma once

#include "renderer/gcm/GCMRenderer.h"
#include "renderer/BatchRenderer.h"

class CGCMBatchRenderer : public CGCMRenderer, public CBatchRenderer
{
public:
	CGCMBatchRenderer();
	virtual ~CGCMBatchRenderer();

#ifdef PS3_SPU_ENABLED
	virtual void EndFrame() GCMGL_OVERRIDE;
	virtual void Shutdown() GCMGL_OVERRIDE;
#endif // PS3_SPU_ENABLED

	virtual void DrawBatched(
		uint32 vertexCount,
		const CBatch& batch,
		const CMatrix4& viewProjection,
		uint32 startVertex = 0) GCMGL_OVERRIDE;
	virtual void DrawIndexedBatched(
		uint32 indexCount,
		uint32 vertexCount,
		const CBatch& batch,
		const CMatrix4& viewProjection,
		uint32 startIndex = 0,
		int32 baseVertex = 0,
		bool isPerInstanceCull = true) GCMGL_OVERRIDE;
protected:
	virtual void FrustumCullBatch(
		const CBatch& batch,
		const Plane_t* pFrustumPlanes,
		CUtlVector<BatchChunkTransform_t>& batchChunkTransforms,
		bool isPerInstanceCull = true) GCMGL_OVERRIDE;
	virtual void DrawBatchedChunk(
		uint32 vertexCount,
		const CUtlVector<BatchChunkTransform_t>& batchChunkTransforms,
		uint32 chunkStart,
		uint32 chunkSize,
		uint32 startVertex) GCMGL_OVERRIDE;
	virtual void DrawIndexedBatchedChunk(
		uint32 indexCount,
		uint32 vertexCount,
		const CUtlVector<BatchChunkTransform_t>& batchChunkTransforms,
		uint32 chunkStart,
		uint32 chunkSize,
		uint32 startIndex,
		int32 baseVertex) GCMGL_OVERRIDE;
private:
#ifdef PS3_SPU_ENABLED
	void FlushPendingBatches();

	struct PendingDrawState_t
	{
		PipelineState_t m_PipelineState;
		const char* m_pSrcVertexData;
		const uint32* m_pSrcIndices;
		const BatchChunkTransform_t* m_pTransforms;
		BufferHandle m_hVertexBuffer;
		BufferHandle m_hIndexBuffer;
		uint32 m_TotalVertices;
		uint32 m_TotalIndices;
		uint32 m_StartIndex;
		int32 m_BaseVertex;
		uint32 m_SourceVertexCount;
		uint32 m_SourceIndexCount;
		uint32 m_ChunkSize;
		uint32 m_VertexStride;
		uint32 m_VertexPositionOffset;
		bool m_IsIndexed;
		bool m_HasVertexPos;
	};

	void TransformPendingBatch(const PendingDrawState_t& pendingDrawState);

	PendingDrawState_t m_PendingDrawState;
	bool m_HasPendingBatch;
#endif // PS3_SPU_ENABLED
};

#endif // GCM_BATCH_RENDERER_H