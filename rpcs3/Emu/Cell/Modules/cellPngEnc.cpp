#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"
#include "Emu/IdManager.h"
#include "cellPngEnc.h"

LOG_CHANNEL(cellPngEnc);

template <>
void fmt_class_string<CellPngEncError>::format(std::string& out, u64 arg)
{
	format_enum(out, arg, [](CellPngEncError value)
	{
		switch (value)
		{
		STR_CASE(CELL_PNGENC_ERROR_ARG);
		STR_CASE(CELL_PNGENC_ERROR_SEQ);
		STR_CASE(CELL_PNGENC_ERROR_BUSY);
		STR_CASE(CELL_PNGENC_ERROR_EMPTY);
		STR_CASE(CELL_PNGENC_ERROR_RESET);
		STR_CASE(CELL_PNGENC_ERROR_FATAL);
		STR_CASE(CELL_PNGENC_ERROR_STREAM_ABORT);
		STR_CASE(CELL_PNGENC_ERROR_STREAM_SKIP);
		STR_CASE(CELL_PNGENC_ERROR_STREAM_OVERFLOW);
		STR_CASE(CELL_PNGENC_ERROR_STREAM_FILE_OPEN);
		}

		return unknown;
	});
}

struct png_encoder
{
	shared_mutex mutex;
	CellPngEncConfig config{};
	CellPngEncResource resource{};
	CellPngEncResourceEx resourceEx{};
};

bool check_config(vm::cptr<CellPngEncConfig> config)
{
	if (!config ||
		config->maxWidth == 0u || config->maxWidth > 1000000u ||
		config->maxHeight == 0u || config->maxHeight > 1000000u ||
		(config->maxBitDepth != 8u && config->maxBitDepth != 16u) ||
		static_cast<s32>(config->addMemSize) < 0 ||
		config->exParamNum != 0u)
	{
		return false;
	}

	return true;
}

u32 get_mem_size(vm::cptr<CellPngEncConfig> config)
{
	return config->addMemSize
		+ (config->enableSpu ? 0x78200 : 0x47a00)
		+ (config->maxBitDepth >> 1) * config->maxWidth * 7;
}


error_code cellPngEncQueryAttr(vm::cptr<CellPngEncConfig> config, vm::ptr<CellPngEncAttr> attr)
{
	cellPngEnc.todo("cellPngEncQueryAttr(config=*0x%x, attr=*0x%x)", config, attr);

	if (!attr || !check_config(config))
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	const u32 memsize = get_mem_size(config);
	attr->memSize = memsize + 0x1780;
	attr->cmdQueueDepth = 4;
	attr->versionLower = 0;
	attr->versionUpper = 0x270000;

	return CELL_OK;
}

error_code cellPngEncOpen(vm::cptr<CellPngEncConfig> config, vm::cptr<CellPngEncResource> resource, vm::ptr<u32> handle)
{
	cellPngEnc.todo("cellPngEncOpen(config=*0x%x, resource=*0x%x, handle=0x%x)", config, resource, handle);

	if (!handle || !check_config(config) ||
		!resource || !resource->memAddr || !resource->memSize ||
		resource->ppuThreadPriority < 0 || resource->ppuThreadPriority > 0xbff ||
		resource->spuThreadPriority < 0 || resource->ppuThreadPriority > 0xff)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	const u32 required_memsize = get_mem_size(config);

	if (resource->memSize < required_memsize + 0x1780U)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	auto& encoder = g_fxo->get<png_encoder>();
	{
		std::lock_guard lock(encoder.mutex);
		encoder.config = *config;
		encoder.resource = *resource;
	}

	return CELL_OK;
}

error_code cellPngEncOpenEx(vm::cptr<CellPngEncConfig> config, vm::cptr<CellPngEncResourceEx> resource, vm::ptr<u32> handle)
{
	cellPngEnc.todo("cellPngEncOpenEx(config=*0x%x, resourceEx=*0x%x, handle=0x%x)", config, resource, handle);

	if (!handle || !check_config(config) ||
		!resource || !resource->memAddr || !resource->memSize ||
		resource->ppuThreadPriority < 0 || resource->ppuThreadPriority > 0xbff ||
		resource->priority[0] > 15 || resource->priority[1] > 15 ||
		resource->priority[2] > 15 || resource->priority[3] > 15 ||
		resource->priority[4] > 15 || resource->priority[5] > 15 ||
		resource->priority[6] > 15 || resource->priority[7] > 15)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	const u32 required_memsize = get_mem_size(config);

	if (resource->memSize < required_memsize + 0x1780U)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	auto& encoder = g_fxo->get<png_encoder>();
	{
		std::lock_guard lock(encoder.mutex);
		encoder.config = *config;
		encoder.resourceEx = *resource;
	}

	return CELL_OK;
}

