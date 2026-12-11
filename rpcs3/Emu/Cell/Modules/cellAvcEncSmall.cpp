#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellAvcEncSmall);

error_code cellAvcEncSmallCancelAuInfo()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallCancelFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallCancelLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallCancelStream()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallClose()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallEncodeFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallGetAuInfo()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallGetFrameForInput()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallGetLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallGetResult()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallGetStream()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallGetVersion()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallOpen()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallOpenEx()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallOpenExt()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallQueryPresetParameter()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallQueryResource()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallReleaseLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallReopen()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallRestart()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallSendEncCommand()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmallSetEndPoint()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_2754D1BA()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_2E45E639()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_3B9F1828()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_469AEB02()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_4E3E873A()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_6138E01E()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_6515ED2C()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_7DB43EEF()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_86B90F60()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_9B749202()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_A5E2B77D()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_E58F551D()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

error_code cellAvcEncSmall_FD5D8533()
{
	UNIMPLEMENTED_FUNC(cellAvcEncSmall);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellAvcEncSmall)("cellAvcEncSmall", []()
{
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallCancelAuInfo);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallCancelFrame);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallCancelLocalDecodedFrame);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallCancelStream);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallClose);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallEncodeFrame);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallGetAuInfo);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallGetFrameForInput);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallGetLocalDecodedFrame);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallGetResult);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallGetStream);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallGetVersion);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallOpen);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallOpenEx);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallOpenExt);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallQueryPresetParameter);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallQueryResource);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallReleaseLocalDecodedFrame);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallReopen);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallRestart);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallSendEncCommand);
	REG_FUNC(cellAvcEncSmall, cellAvcEncSmallSetEndPoint);
	REG_FNID(cellAvcEncSmall, 0x2754D1BA, cellAvcEncSmall_2754D1BA);
	REG_FNID(cellAvcEncSmall, 0x2E45E639, cellAvcEncSmall_2E45E639);
	REG_FNID(cellAvcEncSmall, 0x3B9F1828, cellAvcEncSmall_3B9F1828);
	REG_FNID(cellAvcEncSmall, 0x469AEB02, cellAvcEncSmall_469AEB02);
	REG_FNID(cellAvcEncSmall, 0x4E3E873A, cellAvcEncSmall_4E3E873A);
	REG_FNID(cellAvcEncSmall, 0x6138E01E, cellAvcEncSmall_6138E01E);
	REG_FNID(cellAvcEncSmall, 0x6515ED2C, cellAvcEncSmall_6515ED2C);
	REG_FNID(cellAvcEncSmall, 0x7DB43EEF, cellAvcEncSmall_7DB43EEF);
	REG_FNID(cellAvcEncSmall, 0x86B90F60, cellAvcEncSmall_86B90F60);
	REG_FNID(cellAvcEncSmall, 0x9B749202, cellAvcEncSmall_9B749202);
	REG_FNID(cellAvcEncSmall, 0xA5E2B77D, cellAvcEncSmall_A5E2B77D);
	REG_FNID(cellAvcEncSmall, 0xE58F551D, cellAvcEncSmall_E58F551D);
	REG_FNID(cellAvcEncSmall, 0xFD5D8533, cellAvcEncSmall_FD5D8533);
});
