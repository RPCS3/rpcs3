#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellAsfParser2AStd);

error_code cellAsfParser2AStdCheckNeedMem()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdGetFrameData()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdGetNextFrameInfo()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdGetNonStreamObjectInfo()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdGetPacketInfo()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdGetStreamObjectInfo()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdInitParser()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdReadData()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdReadUChar8()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdSeekPacketNumber()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdSeekPacketOffset()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdSeekTime()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStdSkipFrameData()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStd_00C3C7E0()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStd_03BB1E7E()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStd_2E6F232B()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStd_4D6BF37A()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStd_A17B4C9D()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStd_BEDDECC9()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

error_code cellAsfParser2AStd_E53B246A()
{
	UNIMPLEMENTED_FUNC(cellAsfParser2AStd);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellAsfParser2AStd)("cellAsfParser2AStd", []()
{
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdCheckNeedMem);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdGetFrameData);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdGetNextFrameInfo);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdGetNonStreamObjectInfo);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdGetPacketInfo);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdGetStreamObjectInfo);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdInitParser);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdReadData);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdReadUChar8);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdSeekPacketNumber);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdSeekPacketOffset);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdSeekTime);
	REG_FUNC(cellAsfParser2AStd, cellAsfParser2AStdSkipFrameData);
	REG_FNID(cellAsfParser2AStd, 0x00C3C7E0, cellAsfParser2AStd_00C3C7E0);
	REG_FNID(cellAsfParser2AStd, 0x03BB1E7E, cellAsfParser2AStd_03BB1E7E);
	REG_FNID(cellAsfParser2AStd, 0x2E6F232B, cellAsfParser2AStd_2E6F232B);
	REG_FNID(cellAsfParser2AStd, 0x4D6BF37A, cellAsfParser2AStd_4D6BF37A);
	REG_FNID(cellAsfParser2AStd, 0xA17B4C9D, cellAsfParser2AStd_A17B4C9D);
	REG_FNID(cellAsfParser2AStd, 0xBEDDECC9, cellAsfParser2AStd_BEDDECC9);
	REG_FNID(cellAsfParser2AStd, 0xE53B246A, cellAsfParser2AStd_E53B246A);
});
