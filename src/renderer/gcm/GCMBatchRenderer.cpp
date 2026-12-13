//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#include "GCMBatchRenderer.h"
#include "dbg.h"
#include "mathsfury/Maths.h"
#include "Main.h"
#ifdef GCMGL_DIAGNOSTICS
#include "utils/NetPerfReporter.h"
#include "utils/PerfTimer.h"
#endif // GCMGL_DIAGNOSTICS
#include <string.h>
#include <malloc.h>
#include <rsx/rsx.h>

#include <sys/thread.h>
#include <lv2/thread.h>
#ifdef SIMD_ENABLED
#include <altivec.h>
#undef bool
#endif // SIMD_ENABLED

#ifdef PS3_SPU_ENABLED
#include "spu/SPUBatchTransformManager.h"
#endif // PS3_SPU_ENABLED

CGCMBatchRenderer::CGCMBatchRenderer()
#ifdef PS3_SPU_ENABLED
	:
	m_HasPendingBatch(false)
#endif // PS3_SPU_ENABLED
{
}

CGCMBatchRenderer::~CGCMBatchRenderer()
{
}

#ifdef PS3_SPU_ENABLED
void CGCMBatchRenderer::Shutdown()
{
	FlushPendingBatches();

	CGCMRenderer::Shutdown();
}

void CGCMBatchRenderer::EndFrame()
{
	FlushPendingBatches();

	CGCMRenderer::EndFrame();
}
#endif // PS3_SPU_ENABLED

#ifdef SIMD_ENABLED
static void FrustumCullThreadVMX(void* pArg)
{
	CullThreadData_t* pData = static_cast<CullThreadData_t*>(pArg);

	vector float planes[6];
	for (int32 i = 0; i < 6; i++)
	{
		planes[i] = (vector float){
			pData->m_pPlanes[i].m_Normal.m_X,
			pData->m_pPlanes[i].m_Normal.m_Y,
			pData->m_pPlanes[i].m_Normal.m_Z,
			pData->m_pPlanes[i].m_Distance
		};
	}

	const vector float zero = (vector float){ 0.0f, 0.0f, 0.0f, 0.0f };

	for (uint32 instanceIndex = pData->m_Start;
		instanceIndex < pData->m_End;
		instanceIndex++)
	{
		const BatchChunkTransform_t& batchChunkTransform =
			pData->m_pSrcTransforms[instanceIndex];

		const vector float center = (vector float){
			batchChunkTransform.m_Position.m_X,
			batchChunkTransform.m_Position.m_Y,
			batchChunkTransform.m_Position.m_Z,
			1.0f
		};
		const vector float extent = (vector float){
			batchChunkTransform.m_Scale.m_X * 0.5f,
			batchChunkTransform.m_Scale.m_Y * 0.5f,
			batchChunkTransform.m_Scale.m_Z * 0.5f,
			0.0f
		};

		bool isVisible = true;
		for (int32 j = 0; j < 6; j++)
		{
			const vector float absPlane = vec_abs(planes[j]);
			const vector float r4 = vec_madd(absPlane, extent, zero);
			const vector float d4 = vec_madd(planes[j], center, zero);
			const float32 radius =
				vec_extract(r4, 0) + vec_extract(r4, 1) + vec_extract(r4, 2);
			const float32 dist =
				vec_extract(d4, 0) + vec_extract(d4, 1) +
				vec_extract(d4, 2) + vec_extract(d4, 3);

			if (dist + radius < 0.0f)
			{
				isVisible = false;

				break;
			}
		}

		if (isVisible)
		{
			pData->m_pDstTransforms->AddToTail(batchChunkTransform);
		}
	}

	sysThreadExit(0);
}
#endif // SIMD_ENABLED

static void FrustumCullThread(void* pArg)
{
	CullThreadData_t* pData = static_cast<CullThreadData_t*>(pArg);

	CBatchRenderer::CullChunk(
		pData->m_pSrcTransforms,
		pData->m_Start,
		pData->m_End,
		pData->m_pPlanes,
		*pData->m_pDstTransforms);

	sysThreadExit(0);
}

#ifdef PS3_SPU_ENABLED
void CGCMBatchRenderer::TransformPendingBatch(
	const PendingDrawState_t& pendingDrawState)
{
	const int32 vertexBufferIndex = m_BufferResources.Find(
		pendingDrawState.m_hVertexBuffer);
	if (vertexBufferIndex == m_BufferResources.InvalidIndex())
	{
		return;
	}

	char* pDstVertexData = static_cast<char*>(
		m_BufferResources.Element(vertexBufferIndex).m_pPtr);
	uint32* pDstIndexData = GCMGL_NULL;

	if (pendingDrawState.m_IsIndexed)
	{
		const int32 indexBufferIndex = m_BufferResources.Find(
			pendingDrawState.m_hIndexBuffer);
		if (indexBufferIndex == m_BufferResources.InvalidIndex())
		{
			return;
		}
		pDstIndexData = static_cast<uint32*>(
			m_BufferResources.Element(indexBufferIndex).m_pPtr);
	}

	for (uint32 i = 0; i < pendingDrawState.m_ChunkSize; i++)
	{
		char* pChunkVertexDst = pDstVertexData +
			uint64(i) * pendingDrawState.m_SourceVertexCount *
			pendingDrawState.m_VertexStride;
		memcpy(
			pChunkVertexDst,
			pendingDrawState.m_pSrcVertexData,
			uint64(pendingDrawState.m_SourceVertexCount) *
			pendingDrawState.m_VertexStride);

		if (pendingDrawState.m_HasVertexPos)
		{
			CBatchRenderer::TransformVertices(
				pChunkVertexDst,
				pendingDrawState.m_SourceVertexCount,
				pendingDrawState.m_VertexStride,
				pendingDrawState.m_VertexPositionOffset,
				pendingDrawState.m_pTransforms[i].ToMatrix());
		}

		if (pendingDrawState.m_IsIndexed)
		{
			uint32* pChunkIndexDst = pDstIndexData +
				uint64(i) * pendingDrawState.m_SourceIndexCount;
			for (uint32 j = 0; j < pendingDrawState.m_SourceIndexCount; j++)
			{
				pChunkIndexDst[j] = pendingDrawState.m_pSrcIndices[j] +
					i * pendingDrawState.m_SourceVertexCount;
			}
		}
	}
}