error_code cellPngEncClose(u32 handle)
{
	cellPngEnc.todo("cellPngEncClose(handle=0x%x)", handle);

	if (!handle)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	return CELL_OK;
}

error_code cellPngEncWaitForInput(u32 handle, b8 block)
{
	cellPngEnc.todo("cellPngEncWaitForInput(handle=0x%x, block=%d)", handle, block);

	if (!handle)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	return CELL_OK;
}

error_code cellPngEncEncodePicture(u32 handle, vm::cptr<CellPngEncPicture> picture, vm::cptr<CellPngEncEncodeParam> encodeParam, vm::cptr<CellPngEncOutputParam> outputParam)
{
	cellPngEnc.todo("cellPngEncEncodePicture(handle=0x%x, picture=*0x%x, encodeParam=*0x%x, outputParam=*0x%x)", handle, picture, encodeParam, outputParam);

	if (!handle || !picture || !picture->width || !picture->height ||
		(picture->packedPixel && picture->bitDepth >= 8) ||
		!picture->pictureAddr || picture->colorSpace > CELL_PNGENC_COLOR_SPACE_ARGB)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	auto& encoder = g_fxo->get<png_encoder>();
	{
		std::lock_guard lock(encoder.mutex);

		if (picture->width > encoder.config.maxWidth ||
			picture->height > encoder.config.maxHeight ||
			picture->bitDepth > encoder.config.maxBitDepth)
		{
			return CELL_PNGENC_ERROR_ARG;
		}
	}

	return CELL_OK;
}

error_code cellPngEncWaitForOutput(u32 handle, vm::ptr<u32> streamInfoNum, b8 block)
{
	cellPngEnc.todo("cellPngEncWaitForOutput(handle=0x%x, streamInfoNum=*0x%x, block=%d)", handle, streamInfoNum, block);

	if (!handle || !streamInfoNum)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	return CELL_OK;
}

error_code cellPngEncGetStreamInfo(u32 handle, vm::ptr<CellPngEncStreamInfo> streamInfo)
{
	cellPngEnc.todo("cellPngEncGetStreamInfo(handle=0x%x, streamInfo=*0x%x)", handle, streamInfo);

	if (!handle || !streamInfo)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	return CELL_OK;
}

error_code cellPngEncReset(u32 handle)
{
	cellPngEnc.todo("cellPngEncReset(handle=0x%x)", handle);

	if (!handle)
	{
		return CELL_PNGENC_ERROR_ARG;
	}

	return CELL_OK;
}

error_code cellPngEncCoreClose()
{
	cellPngEnc.todo("cellPngEncCoreClose()");
	return CELL_OK;
}

error_code cellPngEncCoreCreate()
{
	cellPngEnc.todo("cellPngEncCoreCreate()");
	return CELL_OK;
}

error_code cellPngEncCoreDestroy()
{
	cellPngEnc.todo("cellPngEncCoreDestroy()");
	return CELL_OK;
}

error_code cellPngEncCoreEncodeData()
{
	cellPngEnc.todo("cellPngEncCoreEncodeData()");
	return CELL_OK;
}

error_code cellPngEncCoreExtCreate()
{
	cellPngEnc.todo("cellPngEncCoreExtCreate()");
	return CELL_OK;
}

error_code cellPngEncCoreOpen()
{
	cellPngEnc.todo("cellPngEncCoreOpen()");
	return CELL_OK;
}

error_code cellPngEncCoreOpen2()
{
	cellPngEnc.todo("cellPngEncCoreOpen2()");
	return CELL_OK;
}

error_code cellPngEncCoreWriteHeader()
{
	cellPngEnc.todo("cellPngEncCoreWriteHeader()");
	return CELL_OK;
}

error_code cellPngEnc_151A07D7()
{
	cellPngEnc.todo("cellPngEnc_151A07D7()");
	return CELL_OK;
}

error_code cellPngEnc_17D64665()
{
	cellPngEnc.todo("cellPngEnc_17D64665()");
	return CELL_OK;
}

error_code cellPngEnc_27C15E2E()
{
	cellPngEnc.todo("cellPngEnc_27C15E2E()");
	return CELL_OK;
}

error_code cellPngEnc_40F325FE()
{
	cellPngEnc.todo("cellPngEnc_40F325FE()");
	return CELL_OK;
}

error_code cellPngEnc_5440BFB6()
{
	cellPngEnc.todo("cellPngEnc_5440BFB6()");
	return CELL_OK;
}

error_code cellPngEnc_61B8DCFA()
{
	cellPngEnc.todo("cellPngEnc_61B8DCFA()");
	return CELL_OK;
}

error_code cellPngEnc_73C3C708()
{
	cellPngEnc.todo("cellPngEnc_73C3C708()");
	return CELL_OK;
}

