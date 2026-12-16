#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellAvchatJpgDec);

error_code cellAvchatJpgDecClose()
{
	UNIMPLEMENTED_FUNC(cellAvchatJpgDec);
	return CELL_OK;
}

error_code cellAvchatJpgDecDecodeData()
{
	UNIMPLEMENTED_FUNC(cellAvchatJpgDec);
	return CELL_OK;
}

error_code cellAvchatJpgDecDecodeData2()
{
	UNIMPLEMENTED_FUNC(cellAvchatJpgDec);
	return CELL_OK;
}

error_code cellAvchatJpgDecGetDecodeStatus()
{
	UNIMPLEMENTED_FUNC(cellAvchatJpgDec);
	return CELL_OK;
}

error_code cellAvchatJpgDecOpen()
{
	UNIMPLEMENTED_FUNC(cellAvchatJpgDec);
	return CELL_OK;
}

error_code cellAvchatJpgDecOpenExt()
{
	UNIMPLEMENTED_FUNC(cellAvchatJpgDec);
	return CELL_OK;
}

error_code cellAvchatJpgDecQueryAttr()
{
	UNIMPLEMENTED_FUNC(cellAvchatJpgDec);
	return CELL_OK;
}

error_code cellAvchatJpgDecSetEventInfo()
{
	UNIMPLEMENTED_FUNC(cellAvchatJpgDec);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellAvchatJpgDec)("cellAvchatJpgDec", []()
{
	REG_FUNC(cellAvchatJpgDec, cellAvchatJpgDecClose);
	REG_FUNC(cellAvchatJpgDec, cellAvchatJpgDecDecodeData);
	REG_FUNC(cellAvchatJpgDec, cellAvchatJpgDecDecodeData2);
	REG_FUNC(cellAvchatJpgDec, cellAvchatJpgDecGetDecodeStatus);
	REG_FUNC(cellAvchatJpgDec, cellAvchatJpgDecOpen);
	REG_FUNC(cellAvchatJpgDec, cellAvchatJpgDecOpenExt);
	REG_FUNC(cellAvchatJpgDec, cellAvchatJpgDecQueryAttr);
	REG_FUNC(cellAvchatJpgDec, cellAvchatJpgDecSetEventInfo);
});