void CGCMBatchRenderer::FlushPendingBatches()
{
	if (!m_HasPendingBatch)
	{
		return;
	}

	bool isTransformComplete = true;

	if (m_pSPUBatchTransformManager)
	{
#ifdef GCMGL_DIAGNOSTICS
		const uint64 waitStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		isTransformComplete = m_pSPUBatchTransformManager->WaitBatch() ==
			SPUResult_t::Success;
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add(
			"spu_transform_wait_us",
			PerfTimer_Now() - waitStart);
#endif // GCMGL_DIAGNOSTICS
	}

	if (!isTransformComplete)
	{
		TransformPendingBatch(m_PendingDrawState);
	}

	const PendingDrawState_t& pendingDrawState = m_PendingDrawState;
	m_PipelineState = pendingDrawState.m_PipelineState;
	m_PipelineState.m_hVertexBuffer = pendingDrawState.m_hVertexBuffer;
	m_PipelineState.m_VertexOffset = 0;
	m_StateDirtyFlags = StateDirtyFlags_t::All;

	MarkUniformsDirty(pendingDrawState.m_PipelineState.m_hShaderProgram);
	ApplyVertexConstants(pendingDrawState.m_PipelineState.m_hShaderProgram);
	ApplyFragmentConstants(pendingDrawState.m_PipelineState.m_hShaderProgram);

	if (pendingDrawState.m_IsIndexed)
	{
		m_PipelineState.m_hIndexBuffer = pendingDrawState.m_hIndexBuffer;
		m_PipelineState.m_IndexOffset = 0;

		m_IsVertexCacheDirty = true;

#ifdef GCMGL_DIAGNOSTICS
		const uint64 drawStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		DrawIndexed(
			pendingDrawState.m_TotalIndices,
			pendingDrawState.m_StartIndex,
			pendingDrawState.m_BaseVertex);
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add("draw_us", PerfTimer_Now() - drawStart);
#endif // GCMGL_DIAGNOSTICS
	}
	else
	{
		m_IsVertexCacheDirty = true;

#ifdef GCMGL_DIAGNOSTICS
		const uint64 drawStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		Draw(pendingDrawState.m_TotalVertices);
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add("draw_us", PerfTimer_Now() - drawStart);
#endif // GCMGL_DIAGNOSTICS
	}

	m_HasPendingBatch = false;
}
#endif // PS3_SPU_ENABLED

#ifndef PS3_SPU_ENABLED
#ifdef SIMD_ENABLED
static void TransformVerticesVMX(
	char* pDst,
	uint32 vertexCount,
	uint32 vertexStride,
	uint32 vertexPosOffset,
	const CMatrix4& matrix)
{
	__vector float col0 = vec_ld(0, &matrix.m_Data[0]);
	__vector float col1 = vec_ld(0, &matrix.m_Data[4]);
	__vector float col2 = vec_ld(0, &matrix.m_Data[8]);
	__vector float col3 = vec_ld(0, &matrix.m_Data[12]);
	__vector float vx, vy, vz, result;
	float32 tmp[4];

	for (uint32 i = 0; i < vertexCount; i++)
	{
		float32* pPos = reinterpret_cast<float32*>(
			pDst + uint64(i) * vertexStride + vertexPosOffset);

		vx = vec_splats(pPos[0]);
		vy = vec_splats(pPos[1]);
		vz = vec_splats(pPos[2]);
		result = vec_madd(vx, col0, col3);
		result = vec_madd(vy, col1, result);
		result = vec_madd(vz, col2, result);

		vec_st(result, 0, tmp);
		pPos[0] = tmp[0];
		pPos[1] = tmp[1];
		pPos[2] = tmp[2];
	}
}
#endif // SIMD_ENABLED

static void TransformVertices(
	char* pDst,
	uint32 vertexCount,
	uint32 vertexStride,
	uint32 vertexPosOffset,
	const CMatrix4& matrix)
{
#if defined(SIMD_ENABLED) && defined(GCMGL_SIMD_TRANSFORM_ENABLED)
	TransformVerticesVMX(
		pDst,
		vertexCount,
		vertexStride,
		vertexPosOffset,
		matrix);
#else // SIMD_ENABLED && GCMGL_SIMD_TRANSFORM_ENABLED
	CBatchRenderer::TransformVertices(
		pDst,
		vertexCount,
		vertexStride,
		vertexPosOffset,
		matrix);
#endif // !SIMD_ENABLED || !GCMGL_SIMD_TRANSFORM_ENABLED
}

static void BatchTransformsThread(void* pArg)
{
	BatchThreadData_t* pBatchThreadData = static_cast<BatchThreadData_t*>(pArg);
	for (uint32 i = pBatchThreadData->m_ThreadStart;
		i < pBatchThreadData->m_ThreadEnd;
		i++)
	{
		char* pDst = pBatchThreadData->m_pDstVertexData +
			(uint64(i) * pBatchThreadData->m_VertexCount *
				pBatchThreadData->m_VertexLayoutStride);
		memcpy(
			pDst,
			pBatchThreadData->m_pSrcVertexData,
			uint64(pBatchThreadData->m_VertexCount) *
				pBatchThreadData->m_VertexLayoutStride);

		if (pBatchThreadData->m_HasVertexPos)
		{
			CMatrix4 batchChunkTransformMatrix =
				(*pBatchThreadData->m_pBatchChunkTransforms)[
					pBatchThreadData->m_ChunkStart + i].ToMatrix();
			TransformVertices(
				pDst,
				pBatchThreadData->m_VertexCount,
				pBatchThreadData->m_VertexLayoutStride,
				pBatchThreadData->m_VertexPosOffset,
				batchChunkTransformMatrix);
		}
	}

	sysThreadExit(0);
}
#endif // !PS3_SPU_ENABLED

