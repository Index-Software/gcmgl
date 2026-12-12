
//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#include "Main.h"
#include "dbg.h"
#include "window/WindowManager.h"
#include "renderer/Renderer.h"
#include "utils/Time.h"
#include "mathsfury/Maths.h"
#include "../Camera.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef PLATFORM_PS3
#include <sysmodule/sysmodule.h>
#include <sys/process.h>
#include <sysutil/sysutil.h>
#include <io/pad.h>
#else // PLATFORM_PS3
#include <GLFW/glfw3.h>
#endif // !PLATFORM_PS3

struct SpikeVertex_t
{
	CVector3 m_Position;
	CVector3 m_Normal;

	SpikeVertex_t() :
		m_Position(0.0f, 0.0f, 0.0f),
		m_Normal(0.0f, 1.0f, 0.0f)
	{
	}

	SpikeVertex_t(const CVector3& position, const CVector3& normal) :
		m_Position(position),
		m_Normal(normal)
	{
	}
};

struct SpikeInstance_t
{
	float32 m_Row0[4];
	float32 m_Row1[4];
	float32 m_Row2[4];
};

static const int32 s_CubeVertexCount = 24;
static const int32 s_CubeIndexCount = 36;
static const int32 s_SphereSegments = 16;
static const int32 s_SphereRings = 12;
static const int32 s_SphereVertexCount =
	(s_SphereRings + 1) * (s_SphereSegments + 1);
static const int32 s_SphereIndexCount = s_SphereRings * s_SphereSegments * 6;
static const int32 s_TotalVertexCount = s_CubeVertexCount + s_SphereVertexCount;
static const int32 s_TotalIndexCount = s_CubeIndexCount + s_SphereIndexCount;
static const int32 s_CubeInstanceCount = 1500;
static const int32 s_SphereInstanceCount = 1024;
static const int32 s_TotalInstanceCount =
	s_CubeInstanceCount + s_SphereInstanceCount;


static uint32 GetNeededCopies(uint32 instanceCount)
{
	const uint32 drawInstanceCount = instanceCount < 1024 ? instanceCount : 1024;
	uint32 copies = 1;
	while (copies < drawInstanceCount)
	{
		copies <<= 1;
	}

	return copies;
}

static uint32 GetReplicatedIndexBytes()
{
	const uint32 cubeCopies = GetNeededCopies(uint32(s_CubeInstanceCount));
	const uint32 cubeBytes = cubeCopies *
		uint32(s_CubeIndexCount) *
		(uint64(cubeCopies) * uint32(s_CubeVertexCount) <= 65536 ? 2 : 4);
	const uint32 sphereCopies =
		GetNeededCopies(uint32(s_SphereInstanceCount / 2));
	const uint32 sphereBytes = sphereCopies *
		uint32(s_SphereIndexCount) *
		(uint64(sphereCopies) * uint32(s_SphereVertexCount) <= 65536 ? 2 : 4);

	return cubeBytes + sphereBytes;
}

