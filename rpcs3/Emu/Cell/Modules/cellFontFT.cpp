#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

#include "cellFontFT.h"

LOG_CHANNEL(cellFontFT);

error_code cellFontInitLibraryFreeTypeWithRevision(ppu_thread& ppu, u64 revisionFlags, vm::ptr<CellFontLibraryConfigFT> config, vm::pptr<CellFontLibrary> lib)
{
	cellFontFT.todo("cellFontInitLibraryFreeTypeWithRevision(revisionFlags=0x%llx, config=*0x%x, lib=**0x%x)", revisionFlags, config, lib);

	if (!lib)
	{
		return CELL_FONT_ERROR_INVALID_PARAMETER;
	}

	*lib = {};

	if (!config)
	{
		return CELL_FONT_ERROR_INVALID_PARAMETER;
	}

	if (false) // TODO
	{
		return CELL_FONT_ERROR_UNINITIALIZED;
	}

	ppu.state += cpu_flag::wait;

	lib->set(vm::alloc(sizeof(CellFontLibrary), vm::main));

	ppu.check_state();

	return CELL_OK;
}

error_code cellFontInitLibraryFreeType(ppu_thread& ppu, vm::ptr<CellFontLibraryConfigFT> config, vm::pptr<CellFontLibrary> lib)
{
	cellFontFT.todo("cellFontInitLibraryFreeType(config=*0x%x, lib=**0x%x)", config, lib);

	uint64_t revisionFlags = 0LL;
	//cellFontFTGetStubRevisionFlags(&revisionFlags);
	return cellFontInitLibraryFreeTypeWithRevision(ppu, revisionFlags, config, lib);
}

void cellFontFTGetRevisionFlags(vm::ptr<u64> revisionFlags)
{
	cellFontFT.notice("cellFontFTGetRevisionFlags(revisionFlags=*0x%x)", revisionFlags);

	if (revisionFlags)
	{
		*revisionFlags = 0x43;
	}
}

error_code cellFontFTGetInitializedRevisionFlags(vm::ptr<u64> revisionFlags)
{
	cellFontFT.notice("cellFontFTGetInitializedRevisionFlags(revisionFlags=*0x%x)", revisionFlags);

	if (!revisionFlags)
	{
		return CELL_FONT_ERROR_INVALID_PARAMETER;
	}

	if (false) // TODO
	{
		return CELL_FONT_ERROR_UNINITIALIZED;
	}

	//*revisionFlags = something; // TODO

	return CELL_OK;
}

error_code FTCacheStream_CacheEnd()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTCacheStream_CacheInit()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTCacheStream_CalcCacheIndexSize()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTCacheStream_End()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTCacheStream_Init()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_Close()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_FontFamilyName()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_FontStyleName()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetAscender()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetBoundingBoxHeight()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetBoundingBoxMaxX()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetBoundingBoxMaxY()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetBoundingBoxMinX()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetBoundingBoxMinY()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetBoundingBoxWidth()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetCompositeCodes()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetGlyphImage()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetGlyphMetrics()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetKerning()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetMaxHorizontalAdvance()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetMaxVerticalAdvance()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetRenderBufferSize()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetRenderEffectSlant()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetRenderEffectWeight()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetRenderScale()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetRenderScalePixel()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetRenderScalePoint()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_SetCompositeCodes()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_SetRenderEffectSlant()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_SetRenderEffectWeight()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_SetRenderScalePixel()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_SetRenderScalePoint()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTManager_CloseFace()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTManager_Done_FreeType()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTManager_Init_FreeType()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTManager_OpenFileFace()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTManager_OpenMemFace()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTManager_OpenStreamFace()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTManager_SetFontOpenMode()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_FT_Face()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_FT_Memory()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetDescender()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetEffectAdditionalHeight()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GetEffectAdditionalWidth()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_GlyphMetrics()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_IsOnMemory()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTFaceH_SelectCharMap()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTManager_FT_Memory()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_Adjust()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_End()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_GetRenderMetrics()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_Init()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_Release()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_RenderGlyphImage()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_RenderGlyphImageVertical()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_Reset()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_SetupByScalePixel()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderBuf_SetupByScalePoint()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderSurface_Init()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code FTRenderSurface_SetSissorRect()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code Struct_FTRenderBuf()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_07355636()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_075EF847()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_0BF00483()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_0E6F7369()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_0FAC1256()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_1C9C4D04()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_1D8D330B()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_24A63186()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_2C327632()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_32AB10BC()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_407A3F34()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_40DCBC8D()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_42A0789F()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_4FBE1CB3()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_5EAA5C26()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_70B52CD6()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_75960E0C()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_8373BD2D()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_862012C4()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_94D3415E()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_9AB05121()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_A52C0070()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_A595A0A4()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_B5017E5B()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_B97EC10D()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_BC7553F5()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_BD8EA1CD()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_C1CCB950()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_D0762FD3()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_D5006F80()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_D5637FCF()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_DBF3D33F()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_DC6F1924()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_E3E2108A()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_EC40D9CE()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_EDB917D4()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