void CGCMBatchRenderer::FrustumCullBatch(
	const CBatch& batch,
	const Plane_t* pFrustumPlanes,
	CUtlVector<BatchChunkTransform_t>& batchChunkTransforms,
	bool isPerInstanceCull)
{
#ifdef GCMGL_DIAGNOSTICS
	const uint64 cullStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
	for (int32 chunkIndex = 0;
		chunkIndex < batch.m_BatchChunks.Count();
		chunkIndex++)
	{
		const BatchChunk_t& batchChunk = batch.m_BatchChunks[chunkIndex];

		if (batch.m_pCameraPos)
		{
			static const float32 s_ChunkCullRadius = 20000.0f;
			static const float32 s_ChunkCullRadiusSq =
				s_ChunkCullRadius * s_ChunkCullRadius;
			const CVector3 chunkOffset = batchChunk.m_Center - *batch.m_pCameraPos;
			if (chunkOffset.LengthSq() > s_ChunkCullRadiusSq)
			{
				continue;
			}
		}

		const int32 batchChunkTransformCount =
			batchChunk.m_BatchChunkTransforms.Count();

		const FrustumVisibility_t::Enum frustumVisibility = GetAABBFrustumVisibility(
			batchChunk.m_Center,
			batchChunk.m_Extent,
			pFrustumPlanes);

		if (frustumVisibility == FrustumVisibility_t::Outside)
		{
			continue;
		}

		if (frustumVisibility == FrustumVisibility_t::Inside || !isPerInstanceCull)
		{
			for (int32 j = 0; j < batchChunkTransformCount; j++)
			{
				batchChunkTransforms.AddToTail(
					batchChunk.m_BatchChunkTransforms[j]);
			}

			continue;
		}

#if defined(THREADING_ENABLED) && defined(GCMGL_THREADING_FRUSTUM_CULL_ENABLED)
		if (batchChunkTransformCount > 1)
		{
			static const uint32 numThreads = 2;
			CUtlVector<BatchChunkTransform_t> threadOutput[numThreads];
			CullThreadData_t cullThreadData[numThreads];
			const uint32 halfCount = uint32(batchChunkTransformCount) / 2;
			sys_ppu_thread_t threadIDs[numThreads];

#if defined(SIMD_ENABLED) && defined(GCMGL_SIMD_FRUSTUM_CULL_ENABLED)
			void (*cullThreadEntry)(void*) = FrustumCullThreadVMX;
#else // SIMD_ENABLED && GCMGL_SIMD_FRUSTUM_CULL_ENABLED
			void (*cullThreadEntry)(void*) = FrustumCullThread;
#endif // !SIMD_ENABLED || !GCMGL_SIMD_FRUSTUM_CULL_ENABLED

			for (uint32 j = 0; j < numThreads; j++)
			{
				cullThreadData[j].m_pSrcTransforms =
					batchChunk.m_BatchChunkTransforms.Base();
				cullThreadData[j].m_pDstTransforms = &threadOutput[j];
				cullThreadData[j].m_pPlanes = pFrustumPlanes;
				cullThreadData[j].m_Start = j == 0 ? 0 : halfCount;
				cullThreadData[j].m_End =
					j == 0 ? halfCount : uint32(batchChunkTransformCount);

				const int32 threadCreateResult = sysThreadCreate(
					&threadIDs[j],
					cullThreadEntry,
					&cullThreadData[j],
					1500,
					16 * 1024,
					THREAD_JOINABLE,
					const_cast<char*>("FrustumCullThread"));
				if (threadCreateResult != 0)
				{
					Warning(
						"[CGCMBatchRenderer] Failed to create cull thread %d: %d\n",
						j,
						threadCreateResult);
				}
			}

			for (uint32 j = 0; j < numThreads; j++)
			{
				uint64 exitCode;
				sysThreadJoin(
					threadIDs[j],
					reinterpret_cast<u64*>(&exitCode));
			}

			for (uint32 j = 0; j < numThreads; j++)
			{
				for (int32 k = 0; k < threadOutput[j].Count(); k++)
				{
					batchChunkTransforms.AddToTail(threadOutput[j][k]);
				}
			}

			continue;
		}
#endif // THREADING_ENABLED && GCMGL_THREADING_FRUSTUM_CULL_ENABLED

#if defined(SIMD_ENABLED) && defined(GCMGL_SIMD_FRUSTUM_CULL_ENABLED)
		vector float planes[6];
		for (int32 j = 0; j < 6; j++)
		{
			planes[j] = (vector float){
				pFrustumPlanes[j].m_Normal.m_X,
				pFrustumPlanes[j].m_Normal.m_Y,
				pFrustumPlanes[j].m_Normal.m_Z,
				pFrustumPlanes[j].m_Distance
			};
		}

		const vector float zero = (vector float){ 0.0f, 0.0f, 0.0f, 0.0f };

		for (int32 j = 0; j < batchChunkTransformCount; j++)
		{
			const BatchChunkTransform_t& t = batchChunk.m_BatchChunkTransforms[j];
			const vector float center = (vector float){
				t.m_Position.m_X,
				t.m_Position.m_Y,
				t.m_Position.m_Z,
				1.0f
			};
			const vector float extent = (vector float){
				t.m_Scale.m_X * 0.5f,
				t.m_Scale.m_Y * 0.5f,
				t.m_Scale.m_Z * 0.5f,
				0.0f
			};

			bool isVisible = true;
			for (int32 k = 0; k < 6; k++)
			{
				const vector float absPlane = vec_abs(planes[k]);
				const vector float r4 = vec_madd(absPlane, extent, zero);
				const vector float d4 = vec_madd(planes[k], center, zero);
				const float32 radius =
					vec_extract(r4, 0) +
					vec_extract(r4, 1) +
					vec_extract(r4, 2);
				const float32 dist =
					vec_extract(d4, 0) +
					vec_extract(d4, 1) +
					vec_extract(d4, 2) +
					vec_extract(d4, 3);

				if (dist + radius < 0.0f)
				{
					isVisible = false;

					break;
				}
			}

			if (isVisible)
			{
				batchChunkTransforms.AddToTail(t);
			}
		}
#else // SIMD_ENABLED && GCMGL_SIMD_FRUSTUM_CULL_ENABLED
		CBatchRenderer::CullChunk(
			batchChunk.m_BatchChunkTransforms.Base(),
			0,
			uint32(batchChunkTransformCount),
			pFrustumPlanes,
			batchChunkTransforms);
#endif // !SIMD_ENABLED || !GCMGL_SIMD_FRUSTUM_CULL_ENABLED
	}
#ifdef GCMGL_DIAGNOSTICS
	CNetPerfReporter::Add("cull_us", PerfTimer_Now() - cullStart);
#endif // GCMGL_DIAGNOSTICS
}