int32 RunInstancedExample(
	CWindowManager& windowManager,
	IRenderer* pRenderer,
	IWindow* pWindow,
	const WindowConfig_t& windowConfig)
{
	bool isRunning = true;
	bool hasPrinted = false;

	CTime::Init();

	ShaderProgramHandle hShaderProgram = pRenderer->CreateShaderProgram(
		"ExampleInstanced");
	if (hShaderProgram == 0)
	{
		Error("[Instanced] Failed to create shader program\n");

		return 1;
	}

	static SpikeVertex_t vertices[s_TotalVertexCount];
	static uint16 indices[s_TotalIndexCount];

	const float32 cubeHalf = 0.5f;
	const CVector3 faceNormals[6] = {
		CVector3(0.0f, 0.0f, 1.0f),
		CVector3(0.0f, 0.0f, -1.0f),
		CVector3(1.0f, 0.0f, 0.0f),
		CVector3(-1.0f, 0.0f, 0.0f),
		CVector3(0.0f, 1.0f, 0.0f),
		CVector3(0.0f, -1.0f, 0.0f)
	};
	const float32 faceCorners[6][4][3] = {
		{
			{ -cubeHalf, -cubeHalf, cubeHalf },
			{ cubeHalf, -cubeHalf, cubeHalf },
			{ cubeHalf, cubeHalf, cubeHalf },
			{ -cubeHalf, cubeHalf, cubeHalf }
		},
		{
			{ cubeHalf, -cubeHalf, -cubeHalf },
			{ -cubeHalf, -cubeHalf, -cubeHalf },
			{ -cubeHalf, cubeHalf, -cubeHalf },
			{ cubeHalf, cubeHalf, -cubeHalf }
		},
		{
			{ cubeHalf, -cubeHalf, cubeHalf },
			{ cubeHalf, -cubeHalf, -cubeHalf },
			{ cubeHalf, cubeHalf, -cubeHalf },
			{ cubeHalf, cubeHalf, cubeHalf }
		},
		{
			{ -cubeHalf, -cubeHalf, -cubeHalf },
			{ -cubeHalf, -cubeHalf, cubeHalf },
			{ -cubeHalf, cubeHalf, cubeHalf },
			{ -cubeHalf, cubeHalf, -cubeHalf }
		},
		{
			{ -cubeHalf, cubeHalf, cubeHalf },
			{ cubeHalf, cubeHalf, cubeHalf },
			{ cubeHalf, cubeHalf, -cubeHalf },
			{ -cubeHalf, cubeHalf, -cubeHalf }
		},
		{
			{ -cubeHalf, -cubeHalf, -cubeHalf },
			{ cubeHalf, -cubeHalf, -cubeHalf },
			{ cubeHalf, -cubeHalf, cubeHalf },
			{ -cubeHalf, -cubeHalf, cubeHalf }
		}
	};

	int32 vertexPos = 0;
	int32 indexPos = 0;
	for (int32 face = 0; face < 6; face++)
	{
		for (int32 corner = 0; corner < 4; corner++)
		{
			vertices[vertexPos++] = SpikeVertex_t(
				CVector3(
					faceCorners[face][corner][0],
					faceCorners[face][corner][1],
					faceCorners[face][corner][2]),
				faceNormals[face]);
		}

		const int32 base = face * 4;
		indices[indexPos++] = uint16(base);
		indices[indexPos++] = uint16(base + 1);
		indices[indexPos++] = uint16(base + 2);
		indices[indexPos++] = uint16(base);
		indices[indexPos++] = uint16(base + 2);
		indices[indexPos++] = uint16(base + 3);
	}

	const float32 sphereRadius = 0.45f;
	for (int32 ring = 0; ring <= s_SphereRings; ring++)
	{
		const float32 theta = float32(ring) * CMaths::PI /
			float32(s_SphereRings);
		const float32 sinTheta = sinf(theta);
		const float32 cosTheta = cosf(theta);
		for (int32 seg = 0; seg <= s_SphereSegments; seg++)
		{
			const float32 phi = float32(seg) * 2.0f * CMaths::PI /
				float32(s_SphereSegments);
			const CVector3 direction(
				sinTheta * cosf(phi),
				cosTheta,
				sinTheta * sinf(phi));
			vertices[vertexPos++] = SpikeVertex_t(
				direction * sphereRadius,
				direction);
		}
	}

	for (int32 ring = 0; ring < s_SphereRings; ring++)
	{
		for (int32 seg = 0; seg < s_SphereSegments; seg++)
		{
			const int32 current = ring * (s_SphereSegments + 1) + seg;
			const int32 next = current + s_SphereSegments + 1;
			indices[indexPos++] = uint16(current);
			indices[indexPos++] = uint16(next);
			indices[indexPos++] = uint16(current + 1);
			indices[indexPos++] = uint16(current + 1);
			indices[indexPos++] = uint16(next);
			indices[indexPos++] = uint16(next + 1);
		}
	}

	static SpikeInstance_t instances[s_TotalInstanceCount];

	const int32 gridCols[2] = { 50, 32 };
	const int32 gridRows[2] = { 30, 32 };
	const int32 instanceCounts[2] = {
		s_CubeInstanceCount,
		s_SphereInstanceCount
	};
	const int32 instanceOffsets[2] = { 0, s_CubeInstanceCount };
	const float32 centersX[2] = { -24.0f, 20.0f };
	const float32 spacings[2] = { 0.9f, 1.0f };
	const float32 baseScales[2] = { 0.75f, 1.0f };
	for (int32 group = 0; group < 2; group++)
	{
		const int32 cols = gridCols[group];
		const int32 rows = gridRows[group];
		const int32 count = instanceCounts[group];
		const float32 centerX = centersX[group];
		const float32 spacing = spacings[group];
		const float32 baseScale = baseScales[group];
		for (int32 i = 0; i < count; i++)
		{
			const int32 col = i % cols;
			const int32 row = i / cols;
			const float32 posX = centerX +
				(float32(col) - float32(cols - 1) * 0.5f) * spacing;
			const float32 posZ =
				(float32(row) - float32(rows - 1) * 0.5f) * spacing;
			const float32 variation =
				float32((i * 37 + group * 17) % 10) / 10.0f;
			const float32 scale = baseScale * (0.85f + 0.3f * variation);
			const float32 yaw = float32(col) * 0.13f + float32(row) * 0.07f;
			const float32 posY = scale * 0.55f;
			const float32 cosYaw = cosf(yaw);
			const float32 sinYaw = sinf(yaw);

			SpikeInstance_t& instance =
				instances[instanceOffsets[group] + i];
			instance.m_Row0[0] = cosYaw * scale;
			instance.m_Row0[1] = 0.0f;
			instance.m_Row0[2] = sinYaw * scale;
			instance.m_Row0[3] = posX;
			instance.m_Row1[0] = 0.0f;
			instance.m_Row1[1] = scale;
			instance.m_Row1[2] = 0.0f;
			instance.m_Row1[3] = posY;
			instance.m_Row2[0] = -sinYaw * scale;
			instance.m_Row2[1] = 0.0f;
			instance.m_Row2[2] = cosYaw * scale;
			instance.m_Row2[3] = posZ;
		}
	}

	BufferHandle hVertexBuffer = pRenderer->CreateVertexBuffer(
		vertices,
		sizeof(vertices),
		BufferUsage_t::Static);
	BufferHandle hIndexBuffer = pRenderer->CreateIndexBuffer(
		indices,
		sizeof(indices),
		IndexFormat_t::UInt16,
		BufferUsage_t::Static);
	BufferHandle hInstanceBuffer = pRenderer->CreateVertexBuffer(
		instances,
		sizeof(instances),
		BufferUsage_t::Static);
	BufferHandle hConstantBuffer = pRenderer->CreateConstantBuffer(
		sizeof(CMatrix4),
		BufferUsage_t::Dynamic);

	UniformBlockLayout_t viewProjectionLayout;
	viewProjectionLayout.m_UniformNames.AddToTail("ViewProjection");
	viewProjectionLayout.m_Binding = 0;
	viewProjectionLayout.m_Size = sizeof(CMatrix4);
	UniformBlockLayoutHandle hViewProjectionLayout =
		pRenderer->CreateUniformBlockLayout(viewProjectionLayout);

	CVertexLayout vertexLayout;
	vertexLayout.AddAttribute(
		"position",
		uint32(VertexFormat_t::Float3),
		0,
		VertexSemantic_t::Position);
	vertexLayout.AddAttribute(
		"normal",
		uint32(VertexFormat_t::Float3),
		sizeof(CVector3),
		VertexSemantic_t::Normal);
	vertexLayout.SetStride(sizeof(SpikeVertex_t));

	CVertexLayout instanceLayout;
	instanceLayout.AddAttribute(
		"instanceRow0",
		uint32(VertexFormat_t::Float4),
		0,
		VertexSemantic_t::TexCoord2);
	instanceLayout.AddAttribute(
		"instanceRow1",
		uint32(VertexFormat_t::Float4),
		sizeof(float32) * 4,
		VertexSemantic_t::TexCoord3);
	instanceLayout.AddAttribute(
		"instanceRow2",
		uint32(VertexFormat_t::Float4),
		sizeof(float32) * 8,
		VertexSemantic_t::TexCoord4);
	instanceLayout.SetStride(sizeof(SpikeInstance_t));

	CCamera camera;
	camera.m_Position = CVector3(0.0f, 47.0f, 56.0f);
	const CMatrix4 viewMatrix = CMaths::LookAt(
		camera.m_Position,
		CVector3(0.0f, 0.0f, 0.0f),
		CVector3(0.0f, 1.0f, 0.0f));
	const CMatrix4 projectionMatrix = CMaths::Perspective(
		50.0f,
		windowConfig.m_AspectRatio,
		0.1f,
		500.0f);
	const CMatrix4 viewProjection = projectionMatrix * viewMatrix;

	pRenderer->SetCullMode(CullMode_t::None);

	while (isRunning)
	{
		pWindow->PollEvents();
		if (pWindow->ShouldClose())
		{
			isRunning = false;
		}

		CTime::Update();

		pRenderer->BeginFrame();
		pRenderer->Clear(ClearAll, CColor(0.05f, 0.05f, 0.08f, 1.0f), 1.0f, 0);
		pRenderer->SetFullViewport();
		pRenderer->UpdateBuffer(
			hConstantBuffer,
			&viewProjection,
			sizeof(CMatrix4),
			0);

		pRenderer->SetShaderProgram(hShaderProgram);
		pRenderer->SetConstantBuffer(
			hConstantBuffer,
			hViewProjectionLayout,
			0,
			ShaderStageVertex);
		pRenderer->SetVertexBuffer(
			hVertexBuffer,
			0,
			vertexLayout.GetStride(),
			0,
			&vertexLayout);
		pRenderer->SetIndexBuffer(hIndexBuffer);

		pRenderer->DrawIndexedInstanced(
			uint32(s_CubeIndexCount),
			0,
			0,
			uint32(s_CubeVertexCount),
			hInstanceBuffer,
			0,
			uint32(s_CubeInstanceCount),
			instanceLayout);
		pRenderer->DrawIndexedInstanced(
			uint32(s_SphereIndexCount),
			uint32(s_CubeIndexCount),
			s_CubeVertexCount,
			uint32(s_SphereVertexCount),
			hInstanceBuffer,
			uint32(s_CubeInstanceCount),
			uint32(s_SphereInstanceCount / 2),
			instanceLayout);
		pRenderer->DrawIndexedInstanced(
			uint32(s_SphereIndexCount),
			uint32(s_CubeIndexCount),
			s_CubeVertexCount,
			uint32(s_SphereVertexCount),
			hInstanceBuffer,
			uint32(s_CubeInstanceCount + s_SphereInstanceCount / 2),
			uint32(s_SphereInstanceCount / 2),
			instanceLayout);

		pRenderer->EndFrame();

		if (!hasPrinted)
		{
			hasPrinted = true;
			const RendererStats_t& stats = pRenderer->GetStats();
			const RendererMemoryStats_t memoryStats =
				pRenderer->GetMemoryStats();
			printf(
				"[Instanced] draws=%llu triangles=%llu "
				"instances=%d replicatedIndexBytes=%u bufferBytes=%llu\n",
				static_cast<unsigned long long>(stats.m_DrawCalls),
				static_cast<unsigned long long>(stats.m_Triangles),
				s_TotalInstanceCount,
				GetReplicatedIndexBytes(),
				static_cast<unsigned long long>(
					memoryStats.m_BufferBytes));
			fflush(stdout);
		}
	}

	pRenderer->DestroyBuffer(hVertexBuffer);
	pRenderer->DestroyBuffer(hIndexBuffer);
	pRenderer->DestroyBuffer(hInstanceBuffer);
	pRenderer->DestroyBuffer(hConstantBuffer);
	pRenderer->DestroyShaderProgram(hShaderProgram);

	return 0;
}
