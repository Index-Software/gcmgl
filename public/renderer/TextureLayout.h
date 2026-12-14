//===----------------------------------------------------------------------===//
//
// Part of the gcmgl, under the MIT License.
// See LICENSE for license information.
// SPDX-License-Identifier: MIT
//
//===----------------------------------------------------------------------===//

#ifndef TEXTURE_LAYOUT_H
#define TEXTURE_LAYOUT_H

#pragma once

#include "platform.h"

struct TextureFormat_t
{
	enum Enum
	{
		R8,
		RG8,
		RGB8,
		RGBA8,
		SRGBA8,
		R16F,
		RG16F,
		RGB16F,
		RGBA16F,
		R32F,
		RG32F,
		RGB32F,
		RGBA32F,
		Depth16,
		Depth24,
		Depth32F,
		Depth24Stencil8,
		ARGB8,
		SARGB8,
		BC1,
		SBC1,
		BC3,
		SBC3
	};
};

struct TextureKind_t
{
	enum Enum
	{
		Texture2D,
		Cube
	};
};

struct TextureDesc_t
{
	TextureKind_t::Enum m_Kind;
	TextureFormat_t::Enum m_Format;
	uint32 m_Width;
	uint32 m_Height;
	uint32 m_MipCount;

	TextureDesc_t() :
		m_Kind(TextureKind_t::Texture2D),
		m_Format(TextureFormat_t::ARGB8),
		m_Width(0),
		m_Height(0),
		m_MipCount(1)
	{
	}
};

class CTextureLayout
{
public:
	static const uint32 s_TextureFaceAlignment = 128;
	static const uint32 s_MaxTextureSize = 4096;

	static uint32 GetMipLevelSize(uint32 size, uint32 level)
	{
		const uint32 levelSize = size >> level;

		return levelSize > 0 ? levelSize : 1;
	}

	static bool CanGenerateMips(TextureFormat_t::Enum format)
	{
		return format == TextureFormat_t::RGB8 ||
			format == TextureFormat_t::RGBA8 ||
			format == TextureFormat_t::SRGBA8;
	}

	static uint32 GetFullMipCount(uint32 width, uint32 height)
	{
		uint32 size = width > height ? width : height;
		uint32 count = 1;
		while (size > 1)
		{
			size >>= 1;
			count++;
		}

		return count;
	}

	static bool IsCompressedFormat(TextureFormat_t::Enum format)
	{
		return format == TextureFormat_t::BC1 ||
			format == TextureFormat_t::SBC1 ||
			format == TextureFormat_t::BC3 ||
			format == TextureFormat_t::SBC3;
	}

	static bool IsSRGBFormat(TextureFormat_t::Enum format)
	{
		return format == TextureFormat_t::SRGBA8 ||
			format == TextureFormat_t::SARGB8 ||
			format == TextureFormat_t::SBC1 ||
			format == TextureFormat_t::SBC3;
	}

	static bool IsPayloadFormat(TextureFormat_t::Enum format)
	{
		return format == TextureFormat_t::ARGB8 ||
			format == TextureFormat_t::SARGB8 ||
			IsCompressedFormat(format);
	}

	static uint32 GetTextureLevelByteSize(
		TextureFormat_t::Enum format,
		uint32 width,
		uint32 height,
		uint32 level)
	{
		const uint32 levelWidth = GetMipLevelSize(width, level);
		const uint32 levelHeight = GetMipLevelSize(height, level);
		if (!IsCompressedFormat(format))
		{
			return levelWidth * levelHeight * 4;
		}

		const uint32 blockSize =
			(format == TextureFormat_t::BC1 ||
			format == TextureFormat_t::SBC1) ? 8 : 16;

		return ((levelWidth + 3) / 4) * ((levelHeight + 3) / 4) * blockSize;
	}

	static uint32 GetTextureFaceByteSize(const TextureDesc_t& desc)
	{
		uint32 faceSize = 0;
		for (uint32 level = 0; level < desc.m_MipCount; level++)
		{
			faceSize += GetTextureLevelByteSize(
				desc.m_Format,
				desc.m_Width,
				desc.m_Height,
				level);
		}

		return faceSize;
	}

	static uint32 GetTextureFaceStride(const TextureDesc_t& desc)
	{
		return (GetTextureFaceByteSize(desc) + s_TextureFaceAlignment - 1) &
			~(s_TextureFaceAlignment - 1);
	}

	static uint32 GetTexturePayloadByteSize(const TextureDesc_t& desc)
	{
		const uint32 faces = desc.m_Kind == TextureKind_t::Cube ? 6 : 1;

		return (faces - 1) * GetTextureFaceStride(desc) +
			GetTextureFaceByteSize(desc);
	}
};

#endif // TEXTURE_LAYOUT_H