void CGCMBatchRenderer::DrawBatched(
	uint32 vertexCount,
	const CBatch& batch,
	const CMatrix4& viewProjection,
	uint32 startVertex)
{
	CBatchRenderer::DrawBatched(
		vertexCount,
		batch,
		viewProjection,
		startVertex);

#ifndef PS3_SPU_ENABLED
	rsxFlushBuffer(context);
#endif // !PS3_SPU_ENABLED
}

void CGCMBatchRenderer::DrawIndexedBatched(
	uint32 indexCount,
	uint32 vertexCount,
	const CBatch& batch,
	const CMatrix4& viewProjection,
	uint32 startIndex,
	int32 baseVertex,
	bool isPerInstanceCull)
{
	CBatchRenderer::DrawIndexedBatched(
		indexCount,
		vertexCount,
		batch,
		viewProjection,
		startIndex,
		baseVertex,
		isPerInstanceCull);

#ifndef PS3_SPU_ENABLED
	rsxFlushBuffer(context);
#endif // !PS3_SPU_ENABLED
}

void CGCMBatchRenderer::DrawBatchedChunk(
	uint32 vertexCount,
	const CUtlVector<BatchChunkTransform_t>& batchChunkTransforms,
	uint32 chunkStart,
	uint32 chunkSize,
	uint32 startVertex)
{
	const CVertexLayout* pVertexLayout = m_PipelineState.m_pVertexLayout;
	const char* pSrcVertexData = reinterpret_cast<const char*>(
		m_BufferResources.Element(
			m_BufferResources.Find(
				m_PipelineState.m_hVertexBuffer)).m_pPtr) +
		(uint64(startVertex) * pVertexLayout->GetStride());
	uint32 vertexStride = pVertexLayout->GetStride();
	uint32 totalVertices = vertexCount * chunkSize;
	uint32 alignedVertexSize = ((totalVertices * vertexStride) + 127) & ~127;
	int32 vertexBufferIndex = m_BufferResources.Find(
		m_PipelineState.m_hVertexBuffer);
	if (vertexBufferIndex == m_BufferResources.InvalidIndex()) return;

	WaitPendingFrames();

	StagingBuffer_t& stagingVertexBuffer = m_StagingVertexBuffer[m_StagingIndex];
	if (stagingVertexBuffer.m_Size < alignedVertexSize)
	{
		if (stagingVertexBuffer.m_pPtr)
		{
			m_DynamicHeap.Free(stagingVertexBuffer.m_Alloc);
		}

		stagingVertexBuffer.m_Alloc = m_DynamicHeap.Alloc(
			alignedVertexSize,
			128);
		stagingVertexBuffer.m_pPtr = stagingVertexBuffer.m_Alloc.m_pPtr;
		if (!stagingVertexBuffer.m_pPtr)
		{
			Warning(
				"[CGCMBatchRenderer] Staging heap out of memory for vertex buffer\n");

			return;
		}

		stagingVertexBuffer.m_Size = alignedVertexSize;
		if (!stagingVertexBuffer.m_hBuffer)
		{
			stagingVertexBuffer.m_hBuffer = m_NextHandle++;
		}
	}

	char* pDstVertexData = reinterpret_cast<char*>(stagingVertexBuffer.m_pPtr);

	const uint32 vertexPosOffset = m_VertexPosOffset;
	const bool hasVertexPos = m_HasVertexPos;

#if defined(PS3_SPU_ENABLED) && defined(GCMGL_SPU_BATCH_TRANSFORM_ENABLED)
	if (hasVertexPos && m_pSPUBatchTransformManager)
	{
#ifdef GCMGL_DIAGNOSTICS
		const uint64 spuBeginStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		m_pSPUBatchTransformManager->BeginBatch(
			pSrcVertexData,
			GCMGL_NULL,
			&batchChunkTransforms[chunkStart],
			pDstVertexData,
			GCMGL_NULL,
			vertexCount,
			0,
			chunkSize,
			vertexStride,
			vertexPosOffset,
			0);
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add(
			"spu_transform_begin_us",
			PerfTimer_Now() - spuBeginStart);
#endif // GCMGL_DIAGNOSTICS
	}
	else
	{
#ifdef GCMGL_DIAGNOSTICS
		const uint64 ppuMemcpyStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		for (uint32 i = 0; i < chunkSize; i++)
		{
			memcpy(
				pDstVertexData + uint64(i) * vertexCount * vertexStride,
				pSrcVertexData,
				uint64(vertexCount) * vertexStride);
		}
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add(
			"spu_fallback_memcpy_us",
			PerfTimer_Now() - ppuMemcpyStart);
#endif // GCMGL_DIAGNOSTICS
	}
#else // PS3_SPU_ENABLED && GCMGL_SPU_BATCH_TRANSFORM_ENABLED
#if defined(THREADING_ENABLED) && defined(GCMGL_THREADING_TRANSFORM_ENABLED)
	const uint32 numThreads = (chunkSize > 1) ? 2 : 1;
	if (numThreads > 1)
	{
		BatchThreadData_t batchThreadData[2];
		sys_ppu_thread_t threadIDs[2];
		const uint32 batchesPerThread = (chunkSize + numThreads - 1) / numThreads;

		for (uint32 i = 0; i < numThreads; i++)
		{
			uint32 threadStart = i * batchesPerThread;
			uint32 threadEnd = threadStart + batchesPerThread;
			if (threadEnd > chunkSize) threadEnd = chunkSize;
			if (threadStart >= chunkSize) break;

			batchThreadData[i].m_pDstVertexData = pDstVertexData;
			batchThreadData[i].m_pDstIndexData = GCMGL_NULL;
			batchThreadData[i].m_pSrcVertexData = pSrcVertexData;
			batchThreadData[i].m_pSrcIndices = GCMGL_NULL;
			batchThreadData[i].m_pBatchChunkTransforms = &batchChunkTransforms;
			batchThreadData[i].m_ThreadStart = threadStart;
			batchThreadData[i].m_ThreadEnd = threadEnd;
			batchThreadData[i].m_ChunkStart = chunkStart;
			batchThreadData[i].m_VertexCount = vertexCount;
			batchThreadData[i].m_IndexCount = 0;
			batchThreadData[i].m_VertexLayoutStride = vertexStride;
			batchThreadData[i].m_VertexPosOffset = vertexPosOffset;
			batchThreadData[i].m_HasVertexPos = hasVertexPos;

			int32 threadCreateResult = sysThreadCreate(
				&threadIDs[i],
				BatchTransformsThread,
				&batchThreadData[i],
				1500,
				16 * 1024,
				THREAD_JOINABLE,
				const_cast<char*>("BatchThread"));
			if (threadCreateResult != 0)
			{
				Warning(
					"[CGCMBatchRenderer] Failed to create thread %d: %d\n",
					i,
					threadCreateResult);
			}
		}

		{
#ifdef GCMGL_DIAGNOSTICS
			const uint64 threadedTransformStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
			for (uint32 i = 0; i < numThreads; i++)
			{
				uint64 threadExitCode = 0;
				sysThreadJoin(
					threadIDs[i],
					reinterpret_cast<u64*>(&threadExitCode));
			}
#ifdef GCMGL_DIAGNOSTICS
			CNetPerfReporter::Add(
				"ppu_transform_threaded_us",
				PerfTimer_Now() - threadedTransformStart);
#endif // GCMGL_DIAGNOSTICS
		}
	}
#endif // THREADING_ENABLED && GCMGL_THREADING_TRANSFORM_ENABLED
#if !defined(THREADING_ENABLED) || !defined(GCMGL_THREADING_TRANSFORM_ENABLED)
	{
#ifdef GCMGL_DIAGNOSTICS
		const uint64 ppuTransformStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		for (uint32 i = 0; i < chunkSize; i++)
		{
			char* pChunkVertexDst =
				pDstVertexData + uint64(i) * vertexCount * vertexStride;
			memcpy(
				pChunkVertexDst,
				pSrcVertexData,
				uint64(vertexCount) * vertexStride);

			if (hasVertexPos)
			{
				TransformVertices(
					pChunkVertexDst,
					vertexCount,
					vertexStride,
					vertexPosOffset,
					batchChunkTransforms[chunkStart + i].ToMatrix());
			}
		}
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add(
			"ppu_transform_us",
			PerfTimer_Now() - ppuTransformStart);
#endif // GCMGL_DIAGNOSTICS
	}
#endif // !THREADING_ENABLED || !GCMGL_THREADING_TRANSFORM_ENABLED
#endif // !PS3_SPU_ENABLED || !GCMGL_SPU_BATCH_TRANSFORM_ENABLED

	const BufferResource_t stagingVertexBufferResource = {
		stagingVertexBuffer.m_pPtr,
		stagingVertexBuffer.m_Alloc.m_Offset,
		alignedVertexSize
	};
	m_BufferResources.Insert(
		stagingVertexBuffer.m_hBuffer,
		stagingVertexBufferResource);

#ifdef PS3_SPU_ENABLED
	m_PendingDrawState.m_PipelineState = m_PipelineState;
	m_PendingDrawState.m_hVertexBuffer = stagingVertexBuffer.m_hBuffer;
	m_PendingDrawState.m_hIndexBuffer = 0;
	m_PendingDrawState.m_TotalVertices = totalVertices;
	m_PendingDrawState.m_TotalIndices = 0;
	m_PendingDrawState.m_StartIndex = 0;
	m_PendingDrawState.m_BaseVertex = 0;
	m_PendingDrawState.m_IsIndexed = false;
	m_PendingDrawState.m_pSrcVertexData = pSrcVertexData;
	m_PendingDrawState.m_pSrcIndices = GCMGL_NULL;
	m_PendingDrawState.m_pTransforms = &batchChunkTransforms[chunkStart];
	m_PendingDrawState.m_SourceVertexCount = vertexCount;
	m_PendingDrawState.m_SourceIndexCount = 0;
	m_PendingDrawState.m_ChunkSize = chunkSize;
	m_PendingDrawState.m_VertexStride = vertexStride;
	m_PendingDrawState.m_VertexPositionOffset = vertexPosOffset;
	m_PendingDrawState.m_HasVertexPos = hasVertexPos;

	m_HasPendingBatch = true;
#else // PS3_SPU_ENABLED
	BufferHandle hOriginalVertexBuffer = m_PipelineState.m_hVertexBuffer;
	uint32 originalVertexOffset = m_PipelineState.m_VertexOffset;

	m_PipelineState.m_IndexOffset = 0;
	m_PipelineState.m_hVertexBuffer = stagingVertexBuffer.m_hBuffer;
	m_PipelineState.m_VertexOffset = 0;
	m_StateDirtyFlags = m_StateDirtyFlags | StateDirtyFlags_t::VertexBuffer;

	m_IsVertexCacheDirty = true;

	Draw(totalVertices);

	m_PipelineState.m_IndexOffset = 0;
	m_PipelineState.m_hVertexBuffer = hOriginalVertexBuffer;
	m_PipelineState.m_VertexOffset = originalVertexOffset;
	m_StateDirtyFlags = m_StateDirtyFlags | StateDirtyFlags_t::VertexBuffer;
#endif // !PS3_SPU_ENABLED

	m_StagingIndex = (m_StagingIndex + 1) & 1;
}