error_code cellPngEnc_8343A1BF()
{
	cellPngEnc.todo("cellPngEnc_8343A1BF()");
	return CELL_OK;
}

error_code cellPngEnc_89BE8E6A()
{
	cellPngEnc.todo("cellPngEnc_89BE8E6A()");
	return CELL_OK;
}

error_code cellPngEnc_ABFF71C8()
{
	cellPngEnc.todo("cellPngEnc_ABFF71C8()");
	return CELL_OK;
}

error_code cellPngEnc_C301A3D6()
{
	cellPngEnc.todo("cellPngEnc_C301A3D6()");
	return CELL_OK;
}

error_code cellPngEnc_D1B63B08()
{
	cellPngEnc.todo("cellPngEnc_D1B63B08()");
	return CELL_OK;
}

error_code cellPngEnc_DA85FF96()
{
	cellPngEnc.todo("cellPngEnc_DA85FF96()");
	return CELL_OK;
}

error_code cellPngEnc_DAF2709F()
{
	cellPngEnc.todo("cellPngEnc_DAF2709F()");
	return CELL_OK;
}

error_code cellPngEnc_E4BBD3DC()
{
	cellPngEnc.todo("cellPngEnc_E4BBD3DC()");
	return CELL_OK;
}

error_code cellPngEnc_E6154656()
{
	cellPngEnc.todo("cellPngEnc_E6154656()");
	return CELL_OK;
}

error_code cellPngEnc_FB4A4BF0()
{
	cellPngEnc.todo("cellPngEnc_FB4A4BF0()");
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellPngEnc)("cellPngEnc", []()
{
	REG_FUNC(cellPngEnc, cellPngEncQueryAttr);
	REG_FUNC(cellPngEnc, cellPngEncOpen);
	REG_FUNC(cellPngEnc, cellPngEncOpenEx);
	REG_FUNC(cellPngEnc, cellPngEncClose);
	REG_FUNC(cellPngEnc, cellPngEncWaitForInput);
	REG_FUNC(cellPngEnc, cellPngEncEncodePicture);
	REG_FUNC(cellPngEnc, cellPngEncWaitForOutput);
	REG_FUNC(cellPngEnc, cellPngEncGetStreamInfo);
	REG_FUNC(cellPngEnc, cellPngEncReset);
	REG_FUNC(cellPngEnc, cellPngEncCoreClose);
	REG_FUNC(cellPngEnc, cellPngEncCoreCreate);
	REG_FUNC(cellPngEnc, cellPngEncCoreDestroy);
	REG_FUNC(cellPngEnc, cellPngEncCoreEncodeData);
	REG_FUNC(cellPngEnc, cellPngEncCoreExtCreate);
	REG_FUNC(cellPngEnc, cellPngEncCoreOpen);
	REG_FUNC(cellPngEnc, cellPngEncCoreOpen2);
	REG_FUNC(cellPngEnc, cellPngEncCoreWriteHeader);
	REG_FNID(cellPngEnc, 0x151A07D7, cellPngEnc_151A07D7);
	REG_FNID(cellPngEnc, 0x17D64665, cellPngEnc_17D64665);
	REG_FNID(cellPngEnc, 0x27C15E2E, cellPngEnc_27C15E2E);
	REG_FNID(cellPngEnc, 0x40F325FE, cellPngEnc_40F325FE);
	REG_FNID(cellPngEnc, 0x5440BFB6, cellPngEnc_5440BFB6);
	REG_FNID(cellPngEnc, 0x61B8DCFA, cellPngEnc_61B8DCFA);
	REG_FNID(cellPngEnc, 0x73C3C708, cellPngEnc_73C3C708);
	REG_FNID(cellPngEnc, 0x8343A1BF, cellPngEnc_8343A1BF);
	REG_FNID(cellPngEnc, 0x89BE8E6A, cellPngEnc_89BE8E6A);
	REG_FNID(cellPngEnc, 0xABFF71C8, cellPngEnc_ABFF71C8);
	REG_FNID(cellPngEnc, 0xC301A3D6, cellPngEnc_C301A3D6);
	REG_FNID(cellPngEnc, 0xD1B63B08, cellPngEnc_D1B63B08);
	REG_FNID(cellPngEnc, 0xDA85FF96, cellPngEnc_DA85FF96);
	REG_FNID(cellPngEnc, 0xDAF2709F, cellPngEnc_DAF2709F);
	REG_FNID(cellPngEnc, 0xE4BBD3DC, cellPngEnc_E4BBD3DC);
	REG_FNID(cellPngEnc, 0xE6154656, cellPngEnc_E6154656);
	REG_FNID(cellPngEnc, 0xFB4A4BF0, cellPngEnc_FB4A4BF0);
});