error_code cellFontFT_F3A32EBF()
{
	UNIMPLEMENTED_FUNC(cellFontFT);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellFontFT)("cellFontFT", []()
{
	REG_FUNC(cellFontFT, cellFontInitLibraryFreeType);
	REG_FUNC(cellFontFT, cellFontInitLibraryFreeTypeWithRevision);
	REG_FUNC(cellFontFT, cellFontFTGetRevisionFlags);
	REG_FUNC(cellFontFT, cellFontFTGetInitializedRevisionFlags);

	REG_FUNC(cellFontFT, FTCacheStream_CacheEnd);
	REG_FUNC(cellFontFT, FTCacheStream_CacheInit);
	REG_FUNC(cellFontFT, FTCacheStream_CalcCacheIndexSize);
	REG_FUNC(cellFontFT, FTCacheStream_End);
	REG_FUNC(cellFontFT, FTCacheStream_Init);

	REG_FUNC(cellFontFT, FTFaceH_Close);
	REG_FUNC(cellFontFT, FTFaceH_FontFamilyName);
	REG_FUNC(cellFontFT, FTFaceH_FontStyleName);
	REG_FUNC(cellFontFT, FTFaceH_GetAscender);
	REG_FUNC(cellFontFT, FTFaceH_GetBoundingBoxHeight);
	REG_FUNC(cellFontFT, FTFaceH_GetBoundingBoxMaxX);
	REG_FUNC(cellFontFT, FTFaceH_GetBoundingBoxMaxY);
	REG_FUNC(cellFontFT, FTFaceH_GetBoundingBoxMinX);
	REG_FUNC(cellFontFT, FTFaceH_GetBoundingBoxMinY);
	REG_FUNC(cellFontFT, FTFaceH_GetBoundingBoxWidth);
	REG_FUNC(cellFontFT, FTFaceH_GetCompositeCodes);
	REG_FUNC(cellFontFT, FTFaceH_GetGlyphImage);
	REG_FUNC(cellFontFT, FTFaceH_GetGlyphMetrics);
	REG_FUNC(cellFontFT, FTFaceH_GetKerning);
	REG_FUNC(cellFontFT, FTFaceH_GetMaxHorizontalAdvance);
	REG_FUNC(cellFontFT, FTFaceH_GetMaxVerticalAdvance);
	REG_FUNC(cellFontFT, FTFaceH_GetRenderBufferSize);
	REG_FUNC(cellFontFT, FTFaceH_GetRenderEffectSlant);
	REG_FUNC(cellFontFT, FTFaceH_GetRenderEffectWeight);
	REG_FUNC(cellFontFT, FTFaceH_GetRenderScale);
	REG_FUNC(cellFontFT, FTFaceH_GetRenderScalePixel);
	REG_FUNC(cellFontFT, FTFaceH_GetRenderScalePoint);
	REG_FUNC(cellFontFT, FTFaceH_SetCompositeCodes);
	REG_FUNC(cellFontFT, FTFaceH_SetRenderEffectSlant);
	REG_FUNC(cellFontFT, FTFaceH_SetRenderEffectWeight);
	REG_FUNC(cellFontFT, FTFaceH_SetRenderScalePixel);
	REG_FUNC(cellFontFT, FTFaceH_SetRenderScalePoint);

	REG_FUNC(cellFontFT, FTManager_CloseFace);
	REG_FUNC(cellFontFT, FTManager_Done_FreeType);
	REG_FUNC(cellFontFT, FTManager_Init_FreeType);
	REG_FUNC(cellFontFT, FTManager_OpenFileFace);
	REG_FUNC(cellFontFT, FTManager_OpenMemFace);
	REG_FUNC(cellFontFT, FTManager_OpenStreamFace);
	REG_FUNC(cellFontFT, FTManager_SetFontOpenMode);
	REG_FUNC(cellFontFT, FTFaceH_FT_Face);
	REG_FUNC(cellFontFT, FTFaceH_FT_Memory);
	REG_FUNC(cellFontFT, FTFaceH_GetDescender);
	REG_FUNC(cellFontFT, FTFaceH_GetEffectAdditionalHeight);
	REG_FUNC(cellFontFT, FTFaceH_GetEffectAdditionalWidth);
	REG_FUNC(cellFontFT, FTFaceH_GlyphMetrics);
	REG_FUNC(cellFontFT, FTFaceH_IsOnMemory);
	REG_FUNC(cellFontFT, FTFaceH_SelectCharMap);
	REG_FUNC(cellFontFT, FTManager_FT_Memory);
	REG_FUNC(cellFontFT, FTRenderBuf_Adjust);
	REG_FUNC(cellFontFT, FTRenderBuf_End);
	REG_FUNC(cellFontFT, FTRenderBuf_GetRenderMetrics);
	REG_FUNC(cellFontFT, FTRenderBuf_Init);
	REG_FUNC(cellFontFT, FTRenderBuf_Release);
	REG_FUNC(cellFontFT, FTRenderBuf_RenderGlyphImage);
	REG_FUNC(cellFontFT, FTRenderBuf_RenderGlyphImageVertical);
	REG_FUNC(cellFontFT, FTRenderBuf_Reset);
	REG_FUNC(cellFontFT, FTRenderBuf_SetupByScalePixel);
	REG_FUNC(cellFontFT, FTRenderBuf_SetupByScalePoint);
	REG_FUNC(cellFontFT, FTRenderSurface_Init);
	REG_FUNC(cellFontFT, FTRenderSurface_SetSissorRect);
	REG_FUNC(cellFontFT, Struct_FTRenderBuf);
	REG_FNID(cellFontFT, 0x07355636, cellFontFT_07355636);
	REG_FNID(cellFontFT, 0x075EF847, cellFontFT_075EF847);
	REG_FNID(cellFontFT, 0x0BF00483, cellFontFT_0BF00483);
	REG_FNID(cellFontFT, 0x0E6F7369, cellFontFT_0E6F7369);
	REG_FNID(cellFontFT, 0x0FAC1256, cellFontFT_0FAC1256);
	REG_FNID(cellFontFT, 0x1C9C4D04, cellFontFT_1C9C4D04);
	REG_FNID(cellFontFT, 0x1D8D330B, cellFontFT_1D8D330B);
	REG_FNID(cellFontFT, 0x24A63186, cellFontFT_24A63186);
	REG_FNID(cellFontFT, 0x2C327632, cellFontFT_2C327632);
	REG_FNID(cellFontFT, 0x32AB10BC, cellFontFT_32AB10BC);
	REG_FNID(cellFontFT, 0x407A3F34, cellFontFT_407A3F34);
	REG_FNID(cellFontFT, 0x40DCBC8D, cellFontFT_40DCBC8D);
	REG_FNID(cellFontFT, 0x42A0789F, cellFontFT_42A0789F);
	REG_FNID(cellFontFT, 0x4FBE1CB3, cellFontFT_4FBE1CB3);
	REG_FNID(cellFontFT, 0x5EAA5C26, cellFontFT_5EAA5C26);
	REG_FNID(cellFontFT, 0x70B52CD6, cellFontFT_70B52CD6);
	REG_FNID(cellFontFT, 0x75960E0C, cellFontFT_75960E0C);
	REG_FNID(cellFontFT, 0x8373BD2D, cellFontFT_8373BD2D);
	REG_FNID(cellFontFT, 0x862012C4, cellFontFT_862012C4);
	REG_FNID(cellFontFT, 0x94D3415E, cellFontFT_94D3415E);
	REG_FNID(cellFontFT, 0x9AB05121, cellFontFT_9AB05121);
	REG_FNID(cellFontFT, 0xA52C0070, cellFontFT_A52C0070);
	REG_FNID(cellFontFT, 0xA595A0A4, cellFontFT_A595A0A4);
	REG_FNID(cellFontFT, 0xB5017E5B, cellFontFT_B5017E5B);
	REG_FNID(cellFontFT, 0xB97EC10D, cellFontFT_B97EC10D);
	REG_FNID(cellFontFT, 0xBC7553F5, cellFontFT_BC7553F5);
	REG_FNID(cellFontFT, 0xBD8EA1CD, cellFontFT_BD8EA1CD);
	REG_FNID(cellFontFT, 0xC1CCB950, cellFontFT_C1CCB950);
	REG_FNID(cellFontFT, 0xD0762FD3, cellFontFT_D0762FD3);
	REG_FNID(cellFontFT, 0xD5006F80, cellFontFT_D5006F80);
	REG_FNID(cellFontFT, 0xD5637FCF, cellFontFT_D5637FCF);
	REG_FNID(cellFontFT, 0xDBF3D33F, cellFontFT_DBF3D33F);
	REG_FNID(cellFontFT, 0xDC6F1924, cellFontFT_DC6F1924);
	REG_FNID(cellFontFT, 0xE3E2108A, cellFontFT_E3E2108A);
	REG_FNID(cellFontFT, 0xEC40D9CE, cellFontFT_EC40D9CE);
	REG_FNID(cellFontFT, 0xEDB917D4, cellFontFT_EDB917D4);
	REG_FNID(cellFontFT, 0xF3A32EBF, cellFontFT_F3A32EBF);
});