#ifndef PS3_SPU_ENABLED
static void BatchIndexedTransformsThread(void* pArg)
{
	BatchThreadData_t* pBatchThreadData = static_cast<BatchThreadData_t*>(pArg);
	for (uint32 i = pBatchThreadData->m_ThreadStart;
		i < pBatchThreadData->m_ThreadEnd;
		i++)
	{
		char* pVertexDst = pBatchThreadData->m_pDstVertexData +
			(uint64(i) * pBatchThreadData->m_VertexCount *
				pBatchThreadData->m_VertexLayoutStride);
		uint32* pIndexDst = pBatchThreadData->m_pDstIndexData +
			(uint64(i) * pBatchThreadData->m_IndexCount);

		memcpy(
			pVertexDst,
			pBatchThreadData->m_pSrcVertexData,
			uint64(pBatchThreadData->m_VertexCount) *
				pBatchThreadData->m_VertexLayoutStride);

		if (pBatchThreadData->m_HasVertexPos)
		{
			CMatrix4 batchChunkTransformMatrix =
				(*pBatchThreadData->m_pBatchChunkTransforms)[
					pBatchThreadData->m_ChunkStart + i].ToMatrix();
			TransformVertices(
				pVertexDst,
				pBatchThreadData->m_VertexCount,
				pBatchThreadData->m_VertexLayoutStride,
				pBatchThreadData->m_VertexPosOffset,
				batchChunkTransformMatrix);
		}

		uint32 vertexBase = i * pBatchThreadData->m_VertexCount;
		for (uint32 j = 0; j < pBatchThreadData->m_IndexCount; j++)
		{
			pIndexDst[j] = pBatchThreadData->m_pSrcIndices[j] + vertexBase;
		}
	}

	sysThreadExit(0);
}
#endif // !PS3_SPU_ENABLED

void CGCMBatchRenderer::DrawIndexedBatchedChunk(
	uint32 indexCount,
	uint32 vertexCount,
	const CUtlVector<BatchChunkTransform_t>& batchChunkTransforms,
	uint32 chunkStart,
	uint32 chunkSize,
	uint32 startIndex,
	int32 baseVertex)
{
	const CVertexLayout* pVertexLayout = m_PipelineState.m_pVertexLayout;
	const char* pSrcVertexData = reinterpret_cast<const char*>(
		m_BufferResources.Element(
			m_BufferResources.Find(m_PipelineState.m_hVertexBuffer)).m_pPtr) +
		int64(baseVertex) * int32(pVertexLayout->GetStride());
	const uint32* pSrcIndices = reinterpret_cast<const uint32*>(
		reinterpret_cast<const char*>(
			m_BufferResources.Element(
				m_BufferResources.Find(m_PipelineState.m_hIndexBuffer)).m_pPtr) +
		m_PipelineState.m_IndexOffset +
		uint64(startIndex) * sizeof(uint32));
	uint32 vertexStride = pVertexLayout->GetStride();
	uint32 totalVertices = vertexCount * chunkSize;
	uint32 totalIndices = indexCount * chunkSize;
	uint32 alignedVertexSize = ((totalVertices * vertexStride) + 127) & ~127;
	uint32 alignedIndexSize =
		((totalIndices * uint32(sizeof(uint32))) + 127) & ~127;
	int32 vertexBufferIndex =
		m_BufferResources.Find(m_PipelineState.m_hVertexBuffer);
	int32 indexBufferIndex =
		m_BufferResources.Find(m_PipelineState.m_hIndexBuffer);

	if (vertexBufferIndex == m_BufferResources.InvalidIndex() ||
		indexBufferIndex == m_BufferResources.InvalidIndex())
	{
		return;
	}

	if (m_BufferResources.Element(indexBufferIndex).m_IndexFormat !=
		IndexFormat_t::UInt32)
	{
		Warning("[CGCMBatchRenderer] Batched draws need 32 bit indices\n");

		return;
	}

	WaitPendingFrames();

	StagingBuffer_t& stagingVertexBuffer = m_StagingVertexBuffer[m_StagingIndex];
	if (stagingVertexBuffer.m_Size < alignedVertexSize)
	{
		if (stagingVertexBuffer.m_pPtr)
		{
			m_DynamicHeap.Free(stagingVertexBuffer.m_Alloc);
		}

		stagingVertexBuffer.m_Alloc = m_DynamicHeap.Alloc(
			alignedVertexSize,
			128);
		stagingVertexBuffer.m_pPtr = stagingVertexBuffer.m_Alloc.m_pPtr;
		if (!stagingVertexBuffer.m_pPtr)
		{
			Warning(
				"[CGCMBatchRenderer] Staging heap out of memory for vertex buffer\n");

			return;
		}

		stagingVertexBuffer.m_Size = alignedVertexSize;
		if (!stagingVertexBuffer.m_hBuffer)
		{
			stagingVertexBuffer.m_hBuffer = m_NextHandle++;
		}
	}

	char* pDstVertexData = reinterpret_cast<char*>(stagingVertexBuffer.m_pPtr);

	StagingBuffer_t& stagingIndexBuffer = m_StagingIndexBuffer[m_StagingIndex];
	if (stagingIndexBuffer.m_Size < alignedIndexSize)
	{
		if (stagingIndexBuffer.m_pPtr)
		{
			m_DynamicHeap.Free(stagingIndexBuffer.m_Alloc);
		}

		stagingIndexBuffer.m_Alloc = m_DynamicHeap.Alloc(alignedIndexSize, 128);
		stagingIndexBuffer.m_pPtr = stagingIndexBuffer.m_Alloc.m_pPtr;
		if (!stagingIndexBuffer.m_pPtr)
		{
			Warning(
				"[CGCMBatchRenderer] Staging heap out of memory for index buffer\n");

			return;
		}

		stagingIndexBuffer.m_Size = alignedIndexSize;
		if (!stagingIndexBuffer.m_hBuffer)
		{
			stagingIndexBuffer.m_hBuffer = m_NextHandle++;
		}
	}

	uint32* pDstIndexData = reinterpret_cast<uint32*>(
		stagingIndexBuffer.m_pPtr);

	const uint32 vertexPosOffset = m_VertexPosOffset;
	const bool hasVertexPos = m_HasVertexPos;

#if defined(PS3_SPU_ENABLED) && defined(GCMGL_SPU_BATCH_TRANSFORM_ENABLED)
	if (hasVertexPos && m_pSPUBatchTransformManager)
	{
#ifdef GCMGL_DIAGNOSTICS
		const uint64 spuBeginStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		m_pSPUBatchTransformManager->BeginBatch(
			pSrcVertexData,
			pSrcIndices,
			&batchChunkTransforms[chunkStart],
			pDstVertexData,
			pDstIndexData,
			vertexCount,
			indexCount,
			chunkSize,
			vertexStride,
			vertexPosOffset,
			0);
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add(
			"spu_transform_begin_us",
			PerfTimer_Now() - spuBeginStart);
#endif // GCMGL_DIAGNOSTICS
	}
	else
	{
#ifdef GCMGL_DIAGNOSTICS
		const uint64 ppuMemcpyStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		for (uint32 i = 0; i < chunkSize; i++)
		{
			memcpy(
				pDstVertexData + uint64(i) * vertexCount * vertexStride,
				pSrcVertexData,
				uint64(vertexCount) * vertexStride);

			for (uint32 j = 0; j < indexCount; j++)
			{
				pDstIndexData[i * indexCount + j] =
					pSrcIndices[j] + i * vertexCount;
			}
		}
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add(
			"spu_fallback_memcpy_us",
			PerfTimer_Now() - ppuMemcpyStart);
#endif // GCMGL_DIAGNOSTICS
	}
#else // PS3_SPU_ENABLED && GCMGL_SPU_BATCH_TRANSFORM_ENABLED
#if defined(THREADING_ENABLED) && defined(GCMGL_THREADING_TRANSFORM_ENABLED)
	const uint32 numThreads = (chunkSize > 1) ? 2 : 1;
	if (numThreads > 1)
	{
		BatchThreadData_t batchThreadData[2];
		sys_ppu_thread_t threadIDs[2];
		const uint32 batchesPerThread = (chunkSize + numThreads - 1) / numThreads;

		for (uint32 i = 0; i < numThreads; i++)
		{
			uint32 threadStart = i * batchesPerThread;
			uint32 threadEnd = threadStart + batchesPerThread;
			if (threadEnd > chunkSize) threadEnd = chunkSize;
			if (threadStart >= chunkSize) break;

			batchThreadData[i].m_pDstVertexData = pDstVertexData;
			batchThreadData[i].m_pDstIndexData = pDstIndexData;
			batchThreadData[i].m_pSrcVertexData = pSrcVertexData;
			batchThreadData[i].m_pSrcIndices = pSrcIndices;
			batchThreadData[i].m_pBatchChunkTransforms = &batchChunkTransforms;
			batchThreadData[i].m_ThreadStart = threadStart;
			batchThreadData[i].m_ThreadEnd = threadEnd;
			batchThreadData[i].m_ChunkStart = chunkStart;
			batchThreadData[i].m_VertexCount = vertexCount;
			batchThreadData[i].m_IndexCount = indexCount;
			batchThreadData[i].m_VertexLayoutStride = vertexStride;
			batchThreadData[i].m_VertexPosOffset = vertexPosOffset;
			batchThreadData[i].m_HasVertexPos = hasVertexPos;

			int32 threadCreateResult = sysThreadCreate(
				&threadIDs[i],
				BatchIndexedTransformsThread,
				&batchThreadData[i],
				1500,
				16 * 1024,
				THREAD_JOINABLE,
				const_cast<char*>("BatchThread"));
			if (threadCreateResult != 0)
			{
				Warning(
					"[CGCMBatchRenderer] Failed to create thread %d: %d\n",
					i,
					threadCreateResult);
			}
		}

		{
#ifdef GCMGL_DIAGNOSTICS
			const uint64 threadedTransformStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
			for (uint32 i = 0; i < numThreads; i++)
			{
				uint64 threadExitCode;
				sysThreadJoin(threadIDs[i], reinterpret_cast<u64*>(&threadExitCode));
			}
#ifdef GCMGL_DIAGNOSTICS
			CNetPerfReporter::Add(
				"ppu_transform_threaded_us",
				PerfTimer_Now() - threadedTransformStart);
#endif // GCMGL_DIAGNOSTICS
		}
	}
#endif // THREADING_ENABLED && GCMGL_THREADING_TRANSFORM_ENABLED
#if !defined(THREADING_ENABLED) || !defined(GCMGL_THREADING_TRANSFORM_ENABLED)
	{
#ifdef GCMGL_DIAGNOSTICS
		const uint64 ppuTransformStart = PerfTimer_Now();
#endif // GCMGL_DIAGNOSTICS
		for (uint32 i = 0; i < chunkSize; i++)
		{
			char* pBatchVertexDst =
				pDstVertexData + uint64(i) * vertexCount * vertexStride;
			uint32* pBatchIndexDst = pDstIndexData + uint64(i) * indexCount;
			memcpy(
				pBatchVertexDst,
				pSrcVertexData,
				uint64(vertexCount) * vertexStride);

			if (hasVertexPos)
			{
				TransformVertices(
					pBatchVertexDst,
					vertexCount,
					vertexStride,
					vertexPosOffset,
					batchChunkTransforms[chunkStart + i].ToMatrix());
			}

			uint32 vertexBase = i * vertexCount;
			for (uint32 j = 0; j < indexCount; j++)
			{
				pBatchIndexDst[j] = pSrcIndices[j] + vertexBase;
			}
		}
#ifdef GCMGL_DIAGNOSTICS
		CNetPerfReporter::Add(
			"ppu_transform_us",
			PerfTimer_Now() - ppuTransformStart);
#endif // GCMGL_DIAGNOSTICS
	}
#endif // !THREADING_ENABLED || !GCMGL_THREADING_TRANSFORM_ENABLED
#endif // !PS3_SPU_ENABLED || !GCMGL_SPU_BATCH_TRANSFORM_ENABLED

	const BufferResource_t stagingVertexBufferResource = {
		stagingVertexBuffer.m_pPtr,
		stagingVertexBuffer.m_Alloc.m_Offset,
		alignedVertexSize
	};
	m_BufferResources.Insert(
		stagingVertexBuffer.m_hBuffer,
		stagingVertexBufferResource);

	const BufferResource_t stagingIndexBufferResource = {
		stagingIndexBuffer.m_pPtr,
		stagingIndexBuffer.m_Alloc.m_Offset,
		alignedIndexSize,
		RSXAllocation_t(),
		IndexFormat_t::UInt32
	};
	m_BufferResources.Insert(
		stagingIndexBuffer.m_hBuffer,
		stagingIndexBufferResource);

#ifdef PS3_SPU_ENABLED
	m_PendingDrawState.m_PipelineState = m_PipelineState;
	m_PendingDrawState.m_hVertexBuffer = stagingVertexBuffer.m_hBuffer;
	m_PendingDrawState.m_hIndexBuffer = stagingIndexBuffer.m_hBuffer;
	m_PendingDrawState.m_TotalVertices = totalVertices;
	m_PendingDrawState.m_TotalIndices = totalIndices;
	m_PendingDrawState.m_StartIndex = 0;
	m_PendingDrawState.m_BaseVertex = 0;
	m_PendingDrawState.m_IsIndexed = true;
	m_PendingDrawState.m_pSrcVertexData = pSrcVertexData;
	m_PendingDrawState.m_pSrcIndices = pSrcIndices;
	m_PendingDrawState.m_pTransforms = &batchChunkTransforms[chunkStart];
	m_PendingDrawState.m_SourceVertexCount = vertexCount;
	m_PendingDrawState.m_SourceIndexCount = indexCount;
	m_PendingDrawState.m_ChunkSize = chunkSize;
	m_PendingDrawState.m_VertexStride = vertexStride;
	m_PendingDrawState.m_VertexPositionOffset = vertexPosOffset;
	m_PendingDrawState.m_HasVertexPos = hasVertexPos;

	m_HasPendingBatch = true;
#else // PS3_SPU_ENABLED
	BufferHandle hOriginalVertexBuffer = m_PipelineState.m_hVertexBuffer;
	BufferHandle hOriginalIndexBuffer = m_PipelineState.m_hIndexBuffer;
	uint32 originalVertexOffset = m_PipelineState.m_VertexOffset;
	uint64 originalIndexOffset = m_PipelineState.m_IndexOffset;

	m_PipelineState.m_IndexOffset = 0;
	m_PipelineState.m_hVertexBuffer = stagingVertexBuffer.m_hBuffer;
	m_PipelineState.m_hIndexBuffer = stagingIndexBuffer.m_hBuffer;
	m_PipelineState.m_VertexOffset = 0;
	m_StateDirtyFlags = m_StateDirtyFlags |
		StateDirtyFlags_t::VertexBuffer |
		StateDirtyFlags_t::IndexBuffer;

	m_IsVertexCacheDirty = true;

	DrawIndexed(totalIndices, 0, 0);

	m_PipelineState.m_hVertexBuffer = hOriginalVertexBuffer;
	m_PipelineState.m_hIndexBuffer = hOriginalIndexBuffer;
	m_PipelineState.m_VertexOffset = originalVertexOffset;
	m_PipelineState.m_IndexOffset = originalIndexOffset;
	m_StateDirtyFlags = m_StateDirtyFlags |
		StateDirtyFlags_t::VertexBuffer |
		StateDirtyFlags_t::IndexBuffer;
#endif // !PS3_SPU_ENABLED

	m_StagingIndex = (m_StagingIndex + 1) & 1;
}